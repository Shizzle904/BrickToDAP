/* Uniform partitioned overlap-save convolver with selectable FFT backends,
 * plus a direct time-domain FIR for comparison. Written for Gitea #8.
 * Standard technique; no third-party convolver code is included. */
#include "convolver.h"
#include "cv_pffft_f.h"
#include "pffft_double.h"
#ifndef CV_NO_AVTX
#include <libavutil/tx.h>
#endif
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif
#include <math.h>
#include <stdlib.h>
#include <string.h>

struct Conv {
    CvBackend be;
    int       block, parts, n;          /* n = 2*block */
    size_t    spec_bytes, mem;
    int       pos;                      /* newest slot in the delay line */
    int       delay;                    /* IR padding, for dry alignment */
    int       has[2][2];                /* [input][output] path present */

    void     *x[2];                     /* parts * spec */
    void     *h[2][2];                  /* parts * spec */
    void     *time, *spec, *work;
    float    *prev[2];

    void         *pf;
    PFFFTD_Setup *pd;
#ifndef CV_NO_AVTX
    AVTXContext  *tx_f, *tx_i;
    av_tx_fn      fn_f, fn_i;
    float         tx_scale;
#endif

    /* direct form */
    int       len;
    float    *taps[2][2];               /* time-reversed */
    float    *hist[2];                  /* len - 1 + block */
};

static const char *k_names[CV_BACKEND_COUNT] = { "pffft-float", "pffft-double", "avtx-float", "direct-fir" };

const char *cv_backend_name(CvBackend be) { return k_names[be]; }

int cv_backend_available(CvBackend be) {
#ifdef CV_NO_AVTX
    if (be == CV_AVTX_F) return 0;
#endif
    return be >= 0 && be < CV_BACKEND_COUNT;
}

static void *cv_alloc(Conv *c, size_t bytes) {
    void *p = NULL;
    if (posix_memalign(&p, 64, bytes) != 0) return NULL;
    memset(p, 0, bytes);
    c->mem += bytes;
    return p;
}

#define SPEC(base, c, i) ((void *)((char *)(base) + (size_t)(i) * (c)->spec_bytes))

/* Forward transform of the n samples already placed in c->time. */
static void fwd(Conv *c, void *spec) {
    switch (c->be) {
    case CV_PFFFT_F: cvf_transform(c->pf, c->time, spec, c->work, 0); break;
    case CV_PFFFT_D: pffftd_transform(c->pd, c->time, spec, c->work, PFFFT_FORWARD); break;
#ifndef CV_NO_AVTX
    case CV_AVTX_F:  c->fn_f(c->tx_f, spec, c->time, sizeof(float)); break;
#endif
    default: break;
    }
}

/* Inverse transform of c->spec into c->time (unscaled). */
static void inv(Conv *c) {
    switch (c->be) {
    case CV_PFFFT_F: cvf_transform(c->pf, c->spec, c->time, c->work, 1); break;
    case CV_PFFFT_D: pffftd_transform(c->pd, c->spec, c->time, c->work, PFFFT_BACKWARD); break;
#ifndef CV_NO_AVTX
    case CV_AVTX_F:  c->fn_i(c->tx_i, c->time, c->spec, sizeof(AVComplexFloat)); break;
#endif
    default: break;
    }
}

/* acc += a * b for n/2+1 interleaved complex values. */
static void cmac_interleaved(float *acc, const float *a, const float *b, int n) {
    int bins = n / 2, k = 0;
#ifdef __ARM_NEON
    for (; k + 4 <= bins; k += 4) {
        float32x4x2_t x = vld2q_f32(a + 2 * k), y = vld2q_f32(b + 2 * k), z = vld2q_f32(acc + 2 * k);
        z.val[0] = vfmsq_f32(vfmaq_f32(z.val[0], x.val[0], y.val[0]), x.val[1], y.val[1]);
        z.val[1] = vfmaq_f32(vfmaq_f32(z.val[1], x.val[0], y.val[1]), x.val[1], y.val[0]);
        vst2q_f32(acc + 2 * k, z);
    }
#endif
    for (; k <= bins; k++) {
        float ar = a[2 * k], ai = a[2 * k + 1], br = b[2 * k], bi = b[2 * k + 1];
        acc[2 * k]     += ar * br - ai * bi;
        acc[2 * k + 1] += ar * bi + ai * br;
    }
}

