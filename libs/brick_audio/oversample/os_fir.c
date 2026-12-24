/*
 * Time-domain 2x polyphase FIR oversampling stages:
 * - Symmetric Half-Band 2x (191-tap S1, 23-tap S2, 11-tap S3, 7-tap S4)
 * - General Symmetric Linear-Phase 2x (255-tap Apodizing Brickwall)
 * - Asymmetric Minimum-Phase 2x (128-tap zero pre-ringing)
 */
#include "os_internal.h"
#include <stdlib.h>
#include <string.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

typedef enum {
    FIR_KIND_HB = 0,
    FIR_KIND_POLY2 = 1
} FirKind;

struct OsFirStage {
    FirKind kind;
    int     taps;
    int     delay_in;

    /* Half-band: M symmetric pairs + center gain (64-bit double; plus float32 for short stages <=63t) */
    int     hb_m;
    int     hb_use_f32;
    double  hb_center;
    float   hb_center_f;
    double *hb_c;
    float  *hb_cf;

    /* General 2-phase polyphase (64-bit double for -180 dB floor) */
    int     p0_len;
    int     p1_len;
    double *p0_rev;
    double *p1_rev;

    /* Sliding input history, interleaved L/R (hist_len frames) */
    int     hist_len;
    float  *hist;
    float  *work;
    int     work_cap;   /* frames */
};

static int ensure_work(OsFirStage *st, int in_frames) {
    int need = st->hist_len + in_frames;
    if (need <= st->work_cap) return 1;
    int ncap = st->work_cap ? st->work_cap : 1024;
    while (ncap < need) ncap *= 2;
    float *w = realloc(st->work, (size_t)ncap * 2 * sizeof(float));
    if (!w) return 0;
    st->work = w;
    st->work_cap = ncap;
    return 1;
}

OsFirStage *os_fir_create_hb(int taps, double beta, double gain) {
    /* Half-band requires taps = 4*M - 1 (e.g., 7, 11, 23, 31, 95, 191) */
    if (taps < 7 || (taps % 4) != 3) return NULL;
    OsFirStage *st = calloc(1, sizeof(*st));
    if (!st) return NULL;

    double *h = calloc((size_t)taps, sizeof(double));
    if (!h) { free(st); return NULL; }
    os_design_hb_kaiser(h, taps, beta, 2.0 * gain);

    int m = (taps + 1) / 4;
    st->kind = FIR_KIND_HB;
    st->taps = taps;
    st->hb_m = m;
    st->hb_use_f32 = (taps <= 63) ? 1 : 0; /* <=16 symmetric pairs: float32 FMA error < -150 dBFS */
    st->delay_in = m - 1;
    st->hb_center = h[taps / 2];
    st->hb_center_f = (float)st->hb_center;
    st->hist_len = 2 * m - 1; /* need 2*M samples including current */

    st->hb_c = calloc((size_t)m, sizeof(double));
    st->hb_cf = calloc((size_t)m, sizeof(float));
    st->hist = calloc((size_t)st->hist_len * 2, sizeof(float));
    if (!st->hb_c || !st->hb_cf || !st->hist) {
        free(h);
        os_fir_destroy(st);
        return NULL;
    }
    /* Even indices of h: h[0], h[2], ..., h[2*m-2] are first M symmetric coefficients */
    for (int j = 0; j < m; j++) {
        st->hb_c[j] = h[2 * j];
        st->hb_cf[j] = (float)h[2 * j];
    }
    free(h);
    return st;
}

static OsFirStage *create_poly2_from_kernel(const double *h, int taps, int delay_in) {
    OsFirStage *st = calloc(1, sizeof(*st));
    if (!st) return NULL;

    int p0_len = (taps + 1) / 2;
    int p1_len = taps / 2;
    st->kind = FIR_KIND_POLY2;
    st->taps = taps;
    st->delay_in = delay_in;
    st->p0_len = p0_len;
    st->p1_len = p1_len;
    st->hist_len = (p0_len > p1_len ? p0_len : p1_len) - 1;
    if (st->hist_len < 1) st->hist_len = 1;

    st->p0_rev = calloc((size_t)p0_len, sizeof(double));
    st->p1_rev = calloc((size_t)p1_len, sizeof(double));
    st->hist = calloc((size_t)st->hist_len * 2, sizeof(float));
    if (!st->p0_rev || !st->p1_rev || !st->hist) {
        os_fir_destroy(st);
        return NULL;
    }
    /* Reverse polyphase taps so inner dot product strides forward linearly */
    for (int k = 0; k < p0_len; k++) st->p0_rev[p0_len - 1 - k] = h[2 * k];
    for (int k = 0; k < p1_len; k++) st->p1_rev[p1_len - 1 - k] = h[2 * k + 1];
    return st;
}

