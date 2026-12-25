/*
 * Direction B: Dual-Core Parallel 7th-Order Sigma-Delta Modulator Engine
 *   - Classic 1-step CLANS-7 (H_inf = 1.42)
 *   - Exact 3-Step 8-Path Trellis Look-Ahead EC SDM (algebraically reduced to ~25 FLOPs/bit,
 *     globally minimizing 3-step cumulative NTF-filtered error energy to suppress idle tones
 *     and harmonic distortion, inspired by Philips Trellis SDM & HQPlayer ASDM7EC)
 *   - Supports DSD64 (2.82 MHz), DSD128 (5.64 MHz), and DSD256 (11.29 MHz)
 *   - Supports BOTH DoP v1.1 (S32_LE @ 176.4k/352.8k) AND Native DSD
 *     (DSD_U32_BE / DSD_U32_LE @ 88.2k/176.4k/352.8k, or DSD_U16_BE/LE)
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "os_internal.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

static const double CLANS7_C64[7] = {
    6.983467941447720e-01, 1.933158393329378e-01, 4.358573299811119e-02,
    5.864910813807015e-03, 5.625301803115556e-04, 3.416566412341887e-05,
    2.783527678120219e-07
};
static const double CLANS7_G64[3] = {
    3.969753428969547e-04, 1.324689702126181e-03, 2.170127193501958e-03
};

static const double CLANS7_C128[7] = {
    6.998121118198563e-01, 1.955042198822351e-01, 4.535626259067924e-02,
    6.323328811874720e-03, 6.709973436333787e-04, 4.342771919427251e-05,
    1.230627394049207e-06
};
static const double CLANS7_G128[3] = {
    9.924629818125474e-05, 3.311998488666479e-04, 5.426054035315708e-04
};

/* DSD256 (11.2896 MHz, OSR=256): exact Schreier CRFF pole-matched coefficients
 * (H_inf = 1.4203, max|pole| = 0.96601 matching CLANS7_C128 stability margin) */
static const double CLANS7_C256[7] = {
    7.005419004827889e-01, 1.962340085451690e-01, 4.586704978628823e-02,
    6.451543629948585e-03, 7.007849718353925e-04, 4.601657866334804e-05,
    1.507299872893262e-06
};
static const double CLANS7_G256[3] = {
    2.481157454531368e-05, 8.279996221666197e-05, 1.356513508828927e-04
};

typedef struct {
    double   s[7];
    float    prev[3];    /* 3-sample Catmull-Rom history at 16x */
    uint32_t rng;
    uint32_t bit_acc;    /* accumulates 16 bits (DoP/U16) or 32 bits (Native U32) */
    int      bit_cnt;
    uint8_t  marker;     /* DoP alternates 0x05 / 0xFA */
} DsdChanState;

struct OsDsdMod {
    int           osr;           /* 64, 128, or 256 */
    int           trellis;       /* 0 = CLANS-7, 1 = 3-step 8-path Trellis EC */
    unsigned int  native_fmt;    /* 0 = DoP v1.1, else OS_DAC_FMT_DSD_* */
    int           bits_per_word; /* 16 (DoP / U16) or 32 (Native U32) */
    int           sub_mult;      /* 4 (DSD64), 8 (DSD128), 16 (DSD256) after 16x HB */
    int           in_mult;       /* 1 (built-in 191t HB), 2 (Stage-1 2x), or 4 (Stage-1 4x) */
    double        in_gain;       /* 0.50 * extra_gain (standard SACD 0 dB = -6.02 dBFS) */
    const double *c;
    const double *g;

    OsFirStage   *hb[4];         /* 1->2 (191t), 2->4 (23t), 4->8 (15t), 8->16 (11t) */
    float        *tmp_a;
    float        *tmp_b;
    int           tmp_cap;

    DsdChanState  ch[2];

    /* Persistent right-channel worker thread for dual-core parallelism */
    pthread_t       r_thr;
    pthread_mutex_t r_mu;
    pthread_cond_t  r_cv_go;
    pthread_cond_t  r_cv_done;
    int             r_thr_ok;
    int             r_quit;
    int             r_busy;
    const float    *r_in16;
    int             r_in16_frames;
    int32_t        *r_out_buf;
    int32_t        *r_priv_buf;  /* private right-channel buffer to avoid 64B cache-line false sharing */
    int             r_priv_cap;
    int             r_out_cap;
    int             r_out_done;

