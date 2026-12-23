/* IR loading: a small strict WAV parser, offline resampling with libsoxr,
 * and the attenuate-only preamp. */
#include "convolver.h"
#include "pffft_double.h"
#include <soxr.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IRW_MAX_FILE (8u * 1024u * 1024u)

static uint32_t le16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }

static int fail(char *err, size_t n, const char *why) {
    if (err && n) snprintf(err, n, "%s", why);
    return -1;
}

void irw_free(CvIr *ir) {
    for (int c = 0; c < 4; c++) { free(ir->ch[c]); ir->ch[c] = NULL; }
    ir->channels = ir->frames = ir->rate = ir->delay = 0;
}

static float sample_at(const uint8_t *p, int fmt, int bits) {
    if (fmt == 3) {
        uint32_t u = le32(p);
        float f;
        memcpy(&f, &u, sizeof(f));
        return f;
    }
    if (bits == 16) return (float)(int16_t)le16(p) / 32768.0f;
    if (bits == 24) {
        int32_t v = (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24);
        return (float)((double)v / 2147483648.0);
    }
    return (float)((double)(int32_t)le32(p) / 2147483648.0);
}

static int parse(const uint8_t *d, size_t size, CvIr *ir, char *err, size_t errlen) {
    if (size < 44 || memcmp(d, "RIFF", 4) || memcmp(d + 8, "WAVE", 4)) return fail(err, errlen, "not a RIFF/WAVE file");

    const uint8_t *fmt = NULL, *data = NULL;
    size_t fmt_len = 0, data_len = 0, at = 12;
    while (at + 8 <= size) {
        size_t len = le32(d + at + 4);
        if (len > size - at - 8) return fail(err, errlen, "truncated chunk");
        if (!memcmp(d + at, "fmt ", 4)) { fmt = d + at + 8; fmt_len = len; }
        if (!memcmp(d + at, "data", 4)) { data = d + at + 8; data_len = len; }
        at += 8 + len + (len & 1);
    }
    if (!fmt || fmt_len < 16 || !data) return fail(err, errlen, "missing fmt or data chunk");

    int tag = (int)le16(fmt), channels = (int)le16(fmt + 2), bits = (int)le16(fmt + 14);
    uint32_t rate = le32(fmt + 4);
    int align = (int)le16(fmt + 12);
    if (tag == 0xFFFE) {
        if (fmt_len < 40) return fail(err, errlen, "short extensible fmt");
        tag = (int)le16(fmt + 24);
    }
    if (!((tag == 1 && (bits == 16 || bits == 24 || bits == 32)) || (tag == 3 && bits == 32)))
        return fail(err, errlen, "unsupported sample format");
    if (channels != 1 && channels != 2 && channels != 4) return fail(err, errlen, "channels must be 1, 2 or 4");
    if (rate < 8000 || rate > 768000) return fail(err, errlen, "unsupported sample rate");
    if (align != channels * bits / 8) return fail(err, errlen, "bad block align");
    size_t frames = data_len / (size_t)align;
    if (frames < 1) return fail(err, errlen, "no samples");
    /* up to 16x the output limit, so a high-rate IR can still be resampled down */
    if (frames > (size_t)CV_MAX_IR_FRAMES * 16) return fail(err, errlen, "IR too long");

    ir->channels = channels;
    ir->frames = (int)frames;
    ir->rate = (int)rate;
    for (int c = 0; c < channels; c++) {
        ir->ch[c] = malloc(frames * sizeof(float));
        if (!ir->ch[c]) return fail(err, errlen, "out of memory");
        for (size_t i = 0; i < frames; i++) {
            float v = sample_at(data + i * (size_t)align + (size_t)c * (size_t)(bits / 8), tag, bits);
            if (!isfinite(v) || fabsf(v) > 1000.0f) return fail(err, errlen, "invalid sample value");
            ir->ch[c][i] = v;
        }
    }
    return 0;
}

static int gcd(int a, int b) { while (b) { int t = a % b; a = b; b = t; } return a; }

/* Resample if needed and put CV_PREDELAY (or slightly more) frames of silence
 * in front: a resampled impulse rings on both sides of its peak. The padding
 * is a whole number of samples at both rates, so the delay stays exact. */
