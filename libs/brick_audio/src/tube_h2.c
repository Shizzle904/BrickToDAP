/*
 * Tube H2 DSP core (ported from Glow H2 1.3, see tube_h2.h).
 *
 * Per channel and sample:
 *   282.84 Hz peaking biquad -> 2x/2x nested half-band polyphase oversampled
 *   soft-knee + even*y^2 residual -> 6 Hz DC blocker on the residual ->
 *   dry (72-frame delay) + delayed EQ residual + residual -> BS.1770 K-weighted
 *   loudness match (+/-3 dB) -> 20 ms dry/wet crossfade.
 *
 * License: GNU GPL v3.0 (confirmed for this Glow H2 port; see THIRD_PARTY_LICENSES.md).
 */
#include "tube_h2.h"
#include <math.h>
#include <string.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#define TUBE_PI       3.141592653589793
#define TUBE_TWO_PI   6.283185307179586
#define TUBE_VOICE_HZ 282.84271247
/* Snap a glide onto its target once closer than this (dB / % / blend units). Must stay
 * well above k * ulp(12) at 768 kHz, or the glide can stall one ulp short forever. */
#define TUBE_SETTLED  1e-9

/* 48-tap linear-phase half-band (Glow H2 taps.h, unchanged). */
static const double tube_h[48] = {
    -7.488955146074968e-06, 2.6255702011635714e-05, -6.619179904303042e-05, 0.00014122791726760007,
    -0.00027076009249569306, 0.00048068192992721813, -0.00080437431874579, 0.001283638779734987,
    -0.0019696064526886084, 0.0029237308061942618, -0.00421909309799949, 0.005942442873406802,
    -0.008197716104612476, 0.011112335470935398, -0.01484865175378086, 0.019625013331552803,
    -0.02575559141452515, 0.033729122846284335, -0.044375808439762986, 0.05925884909800382,
    -0.08173875143436177, 0.12059226201748315, -0.20810417796333336, 0.6352426510536933,
    0.6352426510536933, -0.20810417796333336, 0.12059226201748315, -0.08173875143436177,
    0.05925884909800382, -0.044375808439762986, 0.033729122846284335, -0.02575559141452515,
    0.019625013331552803, -0.01484865175378086, 0.011112335470935398, -0.008197716104612476,
    0.005942442873406802, -0.00421909309799949, 0.0029237308061942618, -0.0019696064526886084,
    0.001283638779734987, -0.00080437431874579, 0.00048068192992721813, -0.00027076009249569306,
    0.00014122791726760007, -6.619179904303042e-05, 2.6255702011635714e-05, -7.488955146074968e-06
};

/* 24-tap linear-phase half-band for the inner 2x->4x stage (88.2k->176.4k, where 22-66 kHz
 * is already empty): -119.6 dB stopband >= 0.75*pi, halves inner FIR MACs while keeping H2/H3
 * identical to 5 significant digits (combined latency 48 + 12 + 12 pad = exact 72 frames). */
static const double tube_h24[12] = {
    -7.08431213368001409e-06,  6.98251700440850984e-05, -3.33606296933513494e-04,  1.13341989697449521e-03,
    -3.10456688369688087e-03,  7.29766184524007714e-03, -1.53077455256939304e-02,  2.95329887214198887e-02,
    -5.40271272557545229e-02,  9.78852542035874573e-02, -1.93164515746840737e-01,  6.30025496183787226e-01
};

/* Physical-unit presets: Initial = Glow H2 initial[] host values, 1..3 = analysis.h bank[0..2]. */
static const TubeParams tube_presets[TUBE_PRESET_COUNT] = {
    { 0.4, 0.20, -4.0,  2.0,  0.0 },
    { 0.2, 0.08, -3.0,  0.0, -1.0 },
    { 0.4, 0.20, -4.0,  5.0, -1.0 },
    { 0.8, 0.50, -8.0, 20.0, -2.0 },
};

static const double tube_lo[5]   = { 0.0, 0.0,  -12.0,   0.0, -12.0 };
static const double tube_hi[5]   = { 2.0, 2.0,    0.0, 100.0,  12.0 };
static const double tube_step[5] = { 0.1, 0.05,   0.5,   5.0,   0.5 };

void tube_param_range(int i, double *lo, double *hi, double *step) {
    if (i < 0) i = 0;
    if (i > 4) i = 4;
    if (lo) *lo = tube_lo[i];
    if (hi) *hi = tube_hi[i];
    if (step) *step = tube_step[i];
}