static void cmac(Conv *c, const void *x, const void *h) {
    switch (c->be) {
    case CV_PFFFT_F: cvf_cmac(c->pf, x, h, c->spec, 1.0f / (float)c->n); break;
    case CV_PFFFT_D: pffftd_zconvolve_accumulate(c->pd, x, h, c->spec, 1.0 / (double)c->n); break;
    case CV_AVTX_F:  cmac_interleaved(c->spec, x, h, c->n); break;
    default: break;
    }
}

static void put_time(Conv *c, int at, const float *src, int count) {
    if (c->be == CV_PFFFT_D) {
        double *d = (double *)c->time + at;
        for (int i = 0; i < count; i++) d[i] = src[i];
    } else {
        memcpy((float *)c->time + at, src, (size_t)count * sizeof(float));
    }
}

static int init_fft(Conv *c) {
    size_t n = (size_t)c->n;
    if (c->be == CV_PFFFT_F) {
        c->pf = cvf_new(c->n);
        c->spec_bytes = n * sizeof(float);
        return c->pf ? 0 : -1;
    }
    if (c->be == CV_PFFFT_D) {
        c->pd = pffftd_new_setup(c->n, PFFFT_REAL);
        c->spec_bytes = n * sizeof(double);
        return c->pd ? 0 : -1;
    }
#ifndef CV_NO_AVTX
    if (c->be == CV_AVTX_F) {
        float one = 1.0f;
        c->spec_bytes = ((n + 2) * sizeof(float) + 63) & ~(size_t)63;
        if (av_tx_init(&c->tx_f, &c->fn_f, AV_TX_FLOAT_RDFT, 0, c->n, &one, 0) < 0) return -1;
        if (av_tx_init(&c->tx_i, &c->fn_i, AV_TX_FLOAT_RDFT, 1, c->n, &one, 0) < 0) return -1;
        return 0;
    }
#endif
    return -1;
}

#ifndef CV_NO_AVTX
/* av_tx's round-trip gain depends on the transform type, so measure it. */
static void calibrate_avtx(Conv *c) {
    float *t = c->time;
    memset(t, 0, (size_t)c->n * sizeof(float));
    t[0] = 1.0f;
    fwd(c, c->spec);
    inv(c);
    c->tx_scale = 1.0f / t[0];
}
#endif

static int init_direct(Conv *c, const CvIr *ir, float gain) {
    c->len = ir->frames;
    for (int in = 0; in < 2; in++) {
        c->hist[in] = cv_alloc(c, (size_t)(c->len - 1 + c->block) * sizeof(float));
        if (!c->hist[in]) return -1;
        for (int out = 0; out < 2; out++) {
            if (!c->has[in][out]) continue;
            int src = ir->channels == 4 ? in * 2 + out : (ir->channels == 2 ? in : 0);
            float *t = cv_alloc(c, (size_t)c->len * sizeof(float));
            if (!t) return -1;
            for (int i = 0; i < c->len; i++) t[i] = ir->ch[src][c->len - 1 - i] * gain;
            c->taps[in][out] = t;
        }
    }
    return 0;
}

