/* Host tests for libs/brick_audio/src/style_fx.c. Exits non-zero on failure. */
#include "style_fx.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TWO_PI 6.283185307179586
#define N 96000

static int g_fail = 0;
#define CHECK(cond, ...) do { \
    if (!(cond)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

static StyleFx s;
static float in[2 * N], out[2 * N];

static void fill(double fs, double amp) {
    unsigned r = 12345;
    for (int i = 0; i < N; i++) {
        r ^= r << 13; r ^= r >> 17; r ^= r << 5;
        double n = (double)(int)(r % 2001 - 1000) / 1000.0;
        double v = amp * (0.7 * sin(TWO_PI * 997.0 * i / fs) + 0.2 * sin(TWO_PI * 110.0 * i / fs) + 0.1 * n);
        in[2 * i] = (float)v;
        in[2 * i + 1] = (float)(0.8 * v);
    }
}

static void run_blocks(int from, int to) {
    static const int blk[] = { 1, 7, 64, 1024, 4096 };
    for (int i = from, k = 0; i < to; k++) {
        int n = blk[k % 5];
        if (n > to - i) n = to - i;
        style_run(&s, out + 2 * i, n);
        i += n;
    }
}

static double rms(const float *x, int from, int to) {
    double e = 0;
    for (int i = from; i < to; i++) e += (double)x[2 * i] * x[2 * i];
    return sqrt(e / (to - from));
}

int main(void) {
    static const double rates[] = { 44100, 48000, 96000, 192000, 384000 };
    for (int r = 0; r < 5; r++) {
        double fs = rates[r];
        for (int kind = STYLE_OFF; kind < STYLE_COUNT; kind++) {
            for (int level = 0; level < 3; level++) {
                for (int o = 0; o < 9; o++) {
                    StyleParams p = { kind, level, o / 3, o % 3 };
                    fill(fs, 0.25);
                    memcpy(out, in, sizeof in);
                    style_init(&s, fs, &p);
                    run_blocks(0, N);
                    if (kind == STYLE_OFF) {
                        CHECK(!memcmp(in, out, sizeof in), "off must be bit exact");
                        continue;
                    }
                    double peak = 0;
                    int bad = 0;
                    for (int i = 0; i < 2 * N; i++) {
                        if (!isfinite(out[i])) bad = 1;
                        if (fabs(out[i]) > peak) peak = fabs(out[i]);
                    }
                    double db = 20 * log10(rms(out, N / 4, N) / rms(in, N / 4, N));
                    CHECK(!bad, "non-finite kind %d fs %.0f", kind, fs);
                    CHECK(peak <= 1.0, "peak %.3f kind %d level %d fs %.0f", peak, kind, level, fs);
                    CHECK(db > -3.0 && db < 2.5, "loudness %+.2f dB kind %d level %d opt %d fs %.0f",
                          db, kind, level, o, fs);
                    if (fs == 44100 && o == 0 && level == 1) printf("kind %d: loudness %+.2f dB, peak %.3f\n", kind, db, peak);
                }
            }
        }
    }

    /* full scale stays below full scale */
    for (int kind = STYLE_TAPE; kind < STYLE_COUNT; kind++) {
        StyleParams p = { kind, 2, 1, 1 };
        fill(44100, 1.0);
        memcpy(out, in, sizeof in);
        style_init(&s, 44100, &p);
        run_blocks(0, N);
        double peak = 0;
        for (int i = 0; i < 2 * N; i++) if (fabs(out[i]) > peak) peak = fabs(out[i]);
        CHECK(peak <= 1.0, "full scale peak %.4f kind %d", peak, kind);
    }

    /* switching on, between styles and off: no jumps, and dry again afterwards */
    {
        StyleParams off = { STYLE_OFF, 1, 0, 2 };
        for (int i = 0; i < N; i++) in[2 * i] = in[2 * i + 1] = (float)(0.4 * sin(TWO_PI * 200.0 * i / 44100.0));
        memcpy(out, in, sizeof in);
        style_init(&s, 44100, &off);
        run_blocks(0, N / 5);
        CHECK(!memcmp(in, out, sizeof(float) * 2 * (N / 5)), "dry before switching on");
        const StyleParams seq[] = { { STYLE_TAPE, 1, 2, 2 }, { STYLE_VINYL, 2, 0, 2 }, { STYLE_TAPE, 2, 1, 2 }, off };
        for (int k = 0; k < 4; k++) {
            style_set(&s, &seq[k]);
            run_blocks((k + 1) * N / 5, k == 3 ? N : (k + 2) * N / 5);
        }
        double step = 0;
        for (int i = 1; i < N; i++) {
            double d = fabs((double)out[2 * i] - out[2 * i - 2]);
            if (d > step) step = d;
        }
        CHECK(step < 0.03, "largest sample step while switching %.4f", step);
        int tail = N - 8000;
        CHECK(!memcmp(in + 2 * tail, out + 2 * tail, sizeof(float) * 2 * 8000), "bit exact again after switching off");
    }

    /* the sampler holds its samples: at 26 kHz into 44.1 kHz the four input samples
     * in ten with no new value in them sit on a quantiser step (1 / (2048 * 0.8)) */
    {
        StyleParams p = { STYLE_SAMPLER, 1, 2, 0 };
        fill(44100, 0.3);
        memcpy(out, in, sizeof in);
        style_init(&s, 44100, &p);
        run_blocks(0, N);
        int on_grid = 0;
        for (int i = 0; i < N; i++) {
            double q = out[2 * i] * 2048.0 * 0.8;
            on_grid += fabs(q - floor(q + 0.5)) < 1e-3;
        }
        CHECK(on_grid > 2 * N / 5 && on_grid < N / 2, "%d of %d samples on the 12 bit grid", on_grid, N);
    }
    /* loud masters must not break up: distortion of a full-scale tone */
    {
        static const struct { int kind, level, opt1; double hz, limit; } T[] = {
            { STYLE_TAPE, 0, 2, 1000, 0.025 }, { STYLE_TAPE, 1, 2, 1000, 0.05 }, { STYLE_TAPE, 2, 2, 1000, 0.09 },
            { STYLE_SAMPLER, 1, 0, 1000, 0.03 }, { STYLE_SAMPLER, 2, 0, 1000, 0.03 },
        };
        for (int t = 0; t < (int)(sizeof T / sizeof T[0]); t++) {
            StyleParams p = { T[t].kind, T[t].level, T[t].opt1, 2 };
            for (int i = 0; i < N; i++) out[2 * i] = out[2 * i + 1] = (float)sin(TWO_PI * T[t].hz * i / 44100.0);
            style_init(&s, 44100, &p);
            run_blocks(0, N);
            double a = 0, b = 0, res = 0;
            int from = N / 2, m = N - from;
            for (int i = from; i < N; i++) {
                double w = TWO_PI * T[t].hz * i / 44100.0;
                a += out[2 * i] * sin(w);
                b += out[2 * i] * cos(w);
            }
            a *= 2.0 / m;
            b *= 2.0 / m;
            for (int i = from; i < N; i++) {
                double w = TWO_PI * T[t].hz * i / 44100.0, e = out[2 * i] - a * sin(w) - b * cos(w);
                res += e * e;
            }
            double thd = sqrt(res / m) / sqrt((a * a + b * b) / 2.0);
            CHECK(thd < T[t].limit, "full-scale distortion %.1f%% kind %d level %d", 100 * thd, T[t].kind, T[t].level);
        }
    }
    if (g_fail) { printf("%d failure(s)\n", g_fail); return 1; }
    printf("style_fx: all tests passed\n");
    return 0;
}
