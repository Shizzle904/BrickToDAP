/* ir_fx against a double-precision direct sum, plus its loader, loudness,
 * limiter, latency and track-boundary behaviour. */
#include "ir_fx.h"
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

static void put(FILE *f, uint32_t v, int bytes) {
    for (int i = 0; i < bytes; i++) fputc((int)(v >> (8 * i)) & 0xff, f);
}

/* h[c][i]; `cut` frames are declared but not written. */
static void write_wav(const char *path, int tag, int bits, int channels, int rate,
                      float *const h[], int frames, int cut) {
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
            float v = h ? h[c][i] : 0.25f;
            if (tag == 3) { uint32_t u; memcpy(&u, &v, 4); put(f, u, 4); }
            else put(f, (uint32_t)(int32_t)(v * (float)(1u << (bits - 1))), bits / 8);
        }
    }
    fclose(f);
}

/* Feeds `frames` frames in random chunk sizes. */
static void run(IrFx *fx, float *lr, int frames) {
    int at = 0;
    while (at < frames) {
        int n = 1 + (int)(fabsf(noise()) * 700.0f);
        if (n > frames - at) n = frames - at;
        irfx_process(fx, lr + 2 * at, n);
        at += n;
    }
}

static IrFx *open_fx(const char *path, int rate, float mix) {
    char err[64] = "";
    IrFx *fx = irfx_open(path, rate, mix, err, sizeof(err));
    CHECK(fx != NULL, "open: %s", err);
    if (!fx) exit(1);
    return fx;
}

/* Output equals the direct sum with the energy gain, one latency late. The input
 * is quiet enough that the limiter stays out of it. */
static void test_reference(const char *path, int channels, int irlen, int rate) {
    float *h[4];
    double energy[2] = { 0, 0 };
    for (int c = 0; c < channels; c++) {
        h[c] = malloc((size_t)irlen * sizeof(float));
        for (int i = 0; i < irlen; i++) h[c][i] = noise() * expf(-4.0f * (float)i / (float)irlen) * 0.05f;
        double s = 0;
        for (int i = 0; i < irlen; i++) s += (double)h[c][i] * h[c][i];
        if (channels == 1) energy[0] = energy[1] = s;
        else energy[channels == 4 ? (c & 1) : c] += s;
    }
    double gain = 1.0 / sqrt(energy[0] > energy[1] ? energy[0] : energy[1]);
    write_wav(path, 3, 32, channels, rate, h, irlen, 0);
    IrFx *fx = open_fx(path, rate, 1.0f);

    int lat = irfx_latency(fx), frames = irlen + lat + 9000;
    float *in = malloc((size_t)frames * 8), *out = malloc((size_t)frames * 8);
    for (int i = 0; i < frames * 2; i++) in[i] = noise() * 0.1f;
    memcpy(out, in, (size_t)frames * 8);
    run(fx, out, frames);

    double e = 0, s = 0, peak = 0;
    for (int n = 0; n < frames - lat; n += 7) {         /* every 7th frame keeps the direct sum quick */
        for (int o = 0; o < 2; o++) {
            double y = 0;
            for (int src = 0; src < 2; src++) {
                const float *hh;
                if (channels == 4) hh = h[src * 2 + o];
                else if (src != o) continue;
                else hh = h[channels == 2 ? src : 0];
                for (int k = 0; k < irlen && k <= n; k++) y += (double)hh[k] * in[2 * (n - k) + src];
            }
            y *= gain;
            double d = out[2 * (n + lat) + o] - y;
            e += d * d;
            s += y * y;
            if (fabs(y) > peak) peak = fabs(y);
        }
    }
    double db = 10.0 * log10(e / s + 1e-30);
    printf("  vs direct sum: rate %6d ir %5d x%d latency %5d, peak %.2f: %.1f dB\n", rate, irlen, channels, lat, peak, db);
    CHECK(db < -110.0, "reference error %.1f dB", db);
    CHECK(peak < 0.98, "test signal reaches the limiter");

    irfx_close(fx);
    free(in);
    free(out);
    for (int c = 0; c < channels; c++) free(h[c]);
}