Conv *cv_create(const CvIr *ir, int block, CvBackend be, float gain) {
    if (!ir || !cv_backend_available(be) || ir->frames < 1 || ir->frames > CV_MAX_IR_FRAMES + CV_MAX_DELAY) return NULL;
    if (ir->channels != 1 && ir->channels != 2 && ir->channels != 4) return NULL;
    if (block < 64 || block > 16384 || (block & (block - 1))) return NULL;
    if (ir->delay < 0 || ir->delay > CV_MAX_DELAY) return NULL;

    Conv *c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->be = be;
    c->block = block;
    c->delay = ir->delay;
    c->n = block * 2;
    c->parts = (ir->frames + block - 1) / block;
    c->mem = sizeof(*c);
    c->has[0][0] = c->has[1][1] = 1;
    if (ir->channels == 4) c->has[0][1] = c->has[1][0] = 1;

    if (be == CV_DIRECT_F) {
        if (init_direct(c, ir, gain) != 0) goto fail;
        return c;
    }
    if (init_fft(c) != 0) goto fail;

    size_t sample = be == CV_PFFFT_D ? sizeof(double) : sizeof(float);
    c->time = cv_alloc(c, (size_t)c->n * sample);
    c->work = cv_alloc(c, (size_t)c->n * sample);
    c->spec = cv_alloc(c, c->spec_bytes);
    if (!c->time || !c->work || !c->spec) goto fail;
#ifndef CV_NO_AVTX
    if (be == CV_AVTX_F) calibrate_avtx(c);
#endif

    float *seg = malloc((size_t)block * sizeof(float));
    if (!seg) goto fail;
    for (int in = 0; in < 2; in++) {
        c->x[in] = cv_alloc(c, (size_t)c->parts * c->spec_bytes);
        c->prev[in] = cv_alloc(c, (size_t)block * sizeof(float));
        if (!c->x[in] || !c->prev[in]) { free(seg); goto fail; }
        for (int out = 0; out < 2; out++) {
            if (!c->has[in][out]) continue;
            int src = ir->channels == 4 ? in * 2 + out : (ir->channels == 2 ? in : 0);
            c->h[in][out] = cv_alloc(c, (size_t)c->parts * c->spec_bytes);
            if (!c->h[in][out]) { free(seg); goto fail; }
            for (int p = 0; p < c->parts; p++) {
                int left = ir->frames - p * block;
                int count = left < block ? left : block;
                for (int i = 0; i < block; i++) seg[i] = i < count ? ir->ch[src][p * block + i] * gain : 0.0f;
                memset(c->time, 0, (size_t)c->n * sample);
                put_time(c, 0, seg, block);
                fwd(c, SPEC(c->h[in][out], c, p));
            }
        }
    }
    free(seg);
    return c;
fail:
    cv_destroy(c);
    return NULL;
}

void cv_destroy(Conv *c) {
    if (!c) return;
    for (int in = 0; in < 2; in++) {
        free(c->x[in]);
        free(c->prev[in]);
        free(c->hist[in]);
        for (int out = 0; out < 2; out++) {
            free(c->h[in][out]);
            free(c->taps[in][out]);
        }
    }
    free(c->time);
    free(c->work);
    free(c->spec);
    cvf_free(c->pf);
    if (c->pd) pffftd_destroy_setup(c->pd);
#ifndef CV_NO_AVTX
    av_tx_uninit(&c->tx_f);
    av_tx_uninit(&c->tx_i);
#endif
    free(c);
}

void cv_reset(Conv *c) {
    for (int in = 0; in < 2; in++) {
        if (c->x[in]) memset(c->x[in], 0, (size_t)c->parts * c->spec_bytes);
        if (c->prev[in]) memset(c->prev[in], 0, (size_t)c->block * sizeof(float));
        if (c->hist[in]) memset(c->hist[in], 0, (size_t)(c->len - 1 + c->block) * sizeof(float));
    }
    c->pos = 0;
}

size_t cv_memory_bytes(const Conv *c) { return c->mem; }