void tube_preset(int k, TubeParams *out) {
    if (!out) return;
    if (k < 0) k = 0;
    if (k >= TUBE_PRESET_COUNT) k = TUBE_PRESET_COUNT - 1;
    *out = tube_presets[k];
}

static void params_to_array(const TubeParams *p, double v[5]) {
    v[0] = p->voice_db;
    v[1] = p->even_pct;
    v[2] = p->knee_db;
    v[3] = p->soft_pct;
    v[4] = p->output_db;
    for (int i = 0; i < 5; i++) {
        if (!isfinite(v[i])) v[i] = tube_lo[i] > 0.0 ? tube_lo[i] : (tube_hi[i] < 0.0 ? tube_hi[i] : 0.0);
        if (v[i] < tube_lo[i]) v[i] = tube_lo[i];
        if (v[i] > tube_hi[i]) v[i] = tube_hi[i];
    }
}

/* ---------- half-band polyphase oversampler ---------- */

static inline double *ring_push(TubeRing *r, double x) {
    int i = r->pos ? r->pos - 1 : 47;
    r->pos = i;
    r->buf[i] = r->buf[i + 48] = x;
    return r->buf + i;
}

static inline double *ring_push24(TubeRing *r, double x) {
    int i = r->pos ? r->pos - 1 : 23;
    r->pos = i;
    r->buf[i] = r->buf[i + 24] = x;
    return r->buf + i;
}

/* Four independent partial sums (or AArch64 NEON 2-way FMA) to hide FP latency on Cortex-A53. */
static inline double hb_dot(const double *x) {
#if defined(__aarch64__)
    float64x2_t s0 = vdupq_n_f64(0.0), s1 = s0;
    for (int i = 0; i < 24; i += 4) {
        float64x2_t hi0 = vld1q_f64(x + 46 - i);
        float64x2_t hi1 = vld1q_f64(x + 44 - i);
        s0 = vfmaq_f64(s0, vld1q_f64(tube_h + i),     vaddq_f64(vld1q_f64(x + i),     vextq_f64(hi0, hi0, 1)));
        s1 = vfmaq_f64(s1, vld1q_f64(tube_h + i + 2), vaddq_f64(vld1q_f64(x + i + 2), vextq_f64(hi1, hi1, 1)));
    }
    return vaddvq_f64(vaddq_f64(s0, s1));
#else
    double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
    for (int i = 0; i < 24; i += 4) {
        s0 += tube_h[i]     * (x[i]     + x[47 - i]);
        s1 += tube_h[i + 1] * (x[i + 1] + x[46 - i]);
        s2 += tube_h[i + 2] * (x[i + 2] + x[45 - i]);
        s3 += tube_h[i + 3] * (x[i + 3] + x[44 - i]);
    }
    return (s0 + s1) + (s2 + s3);
#endif
}

static inline double hb_dot24(const double *x) {
#if defined(__aarch64__)
    float64x2_t s0 = vdupq_n_f64(0.0), s1 = s0;
    for (int i = 0; i < 12; i += 4) {
        float64x2_t hi0 = vld1q_f64(x + 22 - i);
        float64x2_t hi1 = vld1q_f64(x + 20 - i);
        s0 = vfmaq_f64(s0, vld1q_f64(tube_h24 + i),     vaddq_f64(vld1q_f64(x + i),     vextq_f64(hi0, hi0, 1)));
        s1 = vfmaq_f64(s1, vld1q_f64(tube_h24 + i + 2), vaddq_f64(vld1q_f64(x + i + 2), vextq_f64(hi1, hi1, 1)));
    }
    return vaddvq_f64(vaddq_f64(s0, s1));
#else
    double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
    for (int i = 0; i < 12; i += 4) {
        s0 += tube_h24[i]     * (x[i]     + x[23 - i]);
        s1 += tube_h24[i + 1] * (x[i + 1] + x[22 - i]);
        s2 += tube_h24[i + 2] * (x[i + 2] + x[21 - i]);
        s3 += tube_h24[i + 3] * (x[i + 3] + x[20 - i]);
    }
    return (s0 + s1) + (s2 + s3);
#endif
}