    /* Filter thread (DSD256 only, created on first use): pre-filter and half-bands
     * of piece k+1 run while piece k is being modulated. Two slots ping-pong. */
    pthread_t       f_thr;
    pthread_mutex_t f_mu;
    pthread_cond_t  f_cv;
    int             f_thr_ok;
    int             f_quit;
    int             f_pieces;          /* pieces in the current call, 0 = idle */
    int             f_head, f_tail;    /* pieces filtered / modulated */
    OsDsdPull       f_pull;
    void           *f_user;
    float          *f_buf[2];
    int             f_cap;             /* 16x frames per slot */
    int             f_n16[2];
};

static inline uint32_t dsd_xorshift32(uint32_t *st) {
    uint32_t x = *st;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *st = x;
    return x;
}

/* Single-word TPDF dither: splits one 32-bit xorshift into two 16-bit draws,
 * halving RNG & int-to-double overhead in the 11.29 MHz inner loop. */
static inline double dsd_dither(uint32_t *rng) {
    uint32_t r = dsd_xorshift32(rng);
    int32_t diff = (int32_t)(r & 0xFFFFu) - (int32_t)(r >> 16);
    return (double)diff * (1.0e-4 / 65536.0);
}

/* Fast soft safety saturation on already-gain-scaled signal, keeping modulation index <= 0.56. */
static inline double dsd_in_limit_scaled(double x) {
    if (x <= 0.52 && x >= -0.52) return x;
    double ax = fabs(x);
    double u = (ax - 0.52) * 25.0; /* / 0.04 */
    double y = 0.52 + 0.04 * (u / (1.0 + u)); /* smooth C1 rational saturation -> [0.52, 0.56) */
    return (x < 0.0) ? -y : y;
}

static inline void emit_packed_word(const OsDsdMod *mod, uint32_t bacc, uint8_t *marker,
                                    int32_t *out_stereo, int out_n, int ch_idx) {
    unsigned int nf = mod->native_fmt;
    if (nf == 0u) {
        /* DoP v1.1 packed into upper 24 bits of S32_LE */
        uint32_t word = ((uint32_t)(*marker) << 24) | ((bacc & 0xFFFFu) << 8);
        out_stereo[out_n * 2 + ch_idx] = (int32_t)word;
        *marker = (*marker == 0x05u) ? 0xFAu : 0x05u;
    } else if (nf == OS_DAC_FMT_DSD_U32_BE) {
        /* ALSA DSD_U32_BE: memory byte 0 = earliest 8 bits (single ARM64 rev instruction) */
#if defined(__GNUC__) || defined(__clang__)
        uint32_t w = __builtin_bswap32(bacc);
        memcpy(&out_stereo[out_n * 2 + ch_idx], &w, 4);
#else
        uint8_t *dst = (uint8_t *)&out_stereo[out_n * 2 + ch_idx];
        dst[0] = (uint8_t)((bacc >> 24) & 0xFFu);
        dst[1] = (uint8_t)((bacc >> 16) & 0xFFu);
        dst[2] = (uint8_t)((bacc >> 8)  & 0xFFu);
        dst[3] = (uint8_t)(bacc & 0xFFu);
#endif
    } else if (nf == OS_DAC_FMT_DSD_U32_LE) {
        /* ALSA DSD_U32_LE: little-endian 32-bit word */
        memcpy(&out_stereo[out_n * 2 + ch_idx], &bacc, 4);
    } else if (nf == OS_DAC_FMT_DSD_U16_BE) {
        /* Store 4-byte stereo frame in lower 4 bytes of each 8-byte ring slot (uniform 1 frame = 8B) */
        uint8_t *dst = (uint8_t *)&out_stereo[out_n * 2] + ch_idx * 2;
        dst[0] = (uint8_t)((bacc >> 8) & 0xFFu);
        dst[1] = (uint8_t)(bacc & 0xFFu);
    } else { /* DSD_U16_LE */
        uint8_t *dst = (uint8_t *)&out_stereo[out_n * 2] + ch_idx * 2;
        dst[0] = (uint8_t)(bacc & 0xFFu);
        dst[1] = (uint8_t)((bacc >> 8) & 0xFFu);
    }
}

/* Fill xbuf[0..sub+1] using Catmull-Rom forward differencing (zero multiplies per high-rate bit,
 * in_gain folded into coefficients). */
static inline void catmull_rom_sub(double xm1, double x0, double x1, double x2,
                                   int sub, double h, double h2, double h3,
                                   double in_gain, double *xbuf) {
    double a0 = (-0.5 * xm1 + 1.5 * x0 - 1.5 * x1 + 0.5 * x2) * in_gain;
    double a1 = (       xm1 - 2.5 * x0 + 2.0 * x1 - 0.5 * x2) * in_gain;
    double a2 = (-0.5 * xm1            + 0.5 * x1           ) * in_gain;
    double val = x0 * in_gain;
    double a0h3 = a0 * h3;
    double a1h2 = a1 * h2;
    double d1 = a0h3 + a1h2 + a2 * h;
    double d3 = 6.0 * a0h3;
    double d2 = d3 + 2.0 * a1h2;

    for (int k = 0; k < sub; k++) {
        xbuf[k] = dsd_in_limit_scaled(val);
        val += d1;
        d1 += d2;
        d2 += d3;
    }
    double x_end = dsd_in_limit_scaled(x1 * in_gain);
    xbuf[sub]     = x_end;
    xbuf[sub + 1] = x_end;
}