static float dot(const float *a, const float *b, int n) {
    int i = 0;
    float sum = 0.0f;
#ifdef __ARM_NEON
    float32x4_t s0 = vdupq_n_f32(0), s1 = s0, s2 = s0, s3 = s0;
    for (; i + 16 <= n; i += 16) {
        s0 = vfmaq_f32(s0, vld1q_f32(a + i),      vld1q_f32(b + i));
        s1 = vfmaq_f32(s1, vld1q_f32(a + i + 4),  vld1q_f32(b + i + 4));
        s2 = vfmaq_f32(s2, vld1q_f32(a + i + 8),  vld1q_f32(b + i + 8));
        s3 = vfmaq_f32(s3, vld1q_f32(a + i + 12), vld1q_f32(b + i + 12));
    }
    sum = vaddvq_f32(vaddq_f32(vaddq_f32(s0, s1), vaddq_f32(s2, s3)));
#endif
    for (; i < n; i++) sum += a[i] * b[i];
    return sum;
}

static void process_direct(Conv *c, const float *in, float *out) {
    const int B = c->block, L = c->len;
    for (int ch = 0; ch < 2; ch++)
        for (int i = 0; i < B; i++) c->hist[ch][L - 1 + i] = in[2 * i + ch];
    for (int o = 0; o < 2; o++) {
        for (int i = 0; i < B; i++) {
            float y = 0.0f;
            for (int ch = 0; ch < 2; ch++)
                if (c->has[ch][o]) y += dot(c->hist[ch] + i, c->taps[ch][o], L);
            out[2 * i + o] = y;
        }
    }
    for (int ch = 0; ch < 2; ch++) memmove(c->hist[ch], c->hist[ch] + B, (size_t)(L - 1) * sizeof(float));
}

void cv_process(Conv *c, const float *in, float *out) {
    if (c->be == CV_DIRECT_F) { process_direct(c, in, out); return; }

    const int B = c->block, P = c->parts;
    c->pos = (c->pos + 1) % P;

    for (int ch = 0; ch < 2; ch++) {
        put_time(c, 0, c->prev[ch], B);
        for (int i = 0; i < B; i++) c->prev[ch][i] = in[2 * i + ch];
        put_time(c, B, c->prev[ch], B);
        fwd(c, SPEC(c->x[ch], c, c->pos));
    }

    for (int o = 0; o < 2; o++) {
        memset(c->spec, 0, c->spec_bytes);
        for (int ch = 0; ch < 2; ch++) {
            if (!c->has[ch][o]) continue;
            for (int p = 0; p < P; p++) {
                int idx = c->pos - p;
                if (idx < 0) idx += P;
                cmac(c, SPEC(c->x[ch], c, idx), SPEC(c->h[ch][o], c, p));
            }
        }
        inv(c);
        if (c->be == CV_PFFFT_D) {
            const double *t = (const double *)c->time + B;
            for (int i = 0; i < B; i++) out[2 * i + o] = (float)t[i];
        } else {
            const float *t = (const float *)c->time + B;
            float g = 1.0f;
#ifndef CV_NO_AVTX
            if (c->be == CV_AVTX_F) g = c->tx_scale;
#endif
            for (int i = 0; i < B; i++) out[2 * i + o] = t[i] * g;
        }
    }
}

/* ------------------------------------------------------------------------- */

#define CVS_FADE_MS 15
#define CVS_RING    8192                  /* > CV_MAX_DELAY, power of two */

struct CvStream {
    Conv  *cur, *next;
    int    block, fill, fade_frames, fade_pos;
    int    idle;                 /* fully bypassed: engine skipped */
    float  mix, wet, step;
    int    bypass;
    float *in, *out, *a, *b;     /* block stereo frames each */
    float  ring[CVS_RING * 2];   /* dry history for IRs with a delay */
    unsigned long long frame;    /* stereo frames written to the ring */
};

CvStream *cvs_create(Conv *first, int block, int rate) {
    if (!first || first->block != block) return NULL;
    CvStream *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->cur = first;
    s->block = block;
    s->wet = 1.0f;
    s->mix = 1.0f;
    s->fade_frames = rate * CVS_FADE_MS / 1000;
    s->step = 1.0f / (float)s->fade_frames;
    size_t bytes = (size_t)block * 2 * sizeof(float);
    s->in = calloc(1, bytes);
    s->out = calloc(1, bytes);
    s->a = calloc(1, bytes);
    s->b = calloc(1, bytes);
    if (!s->in || !s->out || !s->a || !s->b) { cvs_destroy(s); return NULL; }
    return s;
}