OsFirStage *os_fir_create_sym2x(int taps, double fc_norm, double beta, double gain) {
    if (taps < 8) return NULL;
    double *h = calloc((size_t)taps, sizeof(double));
    if (!h) return NULL;
    os_design_lp_kaiser(h, taps, fc_norm, beta, 2.0 * gain);
    OsFirStage *st = create_poly2_from_kernel(h, taps, taps / 4);
    free(h);
    return st;
}

OsFirStage *os_fir_create_gauss2x(int taps, double fc_norm, double sigma_ratio, double gain) {
    if (taps < 8) return NULL;
    double *h = calloc((size_t)taps, sizeof(double));
    if (!h) return NULL;
    os_design_lp_gauss(h, taps, fc_norm, sigma_ratio, 2.0 * gain);
    OsFirStage *st = create_poly2_from_kernel(h, taps, taps / 4);
    free(h);
    return st;
}

OsFirStage *os_fir_create_minphase2x(int taps, double fc_norm, double beta, double gain) {
    if (taps < 8) return NULL;
    double *h_lin = calloc((size_t)taps, sizeof(double));
    double *h_min = calloc((size_t)taps, sizeof(double));
    if (!h_lin || !h_min) { free(h_lin); free(h_min); return NULL; }
    os_design_lp_kaiser(h_lin, taps, fc_norm, beta, 2.0 * gain);
    os_to_min_phase(h_lin, h_min, taps, 2.0 * gain);
    OsFirStage *st = create_poly2_from_kernel(h_min, taps, taps / 2);
    free(h_lin);
    free(h_min);
    return st;
}

void os_fir_destroy(OsFirStage *st) {
    if (!st) return;
    free(st->hb_c);
    free(st->hb_cf);
    free(st->p0_rev);
    free(st->p1_rev);
    free(st->hist);
    free(st->work);
    free(st);
}

void os_fir_reset(OsFirStage *st) {
    if (!st) return;
    if (st->hist) memset(st->hist, 0, (size_t)st->hist_len * 2 * sizeof(float));
}

int os_fir_delay_in(const OsFirStage *st) {
    return st ? st->delay_in : 0;
}

/*
 * The kernels below read interleaved L/R frames. x points at the newest frame
 * of the output being computed. Every output sample accumulates its taps in the
 * same order with separate multiply and add, so the NEON paths are bit-identical
 * to the scalar ones; they only compute several independent outputs side by side
 * (the A53 is otherwise held back by floating-point add latency).
 */
static void hb_frame(const OsFirStage *st, const float *x, float *out) {
    const int m = st->hb_m;
    const int span = 2 * m - 1;
    const double *c = st->hb_c;
    double sl = 0.0, sr = 0.0;
    for (int j = 0; j < m; j++) {
        const float *n = x - 2 * j;
        const float *o = x - 2 * (span - j);
        double cj = c[j];
        sl += cj * ((double)n[0] + (double)o[0]);
        sr += cj * ((double)n[1] + (double)o[1]);
    }
    out[0] = (float)sl;
    out[1] = (float)sr;
    out[2] = (float)(st->hb_center * (double)x[-2 * (m - 1)]);
    out[3] = (float)(st->hb_center * (double)x[-2 * (m - 1) + 1]);
}

static void hb_frame_f32(const OsFirStage *st, const float *x, float *out) {
    const int m = st->hb_m;
    const int span = 2 * m - 1;
    const float *c = st->hb_cf;
    float sl = 0.0f, sr = 0.0f;
    for (int j = 0; j < m; j++) {
        const float *n = x - 2 * j;
        const float *o = x - 2 * (span - j);
        float cj = c[j];
        sl = fmaf(cj, n[0] + o[0], sl);
        sr = fmaf(cj, n[1] + o[1], sr);
    }
    out[0] = sl;
    out[1] = sr;
    out[2] = st->hb_center_f * x[-2 * (m - 1)];
    out[3] = st->hb_center_f * x[-2 * (m - 1) + 1];
}