/* A unit impulse at any mix is a pure delay of the reported latency. */
static void test_delay(const char *path) {
    float one = 1.0f, *h[1] = { &one };
    write_wav(path, 3, 32, 1, 44100, h, 1, 0);
    static const int rates[] = { 44100, 48000, 96000, 192000 };
    static const float mixes[] = { 0.0f, 0.5f, 1.0f };
    for (int r = 0; r < 4; r++) {
        for (int m = 0; m < 3; m++) {
            IrFx *fx = open_fx(path, rates[r], mixes[m]);
            int lat = irfx_latency(fx), frames = lat + 20000;
            float *in = malloc((size_t)frames * 8), *out = malloc((size_t)frames * 8);
            /* a slow sine: inside the band at every rate, so the resampled "impulse" leaves it alone */
            for (int i = 0; i < frames; i++) in[2 * i] = in[2 * i + 1] = 0.5f * sinf((float)i * 6.2831853f * 440.0f / (float)rates[r]);
            memcpy(out, in, (size_t)frames * 8);
            run(fx, out, frames);
            double worst = 0;
            for (int i = lat + 4000; i < frames; i++) worst = fmax(worst, fabs(out[2 * i] - in[2 * (i - lat)]));
            CHECK(worst < 2e-3, "rate %d mix %.1f latency %d: error %g", rates[r], mixes[m], lat, worst);
            if (m == 2) printf("  rate %6d: latency %5d frames = %.1f ms, delay error %.2g\n", rates[r], lat, lat * 1000.0 / rates[r], worst);
            irfx_close(fx);
            free(in);
            free(out);
        }
    }
}

/* Feeding a track, taking its tail and feeding the next must equal one long feed. */
static void test_tracks(const char *path) {
    float *h[2];
    for (int c = 0; c < 2; c++) {
        h[c] = malloc(3000 * sizeof(float));
        for (int i = 0; i < 3000; i++) h[c][i] = noise() * expf(-(float)i / 500.0f);
    }
    write_wav(path, 3, 32, 2, 44100, h, 3000, 0);
    IrFx *whole = open_fx(path, 44100, 0.7f), *split = open_fx(path, 44100, 0.7f);
    int lat = irfx_latency(whole), a = 7001, b = 9000, frames = a + b + lat;
    float *in = calloc((size_t)frames, 8), *ref = malloc((size_t)frames * 8), *got = malloc((size_t)frames * 8);
    for (int i = 0; i < (a + b) * 2; i++) in[i] = noise() * 0.6f;      /* loud: exercises the limiter too */
    memcpy(ref, in, (size_t)frames * 8);
    irfx_process(whole, ref, frames);

    float *tail = malloc((size_t)lat * 8);
    memcpy(got, in, (size_t)(a + b) * 8);
    run(split, got, a);
    CHECK(irfx_tail(split, tail, lat - 1) == 0, "tail ignored its capacity");
    CHECK(irfx_tail(split, tail, lat) == lat, "tail length");
    run(split, got + 2 * a, b);

    CHECK(!memcmp(got, ref, (size_t)(a + b) * 8), "the tail disturbed the following track");
    /* ring of the first track up to its end, as if silence followed */
    double worst = 0;
    IrFx *cut = open_fx(path, 44100, 0.7f);
    float *silent = calloc((size_t)(a + lat), 8);
    memcpy(silent, in, (size_t)a * 8);
    irfx_process(cut, silent, a + lat);
    for (int i = 0; i < lat * 2; i++) worst = fmax(worst, fabs(tail[i] - silent[2 * a + i]));
    CHECK(worst == 0.0, "tail differs from feeding silence by %g", worst);

    irfx_reset(split);
    memcpy(got, in, (size_t)frames * 8);
    irfx_process(split, got, frames);
    CHECK(!memcmp(got, ref, (size_t)frames * 8), "reset does not restore the start state");

    irfx_close(whole);
    irfx_close(split);
    irfx_close(cut);
    free(in); free(ref); free(got); free(tail); free(silent); free(h[0]); free(h[1]);
}

/* A player's stage: each track comes out whole and aligned, and the filter
 * memory runs across the boundary as in one long file. */