/* Soft knee + even-order injection; returns the residual (shaped - input). */
static inline double shape_delta(const TubeState *t, double x) {
    double d = fabs(x) - t->knee;
    double y = d > 0.0 ? x - copysign(t->soft * (d - d / sqrt(1.0 + 8.0 * d * d)), x) : x;
    return (y - x) + t->even * y * y;
}

/* Half-band interpolation yields samples at n-24 and n-23.5; decimation uses the
 * previous odd phase. Each 48-tap up/down pair delays by 48 frames. */
static inline double hb_down(TubeStage *a, double even, double odd) {
    double e = ring_push(&a->even, even)[24];
    double y = e + hb_dot(a->odd.buf + a->odd.pos);
    ring_push(&a->odd, odd);
    return 0.5 * y;
}

static inline double hb_down24(TubeStage *b, double even, double odd) {
    double e = ring_push24(&b->even, even)[12];
    double y = e + hb_dot24(b->odd.buf + b->odd.pos);
    ring_push24(&b->odd, odd);
    return 0.5 * y;
}

static inline double hb_inner(const TubeState *t, TubeStage *b, double x) {
    double *s = ring_push(&b->up, x);
    double ev = shape_delta(t, s[24]);
    double od = shape_delta(t, hb_dot(s));
    return hb_down(b, ev, od);
}

static inline double hb_inner24(const TubeState *t, TubeStage *b, double x) {
    double *s = ring_push24(&b->up, x);
    double ev = shape_delta(t, s[12]);
    double od = shape_delta(t, hb_dot24(s));
    return hb_down24(b, ev, od);
}

/* Residual of the shaper. 4x: 48 + 12 (24t @ 2x) + 12 padding = 72 frames;
 * 2x: 48 frames + 24 padding; 1x: 72 frames of padding. */
static inline double wet(const TubeState *t, TubeChannel *c, double x) {
    double r;
    if (t->stages == 2) {
        double *s = ring_push(&c->a.up, x);
        double u = hb_inner24(t, &c->b, s[24]);
        double v = hb_inner24(t, &c->b, hb_dot(s));
        r = hb_down(&c->a, u, v);
    } else if (t->stages == 1) {
        r = hb_inner(t, &c->a, x);
    } else {
        r = shape_delta(t, x);
    }
    double out = c->pad[c->ppos];
    c->pad[c->ppos] = r;
    if (++c->ppos >= t->pad_len) c->ppos = 0;
    return out;
}

/* ---------- BS.1770 K-weighted relative loudness match (De Man realization) ---------- */

static void match_init(TubeMatcher *m, double fs, int enabled) {
    memset(m, 0, sizeof *m);
    double k = tan(TUBE_PI * 1681.974450955533 / fs), q = 0.7071752369554196;
    double H = pow(10.0, 3.999843853973347 / 20.0), B = pow(H, 0.4996667741545416);
    double d = 1.0 + k / q + k * k;
    m->c[0] = (TubeCoeff){ (H + B * k / q + k * k) / d, 2.0 * (k * k - H) / d,
                           (H - B * k / q + k * k) / d, 2.0 * (k * k - 1.0) / d,
                           (1.0 - k / q + k * k) / d };
    k = tan(TUBE_PI * 38.13547087602444 / fs);
    q = 0.5003270373238773;
    d = 1.0 + k / q + k * k;
    m->c[1] = (TubeCoeff){ 1.0, -2.0, 1.0, 2.0 * (k * k - 1.0) / d, (1.0 - k / q + k * k) / d };
    m->a = 1.0 - exp(-1.0 / (fs * 0.8));
    m->b = 1.0 - exp(-1.0 / (fs * 0.25));
    m->blend = enabled ? 1.0 : 0.0;
    m->correction = 1.0;
    m->goal = 1.0;
    m->tick = 0;
}

static inline double match_weighted(TubeMatcher *m, int path, int ch, double x) {
    for (int i = 0; i < 2; i++) {
        TubeMem *s = &m->mem[path][ch][i];
        const TubeCoeff *c = &m->c[i];
        double y = x * c->b0 + s->z1;
        s->z1 = x * c->b1 - y * c->a1 + s->z2;
        s->z2 = x * c->b2 - y * c->a2;
        x = y;
    }
    return x * x;
}