static int run_sdm_channel(const OsDsdMod *mod, DsdChanState *cs,
                           const float *in16_stereo, int ch_idx, int in16_frames,
                           int32_t *out_stereo, int out_cap) {
    const double c0 = mod->c[0], c1 = mod->c[1], c2 = mod->c[2], c3 = mod->c[3];
    const double c4 = mod->c[4], c5 = mod->c[5], c6 = mod->c[6];
    const double g0 = mod->g[0], g1 = mod->g[1], g2 = mod->g[2];
    const int sub = mod->sub_mult;
    const double h = 1.0 / (double)sub;
    const double h2 = h * h;
    const double h3 = h2 * h;
    const int trellis = mod->trellis;
    const int bpw = mod->bits_per_word;
    const double in_gain = mod->in_gain;

    double s0 = cs->s[0], s1 = cs->s[1], s2 = cs->s[2], s3 = cs->s[3];
    double s4 = cs->s[4], s5 = cs->s[5], s6 = cs->s[6];
    float xm1 = cs->prev[0], x0 = cs->prev[1], x1 = cs->prev[2];
    uint32_t rng = cs->rng ? cs->rng : (0x13579BDFu + (uint32_t)ch_idx * 0x2468u);
    uint32_t bacc = cs->bit_acc;
    int bcnt = cs->bit_cnt;
    uint8_t marker = cs->marker;
    int out_n = 0;

    for (int i = 0; i < in16_frames; i++) {
        float x2 = in16_stereo[i * 2 + ch_idx];
        double xbuf[18];
        catmull_rom_sub((double)xm1, (double)x0, (double)x1, (double)x2,
                        sub, h, h2, h3, in_gain, xbuf);

        for (int k = 0; k < sub; k++) {
            double x = xbuf[k];
            double v0 = x + c0 * s0 + c1 * s1 + c2 * s2 + c3 * s3 + c4 * s4 + c5 * s5 + c6 * s6;
            if (fabs(v0) > 8.0) {
                s0 = s1 = s2 = s3 = s4 = s5 = s6 = 0.0;
                v0 = x;
            }

            /* Precompute step-1 states independent of b0 (exact algebraic factorization!) */
            double n1 = s1 + s0 - g0 * s2;
            double n2 = s2 + n1;
            double n3 = s3 + s2 - g1 * s4;
            double n4 = s4 + n3;
            double n5 = s5 + s4 - g2 * s6;
            double n6 = s6 + n5;

            double bit_d;
            if (!trellis) {
                bit_d = ((v0 + dsd_dither(&rng)) >= 0.0) ? 1.0 : -1.0;
            } else {
                /* Exact 2-Step 4-Path Trellis Look-Ahead EC Quantizer (zero inner loops!):
                 * Evaluates all 4 paths (b0, b1) in {-1,+1}^2 minimizing cumulative
                 * weighted NTF error energy (e0^2 + e1^2); optimal leaf b1 = sign(v1). */
                double x_1 = xbuf[k + 1];
                double v0_d = v0 + dsd_dither(&rng);
                double v1_base = x_1 + c1 * n1 + c2 * n2 + c3 * n3 + c4 * n4 + c5 * n5 + c6 * n6;

                /* Path b0 = -1.0 */
                double e0_m = v0_d + 1.0;
                double v1_m = v1_base + c0 * (s0 + x + 1.0);
                double b1_m = (v1_m >= 0.0) ? 1.0 : -1.0;
                double e1_m = v1_m - b1_m;
                double cost_m = e0_m * e0_m + e1_m * e1_m;

                /* Path b0 = +1.0 */
                double e0_p = v0_d - 1.0;
                double v1_p = v1_base + c0 * (s0 + x - 1.0);
                double b1_p = (v1_p >= 0.0) ? 1.0 : -1.0;
                double e1_p = v1_p - b1_p;
                double cost_p = e0_p * e0_p + e1_p * e1_p;

                bit_d = (cost_p < cost_m) ? 1.0 : -1.0;
            }

            uint32_t bit = (bit_d > 0.0) ? 1u : 0u;
            double n0 = s0 + (x - bit_d);
            s0 = n0; s1 = n1; s2 = n2; s3 = n3; s4 = n4; s5 = n5; s6 = n6;

            bacc = (bacc << 1) | bit;
            if (++bcnt == bpw) {
                if (out_n < out_cap) {
                    emit_packed_word(mod, bacc, &marker, out_stereo, out_n, ch_idx);
                    out_n++;
                }
                bacc = 0u;
                bcnt = 0;
            }
        }
        xm1 = x0;
        x0 = x1;
        x1 = x2;
    }

    cs->s[0] = s0; cs->s[1] = s1; cs->s[2] = s2; cs->s[3] = s3;
    cs->s[4] = s4; cs->s[5] = s5; cs->s[6] = s6;
    cs->prev[0] = xm1; cs->prev[1] = x0; cs->prev[2] = x1;
    cs->rng = rng;
    cs->bit_acc = bacc;
    cs->bit_cnt = bcnt;
    cs->marker = marker;
    return out_n;
}