static void test_player(const char *path) {
    float *h[1];
    h[0] = malloc(2000 * sizeof(float));
    for (int i = 0; i < 2000; i++) h[0][i] = noise() * expf(-(float)i / 300.0f) * 0.1f;
    write_wav(path, 3, 32, 1, 44100, h, 2000, 0);
    const int len[3] = { 20000, 100, 9000 }, total = 29100;
    float *in = malloc((size_t)total * 8), *got = malloc((size_t)total * 8), *ref, *tail;
    for (int i = 0; i < total * 2; i++) in[i] = noise() * 0.1f;

    IrFx *whole = open_fx(path, 44100, 1.0f);
    int lat = irfx_latency(whole);
    ref = calloc((size_t)(total + lat), 8);
    memcpy(ref, in, (size_t)total * 8);
    irfx_process(whole, ref, total + lat);

    IrTrack t;
    memset(&t, 0, sizeof(t));
    int at = 0, out = 0;
    for (int k = 0; k < 3; k++) {
        irtrack_begin(&t, path, 44100, 1.0f, 7);
        CHECK(t.on, "player stage did not start");
        float *chunk = malloc((size_t)len[k] * 8);
        memcpy(chunk, in + 2 * at, (size_t)len[k] * 8);
        int n = irtrack_render(&t, chunk, len[k]);
        memcpy(got + 2 * out, chunk, (size_t)n * 8);
        out += n;
        int m = irtrack_tail(&t, &tail);
        CHECK(n + m == len[k], "track %d: %d frames in, %d out", k, len[k], n + m);
        memcpy(got + 2 * out, tail, (size_t)m * 8);
        out += m;
        at += len[k];
        free(chunk);
    }
    double worst = 0;
    int bounds[2] = { len[0], len[0] + len[1] };
    for (int i = 0; i < total; i++) {
        /* the last `lat` frames of a track hear silence ahead of them, not the next track */
        if ((i >= bounds[0] - lat && i < bounds[1]) || i >= total - lat) continue;
        worst = fmax(worst, fabs(got[2 * i] - ref[2 * (i + lat)]));
    }
    CHECK(worst < 1e-6, "tracks differ from one long file by %g", worst);
    irtrack_begin(&t, "", 44100, 1.0f, 8);
    CHECK(!t.on && irtrack_render(&t, got, 100) == 100 && irtrack_tail(&t, &tail) == 0, "off stage is not transparent");
    irtrack_free(&t);
    irfx_close(whole);
    free(in); free(got); free(ref); free(h[0]);
}

static void test_level(const char *path) {
    /* two equal taps: energy 0.5, so the filter is raised by sqrt(2); peaks are limited */
    float tap[2] = { 0.5f, 0.5f }, *h[1] = { tap };
    write_wav(path, 3, 32, 1, 44100, h, 2, 0);
    IrFx *fx = open_fx(path, 44100, 1.0f);
    int lat = irfx_latency(fx), frames = lat + 30000;
    float *x = malloc((size_t)frames * 8);
    for (int i = 0; i < frames * 2; i++) x[i] = noise() * 0.3f;
    double in_pow = 0, out_pow = 0;
    for (int i = 0; i < 20000 * 2; i++) in_pow += (double)x[i] * x[i];
    irfx_process(fx, x, frames);
    for (int i = 0; i < 20000 * 2; i++) out_pow += (double)x[2 * lat + i] * x[2 * lat + i];
    double db = 10 * log10(out_pow / in_pow);
    printf("  broadband level change: %.2f dB\n", db);
    CHECK(fabs(db) < 0.3, "level changed by %.2f dB", db);

    for (int i = 0; i < frames; i++) x[2 * i] = x[2 * i + 1] = 0.99f;
    irfx_reset(fx);
    irfx_process(fx, x, frames);
    float peak = 0;
    for (int i = 0; i < frames * 2; i++) peak = fmaxf(peak, fabsf(x[i]));
    printf("  peak with +3 dB gain on a full-scale input: %.4f\n", peak);
    CHECK(peak <= 0.9950f, "limiter let %.4f through", peak);

    /* mix change glides */
    for (int i = 0; i < frames; i++) x[2 * i] = x[2 * i + 1] = 0.3f;
    irfx_reset(fx);
    irfx_process(fx, x, 16000);
    irfx_set_mix(fx, 0.0f);
    irfx_process(fx, x + 2 * 16000, frames - 16000);
    float step = 0;
    for (int i = 12001; i < frames; i++) step = fmaxf(step, fabsf(x[2 * i] - x[2 * (i - 1)]));
    CHECK(step < 0.002f, "mix change stepped by %.4f", step);
    CHECK(fabsf(x[2 * (frames - 1)] - 0.3f) < 1e-6f, "mix 0 is not the dry signal");
    irfx_close(fx);
    free(x);
}

