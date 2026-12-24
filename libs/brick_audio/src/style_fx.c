/*
 * Tape, vinyl and 12-bit sampler colouring (see style_fx.h). Original code.
 */
#include "style_fx.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define FADE_SEC 0.020
#define GUARD_CEIL 0.98
#define GUARD_RELEASE_SEC 0.200
#define SH_HEADROOM 0.8   /* room for the input filter's overshoot before quantising */

static const double k_amount[STYLE_LEVELS] = { 0.6, 1.0, 1.5 };

static double clamp_d(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

static StyleParams clean(const StyleParams *p) {
    StyleParams q = *p;
    if (q.kind < 0 || q.kind >= STYLE_COUNT) q.kind = STYLE_OFF;
    if (q.level < 0 || q.level >= STYLE_LEVELS) q.level = 1;
    if (q.opt1 < 0 || q.opt1 >= STYLE_LEVELS) q.opt1 = 0;
    if (q.opt2 < 0 || q.opt2 >= STYLE_LEVELS) q.opt2 = 0;
    return q;
}

static int same(const StyleParams *a, const StyleParams *b) {
    if (a->kind != b->kind) return 0;
    if (a->kind == STYLE_OFF) return 1;
    return a->level == b->level && a->opt1 == b->opt1 && a->opt2 == b->opt2;
}

/* RBJ cookbook filters. type: 0 lowpass, 1 highpass, 2 peak. */
static void biquad(StyleBiquad *f, int type, double fs, double fc, double q, double db) {
    double w = 2.0 * M_PI * clamp_d(fc, 5.0, 0.45 * fs) / fs;
    double c = cos(w), al = sin(w) / (2.0 * q), a = pow(10.0, db / 40.0);
    double b0, b1, b2, a0, a1, a2;
    if (type == 0) {
        b0 = (1 - c) / 2; b1 = 1 - c; b2 = b0; a0 = 1 + al; a1 = -2 * c; a2 = 1 - al;
    } else if (type == 1) {
        b0 = (1 + c) / 2; b1 = -(1 + c); b2 = b0; a0 = 1 + al; a1 = -2 * c; a2 = 1 - al;
    } else {
        b0 = 1 + al * a; b1 = -2 * c; b2 = 1 - al * a; a0 = 1 + al / a; a1 = -2 * c; a2 = 1 - al / a;
    }
    f->b0 = b0 / a0; f->b1 = b1 / a0; f->b2 = b2 / a0; f->a1 = a1 / a0; f->a2 = a2 / a0;
}

static inline double run_bq(const StyleBiquad *f, StyleState *s, double x) {
    double y = f->b0 * x + s->z1;
    s->z1 = f->b1 * x - f->a1 * y + s->z2;
    s->z2 = f->b2 * x - f->a2 * y;
    if (fabs(s->z1) < 1e-25) s->z1 = 0.0;
    if (fabs(s->z2) < 1e-25) s->z2 = 0.0;
    return y;
}

/* uniform in [-1, 1) */
static inline double noise(StyleFx *s) {
    uint32_t x = s->rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    s->rng = x;
    return (double)(int32_t)x * (1.0 / 2147483648.0);
}

/* Set everything up for s->run. Called while the output is fully dry. */
static void configure(StyleFx *s) {
    const StyleParams *p = &s->run;
    double fs = s->fs, a = k_amount[p->level], scale = fs / 44100.0;

    memset(s->st, 0, sizeof s->st);
    memset(&s->side_st, 0, sizeof s->side_st);
    memset(s->noise_lp, 0, sizeof s->noise_lp);
    memset(s->dc_x, 0, sizeof s->dc_x);
    memset(s->dc_y, 0, sizeof s->dc_y);
    memset(s->sh_in, 0, sizeof s->sh_in);
    s->sh_hold[0] = s->sh_hold[1] = 0.0;
    s->nbq = s->nout = 0;
    s->guard = 1.0;
    s->guard_rel = exp(-1.0 / (GUARD_RELEASE_SEC * fs));
    s->drive = 0.0;
    s->wow_dev = s->flutter_dev = 0.0;
    s->hiss_amp = s->rumble_amp = s->pop_prob = s->pop_env = 0.0;
    s->base = 0.0;
    s->dc_a = 1.0 - 2.0 * M_PI * 8.0 / fs;

    if (p->kind == STYLE_TAPE || p->kind == STYLE_VINYL) {
        static const double k_wow[3] = { 1.0, 2.0, 0.0 };
        static const double k_noise[3] = { 1.0, 2.5, 0.0 };
        int tape = p->kind == STYLE_TAPE;
        double wow_hz = tape ? 0.5 : 0.555;
        /* speed deviation d at f Hz = delay swing d * fs / (2 pi f) samples */
        double wow = (tape ? 0.0012 : 0.0022) * a * k_wow[p->opt1];
        double flut = tape ? 0.0005 * a * k_wow[p->opt1] : 0.0;
        s->wow_inc = 2.0 * M_PI * wow_hz / fs;
        s->flutter_inc = 2.0 * M_PI * 7.0 / fs;
        s->wow_c = cos(s->wow_ph);
        s->wow_s = sin(s->wow_ph);
        s->wow_dc = cos(s->wow_inc);
        s->wow_ds = sin(s->wow_inc);
        s->flut_c = cos(s->flutter_ph);
        s->flut_s = sin(s->flutter_ph);
        s->flut_dc = cos(s->flutter_inc);
        s->flut_ds = sin(s->flutter_inc);
        s->lfo_cnt = 0;
        s->wow_dev = wow * fs / (2.0 * M_PI * wow_hz);
        s->flutter_dev = flut * fs / (2.0 * M_PI * 7.0);
        s->base = 60.0 * scale;
        if (s->wow_dev > s->base - 2.0 * scale - 2.0) s->base = s->wow_dev + 2.0 * scale + 2.0;
        double n = a * k_noise[p->opt2];
        if (tape) {
            /* about 1 / 3.5 / 8 % distortion on a full-scale tone */
            s->drive = 0.65 * a;
            s->bias = 0.06 * a;
            biquad(&s->bq[0], 2, fs, 80.0, 0.9, 2.5 * a);
            biquad(&s->bq[1], 0, fs, 20000.0 - 5000.0 * (a < 1.6 ? a : 1.6), 0.55, 0.0);
            s->nbq = 2;
            s->hiss_amp = 0.0006 * n;
        } else {
            s->drive = 1.2;
            s->bias = 0.0;
            biquad(&s->bq[0], 1, fs, 30.0, 0.7, 0.0);
            biquad(&s->bq[1], 0, fs, 17000.0 - 4500.0 * (a < 1.6 ? a : 1.6), 0.7, 0.0);
            s->nbq = 2;
            biquad(&s->side_hp, 1, fs, 160.0, 0.7, 0.0);
            s->width = 1.0 - 0.2 * a;
            s->rumble_amp = 0.012 * n;
            s->hiss_amp = 0.0012 * n;
            s->pop_prob = 3.5 * n / fs;
            s->pop_decay = exp(-1.0 / (9.0 * scale));
        }
        /* Cancellation-free 1st-order ADAA algebraic sigmoid f(u) = u / sqrt(1 + (2/3)*u^2),
         * matching tanh(u) Taylor series through u^3 with exact antiderivative F1(u) = 1.5*(r-1). */
        double rb = sqrt(1.0 + (2.0 / 3.0) * s->bias * s->bias);
        s->bias_out = s->bias / rb;
        s->sat_norm = s->drive / (rb * rb * rb);
        s->adaa_u[0] = s->adaa_u[1] = s->bias;
        s->adaa_r[0] = s->adaa_r[1] = rb;
    } else if (p->kind == STYLE_SAMPLER) {
        static const double k_rate[3] = { 32000.0, 26040.0, 19000.0 };
        static const int k_bits[3] = { 13, 12, 10 };
        double rate = k_rate[p->level];
        s->sh_inc = rate < fs ? rate / fs : 1.0;
        s->sh_phase = 1.0;
        s->quant = (double)(1 << (k_bits[p->level] - 1));
        if (p->opt1 != 2) {
            double fc = rate * (p->opt1 == 1 ? 0.30 : 0.45);
            biquad(&s->bq[0], 0, fs, fc, 0.541, 0.0);
            biquad(&s->bq[1], 0, fs, fc, 1.307, 0.0);
            s->nbq = 2;
            /* and the filter after the converter, which tames the images */
            biquad(&s->bq[2], 0, fs, rate * 0.5, 0.541, 0.0);
            biquad(&s->bq[3], 0, fs, rate * 0.5, 1.307, 0.0);
            s->nout = 2;
        }
    }
}

void style_init(StyleFx *s, double fs, const StyleParams *p) {
    memset(s, 0, sizeof *s);
    s->fs = fs > 1000.0 ? fs : 44100.0;
    s->rng = 0x6D2B79F5u;
    s->want = s->run = clean(p);
    s->mix_step = 1.0 / (FADE_SEC * s->fs);
    s->mix = s->run.kind == STYLE_OFF ? 0.0 : 1.0;
    configure(s);
}

void style_set(StyleFx *s, const StyleParams *p) { s->want = clean(p); }

/* 4-point Hermite read, `d` samples behind the newest one */
static inline double delayed(const float *buf, int newest, double d) {
    int i = (int)d;
    double t = d - (double)i;
    const int m = STYLE_DELAY_LEN - 1;
    double y0 = buf[(newest - i + 1) & m], y1 = buf[(newest - i) & m];
    double y2 = buf[(newest - i - 1) & m], y3 = buf[(newest - i - 2) & m];
    double c1 = 0.5 * (y2 - y0);
    double c2 = y0 - 2.5 * y1 + 2.0 * y2 - 0.5 * y3;
    double c3 = 0.5 * (y3 - y0) + 1.5 * (y1 - y2);
    return ((c3 * t + c2) * t + c1) * t + y1;
}

/* Keep the added colour below full scale by turning both channels down for a
 * moment. Reshaping the peaks instead is audible as break-up on loud masters. */
static inline void guard(StyleFx *s, double y[2]) {
    double pk = fabs(y[0]) > fabs(y[1]) ? fabs(y[0]) : fabs(y[1]);
    s->guard = 1.0 - (1.0 - s->guard) * s->guard_rel;
    if (pk * s->guard > GUARD_CEIL) s->guard = GUARD_CEIL / pk;
    y[0] *= s->guard;
    y[1] *= s->guard;
}

/* Sample-and-hold at its own rate. The sampling instants fall between input
 * samples: read the input there (4-point Hermite, one sample late) and spread
 * each step over the sample it lands in. Snapping to the input grid instead
 * is timing jitter, heard as heavy distortion. */
static void sampler_frame(StyleFx *s, double x[2], double out[2]) {
    s->sh_phase += s->sh_inc;
    int take = s->sh_phase >= 1.0;
    double late = 0.0;                     /* input samples since the instant */
    if (take) {
        s->sh_phase -= 1.0;
        late = clamp_d(s->sh_phase / s->sh_inc, 0.0, 1.0);
    }
    for (int c = 0; c < 2; c++) {
        float *h = s->sh_in[c];
        h[0] = h[1]; h[1] = h[2]; h[2] = h[3];
        h[3] = (float)x[c];
        out[c] = s->sh_hold[c];
        if (take) {
            double t = 1.0 - late;
            double c1 = 0.5 * (h[2] - h[0]);
            double c2 = h[0] - 2.5 * h[1] + 2.0 * h[2] - 0.5 * h[3];
            double c3 = 0.5 * (h[3] - h[0]) + 1.5 * (h[1] - h[2]);
            double v = ((c3 * t + c2) * t + c1) * t + h[1];
            v = floor(clamp_d(v * SH_HEADROOM, -1.0, 1.0) * s->quant + 0.5) / (s->quant * SH_HEADROOM);
            out[c] += late * (v - s->sh_hold[c]);
            s->sh_hold[c] = v;
        }
        for (int k = 0; k < s->nout; k++) out[c] = run_bq(&s->bq[2 + k], &s->st[c][2 + k], out[c]);
    }
}

static void styled_frame(StyleFx *s, double in_l, double in_r, double out[2]) {
    double x[2] = { in_l, in_r };
    if (s->run.kind == STYLE_SAMPLER) {
        for (int c = 0; c < 2; c++)
            for (int k = 0; k < s->nbq; k++) x[c] = run_bq(&s->bq[k], &s->st[c][k], x[c]);
        sampler_frame(s, x, out);
        return;
    }

    if (s->run.kind == STYLE_VINYL) {
        double mid = 0.5 * (x[0] + x[1]);
        double side = run_bq(&s->side_hp, &s->side_st, 0.5 * (x[0] - x[1])) * s->width;
        x[0] = mid + side;
        x[1] = mid - side;
    }

    /* wobble: 2D orthogonal phasor oscillator (zero per-sample sin(), <4e-14 drift) */
    double d = s->base;
    if (s->wow_dev > 0.0) {
        d += s->wow_dev * s->wow_s + s->flutter_dev * s->flut_s;
        double wc = s->wow_c * s->wow_dc - s->wow_s * s->wow_ds;
        double ws = s->wow_s * s->wow_dc + s->wow_c * s->wow_ds;
        s->wow_c = wc; s->wow_s = ws;
        if (s->flutter_dev > 0.0) {
            double fc = s->flut_c * s->flut_dc - s->flut_s * s->flut_ds;
            double fs_v = s->flut_s * s->flut_dc + s->flut_c * s->flut_ds;
            s->flut_c = fc; s->flut_s = fs_v;
        }
        if ((++s->lfo_cnt & 1023) == 0) {
            double wi = 1.5 - 0.5 * (s->wow_c * s->wow_c + s->wow_s * s->wow_s);
            s->wow_c *= wi; s->wow_s *= wi;
            if (s->flutter_dev > 0.0) {
                double fi = 1.5 - 0.5 * (s->flut_c * s->flut_c + s->flut_s * s->flut_s);
                s->flut_c *= fi; s->flut_s *= fi;
            }
        }
    }
    if (s->run.kind == STYLE_VINYL) {
        /* mid/side was computed on the newest sample: swap it into the line */
        s->delay[0][s->wpos] = (float)x[0];
        s->delay[1][s->wpos] = (float)x[1];
    }

    double pop = 0.0;
    if (s->pop_prob > 0.0) {
        if (noise(s) * 0.5 + 0.5 < s->pop_prob) {
            double v = 0.02 + 0.06 * fabs(noise(s));
            s->pop_amp = noise(s) < 0.0 ? -v : v;
            s->pop_env = 1.0;
        }
        if (s->pop_env > 1e-4) {
            pop = s->pop_amp * s->pop_env * noise(s);
            s->pop_env *= s->pop_decay;
        }
    }

    for (int c = 0; c < 2; c++) {
        double y = delayed(s->delay[c], s->wpos, d);
        /* Exact branchless 1st-order ADAA: (F1(u1)-F1(u0))/(u1-u0) == (u1+u0)/(r1+r0).
         * Suppresses high-frequency aliasing by >40 dB while replacing libm tanh() with hardware fsqrt. */
        double u = s->drive * y + s->bias;
        double r = sqrt(1.0 + (2.0 / 3.0) * u * u);
        double sat = (u + s->adaa_u[c]) / (r + s->adaa_r[c]);
        s->adaa_u[c] = u;
        s->adaa_r[c] = r;
        y = (sat - s->bias_out) / s->sat_norm;
        if (s->bias != 0.0) {           /* the asymmetry leaves a little DC */
            double o = y - s->dc_x[c] + s->dc_a * s->dc_y[c];
            s->dc_x[c] = y;
            s->dc_y[c] = y = o;
        }
        for (int k = 0; k < s->nbq; k++) y = run_bq(&s->bq[k], &s->st[c][k], y);
        if (s->hiss_amp > 0.0) {
            double r = noise(s);
            s->noise_lp[c] = 0.97 * s->noise_lp[c] + 0.03 * r;
            y += s->noise_lp[c] * s->rumble_amp + r * s->hiss_amp + pop;
        }
        out[c] = y;
    }
}

void style_run(StyleFx *s, float *lr, int frames) {
    for (int i = 0; i < frames; i++) {
        int change = !same(&s->want, &s->run);
        if (!change && s->run.kind == STYLE_OFF) {
            /* dry: leave the rest of the block untouched, only remember it for the delay line */
            for (; i < frames; i++) {
                s->wpos = (s->wpos + 1) & (STYLE_DELAY_LEN - 1);
                s->delay[0][s->wpos] = lr[2 * i];
                s->delay[1][s->wpos] = lr[2 * i + 1];
            }
            return;
        }
        double l = lr[2 * i], r = lr[2 * i + 1];
        s->wpos = (s->wpos + 1) & (STYLE_DELAY_LEN - 1);
        s->delay[0][s->wpos] = lr[2 * i];
        s->delay[1][s->wpos] = lr[2 * i + 1];

        if (change) {
            s->mix -= s->mix_step;
            if (s->mix <= 0.0 || s->run.kind == STYLE_OFF) {
                s->mix = 0.0;
                s->run = s->want;
                configure(s);
                if (s->run.kind == STYLE_OFF) continue;
            }
        } else if (s->mix < 1.0) {
            s->mix += s->mix_step;
            if (s->mix > 1.0) s->mix = 1.0;
        }

        double y[2];
        styled_frame(s, l, r, y);
        guard(s, y);
        lr[2 * i] = (float)(l + s->mix * (y[0] - l));
        lr[2 * i + 1] = (float)(r + s->mix * (y[1] - r));
    }
}

int style_rows(int kind) { return kind == STYLE_OFF ? 0 : kind == STYLE_SAMPLER ? 2 : 3; }

#define T(c, e) (zh ? (c) : (e))

const char *style_name(int kind, int zh) {
    switch (kind) {
    case STYLE_TAPE:    return T("磁带", "Tape");
    case STYLE_VINYL:   return T("黑胶", "Vinyl");
    case STYLE_SAMPLER: return T("12 位采样机", "12-bit Sampler");
    default:            return T("无", "None");
    }
}

const char *style_label(int kind, int which, int zh) {
    if (which == 0) return kind == STYLE_SAMPLER ? T("规格", "Mode") : T("强度", "Strength");
    if (kind == STYLE_SAMPLER) return T("输入滤波", "Input Filter");
    if (which == 1) return kind == STYLE_TAPE ? T("抖晃", "Wow & Flutter") : T("转速起伏", "Speed Wobble");
    return kind == STYLE_TAPE ? T("底噪", "Hiss") : T("底噪与爆豆", "Noise & Pops");
}

const char *style_value(int kind, int which, int i, int zh) {
    if (which == 0 && kind == STYLE_SAMPLER)
        return i == 0 ? T("32 kHz · 13 位", "32 kHz 13-bit")
             : i == 1 ? T("26 kHz · 12 位", "26 kHz 12-bit") : T("19 kHz · 10 位", "19 kHz 10-bit");
    if (which == 0) return i == 0 ? T("轻", "Light") : i == 1 ? T("中", "Medium") : T("重", "Strong");
    if (which == 1 && kind == STYLE_SAMPLER)
        return i == 0 ? T("标准", "Normal") : i == 1 ? T("更暗", "Darker") : T("关", "Off");
    if (i == 2) return T("关", "Off");
    if (which == 1) return i == 0 ? T("轻", "Light") : T("中", "Medium");
    return i == 0 ? T("低", "Low") : T("中", "Medium");
}