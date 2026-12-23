#include "asrc.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.14159265358979323846

static double bessel_i0(double x) {
    double s = 1.0, t = 1.0;
    for (int k = 1; k < 40; k++) { t *= (x / (2 * k)) * (x / (2 * k)); s += t; }
    return s;
}

/* The table for every output rate that is not lower than the input. Takes 90 ms on the handheld, so it is kept. */
static float *s_unity;

static void table_fill(float *table, int taps, double cut) {
    const double beta = 10.0;
    int half = taps / 2;
    for (int p = 0; p <= ASRC_PHASES; p++) {
        float *row = table + (size_t)p * (size_t)taps;
        double sum = 0.0;
        for (int k = 0; k < taps; k++) {
            double t = k - (half - 1) - (double)p / ASRC_PHASES;
            double w = 1.0 - (t / half) * (t / half);
            double x = PI * cut * t;
            double h = cut * (fabs(x) < 1e-9 ? 1.0 : sin(x) / x) * (w > 0 ? bessel_i0(beta * sqrt(w)) : 1.0);
            row[k] = (float)h;
            sum += h;
        }
        for (int k = 0; k < taps; k++) row[k] = (float)(row[k] / sum);   /* exact unity gain at DC */
    }
}

int asrc_init(Asrc *a, double in_rate, double out_rate) {
    memset(a, 0, sizeof(*a));
    a->step = in_rate / out_rate;
    int mul = (int)ceil(a->step - 1e-6);
    if (mul < 1) mul = 1;
    a->taps = 64 * mul;
    double cut = a->step > 1.0 ? 1.0 / a->step : 1.0;
    int unity = cut == 1.0 && mul == 1;
    a->table = unity && s_unity ? s_unity : malloc(sizeof(float) * (size_t)(ASRC_PHASES + 1) * (size_t)a->taps);
    for (int c = 0; c < 2; c++) a->hist[c] = calloc((size_t)(a->taps + ASRC_MAX_IN), sizeof(float));
    if (!a->table || !a->hist[0] || !a->hist[1]) { asrc_free(a); return -1; }
    if (a->table != s_unity) table_fill(a->table, a->taps, cut);
    if (unity) s_unity = a->table;
    a->fill = a->taps - 1;       /* starts on silence */
    return 0;
}

void asrc_free(Asrc *a) {
    if (a->table != s_unity) free(a->table);
    free(a->hist[0]);
    free(a->hist[1]);
    memset(a, 0, sizeof(*a));
}

int asrc_max_out(const Asrc *a, int in_frames) { return (int)(in_frames / a->step * 1.01) + 8; }

static void fir(const float *restrict c0, const float *restrict c1, float t, const float *restrict l,
                const float *restrict r, int n, float *restrict out) {
    float sl = 0.f, sr = 0.f;
    for (int k = 0; k < n; k++) {
        float c = c0[k] + t * (c1[k] - c0[k]);
        sl += l[k] * c;
        sr += r[k] * c;
    }
    out[0] = sl;
    out[1] = sr;
}

int asrc_run(Asrc *a, double ppm, const float *in, int frames, float *out, int cap) {
    if (frames > ASRC_MAX_IN) frames = ASRC_MAX_IN;
    for (int i = 0; i < frames; i++) {
        a->hist[0][a->fill + i] = in[2 * i];
        a->hist[1][a->fill + i] = in[2 * i + 1];
    }
    a->fill += frames;
    double step = a->step * (1.0 + ppm * 1e-6);
    int n = 0;
    while (n < cap) {
        int i = (int)a->pos;
        if (i + a->taps > a->fill) break;
        double ph = (a->pos - i) * ASRC_PHASES;
        int p = (int)ph;
        const float *c = a->table + (size_t)p * (size_t)a->taps;
        fir(c, c + a->taps, (float)(ph - p), a->hist[0] + i, a->hist[1] + i, a->taps, out + 2 * n);
        n++;
        a->pos += step;
    }
    int drop = (int)a->pos;
    if (drop > a->fill) drop = a->fill;
    a->fill -= drop;
    a->pos -= drop;
    for (int c = 0; c < 2; c++) memmove(a->hist[c], a->hist[c] + drop, sizeof(float) * (size_t)a->fill);
    return n;
}

/* PI loop, critically damped at 0.1 rad/s: it needs about a minute to learn the clock offset and
 * is far too slow for its corrections to be heard as pitch. */
#define KP 200.0      /* ppm per ms */
#define KI 10.0       /* ppm per ms and second */
#define MAX_PPM 1500.0

static double lim(double v, double m) { return v > m ? m : v < -m ? -m : v; }

double drift_step(Drift *d, double error_ms, double dt_s) {
    if (!d->have) { d->avg = error_ms; d->have = 1; }
    d->avg += (error_ms - d->avg) * (dt_s < 1.0 ? dt_s : 1.0);      /* 1 s smoothing */
    double raw = KP * d->avg + d->integ, out = lim(raw, MAX_PPM);
    if (raw == out) d->integ = lim(d->integ + KI * d->avg * dt_s, MAX_PPM);   /* no wind-up at the limit */
    return out;
}

void drift_restart(Drift *d) { d->have = 0; }
