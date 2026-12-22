/* DAC app: resampler quality and the clock-matching loop. */
#include "asrc.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define PI 3.14159265358979323846

/* Everything that is not the test tone, relative to it. */
static double noise_db(double in_rate, double out_rate, double hz, double *gain_db) {
    enum { SEC_IN = 2 };
    int n = (int)in_rate * SEC_IN, cap = (int)(out_rate * SEC_IN * 1.02), got = 0;
    float *in = malloc(sizeof(float) * 2 * (size_t)n), *out = malloc(sizeof(float) * 2 * (size_t)cap);
    for (int i = 0; i < n; i++) { in[2 * i] = (float)(0.5 * sin(2 * PI * hz * i / in_rate)); in[2 * i + 1] = -in[2 * i]; }
    Asrc a;
    assert(asrc_init(&a, in_rate, out_rate) == 0);
    for (int i = 0; i < n; i += 480) got += asrc_run(&a, 0, in + 2 * i, n - i < 480 ? n - i : 480, out + 2 * got, cap - got);
    asrc_free(&a);
    assert(abs(got - (int)(out_rate * SEC_IN)) < 300);
    int s = got / 4, m = (int)out_rate;
    double c = 0, d = 0, e = 0, r = 0;
    for (int i = 0; i < m; i++) {
        double p = 2 * PI * hz * i / out_rate, w = 0.5 - 0.5 * cos(2 * PI * i / m);
        c += w * out[2 * (s + i)] * cos(p);
        d += w * out[2 * (s + i)] * sin(p);
    }
    c *= 4.0 / m; d *= 4.0 / m;
    for (int i = 0; i < m; i++) {
        double p = 2 * PI * hz * i / out_rate, t = c * cos(p) + d * sin(p), x = out[2 * (s + i)] - t;
        assert(fabsf(out[2 * (s + i)] + out[2 * (s + i) + 1]) < 1e-6f);
        e += t * t;
        r += x * x;
    }
    *gain_db = 20 * log10(sqrt(c * c + d * d) / 0.5);
    free(in);
    free(out);
    return 10 * log10(r / e);
}

/* A computer whose clock is `off` ppm fast, 5 ms blocks with jitter, an output queue. */
static void clock_test(double off, double seconds) {
    enum { RATE = 96000, BLK = 480, TARGET = 5760 };
    static float in[2 * BLK], out[2 * BLK * 2];
    Asrc a;
    Drift d = { 0, 0, 0 };
    assert(asrc_init(&a, RATE, RATE) == 0);
    double q = TARGET, last = 0, lo = 1e9, hi = -1e9, ppm = 0, plo = 1e9, phi = -1e9;
    unsigned seed = 1;
    for (double t = 0; t < seconds;) {
        t += (double)BLK / RATE / (1 + off * 1e-6);
        seed = seed * 1103515245u + 12345u;
        double at = t + ((seed >> 16) % 1000) * 1e-6;          /* handled up to 1 ms late */
        q -= (at - last) * RATE;
        last = at;
        assert(q > 0);
        double seen = floor(q / 48) * 48;                      /* hardware reports in steps */
        ppm = drift_step(&d, (seen - TARGET) * 1000.0 / RATE, (double)BLK / RATE);
        q += asrc_run(&a, ppm, in, BLK, out, BLK * 2);
        if (t > seconds * 0.7) {
            if (q < lo) lo = q;
            if (q > hi) hi = q;
            if (ppm < plo) plo = ppm;
            if (ppm > phi) phi = ppm;
        }
    }
    printf("  clock %+.0f ppm: correction %.0f..%.0f ppm, queue %.1f..%.1f ms\n", off, plo, phi, lo / 96, hi / 96);
    assert(fabs((plo + phi) / 2 - off) < 15 && phi - plo < 60);
    assert(lo / 96 > 50 && hi / 96 < 75);
    asrc_free(&a);
}

int main(void) {
    static const double c[][3] = {
        { 44100, 44100, 997 }, { 48000, 48000, 10000 }, { 96000, 96000, 15000 }, { 44100, 48000, 997 },
        { 88200, 96000, 10000 }, { 176400, 192000, 15000 }, { 192000, 48000, 10000 }, { 96000, 44100, 997 },
    };
    for (unsigned i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
        double g, n = noise_db(c[i][0], c[i][1], c[i][2], &g);
        printf("  %.0f -> %.0f, %.0f Hz: noise %.1f dB, gain %+.4f dB\n", c[i][0], c[i][1], c[i][2], n, g);
        assert(n < -95 && fabs(g) < 0.01);
    }
    /* Above the output's range: must not fold back. */
    double g;
    noise_db(192000, 48000, 40000, &g);
    printf("  192000 -> 48000, 40 kHz leaks at %.0f dB\n", g);
    assert(g < -90);
    clock_test(0, 300);
    clock_test(150, 400);
    clock_test(-300, 400);
    puts("test_dac: OK");
    return 0;
}