static inline void match_track(TubeMatcher *m, double dry, double wt) {
    m->energy[0] += m->a * (dry - m->energy[0]);
    m->energy[1] += m->a * (wt - m->energy[1]);
    if (m->energy[0] > 1e-7 && m->energy[1] > 1e-9) {
        /* Recompute sqrt() every 32 frames (250 ms/800 ms time constants: <0.001 dB difference). */
        if ((m->tick++ & 31) == 0) {
            double ratio = sqrt(m->energy[0] / m->energy[1]);
            m->goal = fmax(0.707945784, fmin(1.412537545, ratio));
        }
        m->correction += m->b * (m->goal - m->correction);
    }
}

/* ---------- state ---------- */

static void coeffs_update(TubeState *t) {
    double A = pow(10.0, t->v[0] / 40.0), den = 1.0 + t->alpha / A;
    t->b0 = (1.0 + t->alpha * A) / den;
    t->b1 = t->co / den;
    t->b2 = (1.0 - t->alpha * A) / den;
    t->a2 = (1.0 - t->alpha / A) / den;
    t->even = t->v[1] * 0.02;
    t->knee = pow(10.0, t->v[2] / 20.0);
    t->soft = t->v[3] * 0.01;
    t->out_gain = pow(10.0, t->v[4] / 20.0);
}

void tube_init(TubeState *t, double fs, const TubeParams *p, int on, int match_on) {
    TubeParams def;
    if (!t) return;
    if (!p) { tube_preset(0, &def); p = &def; }
    if (!(fs >= 8000.0)) fs = 48000.0;
    if (fs > 768000.0) fs = 768000.0;
    memset(t, 0, sizeof *t);
    t->fs = fs;
    t->stages  = (fs < 88200.0) ? 2 : (fs < 176400.0 ? 1 : 0);
    t->pad_len = (t->stages == 2) ? (TUBE_DELAY_FRAMES - 60)
                                  : (t->stages == 1 ? TUBE_DELAY_FRAMES - 48 : TUBE_DELAY_FRAMES);
    params_to_array(p, t->target);
    memcpy(t->v, t->target, sizeof t->v);
    t->on = on ? 1 : 0;
    t->match_on = match_on ? 1 : 0;
    t->mix = t->on ? 1.0 : 0.0;
    match_init(&t->match, fs, t->match_on);

    double w = TUBE_TWO_PI * TUBE_VOICE_HZ / fs;
    t->alpha = sin(w) * 700.0 / (2.0 * TUBE_VOICE_HZ);
    t->co = -2.0 * cos(w);
    t->k = 1.0 - exp(-1.0 / (0.01 * fs));
    t->dc_k = 1.0 - exp(-TUBE_TWO_PI * 6.0 / fs);
    t->mix_step = 50.0 / fs;
    coeffs_update(t);
}

void tube_set_target(TubeState *t, const TubeParams *p, int on, int match_on) {
    if (!t) return;
    if (p) params_to_array(p, t->target);
    t->on = on ? 1 : 0;
    t->match_on = match_on ? 1 : 0;
}

/* Off and faded out: only the dry delay line runs (exactly what the full path outputs at
 * mix == 0), so a live "off" costs almost nothing for the rest of the track. */
static void tube_dormant_frame(TubeState *t, double *l, double *r) {
    double *io[2] = { l, r };
    for (int j = 0; j < 2; j++) {
        TubeChannel *c = &t->ch[j];
        double x = *io[j];
        if (!isfinite(x)) x = 0.0;
        int di = c->pos;
        if (++c->pos >= TUBE_DELAY_FRAMES) c->pos = 0;
        *io[j] = c->dry[di];
        c->dry[di] = x;
    }
}

/* Leaving dormancy: the filters, oversampler rings, residual delays and loudness meters
 * hold stale state from before the fade-out. Clear them (the dry line keeps running) and
 * let the 20 ms mix ramp bring the fresh processing in. */
static void tube_wake(TubeState *t) {
    for (int j = 0; j < 2; j++) {
        TubeChannel *c = &t->ch[j];
        memset(&c->a, 0, sizeof c->a);
        memset(&c->b, 0, sizeof c->b);
        c->z1 = c->z2 = c->dc = 0.0;
        memset(c->eq, 0, sizeof c->eq);
        memset(c->pad, 0, sizeof c->pad);
        c->ppos = 0;
    }
    memset(t->match.mem, 0, sizeof t->match.mem);
    t->match.energy[0] = t->match.energy[1] = 0.0;
    t->match.goal = t->match.correction;
    t->match.tick = 0;
    memcpy(t->v, t->target, sizeof t->v);
    coeffs_update(t);
    t->dormant = 0;
}