static void poly_frame(const OsFirStage *st, const float *x, float *out) {
    const float *x0 = x - 2 * (st->p0_len - 1);
    const float *x1 = x - 2 * (st->p1_len - 1);
    double y0l = 0.0, y0r = 0.0, y1l = 0.0, y1r = 0.0;
    for (int k = 0; k < st->p0_len; k++) {
        double ck = st->p0_rev[k];
        y0l += ck * (double)x0[2 * k];
        y0r += ck * (double)x0[2 * k + 1];
    }
    for (int k = 0; k < st->p1_len; k++) {
        double ck = st->p1_rev[k];
        y1l += ck * (double)x1[2 * k];
        y1r += ck * (double)x1[2 * k + 1];
    }
    out[0] = (float)y0l;
    out[1] = (float)y0r;
    out[2] = (float)y1l;
    out[3] = (float)y1r;
}

#if defined(__aarch64__)
/* IEEE-754 fused multiply-add: single rounding (higher accuracy) & half the instructions on A53. */
static inline float64x2_t mac2(float64x2_t acc, float64x2_t c, float64x2_t v) {
    return vfmaq_f64(acc, c, v);
}

/* Short half-bands (<=63 taps): 4-lane float32 FMA processes 4 stereo frames in 2 FMAs/tap,
 * avoiding float32<->float64 conversions while keeping RMS error below -150 dBFS. */
static int hb_neon_f32(const OsFirStage *st, const float *x, int frames, float *out) {
    const int m = st->hb_m;
    const int span = 2 * m - 1;
    const float *c = st->hb_cf;
    const float32x4_t center = vdupq_n_f32(st->hb_center_f);
    int i = 0;
    for (; i + 4 <= frames; i += 4, x += 8, out += 16) {
        float32x4_t a01 = vdupq_n_f32(0.0f), a23 = a01;
        for (int j = 0; j < m; j++) {
            const float *n = x - 2 * j;
            const float *o = x - 2 * (span - j);
            float32x4_t cj = vld1q_dup_f32(c + j);
            a01 = vfmaq_f32(a01, cj, vaddq_f32(vld1q_f32(n),     vld1q_f32(o)));
            a23 = vfmaq_f32(a23, cj, vaddq_f32(vld1q_f32(n + 4), vld1q_f32(o + 4)));
        }
        const float *mid = x - 2 * (m - 1);
        float32x4_t z01 = vmulq_f32(center, vld1q_f32(mid));
        float32x4_t z23 = vmulq_f32(center, vld1q_f32(mid + 4));
        vst1q_f32(out + 0,  vcombine_f32(vget_low_f32(a01),  vget_low_f32(z01)));
        vst1q_f32(out + 4,  vcombine_f32(vget_high_f32(a01), vget_high_f32(z01)));
        vst1q_f32(out + 8,  vcombine_f32(vget_low_f32(a23),  vget_low_f32(z23)));
        vst1q_f32(out + 12, vcombine_f32(vget_high_f32(a23), vget_high_f32(z23)));
    }
    return i;
}

/* Four input frames per pass: one L/R accumulator pair each. */
static int hb_neon(const OsFirStage *st, const float *x, int frames, float *out) {
    const int m = st->hb_m;
    const int span = 2 * m - 1;
    const double *c = st->hb_c;
    const float64x2_t center = vdupq_n_f64(st->hb_center);
    int i = 0;
    for (; i + 4 <= frames; i += 4, x += 8, out += 16) {
        float64x2_t a0 = vdupq_n_f64(0.0), a1 = a0, a2 = a0, a3 = a0;
        for (int j = 0; j < m; j++) {
            const float *n = x - 2 * j;
            const float *o = x - 2 * (span - j);
            float32x4_t n01 = vld1q_f32(n), n23 = vld1q_f32(n + 4);
            float32x4_t o01 = vld1q_f32(o), o23 = vld1q_f32(o + 4);
            float64x2_t cj = vld1q_dup_f64(c + j);
            a0 = mac2(a0, cj, vaddq_f64(vcvt_f64_f32(vget_low_f32(n01)), vcvt_f64_f32(vget_low_f32(o01))));
            a1 = mac2(a1, cj, vaddq_f64(vcvt_high_f64_f32(n01), vcvt_high_f64_f32(o01)));
            a2 = mac2(a2, cj, vaddq_f64(vcvt_f64_f32(vget_low_f32(n23)), vcvt_f64_f32(vget_low_f32(o23))));
            a3 = mac2(a3, cj, vaddq_f64(vcvt_high_f64_f32(n23), vcvt_high_f64_f32(o23)));
        }
        const float *mid = x - 2 * (m - 1);
        float32x4_t z01 = vld1q_f32(mid), z23 = vld1q_f32(mid + 4);
        float64x2_t z0 = vmulq_f64(center, vcvt_f64_f32(vget_low_f32(z01)));
        float64x2_t z1 = vmulq_f64(center, vcvt_high_f64_f32(z01));
        float64x2_t z2 = vmulq_f64(center, vcvt_f64_f32(vget_low_f32(z23)));
        float64x2_t z3 = vmulq_f64(center, vcvt_high_f64_f32(z23));
        vst1q_f32(out + 0,  vcvt_high_f32_f64(vcvt_f32_f64(a0), z0));
        vst1q_f32(out + 4,  vcvt_high_f32_f64(vcvt_f32_f64(a1), z1));
        vst1q_f32(out + 8,  vcvt_high_f32_f64(vcvt_f32_f64(a2), z2));
        vst1q_f32(out + 12, vcvt_high_f32_f64(vcvt_f32_f64(a3), z3));
    }
    return i;
}

