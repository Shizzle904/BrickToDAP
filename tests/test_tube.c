/*
 * Host unit tests for apps/sonata/src/engine/tube_h2.c (Glow H2 1.3 port).
 * Baselines: GlowH2-1.3 measurements.txt (manual mode = Match off).
 */
#include "tube_h2.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TWO_PI 6.283185307179586

static int g_fail = 0;
static TubeState g_t;   /* ~12 KB: keep off the stack */

#define CHECK(cond, ...) do { \
    if (!(cond)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

static void params_from(TubeParams *p, double voice, double even, double knee, double soft, double out) {
    p->voice_db = voice; p->even_pct = even; p->knee_db = knee; p->soft_pct = soft; p->output_db = out;
}

/* Port of Glow H2 analysis.h analyze(): coherent ~1 kHz sine, left channel only,
 * harmonics 2..10 in percent of the fundamental. */
static void analyze_state(TubeState *t, double fs, double level_db, double harm[11]) {
    int period = (int)lround(fs / 1000.0), count = period * 208;
    double a[11] = { 0 }, b[11] = { 0 }, amp = pow(10.0, level_db / 20.0);
    for (int i = 0; i < count; i++) {
        double l = (float)(amp * sin(TWO_PI * (i % period) / period)), r = 0.0;
        tube_frame(t, &l, &r);
        float out = (float)l;
        if (i >= 192 * period) {
            double u = TWO_PI * (i % period) / period;
            for (int h = 1; h <= 10; h++) { a[h] += out * cos(h * u); b[h] += out * sin(h * u); }
        }
    }
    for (int h = 0; h <= 10; h++) harm[h] = 0.0;
    for (int h = 2; h <= 10; h++)
        if (2 * h < period) harm[h] = 100.0 * hypot(a[h], b[h]) / hypot(a[1], b[1]);
}

static void analyze(const TubeParams *p, double fs, double level_db, double harm[11]) {
    tube_init(&g_t, fs, p, 1, 0);
    analyze_state(&g_t, fs, level_db, harm);
}

/* Gain at f (dB) for a sine of amplitude amp, measured against the input delayed by
 * TUBE_DELAY_FRAMES: least-squares sine fit over the second half of 1 s. */
static double gain_amp(const TubeParams *p, double fs, double f, double amp) {
    int n = (int)fs;
    double ss = 0, cc = 0, sc = 0, xs = 0, xc = 0;
    tube_init(&g_t, fs, p, 1, 0);
    for (int i = 0; i < n; i++) {
        double ph = TWO_PI * f * i / fs;
        double l = amp * sin(ph), r = l;
        tube_frame(&g_t, &l, &r);
        if (i >= n / 2) {
            double ph2 = TWO_PI * f * (i - TUBE_DELAY_FRAMES) / fs;
            double s = sin(ph2), c = cos(ph2);
            ss += s * s; cc += c * c; sc += s * c; xs += l * s; xc += l * c;
        }
    }
    double det = ss * cc - sc * sc;
    double ka = (xs * cc - xc * sc) / det, kb = (xc * ss - xs * sc) / det;
    return 20.0 * log10(hypot(ka, kb) / amp);
}

static double gain_at(const TubeParams *p, double fs, double f) { return gain_amp(p, fs, f, 0.01); }

static unsigned int g_seed = 12345u;
static float noise(void) {
    g_seed = g_seed * 1664525u + 1013904223u;
    return (float)((double)(g_seed >> 8) / 16777216.0 * 1.6 - 0.8);
}

static void test_harmonic_baselines(void) {
    TubeParams init;
    double hm[11];
    tube_preset(0, &init);

    analyze(&init, 48000.0, 0.0, hm);
    CHECK(hm[2] > 0.195 && hm[2] < 0.210, "48k 0dBFS H2 %.5f%% (want ~0.2027)", hm[2]);
    CHECK(hm[3] > 0.080 && hm[3] < 0.094, "48k 0dBFS H3 %.5f%% (want ~0.0871)", hm[3]);
    analyze(&init, 48000.0, -12.0, hm);
    CHECK(hm[2] > 0.0485 && hm[2] < 0.0536, "48k -12dBFS H2 %.5f%% (want ~0.0511)", hm[2]);
    CHECK(hm[3] < 1e-4, "48k -12dBFS H3 %.6f%% (want ~0)", hm[3]);
    analyze(&init, 48000.0, -40.0, hm);
    CHECK(hm[2] > 0.00190 && hm[2] < 0.00215, "48k -40dBFS H2 %.6f%% (want ~0.00203)", hm[2]);
    analyze(&init, 44100.0, 0.0, hm);
    CHECK(hm[2] > 0.195 && hm[2] < 0.210, "44.1k 0dBFS H2 %.5f%%", hm[2]);
    analyze(&init, 96000.0, 0.0, hm);    /* 2x internal oversampling */
    CHECK(hm[2] > 0.190 && hm[2] < 0.215 && hm[2] > hm[3], "96k 0dBFS H2 %.5f%% H3 %.5f%%", hm[2], hm[3]);
    analyze(&init, 192000.0, 0.0, hm);   /* no internal oversampling */
    CHECK(hm[2] > 0.190 && hm[2] < 0.215 && hm[2] > hm[3], "192k 0dBFS H2 %.5f%% H3 %.5f%%", hm[2], hm[3]);
    analyze(&init, 192000.0, -12.0, hm);
    CHECK(hm[2] > 0.0485 && hm[2] < 0.0536, "192k -12dBFS H2 %.5f%%", hm[2]);

    for (int k = 0; k < TUBE_PRESET_COUNT; k++) {
        TubeParams p;
        tube_preset(k, &p);
        analyze(&p, 48000.0, -12.0, hm);
        CHECK(hm[2] > hm[3], "preset %d -12dBFS H2 %.5f <= H3 %.5f", k, hm[2], hm[3]);
    }

    double prev = -1.0;
    const double evens[3] = { 0.1, 0.2, 0.5 };
    for (int i = 0; i < 3; i++) {
        TubeParams p = init;
        p.even_pct = evens[i];
        analyze(&p, 48000.0, -12.0, hm);
        CHECK(hm[2] > prev, "H2 not monotonic in Even (%.2f%% -> %.5f)", evens[i], hm[2]);
        prev = hm[2];
    }
}

static void test_response(void) {
    TubeParams init;
    tube_preset(0, &init);
    double g283 = gain_at(&init, 48000.0, 282.84271247);
    CHECK(fabs(g283 - 0.4) < 0.02, "283 Hz gain %.4f dB (want +0.4)", g283);
    double g10k = gain_at(&init, 48000.0, 10000.0);
    CHECK(fabs(g10k) < 0.01, "10 kHz gain %.4f dB (want ~0)", g10k);
}

/* The residual must line up with the 72-frame dry path in every internal-oversampling mode:
 * at 0 dBFS the soft knee engages, so a misaligned residual would change the fundamental. */
static void test_rate_modes_aligned(void) {
    TubeParams rich;
    tube_preset(3, &rich);
    rich.output_db = 0.0;
    double g48 = gain_amp(&rich, 48000.0, 1000.0, 1.0);
    double g96 = gain_amp(&rich, 96000.0, 1000.0, 1.0);
    double g192 = gain_amp(&rich, 192000.0, 1000.0, 1.0);
    CHECK(g48 < -0.05, "0 dBFS knee should compress the fundamental (%.4f dB)", g48);
    CHECK(fabs(g96 - g48) < 0.02, "96k fundamental %.4f dB vs 48k %.4f dB", g96, g48);
    CHECK(fabs(g192 - g48) < 0.02, "192k fundamental %.4f dB vs 48k %.4f dB", g192, g48);
    CHECK(g_t.stages == 0 && g_t.pad_len == TUBE_DELAY_FRAMES, "192k mode stages=%d pad=%d", g_t.stages, g_t.pad_len);
}

static void test_neutral_and_bypass(void) {
    enum { N = 8192 };
    static float in[N * 2], out[N * 2];
    for (int i = 0; i < N * 2; i++) in[i] = noise();

    /* Neutral: voice 0, even 0, soft 0, output 0 dB, Match off -> exact 72-frame delay. */
    TubeParams neu;
    params_from(&neu, 0.0, 0.0, -4.0, 0.0, 0.0);
    const double rates[3] = { 48000.0, 96000.0, 192000.0 };
    for (int k = 0; k < 3; k++) {
        tube_init(&g_t, rates[k], &neu, 1, 0);
        memcpy(out, in, sizeof out);
        tube_run(&g_t, out, N);
        CHECK(memcmp(out + TUBE_DELAY_FRAMES * 2, in, (size_t)(N - TUBE_DELAY_FRAMES) * 2 * sizeof(float)) == 0,
              "%.0f Hz: neutral settings are not an exact 72-frame delay", rates[k]);
    }

    /* Bypass from init: exact delayed dry, mix stays 0. */
    TubeParams rich;
    tube_preset(3, &rich);
    tube_init(&g_t, 48000.0, &rich, 0, 1);
    memcpy(out, in, sizeof out);
    tube_run(&g_t, out, N);
    CHECK(memcmp(out + TUBE_DELAY_FRAMES * 2, in, (size_t)(N - TUBE_DELAY_FRAMES) * 2 * sizeof(float)) == 0,
          "bypass is not an exact 72-frame delay");
    CHECK(tube_get_mix(&g_t) == 0.0, "bypass mix %.6f", tube_get_mix(&g_t));

    /* On -> off: 20 ms crossfade, then exact delayed dry again. */
    tube_init(&g_t, 48000.0, &rich, 1, 1);
    memcpy(out, in, sizeof out);
    tube_run(&g_t, out, 2048);
    tube_set_target(&g_t, &rich, 0, 1);
    tube_run(&g_t, out + 2048 * 2, N - 2048);
    CHECK(tube_get_mix(&g_t) == 0.0, "mix after off ramp %.6f", tube_get_mix(&g_t));
    int tail = 2048 + 2048;   /* 2048 frames >> 960-frame ramp */
    CHECK(memcmp(out + tail * 2, in + (tail - TUBE_DELAY_FRAMES) * 2,
                 (size_t)(N - tail) * 2 * sizeof(float)) == 0,
          "after off ramp the output is not an exact delayed dry");
}

static void test_dc_and_match(void) {
    /* The even*y^2 term makes DC; the 6 Hz blocker must remove it. */
    TubeParams rich;
    tube_preset(3, &rich);
    double fs = 48000.0, sum = 0.0, in_e = 0.0, out_e = 0.0;
    int n = (int)(fs * 4);
    tube_init(&g_t, fs, &rich, 1, 1);
    for (int i = 0; i < n; i++) {
        double x = 0.5 * sin(TWO_PI * 1000.0 * i / fs);
        double l = x, r = x;
        tube_frame(&g_t, &l, &r);
        if (i >= n - (int)fs) { sum += l; in_e += x * x; out_e += l * l; }
    }
    double mean = sum / fs;
    CHECK(fabs(mean) < 1e-5, "residual DC %.3e", mean);
    double ldiff = 10.0 * log10(out_e / in_e);
    CHECK(fabs(ldiff) < 0.5, "Match loudness difference %.3f dB", ldiff);
    double corr = tube_get_correction_db(&g_t);
    CHECK(corr >= -3.01 && corr <= 3.01, "Match correction %.3f dB outside +/-3 dB", corr);
}

static void test_high_rate_smoke(void) {
    TubeParams rich;
    tube_preset(3, &rich);
    tube_init(&g_t, 384000.0, &rich, 1, 1);
    int bad = 0;
    double peak = 0.0;
    for (int i = 0; i < 384000; i++) {
        double l = noise(), r = noise();
        tube_frame(&g_t, &l, &r);
        if (!isfinite(l) || !isfinite(r)) bad++;
        if (fabs(l) > peak) peak = fabs(l);
        if ((i & 4095) == 0) tube_flush_denormals(&g_t);
    }
    CHECK(bad == 0, "384k produced %d non-finite samples", bad);
    CHECK(peak < 2.0, "384k peak %.3f", peak);

    /* Parameters glide and settle exactly on the target. */
    TubeParams init;
    tube_preset(0, &init);
    tube_set_target(&g_t, &init, 1, 0);
    for (int i = 0; i < 384000; i++) {
        double l = 0.0, r = 0.0;
        tube_frame(&g_t, &l, &r);
    }
    CHECK(g_t.v[0] == g_t.target[0] && g_t.v[4] == g_t.target[4] && g_t.match.blend == 0.0,
          "parameters did not settle (v0=%.17g v4=%.17g blend=%.17g)", g_t.v[0], g_t.v[4], g_t.match.blend);
}

/* Live settings changes (what the decoder does per chunk): no step in the output when a
 * preset changes mid-signal, off goes dormant (exact dry delay), and waking from dormancy
 * restores normal processing. */
static void test_live_changes(void) {
    double fs = 48000.0;
    TubeParams transp, rich, init;
    tube_preset(1, &transp);
    tube_preset(3, &rich);
    tube_preset(0, &init);

    tube_init(&g_t, fs, &transp, 1, 1);
    double prev = 0.0, max_step = 0.0;
    int n = (int)fs;
    for (int i = 0; i < n; i++) {
        if (i == n / 2) tube_set_target(&g_t, &rich, 1, 1);
        double x = 0.9 * sin(TWO_PI * 1000.0 * i / fs);
        double l = x, r = x;
        tube_frame(&g_t, &l, &r);
        if (i > TUBE_DELAY_FRAMES + 1 && fabs(l - prev) > max_step) max_step = fabs(l - prev);
        prev = l;
    }
    /* a clean 0.9 sine at 1 kHz moves at most 0.118 per sample (+3 dB Match: 0.167) */
    CHECK(max_step < 0.18, "preset change made a step of %.4f", max_step);

    enum { N = 8192 };
    static float in[N * 2], out[N * 2];
    for (int i = 0; i < N * 2; i++) in[i] = noise();
    tube_set_target(&g_t, &rich, 0, 1);
    memcpy(out, in, sizeof out);
    tube_run(&g_t, out, N);
    CHECK(g_t.dormant == 1 && tube_get_mix(&g_t) == 0.0, "off did not go dormant (dormant=%d mix=%.6f)",
          g_t.dormant, tube_get_mix(&g_t));
    memcpy(out, in, sizeof out);
    tube_run(&g_t, out, N);
    CHECK(memcmp(out + TUBE_DELAY_FRAMES * 2, in, (size_t)(N - TUBE_DELAY_FRAMES) * 2 * sizeof(float)) == 0,
          "dormant output is not an exact 72-frame delay");

    tube_set_target(&g_t, &init, 1, 0);
    double hm[11];
    analyze_state(&g_t, fs, -12.0, hm);
    CHECK(g_t.dormant == 0 && tube_get_mix(&g_t) == 1.0, "did not wake (dormant=%d mix=%.6f)", g_t.dormant,
          tube_get_mix(&g_t));
    CHECK(hm[2] > 0.0485 && hm[2] < 0.0536, "after wake -12dBFS H2 %.5f%% (want ~0.0511)", hm[2]);

    double lo, hi, st;
    tube_param_range(2, &lo, &hi, &st);
    CHECK(lo == -12.0 && hi == 0.0 && st == 0.5, "knee range %.1f..%.1f step %.2f", lo, hi, st);
}

int main(void) {
    test_harmonic_baselines();
    test_response();
    test_rate_modes_aligned();
    test_neutral_and_bypass();
    test_dc_and_match();
    test_high_rate_smoke();
    test_live_changes();
    if (g_fail) {
        printf("test_tube: %d failure(s)\n", g_fail);
        return 1;
    }
    printf("test_tube: all tests passed\n");
    return 0;
}