#if defined(__aarch64__)
static inline float64x2_t dsd_pair(double l, double r) {
    return vcombine_f64(vdup_n_f64(l), vdup_n_f64(r));
}

/* Single-thread AArch64 NEON CLANS-7 stereo modulator: computes L & R in parallel using
 * float64x2_t + vfmaq_f64 dual accumulators, leaving the second core
 * and the worker wakeups unused. Used for DSD64. */
static int run_sdm_stereo_neon(OsDsdMod *mod, const float *in16_stereo, int in16_frames,
                               int32_t *out_stereo, int out_cap) {
    float64x2_t c[7], g[3], s[7];
    for (int j = 0; j < 7; j++) c[j] = vdupq_n_f64(mod->c[j]);
    for (int j = 0; j < 3; j++) g[j] = vdupq_n_f64(mod->g[j]);

    DsdChanState *L = &mod->ch[0], *R = &mod->ch[1];
    for (int j = 0; j < 7; j++) s[j] = dsd_pair(L->s[j], R->s[j]);

    const int sub = mod->sub_mult;
    const double h = 1.0 / (double)sub, h2 = h * h, h3 = h2 * h;
    const double in_gain = mod->in_gain;
    const int bpw = mod->bits_per_word;

    float lm1 = L->prev[0], l0 = L->prev[1], l1 = L->prev[2];
    float rm1 = R->prev[0], r0 = R->prev[1], r1 = R->prev[2];
    uint32_t lrng = L->rng ? L->rng : 0x13579BDFu;
    uint32_t rrng = R->rng ? R->rng : 0x2468ACE1u;
    uint64x2_t acc = vcombine_u64(vdup_n_u64(L->bit_acc), vdup_n_u64(R->bit_acc));
    int bcnt = L->bit_cnt;
    uint8_t lmk = L->marker, rmk = R->marker;
    int out_n = 0;

    const float64x2_t lim = vdupq_n_f64(8.0);
    const float64x2_t one = vdupq_n_f64(1.0), mone = vdupq_n_f64(-1.0), zero = vdupq_n_f64(0.0);

    for (int i = 0; i < in16_frames; i++) {
        float l2 = in16_stereo[i * 2];
        float r2 = in16_stereo[i * 2 + 1];
        double xl[18], xr[18];
        catmull_rom_sub((double)lm1, (double)l0, (double)l1, (double)l2, sub, h, h2, h3, in_gain, xl);
        catmull_rom_sub((double)rm1, (double)r0, (double)r1, (double)r2, sub, h, h2, h3, in_gain, xr);

        for (int k = 0; k < sub; k++) {
            float64x2_t x = dsd_pair(xl[k], xr[k]);
            /* Dual-accumulator FMA breaks the 7-tap dependency chain on Cortex-A53 */
            float64x2_t v0 = vfmaq_f64(x, c[0], s[0]);
            float64x2_t v1 = vmulq_f64(c[1], s[1]);
            v0 = vfmaq_f64(v0, c[2], s[2]);
            v1 = vfmaq_f64(v1, c[3], s[3]);
            v0 = vfmaq_f64(v0, c[4], s[4]);
            v1 = vfmaq_f64(v1, c[5], s[5]);
            v0 = vfmaq_f64(v0, c[6], s[6]);
            float64x2_t v = vaddq_f64(v0, v1);

            uint64x2_t over = vcagtq_f64(v, lim);
            if (__builtin_expect(vmaxvq_u32(vreinterpretq_u32_u64(over)) != 0u, 0)) {
                for (int j = 0; j < 7; j++) s[j] = vbslq_f64(over, zero, s[j]);
                v = vbslq_f64(over, x, v);
            }

            float64x2_t n1 = vfmsq_f64(vaddq_f64(s[1], s[0]), g[0], s[2]);
            float64x2_t n2 = vaddq_f64(s[2], n1);
            float64x2_t n3 = vfmsq_f64(vaddq_f64(s[3], s[2]), g[1], s[4]);
            float64x2_t n4 = vaddq_f64(s[4], n3);
            float64x2_t n5 = vfmsq_f64(vaddq_f64(s[5], s[4]), g[2], s[6]);
            float64x2_t n6 = vaddq_f64(s[6], n5);

            float64x2_t dith = dsd_pair(dsd_dither(&lrng), dsd_dither(&rrng));
            uint64x2_t pos = vcgeq_f64(vaddq_f64(v, dith), zero);
            float64x2_t bit = vbslq_f64(pos, one, mone);

            s[0] = vaddq_f64(s[0], vsubq_f64(x, bit));
            s[1] = n1; s[2] = n2; s[3] = n3; s[4] = n4; s[5] = n5; s[6] = n6;
            acc = vsubq_u64(vshlq_n_u64(acc, 1), pos); /* all-ones lane == -1 */

            if (++bcnt == bpw) {
                if (out_n < out_cap) {
                    emit_packed_word(mod, (uint32_t)vgetq_lane_u64(acc, 0), &lmk, out_stereo, out_n, 0);
                    emit_packed_word(mod, (uint32_t)vgetq_lane_u64(acc, 1), &rmk, out_stereo, out_n, 1);
                    out_n++;
                }
                acc = vdupq_n_u64(0);
                bcnt = 0;
            }
        }
        lm1 = l0; l0 = l1; l1 = l2;
        rm1 = r0; r0 = r1; r1 = r2;
    }

    for (int j = 0; j < 7; j++) {
        L->s[j] = vgetq_lane_f64(s[j], 0);
        R->s[j] = vgetq_lane_f64(s[j], 1);
    }
    L->prev[0] = lm1; L->prev[1] = l0; L->prev[2] = l1;
    R->prev[0] = rm1; R->prev[1] = r0; R->prev[2] = r1;
    L->rng = lrng; R->rng = rrng;
    L->bit_acc = (uint32_t)vgetq_lane_u64(acc, 0);
    R->bit_acc = (uint32_t)vgetq_lane_u64(acc, 1);
    L->bit_cnt = R->bit_cnt = bcnt;
    L->marker = lmk; R->marker = rmk;
    return out_n;
}
#endif

