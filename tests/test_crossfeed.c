/* Host test for libs/brick_audio/src/crossfeed.c */
#define _GNU_SOURCE
#include "crossfeed.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int fails = 0;
#define CHECK(cond, ...) do { if (!(cond)) { fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

#define N 16384
static float buf[N * 2];

/* Steady-state gain (dB) at each ear for a sine at f, fed with amplitudes al / ar. */
static void sine_gain(Crossfeed *x, double fs, double f, double al, double ar, double *gl, double *gr) {
    double pl = 0.0, pr = 0.0, ref = 0.0;
    long t = 0;
    for (int blk = 0; blk < 24; blk++) {
        for (int i = 0; i < N; i++, t++) {
            double s = 0.25 * sin(2.0 * M_PI * f * (double)t / fs);
            buf[i * 2] = (float)(al * s);
            buf[i * 2 + 1] = (float)(ar * s);
        }
        xf_run(x, buf, N);
        if (blk >= 8) {
            long t0 = t - N;
            for (int i = 0; i < N; i++) {
                double s = 0.25 * sin(2.0 * M_PI * f * (double)(t0 + i) / fs);
                ref += s * s;
                pl += (double)buf[i * 2] * buf[i * 2];
                pr += (double)buf[i * 2 + 1] * buf[i * 2 + 1];
            }
        }
    }
    if (gl) *gl = 10.0 * log10(pl / ref + 1e-30);
    if (gr) *gr = 10.0 * log10(pr / ref + 1e-30);
}

int main(void) {
    static const double rates[] = { 44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000 };
    static const int fcuts[] = { XF_FCUT_MIN, XF_FCUT_DEF, XF_FCUT_MAX };
    static const int feeds[] = { XF_FEED_MIN, XF_FEED_DEF, XF_FEED_MAX };
    Crossfeed x;
    double gl, gr;

    /* Off is bit-exact */
    float a[256], b[256];
    for (int i = 0; i < 256; i++) a[i] = b[i] = (float)sin(i * 0.37) * 0.9f;
    xf_init(&x, 48000, 700, 45, 0);
    xf_run(&x, a, 128);
    CHECK(memcmp(a, b, sizeof a) == 0, "off must leave samples untouched");

    /* Bass: mono keeps its level; a hard-left signal reaches the right ear feed dB below the left */
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            xf_init(&x, 48000, fcuts[i], feeds[j], 1);
            sine_gain(&x, 48000, 20.0, 1, 1, &gl, &gr);
            CHECK(fabs(gl) < 0.1 && fabs(gr) < 0.1, "mono 20 Hz fc=%d feed=%d: %.2f/%.2f dB", fcuts[i], feeds[j], gl, gr);
            xf_init(&x, 48000, fcuts[i], feeds[j], 1);
            sine_gain(&x, 48000, 20.0, 1, 0, &gl, &gr);
            CHECK(fabs((gl - gr) - feeds[j] / 10.0) < 0.15, "separation fc=%d feed=%d: %.2f dB", fcuts[i], feeds[j], gl - gr);
        }
    }

    /* Treble stays much more separated than bass */
    xf_init(&x, 48000, 700, 45, 1);
    sine_gain(&x, 48000, 10000.0, 1, 0, &gl, &gr);
    CHECK(gl - gr > 15.0, "10 kHz separation only %.2f dB", gl - gr);

    /* Worst-case steady-state gain over the whole setting and frequency range */
    double peak = -100.0;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            for (double f = 20.0; f < 20000.0; f *= 1.6) {
                static const double pan[3][2] = { { 1, 1 }, { 1, 0 }, { 1, -1 } };
                for (int p = 0; p < 3; p++) {
                    xf_init(&x, 48000, fcuts[i], feeds[j], 1);
                    sine_gain(&x, 48000, f, pan[p][0], pan[p][1], &gl, &gr);
                    if (gl > peak) peak = gl;
                    if (gr > peak && pan[p][1] != 0) peak = gr;
                }
            }
        }
    }
    printf("peak steady-state gain: %+.2f dB\n", peak);
    CHECK(peak < 1.0, "gain too high: %+.2f dB", peak);

    /* Every rate: stable and finite on a full-scale square wave */
    for (size_t r = 0; r < sizeof rates / sizeof rates[0]; r++) {
        xf_init(&x, rates[r], 700, 45, 1);
        for (int i = 0; i < N; i++) {
            buf[i * 2] = (i / 50) & 1 ? 1.0f : -1.0f;
            buf[i * 2 + 1] = (i / 70) & 1 ? 1.0f : -1.0f;
        }
        xf_run(&x, buf, N);
        for (int i = 0; i < N * 2; i++) {
            if (!(fabsf(buf[i]) < 2.0f)) { CHECK(0, "rate %.0f unstable", rates[r]); break; }
        }
    }

    /* Switching on, off and changing parameters mid-signal must not click:
     * compare the largest sample-to-sample jump with that of the input sine. */
    xf_init(&x, 48000, 700, 45, 0);
    double prev = 0.0, max_step = 0.0;
    long t = 0;
    for (int blk = 0; blk < 60; blk++) {
        if (blk == 10) xf_set(&x, 700, 45, 1);
        if (blk == 20) xf_set(&x, 2000, 10, 1);
        if (blk == 30) xf_set(&x, 300, 150, 1);
        if (blk == 40) xf_set(&x, 300, 150, 0);
        for (int i = 0; i < 512; i++, t++) {
            buf[i * 2] = (float)(0.5 * sin(2.0 * M_PI * 200.0 * (double)t / 48000.0));
            buf[i * 2 + 1] = 0.0f;
        }
        xf_run(&x, buf, 512);
        for (int i = 0; i < 512; i++) {
            double d = fabs(buf[i * 2] - prev);
            if (d > max_step) max_step = d;
            prev = buf[i * 2];
        }
    }
    double sine_step = 0.5 * 2.0 * M_PI * 200.0 / 48000.0;
    CHECK(max_step < sine_step * 1.2, "click: max step %.5f, sine %.5f", max_step, sine_step);
    CHECK(x.mix == 0.0, "did not reach full bypass");

    /* Out-of-range settings are clamped */
    xf_init(&x, 48000, 1, 9999, 1);
    CHECK(x.fcut == XF_FCUT_MIN && x.feed == XF_FEED_MAX, "clamp: %d %d", x.fcut, x.feed);

    if (fails) { printf("test_crossfeed: %d FAILED\n", fails); return 1; }
    printf("test_crossfeed: OK\n");
    return 0;
}
