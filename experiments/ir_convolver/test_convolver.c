/* Correctness tests: every backend against a double-precision direct sum. */
#include "convolver.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail = 0;
#define CHECK(cond, ...) do { if (!(cond)) { g_fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static uint32_t g_seed = 1;
static float noise(void) {
    g_seed = g_seed * 1664525u + 1013904223u;
    return (float)((int32_t)g_seed) / 2147483648.0f;
}

static CvIr make_ir(int channels, int frames) {
    CvIr ir = { { 0 }, channels, frames, 44100, 0 };
    for (int c = 0; c < channels; c++) {
        ir.ch[c] = malloc((size_t)frames * sizeof(float));
        for (int i = 0; i < frames; i++) ir.ch[c][i] = noise() * expf(-4.0f * (float)i / (float)frames) * 0.05f;
    }
    return ir;
}

static void reference(const CvIr *ir, const float *in, double *out, int frames) {
    memset(out, 0, (size_t)frames * 2 * sizeof(double));
    for (int src = 0; src < 2; src++) {
        for (int dst = 0; dst < 2; dst++) {
            const float *h;
            if (ir->channels == 4) h = ir->ch[src * 2 + dst];
            else if (src != dst) continue;
            else h = ir->ch[ir->channels == 2 ? src : 0];
            for (int n = 0; n < frames; n++) {
                double y = 0;
                for (int k = 0; k < ir->frames && k <= n; k++) y += (double)h[k] * in[2 * (n - k) + src];
                out[2 * n + dst] += y;
            }
        }
    }
}

static double error_db(const float *got, const double *want, int count) {
    double e = 0, s = 0;
    for (int i = 0; i < count; i++) {
        e += (got[i] - want[i]) * (got[i] - want[i]);
        s += want[i] * want[i];
    }
    return 10.0 * log10(e / s + 1e-30);
}

static void test_impulse(CvBackend be, int block) {
    float one = 1.0f;
    CvIr ir = { { &one }, 1, 1, 44100, 0 };
    Conv *c = cv_create(&ir, block, be, 1.0f);
    CHECK(c != NULL, "%s create", cv_backend_name(be));
    if (!c) return;
    int frames = block * 4;
    float *in = malloc((size_t)frames * 8), *out = malloc((size_t)frames * 8);
    for (int i = 0; i < frames * 2; i++) in[i] = noise() * 0.9f;
    for (int b = 0; b < 4; b++) cv_process(c, in + 2 * block * b, out + 2 * block * b);
    double worst = 0;
    for (int i = 0; i < frames * 2; i++) worst = fmax(worst, fabs(out[i] - in[i]));
    double db = 20 * log10(worst + 1e-30);
    printf("  unit impulse %-12s block %5d: max error %.1f dBFS\n", cv_backend_name(be), block, db);
    CHECK(db < -120.0, "%s impulse error %.1f dB", cv_backend_name(be), db);
    free(in);
    free(out);
    cv_destroy(c);
}

static void test_reference(CvBackend be, int block, int irlen, int channels) {
    CvIr ir = make_ir(channels, irlen);
    int blocks = (irlen + block * 3) / block + 1, frames = blocks * block;
    float *in = malloc((size_t)frames * 8), *out = malloc((size_t)frames * 8);
    double *want = malloc((size_t)frames * 16);
    for (int i = 0; i < frames * 2; i++) in[i] = noise() * 0.5f;
    reference(&ir, in, want, frames);
    Conv *c = cv_create(&ir, block, be, 1.0f);
    CHECK(c != NULL, "%s create", cv_backend_name(be));
    if (c) {
        for (int b = 0; b < blocks; b++) cv_process(c, in + 2 * block * b, out + 2 * block * b);
        double db = error_db(out, want, frames * 2);
        printf("  vs direct sum %-12s block %5d ir %5d x%d: %.1f dB\n", cv_backend_name(be), block, irlen, channels, db);
        CHECK(db < -120.0, "%s reference error %.1f dB", cv_backend_name(be), db);
    }
    cv_destroy(c);
    free(in);
    free(out);
    free(want);
    for (int k = 0; k < channels; k++) free(ir.ch[k]);
}

static void run_stream(CvStream *s, const float *in, float *out, int frames) {
    int at = 0;
    while (at < frames) {
        int n = 1 + (int)(fabsf(noise()) * 700.0f);
        if (n > frames - at) n = frames - at;
        cvs_process(s, in + 2 * at, out + 2 * at, n);
        at += n;
    }
}