void cvs_destroy(CvStream *s) {
    if (!s) return;
    cv_destroy(s->cur);
    cv_destroy(s->next);
    free(s->in);
    free(s->out);
    free(s->a);
    free(s->b);
    free(s);
}

void cvs_set_mix(CvStream *s, float wet) { s->wet = wet < 0 ? 0 : (wet > 1 ? 1 : wet); }
void cvs_set_bypass(CvStream *s, int bypass) { s->bypass = bypass != 0; }
int  cvs_latency(const CvStream *s) { return s->block + s->cur->delay; }

void cvs_set_conv(CvStream *s, Conv *next) {
    if (!next || next->block != s->block) { cv_destroy(next); return; }
    if (s->next) {                 /* a fade is still running: finish it now */
        cv_destroy(s->cur);
        s->cur = s->next;
    }
    s->next = next;
    s->fade_pos = 0;
}

static void cvs_block(CvStream *s) {
    const int B = s->block;
    float goal = s->bypass ? 0.0f : s->wet;
    int bypassed = s->mix == 0.0f && goal == 0.0f;
    float t = 0.0f;                       /* IR switch progress */

    if (bypassed && s->next) { cv_destroy(s->cur); s->cur = s->next; s->next = NULL; }
    if (bypassed) {
        s->idle = 1;
    } else {
        if (s->idle) { cv_reset(s->cur); s->idle = 0; }
        cv_process(s->cur, s->in, s->a);
        if (s->next) cv_process(s->next, s->in, s->b);
    }

    for (int i = 0; i < B; i++, s->frame++) {
        unsigned w = (unsigned)(s->frame & (CVS_RING - 1));
        s->ring[2 * w] = s->in[2 * i];
        s->ring[2 * w + 1] = s->in[2 * i + 1];
        if (s->next) t = s->fade_pos < s->fade_frames ? (float)s->fade_pos++ * s->step : 1.0f;
        if (s->mix < goal) { s->mix += s->step; if (s->mix > goal) s->mix = goal; }
        else if (s->mix > goal) { s->mix -= s->step; if (s->mix < goal) s->mix = goal; }

        unsigned r0 = (w - (unsigned)s->cur->delay) & (CVS_RING - 1);
        unsigned r1 = s->next ? (w - (unsigned)s->next->delay) & (CVS_RING - 1) : r0;
        for (int ch = 0; ch < 2; ch++) {
            float dry = s->ring[2 * r0 + ch], wet = bypassed ? 0.0f : s->a[2 * i + ch];
            if (s->next) {
                dry += (s->ring[2 * r1 + ch] - dry) * t;
                wet += (s->b[2 * i + ch] - wet) * t;
            }
            /* exact endpoints: no rounding when fully dry or fully wet */
            s->out[2 * i + ch] = s->mix == 0.0f ? dry : (s->mix == 1.0f ? wet : dry + (wet - dry) * s->mix);
        }
    }
    if (s->next && s->fade_pos >= s->fade_frames) { cv_destroy(s->cur); s->cur = s->next; s->next = NULL; }
}

void cvs_process(CvStream *s, const float *in, float *out, int frames) {
    while (frames > 0) {
        int take = s->block - s->fill;
        if (take > frames) take = frames;
        size_t bytes = (size_t)take * 2 * sizeof(float);
        memcpy(s->in + 2 * s->fill, in, bytes);
        memcpy(out, s->out + 2 * s->fill, bytes);   /* previous block */
        s->fill += take;
        in += 2 * take;
        out += 2 * take;
        frames -= take;
        if (s->fill == s->block) {
            cvs_block(s);
            s->fill = 0;
        }
    }
}
