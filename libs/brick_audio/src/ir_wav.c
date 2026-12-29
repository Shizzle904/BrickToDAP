/* IR loading: a small strict WAV parser and offline resampling with libsoxr. */
#include "ir_fx.h"
#include "ir_internal.h"
#include <soxr.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IR_MAX_FILE (8u * 1024u * 1024u)

static uint32_t le16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }

static int fail(char *err, size_t n, const char *why) {
    if (err && n) snprintf(err, n, "%s", why);
    return -1;
}

void ir_data_free(IrData *ir) {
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

static int parse(const uint8_t *d, size_t size, IrData *ir, char *err, size_t errlen) {
    if (size < 44 || memcmp(d, "RIFF", 4) || memcmp(d + 8, "WAVE", 4)) return fail(err, errlen, "not a WAV file");

    const uint8_t *fmt = NULL, *data = NULL;
    size_t fmt_len = 0, data_len = 0, at = 12;
    while (at + 8 <= size) {
        size_t len = le32(d + at + 4);
        if (len > size - at - 8) return fail(err, errlen, "truncated file");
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
    /* the limit is a duration; refuse before allocating */
    if ((uint64_t)frames * 44100u > (uint64_t)IRFX_MAX_FRAMES_44K * rate) return fail(err, errlen, "IR longer than 1.49 s");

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

/* What a broadband signal gains in power, for the louder output. Measured on the
 * file's own samples so that it does not depend on the stream rate. */
static double energy_of(const IrData *ir) {
    double e[2] = { 0, 0 };
    for (int c = 0; c < ir->channels; c++) {
        double s = 0;
        for (int i = 0; i < ir->frames; i++) s += (double)ir->ch[c][i] * ir->ch[c][i];
        if (ir->channels == 1) e[0] = e[1] = s;
        else e[ir->channels == 4 ? (c & 1) : c] += s;
    }
    return e[0] > e[1] ? e[0] : e[1];
}

static int gcd(int a, int b) { while (b) { int t = a % b; a = b; b = t; } return a; }

/* Resample if needed and put IR_PREDELAY (or slightly more) frames of silence
 * in front. A resampled impulse rings on both sides of its peak, so a resampled
 * IR keeps as much room behind it too. The padding is a whole number of samples
 * at both rates, so the delay stays exact. */
static int condition(IrData *ir, int out_rate, char *err, size_t errlen) {
    int g = gcd(ir->rate, out_rate);
    int unit_in = ir->rate / g, unit_out = out_rate / g;
    int k = (IR_PREDELAY + unit_out - 1) / unit_out;
    if (unit_out > IR_MAX_DELAY || k * unit_out > IR_MAX_DELAY) return fail(err, errlen, "unsupported sample rate");
    int pad_in = k * unit_in, delay = k * unit_out;

    double ratio = (double)out_rate / (double)ir->rate;
    size_t body = (size_t)(((uint64_t)ir->frames * (uint64_t)unit_out + (uint64_t)unit_in - 1) / (uint64_t)unit_in);
    int tail = ir->rate == out_rate ? 0 : delay, tail_in = tail ? pad_in : 0;
    size_t want = body + (size_t)delay + (size_t)tail, have = (size_t)pad_in + (size_t)ir->frames + (size_t)tail_in;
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
    ir->tail = tail;
    return 0;
}

int irfx_probe_wav(const char *path, double *seconds, int *channels, char *err, size_t errlen) {
    if (!path || !path[0]) return fail(err, errlen, "cannot open");
    FILE *f = fopen(path, "rb");
    if (!f) return fail(err, errlen, "cannot open");
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return fail(err, errlen, "cannot open"); }
    long fsz = ftell(f);
    if (fsz < 0 || (unsigned long)fsz > IR_MAX_FILE) { fclose(f); return fail(err, errlen, "file too large"); }
    if (fsz < 44 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return fail(err, errlen, "not a WAV file"); }

    uint8_t riff[12];
    if (fread(riff, 1, 12, f) != 12 || memcmp(riff, "RIFF", 4) || memcmp(riff + 8, "WAVE", 4)) {
        fclose(f);
        return fail(err, errlen, "not a WAV file");
    }

    int have_fmt = 0, have_data = 0;
    uint8_t fmt[40];
    size_t fmt_len = 0, data_len = 0;
    unsigned long at = 12;
    unsigned long size = (unsigned long)fsz;
    while (at + 8 <= size) {
        uint8_t chdr[8];
        if (fseek(f, (long)at, SEEK_SET) != 0 || fread(chdr, 1, 8, f) != 8) {
            fclose(f);
            return fail(err, errlen, "truncated file");
        }
        size_t len = le32(chdr + 4);
        if (len > size - at - 8) {
            fclose(f);
            return fail(err, errlen, "truncated file");
        }
        if (!memcmp(chdr, "fmt ", 4)) {
            fmt_len = len;
            size_t rlen = len < sizeof(fmt) ? len : sizeof(fmt);
            if (rlen > 0 && fread(fmt, 1, rlen, f) != rlen) {
                fclose(f);
                return fail(err, errlen, "truncated file");
            }
            have_fmt = 1;
        } else if (!memcmp(chdr, "data", 4)) {
            data_len = len;
            have_data = 1;
        }
        at += 8 + (unsigned long)len + (unsigned long)(len & 1);
    }
    fclose(f);

    if (!have_fmt || fmt_len < 16 || !have_data) return fail(err, errlen, "missing fmt or data chunk");
    int tag = (int)le16(fmt), ch = (int)le16(fmt + 2), bits = (int)le16(fmt + 14);
    uint32_t rate = le32(fmt + 4);
    int align = (int)le16(fmt + 12);
    if (tag == 0xFFFE) {
        if (fmt_len < 40) return fail(err, errlen, "short extensible fmt");
        tag = (int)le16(fmt + 24);
    }
    if (!((tag == 1 && (bits == 16 || bits == 24 || bits == 32)) || (tag == 3 && bits == 32)))
        return fail(err, errlen, "unsupported sample format");
    if (ch != 1 && ch != 2 && ch != 4) return fail(err, errlen, "channels must be 1, 2 or 4");
    if (rate < 8000 || rate > 768000) return fail(err, errlen, "unsupported sample rate");
    if (align != ch * bits / 8) return fail(err, errlen, "bad block align");
    size_t frames = data_len / (size_t)align;
    if (frames < 1) return fail(err, errlen, "no samples");
    if ((uint64_t)frames * 44100u > (uint64_t)IRFX_MAX_FRAMES_44K * rate) return fail(err, errlen, "IR longer than 1.49 s");

    if (seconds) *seconds = (double)frames / (double)rate;
    if (channels) *channels = ch;
    return 0;
}

int ir_load(const char *path, int out_rate, IrData *ir, char *err, size_t errlen) {
    memset(ir, 0, sizeof(*ir));
    FILE *f = fopen(path, "rb");
    if (!f) return fail(err, errlen, "cannot open");
    long size = -1;
    if (fseek(f, 0, SEEK_END) == 0) size = ftell(f);
    if (size < 0 || (unsigned long)size > IR_MAX_FILE || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return fail(err, errlen, "file too large");
    }
    uint8_t *d = malloc((size_t)size + 1);
    size_t got = d ? fread(d, 1, (size_t)size, f) : 0;
    fclose(f);
    if (!d) return fail(err, errlen, "out of memory");

    int rc = parse(d, got, ir, err, errlen);
    free(d);
    if (rc == 0) {
        ir->energy = energy_of(ir);
        if (!(ir->energy > 1e-12)) rc = fail(err, errlen, "IR is silent");
    }
    if (rc == 0) rc = condition(ir, out_rate, err, errlen);
    if (rc != 0) ir_data_free(ir);
    return rc;
}
