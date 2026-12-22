/*
 * Headphone crossfeed. Coefficient formulas from libbs2b 3.1.0,
 * Copyright (c) 2005 Boris Mikhaylov, MIT License.
 */
#define _GNU_SOURCE
#include "crossfeed.h"
#include <math.h>
#include <string.h>

#define XF_RAMP_SEC 0.020

int xf_clamp_fcut(int fcut) {
    return fcut < XF_FCUT_MIN ? XF_FCUT_MIN : fcut > XF_FCUT_MAX ? XF_FCUT_MAX : fcut;
}

int xf_clamp_feed(int feed) {
    return feed < XF_FEED_MIN ? XF_FEED_MIN : feed > XF_FEED_MAX ? XF_FEED_MAX : feed;
}

static void xf_design(double fs, int fcut, int feed, XfCoef *c) {
    double level = (double)feed / 10.0;
    double gb_lo = level * -5.0 / 6.0 - 3.0;
    double gb_hi = level / 6.0 - 3.0;
    double g_lo  = pow(10.0, gb_lo / 20.0);
    double g_hi  = 1.0 - pow(10.0, gb_hi / 20.0);
    double fc_hi = (double)fcut * pow(2.0, (gb_lo - 20.0 * log10(g_hi)) / 12.0);
    double x_lo  = exp(-2.0 * M_PI * (double)fcut / fs);
    double x_hi  = exp(-2.0 * M_PI * fc_hi / fs);

    c->b1_lo = x_lo;
    c->a0_lo = g_lo * (1.0 - x_lo);
    c->b1_hi = x_hi;
    c->a0_hi = 1.0 - g_hi * (1.0 - x_hi);
    c->a1_hi = -x_hi;
    c->gain  = 1.0 / (1.0 - g_hi + g_lo);
}

static void xf_clear_state(Crossfeed *x) {
    memset(x->lo, 0, sizeof x->lo);
    memset(x->hi, 0, sizeof x->hi);
    memset(x->in, 0, sizeof x->in);
}

void xf_init(Crossfeed *x, double fs, int fcut, int feed, int on) {
    memset(x, 0, sizeof *x);
    x->fs = fs > 0.0 ? fs : 48000.0;
    x->fcut = xf_clamp_fcut(fcut);
    x->feed = xf_clamp_feed(feed);
    xf_design(x->fs, x->fcut, x->feed, &x->tgt);
    x->cur = x->tgt;
    x->mix = x->mix_tgt = on ? 1.0 : 0.0;
}

void xf_set(Crossfeed *x, int fcut, int feed, int on) {
    fcut = xf_clamp_fcut(fcut);
    feed = xf_clamp_feed(feed);
    /* Waking up from full bypass: the filter memory is stale, start it clean. */
    if (on && x->mix <= 0.0 && x->mix_tgt <= 0.0) {
        xf_clear_state(x);
        x->fcut = fcut;
        x->feed = feed;
        xf_design(x->fs, fcut, feed, &x->tgt);
        x->cur = x->tgt;
        x->glide = 0;
    } else if (fcut != x->fcut || feed != x->feed) {
        x->fcut = fcut;
        x->feed = feed;
        xf_design(x->fs, fcut, feed, &x->tgt);
        x->glide = (int)(x->fs * XF_RAMP_SEC);
        if (x->glide < 1) x->glide = 1;
        double n = (double)x->glide;
        x->step.a0_lo = (x->tgt.a0_lo - x->cur.a0_lo) / n;
        x->step.b1_lo = (x->tgt.b1_lo - x->cur.b1_lo) / n;
        x->step.a0_hi = (x->tgt.a0_hi - x->cur.a0_hi) / n;
        x->step.a1_hi = (x->tgt.a1_hi - x->cur.a1_hi) / n;
        x->step.b1_hi = (x->tgt.b1_hi - x->cur.b1_hi) / n;
        x->step.gain  = (x->tgt.gain  - x->cur.gain)  / n;
    }
    x->mix_tgt = on ? 1.0 : 0.0;
}

void xf_run(Crossfeed *x, float *lr, int frames) {
    if (x->mix <= 0.0 && x->mix_tgt <= 0.0) return;

    double mix_step = 1.0 / (x->fs * XF_RAMP_SEC);
    for (int i = 0; i < frames; i++) {
        if (x->glide > 0) {
            if (--x->glide == 0) {
                x->cur = x->tgt;
            } else {
                x->cur.a0_lo += x->step.a0_lo;
                x->cur.b1_lo += x->step.b1_lo;
                x->cur.a0_hi += x->step.a0_hi;
                x->cur.a1_hi += x->step.a1_hi;
                x->cur.b1_hi += x->step.b1_hi;
                x->cur.gain  += x->step.gain;
            }
        }
        const XfCoef *c = &x->cur;
        double l = (double)lr[i * 2];
        double r = (double)lr[i * 2 + 1];

        x->lo[0] = c->a0_lo * l + c->b1_lo * x->lo[0];
        x->lo[1] = c->a0_lo * r + c->b1_lo * x->lo[1];
        x->hi[0] = c->a0_hi * l + c->a1_hi * x->in[0] + c->b1_hi * x->hi[0];
        x->hi[1] = c->a0_hi * r + c->a1_hi * x->in[1] + c->b1_hi * x->hi[1];
        x->in[0] = l;
        x->in[1] = r;

        double wl = (x->hi[0] + x->lo[1]) * c->gain;
        double wr = (x->hi[1] + x->lo[0]) * c->gain;

        if (x->mix != x->mix_tgt) {
            if (x->mix < x->mix_tgt) {
                x->mix += mix_step;
                if (x->mix > x->mix_tgt) x->mix = x->mix_tgt;
            } else {
                x->mix -= mix_step;
                if (x->mix < x->mix_tgt) x->mix = x->mix_tgt;
            }
        }
        lr[i * 2]     = (float)(l + (wl - l) * x->mix);
        lr[i * 2 + 1] = (float)(r + (wr - r) * x->mix);
    }

    /* Denormal flush */
    for (int c = 0; c < 2; c++) {
        if (fabs(x->lo[c]) < 1e-18) x->lo[c] = 0.0;
        if (fabs(x->hi[c]) < 1e-18) x->hi[c] = 0.0;
    }
}