static void test_stream(void) {
    const int block = 1024, frames = 1024 * 12;
    CvIr ir = make_ir(2, 3000);
    float *in = malloc((size_t)frames * 8), *out = malloc((size_t)frames * 8), *want = malloc((size_t)frames * 8);

    /* odd chunk sizes give the same samples as whole blocks, one block late */
    for (int i = 0; i < frames * 2; i++) in[i] = noise() * 0.5f;
    Conv *ref = cv_create(&ir, block, CV_PFFFT_F, 1.0f);
    for (int b = 0; b < frames / block; b++) cv_process(ref, in + 2 * block * b, want + 2 * block * b);
    CvStream *s = cvs_create(cv_create(&ir, block, CV_PFFFT_F, 1.0f), block, 44100);
    run_stream(s, in, out, frames);
    CHECK(!memcmp(out + 2 * block, want, (size_t)(frames - block) * 8), "chunked output differs from block output");
    cvs_destroy(s);

    /* bypass: once faded out, exactly the input delayed by one block */
    s = cvs_create(cv_create(&ir, block, CV_PFFFT_F, 1.0f), block, 44100);
    cvs_set_bypass(s, 1);
    run_stream(s, in, out, frames);
    CHECK(!memcmp(out + 2 * (block * 3), in + 2 * (block * 2), (size_t)(block * 8) * 8), "bypass is not a pure delay");
    cvs_destroy(s);

    /* IR switch and bypass toggles on a DC input: no steps */
    float h1 = 0.5f, h2 = -0.5f;
    CvIr a = { { &h1 }, 1, 1, 44100, 0 }, b = { { &h2 }, 1, 1, 44100, 0 };
    for (int i = 0; i < frames * 2; i++) in[i] = 0.8f;
    s = cvs_create(cv_create(&a, block, CV_PFFFT_F, 1.0f), block, 44100);
    cvs_process(s, in, out, block * 3);
    cvs_set_conv(s, cv_create(&b, block, CV_PFFFT_F, 1.0f));
    cvs_process(s, in + 2 * block * 3, out + 2 * block * 3, block * 3);
    cvs_set_bypass(s, 1);
    cvs_process(s, in + 2 * block * 6, out + 2 * block * 6, block * 3);
    cvs_set_bypass(s, 0);
    cvs_process(s, in + 2 * block * 9, out + 2 * block * 9, block * 3);
    float jump = 0;
    for (int i = block + 1; i < frames; i++) jump = fmaxf(jump, fabsf(out[2 * i] - out[2 * (i - 1)]));
    printf("  switch/bypass largest step on DC: %.5f\n", jump);
    CHECK(jump < 0.005f, "click: step %.4f", jump);
    CHECK(fabsf(out[2 * (frames - 1)] + 0.4f) < 1e-4f, "switched IR not active");
    cvs_destroy(s);

    cv_destroy(ref);
    free(in);
    free(out);
    free(want);
    free(ir.ch[0]);
    free(ir.ch[1]);
}

static void put(FILE *f, uint32_t v, int bytes) {
    for (int i = 0; i < bytes; i++) fputc((int)(v >> (8 * i)) & 0xff, f);
}

static void write_wav(const char *path, int tag, int bits, int channels, int rate, int frames, int cut) {
    FILE *f = fopen(path, "wb");
    int align = channels * bits / 8;
    fwrite("RIFF", 1, 4, f);
    put(f, (uint32_t)(36 + frames * align), 4);
    fwrite("WAVEfmt ", 1, 8, f);
    put(f, 16, 4);
    put(f, (uint32_t)tag, 2);
    put(f, (uint32_t)channels, 2);
    put(f, (uint32_t)rate, 4);
    put(f, (uint32_t)(rate * align), 4);
    put(f, (uint32_t)align, 2);
    put(f, (uint32_t)bits, 2);
    fwrite("data", 1, 4, f);
    put(f, (uint32_t)(frames * align), 4);
    for (int i = 0; i < frames - cut; i++) {
        for (int c = 0; c < channels; c++) {
            float v = i == 0 ? 0.5f : 0.0f;
            if (tag == 3) { uint32_t u; memcpy(&u, &v, 4); put(f, u, 4); }
            else put(f, (uint32_t)(int32_t)(v * (float)(1u << (bits - 1))), bits / 8);
        }
    }
    fclose(f);
}