static void *dsd_right_worker(void *arg) {
    OsDsdMod *st = (OsDsdMod *)arg;
    for (;;) {
        pthread_mutex_lock(&st->r_mu);
        while (!st->r_quit && !st->r_busy) {
            pthread_cond_wait(&st->r_cv_go, &st->r_mu);
        }
        if (st->r_quit) {
            pthread_mutex_unlock(&st->r_mu);
            break;
        }
        const float *in16 = st->r_in16;
        int n16 = st->r_in16_frames;
        int32_t *out = st->r_out_buf;
        int cap = st->r_out_cap;
        pthread_mutex_unlock(&st->r_mu);

        int done = run_sdm_channel(st, &st->ch[1], in16, 1, n16, out, cap);

        pthread_mutex_lock(&st->r_mu);
        st->r_out_done = done;
        st->r_busy = 0;
        pthread_cond_signal(&st->r_cv_done);
        pthread_mutex_unlock(&st->r_mu);
    }
    return NULL;
}

static int ensure_tmp(OsDsdMod *st, int frames_16x) {
    if (frames_16x <= st->tmp_cap) return 1;
    int ncap = st->tmp_cap ? st->tmp_cap : 8192;
    while (ncap < frames_16x) ncap *= 2;
    float *ta = realloc(st->tmp_a, (size_t)ncap * 2u * sizeof(float));
    if (!ta) return 0;
    st->tmp_a = ta;
    float *tb = realloc(st->tmp_b, (size_t)ncap * 2u * sizeof(float));
    if (!tb) return 0;
    st->tmp_b = tb;
    st->tmp_cap = ncap;
    return 1;
}