static int condition(CvIr *ir, int out_rate, char *err, size_t errlen) {
    int g = gcd(ir->rate, out_rate);
    int unit_in = ir->rate / g, unit_out = out_rate / g;
    int k = (CV_PREDELAY + unit_out - 1) / unit_out;
    if (unit_out > CV_MAX_DELAY || k * unit_out > CV_MAX_DELAY) return fail(err, errlen, "unsupported sample rate");
    int pad_in = k * unit_in, delay = k * unit_out;

    double ratio = (double)out_rate / (double)ir->rate;
    size_t body = (size_t)(((uint64_t)ir->frames * (uint64_t)unit_out + (uint64_t)unit_in - 1) / (uint64_t)unit_in);
    if (body > CV_MAX_IR_FRAMES) return fail(err, errlen, "IR too long at the output rate");
    size_t want = body + (size_t)delay, have = (size_t)pad_in + (size_t)ir->frames;
    soxr_io_spec_t io = soxr_io_spec(SOXR_FLOAT32_I, SOXR_FLOAT32_I);
    soxr_quality_spec_t q = soxr_quality_spec(SOXR_VHQ, 0);
    for (int c = 0; c < ir->channels; c++) {
        float *out = calloc(want, sizeof(float));
        if (!out) return fail(err, errlen, "out of memory");
        if (ir->rate == out_rate) {
            memcpy(out + delay, ir->ch[c], (size_t)ir->frames * sizeof(float));
        } else {
            float *in = calloc(have, sizeof(float));
            if (!in) { free(out); return fail(err, errlen, "out of memory"); }
            memcpy(in + pad_in, ir->ch[c], (size_t)ir->frames * sizeof(float));
            size_t done = 0;
            soxr_error_t e = soxr_oneshot(ir->rate, out_rate, 1, in, have, NULL, out, want, &done, &io, &q, NULL);
            free(in);
            if (e) { free(out); return fail(err, errlen, "resampling failed"); }
            /* An impulse response is a filter, not a recording: keep its gain, not its level. */
            for (size_t i = 0; i < want; i++) out[i] = (float)(out[i] / ratio);
        }
        free(ir->ch[c]);
        ir->ch[c] = out;
    }
    ir->frames = (int)want;
    ir->rate = out_rate;
    ir->delay = delay;
    return 0;
}

int irw_load(const char *path, int out_rate, CvIr *ir, char *err, size_t errlen) {
    memset(ir, 0, sizeof(*ir));
    FILE *f = fopen(path, "rb");
    if (!f) return fail(err, errlen, "cannot open");
    uint8_t *d = malloc(IRW_MAX_FILE + 1);
    size_t size = d ? fread(d, 1, IRW_MAX_FILE + 1, f) : 0;
    fclose(f);
    if (!d) return fail(err, errlen, "out of memory");

    int rc = size > IRW_MAX_FILE ? fail(err, errlen, "file too large") : parse(d, size, ir, err, errlen);
    free(d);
    if (rc == 0) rc = condition(ir, out_rate > 0 ? out_rate : ir->rate, err, errlen);
    if (rc != 0) irw_free(ir);
    return rc;
}
float irw_peak_gain(const CvIr *ir) {
    int n = 8192;
    while (n < ir->frames * 4) n *= 2;
    PFFFTD_Setup *s = pffftd_new_setup(n, PFFFT_REAL);
    double *t = pffftd_aligned_malloc((size_t)n * sizeof(double));
    double *z = pffftd_aligned_malloc((size_t)n * sizeof(double));
    double *w = pffftd_aligned_malloc((size_t)n * sizeof(double));
    double *mag[2] = { calloc((size_t)n / 2 + 1, sizeof(double)), calloc((size_t)n / 2 + 1, sizeof(double)) };
    double peak = 1.0;
    if (s && t && z && w && mag[0] && mag[1]) {
        peak = 0.0;
        for (int c = 0; c < ir->channels; c++) {
            /* output fed by this IR channel: mono feeds both equally, so one is enough */
            int out = ir->channels == 4 ? (c & 1) : c;
            memset(t, 0, (size_t)n * sizeof(double));
            for (int i = 0; i < ir->frames; i++) t[i] = ir->ch[c][i];
            pffftd_transform_ordered(s, t, z, w, PFFFT_FORWARD);
            mag[out][0] += fabs(z[0]);
            mag[out][n / 2] += fabs(z[1]);
            for (int k = 1; k < n / 2; k++) mag[out][k] += hypot(z[2 * k], z[2 * k + 1]);
        }
        for (int o = 0; o < 2; o++)
            for (int k = 0; k <= n / 2; k++)
                if (mag[o][k] > peak) peak = mag[o][k];
    }
    free(mag[0]);
    free(mag[1]);
    pffftd_aligned_free(t);
    pffftd_aligned_free(z);
    pffftd_aligned_free(w);
    if (s) pffftd_destroy_setup(s);
    return (float)peak;
}

float irw_safe_gain(const CvIr *ir) {
    float peak = irw_peak_gain(ir);
    return peak > 1.0f ? 1.0f / peak : 1.0f;
}