static void test_wav(const char *dir) {
    char path[512], err[64] = "";
    snprintf(path, sizeof(path), "%s/irtest.wav", dir);
    static const int fmts[4][2] = { { 1, 16 }, { 1, 24 }, { 1, 32 }, { 3, 32 } };
    for (int i = 0; i < 4; i++) {
        CvIr ir;
        write_wav(path, fmts[i][0], fmts[i][1], 2, 44100, 100, 0);
        int rc = irw_load(path, 0, &ir, err, sizeof(err));
        CHECK(rc == 0 && ir.frames == 100 + CV_PREDELAY && ir.delay == CV_PREDELAY && ir.channels == 2 && fabsf(ir.ch[1][CV_PREDELAY] - 0.5f) < 1e-4f,
              "load tag %d bits %d: %s", fmts[i][0], fmts[i][1], rc ? err : "wrong data");
        if (rc == 0) irw_free(&ir);
    }
    CvIr ir;
    struct { int tag, bits, ch, rate, frames, cut; const char *what; } bad[] = {
        { 1, 8, 2, 44100, 100, 0, "8-bit" },
        { 1, 16, 6, 44100, 100, 0, "6 channels" },
        { 1, 16, 1, 44100, CV_MAX_IR_FRAMES + 1, 0, "too long" },
        { 1, 16, 2, 44100, 100, 50, "truncated" },
        { 1, 16, 1, 1000, 100, 0, "bad rate" },
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        write_wav(path, bad[i].tag, bad[i].bits, bad[i].ch, bad[i].rate, bad[i].frames, bad[i].cut);
        CHECK(irw_load(path, 0, &ir, err, sizeof(err)) != 0, "accepted %s", bad[i].what);
    }
    /* resampled IR keeps its filter gain */
    write_wav(path, 3, 32, 1, 48000, 512, 0);
    int rc = irw_load(path, 44100, &ir, err, sizeof(err));
    CHECK(rc == 0, "resample: %s", err);
    if (rc == 0) {
        float g = irw_peak_gain(&ir);
        printf("  48k impulse (gain 0.5) resampled to 44.1k: peak gain %.4f\n", g);
        CHECK(fabsf(g - 0.5f) < 0.005f, "resampled gain %.4f", g);
        int peak = 0;
        for (int i = 1; i < ir.frames; i++) if (fabsf(ir.ch[0][i]) > fabsf(ir.ch[0][peak])) peak = i;
        CHECK(peak == ir.delay, "resampled impulse at %d, delay says %d", peak, ir.delay);
        irw_free(&ir);
    }
    /* a loaded unit impulse through the stream: wet and dry line up */
    write_wav(path, 3, 32, 1, 44100, 1, 0);
    if (irw_load(path, 44100, &ir, err, sizeof(err)) == 0) {
        CvStream *s = cvs_create(cv_create(&ir, 1024, CV_PFFFT_F, 2.0f), 1024, 44100);
        static float in[8192 * 2], out[8192 * 2];
        for (int i = 0; i < 8192 * 2; i++) in[i] = noise() * 0.5f;
        cvs_set_mix(s, 0.5f);
        cvs_process(s, in, out, 8192);
        int lat = cvs_latency(s);
        double worst = 0;
        for (int i = 4096; i < 8192; i++) worst = fmax(worst, fabs(out[2 * i] - in[2 * (i - lat)]));
        CHECK(lat == 1024 + CV_PREDELAY && worst < 1e-5, "dry/wet alignment, latency %d error %g", lat, worst);
        cvs_destroy(s);
        irw_free(&ir);
    }
    float loud = 4.0f;
    CvIr l = { { &loud }, 1, 1, 44100, 0 };
    CHECK(fabsf(irw_safe_gain(&l) - 0.25f) < 1e-6f, "safe gain");
    remove(path);
}

int main(int argc, char **argv) {
    const char *tmp = argc > 1 ? argv[1] : "/tmp";
    for (int be = 0; be < CV_BACKEND_COUNT; be++) {
        if (!cv_backend_available((CvBackend)be)) continue;
        test_impulse((CvBackend)be, 1024);
        test_impulse((CvBackend)be, 2048);
        test_reference((CvBackend)be, 1024, 5000, 2);
        test_reference((CvBackend)be, 2048, 5000, 4);
        test_reference((CvBackend)be, 256, 100, 1);
    }
    test_reference(CV_PFFFT_F, 4096, 65536, 4);
    test_reference(CV_PFFFT_D, 4096, 65536, 4);
    test_stream();
    test_wav(tmp);
    printf(g_fail ? "test_convolver: %d FAILED\n" : "test_convolver: OK\n", g_fail);
    return g_fail != 0;
}