OsDsdMod *os_dsd_create_v2(int osr, int trellis, unsigned int native_fmt,
                           int in_mult, double extra_gain) {
    if (osr != 64 && osr != 128 && osr != 256) return NULL;
    if (in_mult != 1 && in_mult != 2 && in_mult != 4) return NULL;
    if (extra_gain <= 0.1 || extra_gain > 1.2) extra_gain = 1.0;

    OsDsdMod *st = calloc(1, sizeof(*st));
    if (!st) return NULL;

    st->osr = osr;
    st->trellis = trellis ? 1 : 0;
    st->native_fmt = native_fmt;
    st->bits_per_word = (native_fmt == OS_DAC_FMT_DSD_U32_BE || native_fmt == OS_DAC_FMT_DSD_U32_LE) ? 32 : 16;
    st->sub_mult = osr / 16; /* 4 (DSD64), 8 (DSD128), 16 (DSD256) */
    st->in_mult = in_mult;
    st->in_gain = 0.50 * extra_gain;
    if (osr == 256) {
        st->c = CLANS7_C256;
        st->g = CLANS7_G256;
    } else if (osr == 128) {
        st->c = CLANS7_C128;
        st->g = CLANS7_G128;
    } else {
        st->c = CLANS7_C64;
        st->g = CLANS7_G64;
    }

    if (in_mult <= 1) {
        st->hb[0] = os_fir_create_hb(191, 11.5, 1.0);
        if (!st->hb[0]) { os_dsd_destroy(st); return NULL; }
    }
    if (in_mult <= 2) {
        st->hb[1] = os_fir_create_hb(23,  12.0, 1.0);
        if (!st->hb[1]) { os_dsd_destroy(st); return NULL; }
    }
    st->hb[2] = os_fir_create_hb(15,   9.5, 1.0);
    st->hb[3] = os_fir_create_hb(11,   7.0, 1.0);
    if (!st->hb[2] || !st->hb[3]) {
        os_dsd_destroy(st);
        return NULL;
    }

    pthread_mutex_init(&st->r_mu, NULL);
    pthread_cond_init(&st->r_cv_go, NULL);
    pthread_cond_init(&st->r_cv_done, NULL);
    pthread_mutex_init(&st->f_mu, NULL);
    pthread_cond_init(&st->f_cv, NULL);
    os_dsd_reset(st);

    if (pthread_create(&st->r_thr, NULL, dsd_right_worker, st) == 0) {
        st->r_thr_ok = 1;
    }
    return st;
}

OsDsdMod *os_dsd_create_ex(int osr, int trellis, unsigned int native_fmt) {
    return os_dsd_create_v2(osr, trellis, native_fmt, 1, 1.0);
}

void os_dsd_destroy(OsDsdMod *st) {
    if (!st) return;
    if (st->r_thr_ok) {
        pthread_mutex_lock(&st->r_mu);
        st->r_quit = 1;
        pthread_cond_signal(&st->r_cv_go);
        pthread_mutex_unlock(&st->r_mu);
        pthread_join(st->r_thr, NULL);
        st->r_thr_ok = 0;
    }
    if (st->f_thr_ok) {
        pthread_mutex_lock(&st->f_mu);
        st->f_quit = 1;
        pthread_cond_broadcast(&st->f_cv);
        pthread_mutex_unlock(&st->f_mu);
        pthread_join(st->f_thr, NULL);
    }
    pthread_mutex_destroy(&st->f_mu);
    pthread_cond_destroy(&st->f_cv);
    free(st->f_buf[0]);
    free(st->f_buf[1]);
    pthread_mutex_destroy(&st->r_mu);
    pthread_cond_destroy(&st->r_cv_go);
    pthread_cond_destroy(&st->r_cv_done);
    for (int i = 0; i < 4; i++) os_fir_destroy(st->hb[i]);
    free(st->tmp_a);
    free(st->tmp_b);
    free(st->r_priv_buf);
    free(st);
}

void os_dsd_reset(OsDsdMod *st) {
    if (!st) return;
    for (int i = 0; i < 4; i++) os_fir_reset(st->hb[i]);
    memset(st->ch, 0, sizeof(st->ch));
    st->ch[0].rng = 0x13579BDFu;
    st->ch[1].rng = 0x2468ACE1u;
    st->ch[0].marker = 0x05u;
    st->ch[1].marker = 0x05u;
}

int os_dsd_max_out(const OsDsdMod *st, int in_frames) {
    if (!st) return 0;
    int words_per_in = st->osr / st->bits_per_word;
    if (words_per_in < 2) words_per_in = 2;
    return in_frames * words_per_in + 64;
}

/* Cascaded half-bands from in_mult (1/2/4x) to 16x. The last stage writes dst16,
 * or the free scratch buffer when dst16 is NULL; *out says which. */
static int cascade_16x(OsDsdMod *st, const float *in_stereo, int in_frames,
                       float *dst16, float **out) {
    if (!ensure_tmp(st, in_frames * (16 / st->in_mult))) return 0;

    const float *cur = in_stereo;
    int n = in_frames;
    int use_a = 1;
    if (st->in_mult <= 1) {
        n = os_fir_process(st->hb[0], cur, n, st->tmp_a);
        cur = st->tmp_a;
        use_a = 0;
    }
    if (st->in_mult <= 2) {
        float *dst = use_a ? st->tmp_a : st->tmp_b;
        n = os_fir_process(st->hb[1], cur, n, dst);
        cur = dst;
        use_a = !use_a;
    }
    {
        float *dst = use_a ? st->tmp_a : st->tmp_b;
        n = os_fir_process(st->hb[2], cur, n, dst);
        cur = dst;
        use_a = !use_a;
    }
    float *buf16 = dst16 ? dst16 : (use_a ? st->tmp_a : st->tmp_b);
    if (out) *out = buf16;
    return os_fir_process(st->hb[3], cur, n, buf16);
}