static void test_files(const char *path) {
    static const int fmts[4][2] = { { 1, 16 }, { 1, 24 }, { 1, 32 }, { 3, 32 } };
    char err[64];
    for (int i = 0; i < 4; i++) {
        write_wav(path, fmts[i][0], fmts[i][1], 2, 44100, NULL, 100, 0);
        IrFx *fx = open_fx(path, 48000, 1.0f);
        double sec = 0;
        int ch = 0;
        irfx_info(fx, &sec, &ch);
        CHECK(ch == 2 && fabs(sec - 100.0 / 44100) < 1e-4, "tag %d bits %d: %d ch %.5f s", fmts[i][0], fmts[i][1], ch, sec);
        irfx_close(fx);
    }
    struct { int tag, bits, ch, rate, frames, cut; const char *what; } bad[] = {
        { 1, 8, 2, 44100, 100, 0, "8-bit" },
        { 1, 16, 6, 44100, 100, 0, "6 channels" },
        { 1, 16, 1, 44100, IRFX_MAX_FRAMES_44K + 1, 0, "too long" },
        { 1, 16, 2, 44100, 100, 50, "truncated" },
        { 1, 16, 1, 1000, 100, 0, "bad rate" },
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        write_wav(path, bad[i].tag, bad[i].bits, bad[i].ch, bad[i].rate, NULL, bad[i].frames, bad[i].cut);
        IrFx *fx = irfx_open(path, 44100, 1.0f, err, sizeof(err));
        CHECK(fx == NULL, "accepted %s", bad[i].what);
        irfx_close(fx);
    }
    write_wav(path, 1, 16, 1, 44100, NULL, 100, 0);
    CHECK(irfx_open(path, 352800, 1.0f, err, sizeof(err)) == NULL, "accepted a 352.8k stream");
    CHECK(irfx_open("/nonexistent.wav", 44100, 1.0f, err, sizeof(err)) == NULL, "opened a missing file");
    float zero[4] = { 0 }, *h[1] = { zero };
    write_wav(path, 3, 32, 1, 44100, h, 4, 0);
    CHECK(irfx_open(path, 44100, 1.0f, err, sizeof(err)) == NULL, "accepted a silent IR");

    /* the longest allowed IR at the fastest rate */
    write_wav(path, 1, 16, 2, 44100, NULL, IRFX_MAX_FRAMES_44K, 0);
    IrFx *fx = open_fx(path, 192000, 1.0f);
    printf("  1.49 s stereo IR at 192k: %.1f MB\n", irfx_memory_bytes(fx) / 1048576.0);
    CHECK(irfx_memory_bytes(fx) < 15u * 1048576u, "too much memory");
    irfx_close(fx);
}

static void test_probe(const char *path) {
    char err[64] = "";
    double sec = 0.0;
    int ch = 0;

    static const int chs[3] = { 1, 2, 4 };
    for (int i = 0; i < 3; i++) {
        write_wav(path, i == 2 ? 3 : 1, i == 2 ? 32 : (i == 1 ? 24 : 16), chs[i], 48000, NULL, 24000, 0);
        CHECK(irfx_probe_wav(path, &sec, &ch, err, sizeof(err)) == 0, "probe failed ch=%d: %s", chs[i], err);
        CHECK(ch == chs[i] && fabs(sec - 0.5) < 1e-4, "probe mismatch ch=%d sec=%.4f", ch, sec);
    }
    /* Truncated file */
    write_wav(path, 1, 16, 2, 44100, NULL, 1000, 500);
    CHECK(irfx_probe_wav(path, &sec, &ch, err, sizeof(err)) != 0, "probe accepted truncated");
    /* Too long (> 1.49 s) */
    write_wav(path, 1, 16, 1, 44100, NULL, IRFX_MAX_FRAMES_44K + 1, 0);
    CHECK(irfx_probe_wav(path, &sec, &ch, err, sizeof(err)) != 0, "probe accepted >1.49s");
    /* Bad channel count */
    write_wav(path, 1, 16, 6, 44100, NULL, 100, 0);
    CHECK(irfx_probe_wav(path, &sec, &ch, err, sizeof(err)) != 0, "probe accepted 6ch");
    /* Missing file */
    CHECK(irfx_probe_wav("/nonexistent.wav", &sec, &ch, err, sizeof(err)) != 0, "probe accepted missing");
}

int main(int argc, char **argv) {
    char path[512];
    snprintf(path, sizeof(path), "%s/irtest.wav", argc > 1 ? argv[1] : "/tmp");
    test_reference(path, 1, 100, 44100);
    test_reference(path, 2, 5000, 48000);
    test_reference(path, 4, 9000, 96000);
    test_reference(path, 2, 20000, 192000);
    test_delay(path);
    test_tracks(path);
    test_player(path);
    test_level(path);
    test_files(path);
    test_probe(path);
    remove(path);
    printf(g_fail ? "test_ir: %d FAILED\n" : "test_ir: OK\n", g_fail);
    return g_fail != 0;
}