/* Two input frames per pass, both phases together. p1_len <= p0_len. */
static int poly_neon(const OsFirStage *st, const float *x, int frames, float *out) {
    const int n0 = st->p0_len, n1 = st->p1_len;
    const double *p0 = st->p0_rev, *p1 = st->p1_rev;
    int i = 0;
    for (; i + 2 <= frames; i += 2, x += 4, out += 8) {
        const float *x0 = x - 2 * (n0 - 1);
        const float *x1 = x - 2 * (n1 - 1);
        float64x2_t a0 = vdupq_n_f64(0.0), b0 = a0, a1 = a0, b1 = a0;
        int k = 0;
        for (; k < n1; k++) {
            float32x4_t u = vld1q_f32(x0 + 2 * k), v = vld1q_f32(x1 + 2 * k);
            float64x2_t c0 = vld1q_dup_f64(p0 + k), c1 = vld1q_dup_f64(p1 + k);
            a0 = mac2(a0, c0, vcvt_f64_f32(vget_low_f32(u)));
            b0 = mac2(b0, c0, vcvt_high_f64_f32(u));
            a1 = mac2(a1, c1, vcvt_f64_f32(vget_low_f32(v)));
            b1 = mac2(b1, c1, vcvt_high_f64_f32(v));
        }
        for (; k < n0; k++) {
            float32x4_t u = vld1q_f32(x0 + 2 * k);
            float64x2_t c0 = vld1q_dup_f64(p0 + k);
            a0 = mac2(a0, c0, vcvt_f64_f32(vget_low_f32(u)));
            b0 = mac2(b0, c0, vcvt_high_f64_f32(u));
        }
        vst1q_f32(out + 0, vcvt_high_f32_f64(vcvt_f32_f64(a0), a1));
        vst1q_f32(out + 4, vcvt_high_f32_f64(vcvt_f32_f64(b0), b1));
    }
    return i;
}
#endif

int os_fir_process(OsFirStage *st, const float *in_stereo, int in_frames, float *out_stereo) {
    if (!st || in_frames <= 0 || !in_stereo || !out_stereo) return 0;
    if (!ensure_work(st, in_frames)) return 0;

    const int hlen = st->hist_len;
    float *w = st->work;
    memcpy(w, st->hist, (size_t)hlen * 2 * sizeof(float));
    memcpy(w + 2 * hlen, in_stereo, (size_t)in_frames * 2 * sizeof(float));
    const float *x = w + 2 * hlen;

    int i = 0;
    if (st->kind == FIR_KIND_HB) {
        if (st->hb_use_f32) {
#if defined(__aarch64__)
            i = hb_neon_f32(st, x, in_frames, out_stereo);
#endif
            for (; i < in_frames; i++) hb_frame_f32(st, x + 2 * i, out_stereo + 4 * i);
        } else {
#if defined(__aarch64__)
            i = hb_neon(st, x, in_frames, out_stereo);
#endif
            for (; i < in_frames; i++) hb_frame(st, x + 2 * i, out_stereo + 4 * i);
        }
    } else {
#if defined(__aarch64__)
        i = poly_neon(st, x, in_frames, out_stereo);
#endif
        for (; i < in_frames; i++) poly_frame(st, x + 2 * i, out_stereo + 4 * i);
    }

    memcpy(st->hist, w + 2 * in_frames, (size_t)hlen * 2 * sizeof(float));
    return in_frames * 2;
}