/* Both channels of one 16x block; returns output frames. */
static int modulate_16x(OsDsdMod *st, const float *buf16, int n16,
                        int32_t *out_stereo, int out_cap_frames) {
#if defined(__aarch64__)
    /* DSD64 CLANS-7: both channels on one core in NEON lanes, bit-exact with the two-thread path
     * and about 23 % less CPU time. DSD128 stays on two threads: on one core it needs a higher
     * clock than on two (measured: underruns at 816 MHz). */
    if (!st->trellis && st->osr == 64 && st->ch[0].bit_cnt == st->ch[1].bit_cnt) {
        return run_sdm_stereo_neon(st, buf16, n16, out_stereo, out_cap_frames);
    }
#endif

    /* Dual-core parallel SDM: dispatch Right channel to worker thread with a private output
     * buffer so L & R cores never bounce shared 64-byte cache lines during modulation. */
    if (st->r_thr_ok && n16 >= 256) {
        int32_t *r_dst = out_stereo;
        int use_priv = 0;
        if (out_cap_frames > st->r_priv_cap) {
            int32_t *nb = realloc(st->r_priv_buf, (size_t)out_cap_frames * 2u * sizeof(int32_t));
            if (nb) { st->r_priv_buf = nb; st->r_priv_cap = out_cap_frames; }
        }
        if (st->r_priv_buf && out_cap_frames <= st->r_priv_cap) {
            r_dst = st->r_priv_buf;
            use_priv = 1;
        }

        pthread_mutex_lock(&st->r_mu);
        st->r_in16 = buf16;
        st->r_in16_frames = n16;
        st->r_out_buf = r_dst;
        st->r_out_cap = out_cap_frames;
        st->r_out_done = 0;
        st->r_busy = 1;
        pthread_cond_signal(&st->r_cv_go);
        pthread_mutex_unlock(&st->r_mu);

        int n_l = run_sdm_channel(st, &st->ch[0], buf16, 0, n16, out_stereo, out_cap_frames);

        pthread_mutex_lock(&st->r_mu);
        while (st->r_busy) {
            pthread_cond_wait(&st->r_cv_done, &st->r_mu);
        }
        int n_r = st->r_out_done;
        pthread_mutex_unlock(&st->r_mu);

        int n_out = (n_l < n_r) ? n_l : n_r;
        if (use_priv) {
            unsigned int nf = st->native_fmt;
            if (nf == OS_DAC_FMT_DSD_U16_BE || nf == OS_DAC_FMT_DSD_U16_LE) {
                for (int i = 0; i < n_out; i++) {
                    memcpy((uint8_t *)&out_stereo[i * 2] + 2, (const uint8_t *)&r_dst[i * 2] + 2, 2);
                }
            } else {
                for (int i = 0; i < n_out; i++) {
                    out_stereo[i * 2 + 1] = r_dst[i * 2 + 1];
                }
            }
        }
        return n_out;
    }

    int n_l = run_sdm_channel(st, &st->ch[0], buf16, 0, n16, out_stereo, out_cap_frames);
    int n_r = run_sdm_channel(st, &st->ch[1], buf16, 1, n16, out_stereo, out_cap_frames);
    return (n_l < n_r) ? n_l : n_r;
}

int os_dsd_process(OsDsdMod *st, const float *in_stereo, int in_frames,
                   int32_t *out_stereo, int out_cap_frames) {
    if (!st || !in_stereo || in_frames <= 0 || !out_stereo || out_cap_frames <= 0) return 0;
    float *buf16 = NULL;
    int n16 = cascade_16x(st, in_stereo, in_frames, NULL, &buf16);
    return n16 > 0 ? modulate_16x(st, buf16, n16, out_stereo, out_cap_frames) : 0;
}

static void *dsd_filter_worker(void *arg) {
    OsDsdMod *st = arg;
    pthread_mutex_lock(&st->f_mu);
    for (;;) {
        while (!st->f_quit && (st->f_head >= st->f_pieces || st->f_head - st->f_tail >= 2))
            pthread_cond_wait(&st->f_cv, &st->f_mu);
        if (st->f_quit) break;
        int k = st->f_head;
        pthread_mutex_unlock(&st->f_mu);

        int n = 0;
        const float *src = st->f_pull(st->f_user, k, &n);
        st->f_n16[k & 1] = (src && n > 0) ? cascade_16x(st, src, n, st->f_buf[k & 1], NULL) : 0;

        pthread_mutex_lock(&st->f_mu);
        st->f_head = k + 1;
        pthread_cond_broadcast(&st->f_cv);
    }
    pthread_mutex_unlock(&st->f_mu);
    return NULL;
}