void tube_frame(TubeState *t, double *l, double *r) {
    if (!t->on && t->mix == 0.0) {
        t->dormant = 1;
        tube_dormant_frame(t, l, r);
        return;
    }
    if (t->dormant) tube_wake(t);

    /* Parameter glide; coefficients are rebuilt only while gliding (the original
     * rebuilt them, with three pow() calls, on every sample). */
    int moving = 0;
    for (int j = 0; j < 5; j++) {
        if (t->v[j] != t->target[j]) {
            double d = t->target[j] - t->v[j];
            double nv = t->v[j] + t->k * d;
            t->v[j] = (fabs(d) <= TUBE_SETTLED || nv == t->v[j]) ? t->target[j] : nv;
            moving = 1;
        }
    }
    if (moving) coeffs_update(t);

    t->mix = t->on ? fmin(1.0, t->mix + t->mix_step) : fmax(0.0, t->mix - t->mix_step);

    TubeMatcher *m = &t->match;
    double autog = t->match_on ? 1.0 : 0.0;
    if (m->blend != autog) {
        double nb = m->blend + t->k * (autog - m->blend);
        m->blend = (fabs(autog - nb) <= TUBE_SETTLED || nb == m->blend) ? autog : nb;
    }
    double gain = m->blend * m->correction + (1.0 - m->blend) * t->out_gain;

    int run_match = (t->match_on || m->blend > 0.0);
    double ref = 0.0, fx = 0.0;
    double *io[2] = { l, r };
    for (int j = 0; j < 2; j++) {
        TubeChannel *c = &t->ch[j];
        double x = *io[j];
        if (!isfinite(x)) x = 0.0;
        double y = t->b0 * x + c->z1;
        c->z1 = t->b1 * (x - y) + c->z2;
        c->z2 = t->b2 * x - t->a2 * y;
        /* Dry and EQ-residual delay lines share one index (compare-wrap, no modulo). */
        int di = c->pos;
        if (++c->pos >= TUBE_DELAY_FRAMES) c->pos = 0;
        double dry = c->dry[di];
        c->dry[di] = x;
        double res = wet(t, c, y);
        c->dc += t->dc_k * (res - c->dc);
        /* Delay the EQ residual separately so bypass stays sample-aligned. */
        double eq = c->eq[di];
        c->eq[di] = y - x;
        double processed = dry + eq + res - c->dc;
        if (run_match) {
            ref += match_weighted(m, 0, j, dry);
            fx  += match_weighted(m, 1, j, processed);
        }
        *io[j] = (t->mix == 0.0) ? dry : dry + t->mix * (processed * gain - dry);
    }
    if (run_match) match_track(m, ref, fx);
}

void tube_run(TubeState *t, float *lr, int frames) {
    for (int i = 0; i < frames; i++) {
        double l = lr[i * 2], r = lr[i * 2 + 1];
        tube_frame(t, &l, &r);
        lr[i * 2] = (float)l;
        lr[i * 2 + 1] = (float)r;
    }
}

static inline void flush1(double *x) { if (fabs(*x) < 1e-25) *x = 0.0; }

void tube_flush_denormals(TubeState *t) {
    for (int j = 0; j < 2; j++) {
        flush1(&t->ch[j].z1);
        flush1(&t->ch[j].z2);
        flush1(&t->ch[j].dc);
    }
    for (int p = 0; p < 2; p++)
        for (int j = 0; j < 2; j++)
            for (int s = 0; s < 2; s++) {
                flush1(&t->match.mem[p][j][s].z1);
                flush1(&t->match.mem[p][j][s].z2);
            }
    flush1(&t->match.energy[0]);
    flush1(&t->match.energy[1]);
}

void tube_carry_match(TubeState *dst, const TubeState *src) {
    if (!dst || !src || dst->fs != src->fs) return;
    dst->match.energy[0]  = src->match.energy[0];
    dst->match.energy[1]  = src->match.energy[1];
    dst->match.correction = src->match.correction;
    dst->match.goal       = src->match.goal;
    dst->match.tick       = 0;
}

double tube_get_mix(const TubeState *t) { return t ? t->mix : 0.0; }

double tube_get_correction_db(const TubeState *t) {
    return (t && t->match.correction > 0.0) ? 20.0 * log10(t->match.correction) : 0.0;
}