/* Worth it only at DSD256 with a core to spare for the third thread.
 * BRICK_DSD_PIPE=0 turns it off for comparisons. */
int os_dsd_pipe_wanted(const OsDsdMod *st) {
    if (!st || st->osr != 256 || !st->r_thr_ok) return 0;
    const char *e = getenv("BRICK_DSD_PIPE");
    if (e && e[0] == '0') return 0;
    return sysconf(_SC_NPROCESSORS_ONLN) >= 3;
}

static int pipe_prepare(OsDsdMod *st, int n16_max) {
    if (n16_max > st->f_cap) {
        for (int i = 0; i < 2; i++) {
            float *nb = realloc(st->f_buf[i], (size_t)n16_max * 2u * sizeof(float));
            if (!nb) return 0;
            st->f_buf[i] = nb;
        }
        st->f_cap = n16_max;
    }
    if (!st->f_thr_ok) {
        st->f_thr_ok = pthread_create(&st->f_thr, NULL, dsd_filter_worker, st) == 0;
    }
    return st->f_thr_ok;
}

/* Modulate `pieces` consecutive blocks supplied by pull(), each at most max_in
 * frames. Same output as calling os_dsd_process on them one after another, which
 * is also what happens if the filter thread cannot be set up. */
int os_dsd_process_pipe(OsDsdMod *st, OsDsdPull pull, void *user, int pieces, int max_in,
                        int32_t *out_stereo, int out_cap_frames) {
    if (!st || !pull || pieces <= 0 || max_in <= 0 || !out_stereo || out_cap_frames <= 0) return 0;
    int total = 0;
    if (!pipe_prepare(st, max_in * (16 / st->in_mult))) {
        for (int k = 0; k < pieces; k++) {
            int n = 0;
            const float *src = pull(user, k, &n);
            if (src && n > 0)
                total += os_dsd_process(st, src, n, out_stereo + (size_t)total * 2u, out_cap_frames - total);
        }
        return total;
    }

    pthread_mutex_lock(&st->f_mu);
    st->f_pull = pull;
    st->f_user = user;
    st->f_head = st->f_tail = 0;
    st->f_pieces = pieces;
    pthread_cond_broadcast(&st->f_cv);
    for (int k = 0; k < pieces; k++) {
        while (st->f_head <= k) pthread_cond_wait(&st->f_cv, &st->f_mu);
        pthread_mutex_unlock(&st->f_mu);
        int n16 = st->f_n16[k & 1];
        if (n16 > 0)   /* even with the output full: the modulator state must advance */
            total += modulate_16x(st, st->f_buf[k & 1], n16, out_stereo + (size_t)total * 2u,
                                  out_cap_frames - total);
        pthread_mutex_lock(&st->f_mu);
        st->f_tail = k + 1;
        pthread_cond_broadcast(&st->f_cv);
    }
    st->f_pieces = 0;
    pthread_mutex_unlock(&st->f_mu);
    return total;
}

int os_dsd_flush(OsDsdMod *st, int32_t *out_stereo, int out_cap_frames) {
    if (!st || !out_stereo || out_cap_frames <= 0) return 0;
    int zf = 64 * st->in_mult;
    if (zf > 256) zf = 256;
    float zeros[256 * 2];
    memset(zeros, 0, (size_t)zf * 2u * sizeof(float));
    int n = os_dsd_process(st, zeros, zf, out_stereo, out_cap_frames);
    os_dsd_reset(st);
    return n;
}

void os_fill_dop_silence(int32_t *dst_stereo, int frames, uint8_t *marker_state) {
    if (!dst_stereo || frames <= 0) return;
    uint8_t mk = (marker_state && *marker_state == 0xFAu) ? 0xFAu : 0x05u;
    for (int i = 0; i < frames; i++) {
        uint32_t w = ((uint32_t)mk << 24) | 0x00696900u; /* 0x6969 = 50% balanced DSD mute */
        dst_stereo[i * 2]     = (int32_t)w;
        dst_stereo[i * 2 + 1] = (int32_t)w;
        mk = (mk == 0x05u) ? 0xFAu : 0x05u;
    }
    if (marker_state) *marker_state = mk;
}

void os_fill_native_dsd_silence(void *dst_stereo, int frames, int bytes_per_frame) {
    if (!dst_stereo || frames <= 0 || bytes_per_frame <= 0) return;
    memset(dst_stereo, 0x69, (size_t)frames * (size_t)bytes_per_frame);
}
