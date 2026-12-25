/* Uniform partitioned overlap-save convolver on PFFFT float, fed in chunks of
 * any size. Standard technique; no third-party convolver code is included. */
#define _POSIX_C_SOURCE 200809L
#include "ir_fx.h"
#include "ir_internal.h"
#include "os_internal.h"          /* the look-ahead peak limiter */
#include "fft/pffft.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FADE_MS   15
#define RING      8192            /* > IR_MAX_DELAY, power of two */
#define GAIN_MAX  16.0            /* +-24 dB */

struct IrFx {
    int    rate, block, parts, n;           /* n = 2 * block */
    int    channels, delay, lim_delay;
    double seconds;
    size_t mem;

    PFFFT_Setup *fft;
    float *x[2];                            /* input spectra delay line, parts * n */
    float *h[2][2];                         /* [input][output] filter spectra, NULL = no path */
    float *prev[2];
    float *time, *spec[2], *work;
    int    pos;

    float *in, *out;                        /* one block of interleaved stereo */
    int    fill;
    float *ring;                            /* dry history, RING stereo frames */
    unsigned long long frame;
    float  mix, mix_goal, mix_step;
    OsLimiter *lim;

    /* irfx_tail(): state saved here and put back */
    void  *save;
    size_t save_bytes;
    OsLimiter *lim_save;
};

static void *alloc(IrFx *fx, size_t bytes) {
    void *p = NULL;
    if (posix_memalign(&p, 64, bytes) != 0) return NULL;
    memset(p, 0, bytes);
    fx->mem += bytes;
    return p;
}

static int block_for(int rate) { return rate <= 50000 ? 2048 : rate <= 100000 ? 4096 : 8192; }

/* The limiter returns nothing until its look-ahead line is full; fill it with
 * silence once, after which it gives back as many frames as it takes. */
static void prime_limiter(IrFx *fx) {
    os_limiter_reset(fx->lim);
    memset(fx->out, 0, (size_t)fx->block * 2 * sizeof(float));
    for (int left = fx->lim_delay; left > 0;) {
        int n = left < fx->block ? left : fx->block;
        os_limiter_process(fx->lim, fx->out, n);
        left -= n;
    }
}

void irfx_reset(IrFx *fx) {
    size_t line = (size_t)fx->parts * (size_t)fx->n * sizeof(float);
    for (int c = 0; c < 2; c++) {
        memset(fx->x[c], 0, line);
        memset(fx->prev[c], 0, (size_t)fx->block * sizeof(float));
    }
    memset(fx->ring, 0, RING * 2 * sizeof(float));
    memset(fx->in, 0, (size_t)fx->block * 2 * sizeof(float));
    fx->pos = fx->fill = 0;
    fx->frame = 0;
    fx->mix = fx->mix_goal;
    prime_limiter(fx);
    memset(fx->out, 0, (size_t)fx->block * 2 * sizeof(float));
}

static int build(IrFx *fx, const IrData *ir) {
    double gain = 1.0 / sqrt(ir->energy);
    if (gain > GAIN_MAX) gain = GAIN_MAX;
    if (gain < 1.0 / GAIN_MAX) gain = 1.0 / GAIN_MAX;

    const int B = fx->block, N = fx->n;

    /* Trim trailing partitions whose cumulative energy stays <= -125 dBFS of total IR energy,
     * bounding worst-case truncation RMS error to < -125 dB while stripping padded AutoEQ tails. */
    const double trim_budget = ir->energy * 3e-13;
    double tail_e = 0.0;
    int active_parts = 1;
    for (int p = fx->parts - 1; p >= 1; p--) {
        int left = ir->frames - p * B;
        int count = left < B ? left : B;
        double pe = 0.0;
        for (int c = 0; c < ir->channels; c++) {
            const float *src_p = ir->ch[c] + p * B;
            for (int i = 0; i < count; i++) pe += (double)src_p[i] * (double)src_p[i];
        }
        tail_e += pe;
        if (tail_e > trim_budget) {
            active_parts = p + 1;
            break;
        }
    }
    fx->parts = active_parts;

    size_t line = (size_t)fx->parts * (size_t)N * sizeof(float);
    fx->fft = pffft_new_setup(N, PFFFT_REAL);
    fx->time = alloc(fx, (size_t)N * sizeof(float));
    fx->spec[0] = alloc(fx, (size_t)N * sizeof(float));
    fx->spec[1] = alloc(fx, (size_t)N * sizeof(float));
    fx->work = alloc(fx, (size_t)N * sizeof(float));
    fx->in = alloc(fx, (size_t)B * 2 * sizeof(float));
    fx->out = alloc(fx, (size_t)B * 2 * sizeof(float));
    fx->ring = alloc(fx, RING * 2 * sizeof(float));
    if (!fx->fft || !fx->time || !fx->spec[0] || !fx->spec[1] || !fx->work || !fx->in || !fx->out || !fx->ring) return -1;

    for (int in = 0; in < 2; in++) {
        fx->x[in] = alloc(fx, line);
        fx->prev[in] = alloc(fx, (size_t)B * sizeof(float));
        if (!fx->x[in] || !fx->prev[in]) return -1;
        for (int out = 0; out < 2; out++) {
            if (ir->channels != 4 && in != out) continue;
            /* Mono IR: share the single filter spectrum bank between L and R (halves RAM & DRAM reads). */
            if (ir->channels == 1 && in == 1 && out == 1) {
                fx->h[1][1] = fx->h[0][0];
                continue;
            }
            int src = ir->channels == 4 ? in * 2 + out : (ir->channels == 2 ? in : 0);
            fx->h[in][out] = alloc(fx, line);
            if (!fx->h[in][out]) return -1;
            for (int p = 0; p < fx->parts; p++) {
                int left = ir->frames - p * B;
                int count = left < B ? left : B;
                memset(fx->time, 0, (size_t)N * sizeof(float));
                for (int i = 0; i < count; i++) fx->time[i] = (float)(ir->ch[src][p * B + i] * gain);
                pffft_transform(fx->fft, fx->time, fx->h[in][out] + (size_t)p * N, fx->work, PFFFT_FORWARD);
            }
        }
    }

    fx->lim = os_limiter_create(fx->rate);
    fx->lim_save = os_limiter_create(fx->rate);
    if (!fx->lim || !fx->lim_save) return -1;
    fx->lim_delay = os_limiter_delay(fx->lim);

    fx->save_bytes = 2 * line + 2 * (size_t)B * sizeof(float)          /* x, prev */
                   + 4 * (size_t)B * sizeof(float)                     /* in, out */
                   + RING * 2 * sizeof(float);
    fx->save = alloc(fx, fx->save_bytes);
    return fx->save ? 0 : -1;
}

IrFx *irfx_open(const char *path, int rate, float mix, char *err, size_t errlen) {
    if (rate < 8000 || rate > IRFX_MAX_RATE) {
        if (err && errlen) snprintf(err, errlen, "sample rate above 192 kHz");
        return NULL;
    }
    IrData ir;
    if (ir_load(path, rate, &ir, err, errlen) != 0) return NULL;

    IrFx *fx = calloc(1, sizeof(*fx));
    if (fx) {
        fx->rate = rate;
        fx->block = block_for(rate);
        fx->n = fx->block * 2;
        fx->parts = (ir.frames + fx->block - 1) / fx->block;
        fx->channels = ir.channels;
        fx->delay = ir.delay;
        fx->seconds = (double)(ir.frames - ir.delay - ir.tail) / rate;
        fx->mix_goal = mix < 0 ? 0 : mix > 1 ? 1 : mix;
        fx->mix_step = 1000.0f / ((float)rate * FADE_MS);
        fx->mem = sizeof(*fx);
        if (build(fx, &ir) != 0) {
            irfx_close(fx);
            fx = NULL;
        } else {
            irfx_reset(fx);
        }
    }
    ir_data_free(&ir);
    if (!fx && err && errlen) snprintf(err, errlen, "out of memory");
    return fx;
}

void irfx_close(IrFx *fx) {
    if (!fx) return;
    for (int in = 0; in < 2; in++) {
        free(fx->x[in]);
        free(fx->prev[in]);
        free(fx->h[in][0]);
        if (in == 0 || fx->h[1][1] != fx->h[0][0]) free(fx->h[in][1]);
    }
    free(fx->time);
    free(fx->spec[0]);
    free(fx->spec[1]);
    free(fx->work);
    free(fx->in);
    free(fx->out);
    free(fx->ring);
    free(fx->save);
    os_limiter_destroy(fx->lim);
    os_limiter_destroy(fx->lim_save);
    if (fx->fft) pffft_destroy_setup(fx->fft);
    free(fx);
}

int irfx_rate(const IrFx *fx) { return fx->rate; }
int irfx_latency(const IrFx *fx) { return fx->block + fx->delay + fx->lim_delay; }
void irfx_set_mix(IrFx *fx, float mix) { fx->mix_goal = mix < 0 ? 0 : mix > 1 ? 1 : mix; }
size_t irfx_memory_bytes(const IrFx *fx) { return fx->mem; }

void irfx_info(const IrFx *fx, double *seconds, int *channels) {
    if (seconds) *seconds = fx->seconds;
    if (channels) *channels = fx->channels;
}

/* fx->in holds one block: convolve it, mix with the delayed dry signal and limit, into fx->out. */
static void run_block(IrFx *fx) {
    const int B = fx->block, N = fx->n, P = fx->parts;
    fx->pos = (fx->pos + 1) % P;

    for (int ch = 0; ch < 2; ch++) {
        memcpy(fx->time, fx->prev[ch], (size_t)B * sizeof(float));
        for (int i = 0; i < B; i++) fx->prev[ch][i] = fx->in[2 * i + ch];
        memcpy(fx->time + B, fx->prev[ch], (size_t)B * sizeof(float));
        pffft_transform(fx->fft, fx->time, fx->x[ch] + (size_t)fx->pos * N, fx->work, PFFFT_FORWARD);
    }

    const float inv_n = 1.0f / (float)N;
    memset(fx->spec[0], 0, (size_t)N * sizeof(float));
    memset(fx->spec[1], 0, (size_t)N * sizeof(float));

    /* Partition-outer accumulation: keeps shared mono h[p] and true-stereo x[ch] hot in L1/L2 cache. */
    for (int p = 0; p < P; p++) {
        int idx = fx->pos - p;
        if (idx < 0) idx += P;
        const float *x0 = fx->x[0] + (size_t)idx * N;
        const float *x1 = fx->x[1] + (size_t)idx * N;
        if (fx->channels == 4) {
            pffft_zconvolve_accumulate(fx->fft, x0, fx->h[0][0] + (size_t)p * N, fx->spec[0], inv_n);
            pffft_zconvolve_accumulate(fx->fft, x0, fx->h[0][1] + (size_t)p * N, fx->spec[1], inv_n);
            pffft_zconvolve_accumulate(fx->fft, x1, fx->h[1][0] + (size_t)p * N, fx->spec[0], inv_n);
            pffft_zconvolve_accumulate(fx->fft, x1, fx->h[1][1] + (size_t)p * N, fx->spec[1], inv_n);
        } else if (fx->h[0][0] == fx->h[1][1]) {
            const float *hp = fx->h[0][0] + (size_t)p * N;
            pffft_zconvolve_accumulate(fx->fft, x0, hp, fx->spec[0], inv_n);
            pffft_zconvolve_accumulate(fx->fft, x1, hp, fx->spec[1], inv_n);
        } else {
            pffft_zconvolve_accumulate(fx->fft, x0, fx->h[0][0] + (size_t)p * N, fx->spec[0], inv_n);
            pffft_zconvolve_accumulate(fx->fft, x1, fx->h[1][1] + (size_t)p * N, fx->spec[1], inv_n);
        }
    }

    for (int o = 0; o < 2; o++) {
        pffft_transform(fx->fft, fx->spec[o], fx->time, fx->work, PFFFT_BACKWARD);
        for (int i = 0; i < B; i++) fx->out[2 * i + o] = fx->time[B + i];
    }

    for (int i = 0; i < B; i++, fx->frame++) {
        unsigned w = (unsigned)(fx->frame & (RING - 1));
        unsigned r = (w - (unsigned)fx->delay) & (RING - 1);
        fx->ring[2 * w] = fx->in[2 * i];
        fx->ring[2 * w + 1] = fx->in[2 * i + 1];
        if (fx->mix < fx->mix_goal) { fx->mix += fx->mix_step; if (fx->mix > fx->mix_goal) fx->mix = fx->mix_goal; }
        else if (fx->mix > fx->mix_goal) { fx->mix -= fx->mix_step; if (fx->mix < fx->mix_goal) fx->mix = fx->mix_goal; }
        if (fx->mix >= 1.0f) continue;
        for (int ch = 0; ch < 2; ch++) {
            float dry = fx->ring[2 * r + ch];
            fx->out[2 * i + ch] = dry + (fx->out[2 * i + ch] - dry) * fx->mix;
        }
    }
    os_limiter_process(fx->lim, fx->out, B);
}

void irfx_process(IrFx *fx, float *lr, int frames) {
    while (frames > 0) {
        int take = fx->block - fx->fill;
        if (take > frames) take = frames;
        for (int i = 0; i < take * 2; i++) {
            float x = lr[i];
            lr[i] = fx->out[2 * fx->fill + i];          /* the previous block */
            fx->in[2 * fx->fill + i] = x;
        }
        fx->fill += take;
        lr += 2 * take;
        frames -= take;
        if (fx->fill == fx->block) {
            run_block(fx);
            fx->fill = 0;
        }
    }
}

/* Copies the running state to or from fx->save. */
static void state_copy(IrFx *fx, int restore) {
    const size_t B = (size_t)fx->block;
    char *s = fx->save;
    struct { void *p; size_t n; } part[] = {
        { fx->x[0], (size_t)fx->parts * fx->n * sizeof(float) },
        { fx->x[1], (size_t)fx->parts * fx->n * sizeof(float) },
        { fx->prev[0], B * sizeof(float) },
        { fx->prev[1], B * sizeof(float) },
        { fx->in, B * 2 * sizeof(float) },
        { fx->out, B * 2 * sizeof(float) },
        { fx->ring, RING * 2 * sizeof(float) },
    };
    for (size_t i = 0; i < sizeof(part) / sizeof(part[0]); i++) {
        if (restore) memcpy(part[i].p, s, part[i].n);
        else memcpy(s, part[i].p, part[i].n);
        s += part[i].n;
    }
}

int irfx_tail(IrFx *fx, float *lr, int cap) {
    int n = irfx_latency(fx);
    if (cap < n) return 0;
    int pos = fx->pos, fill = fx->fill;
    unsigned long long frame = fx->frame;
    float mix = fx->mix;
    state_copy(fx, 0);
    os_limiter_copy(fx->lim_save, fx->lim);

    memset(lr, 0, (size_t)n * 2 * sizeof(float));
    irfx_process(fx, lr, n);

    state_copy(fx, 1);
    os_limiter_copy(fx->lim, fx->lim_save);
    fx->pos = pos;
    fx->fill = fill;
    fx->frame = frame;
    fx->mix = mix;
    return n;
}

/* ---------- player stage ---------- */

void irtrack_begin(IrTrack *t, const char *path, int rate, float mix, int gen) {
    if (rate > IRFX_MAX_RATE) path = "";
    if (t->fx && (strcmp(path, t->path) != 0 || irfx_rate(t->fx) != rate)) {
        irfx_close(t->fx);
        t->fx = NULL;
    }
    if (!t->fx && path[0]) {
        char err[64];
        snprintf(t->path, sizeof(t->path), "%s", path);
        t->fx = irfx_open(path, rate, mix, err, sizeof(err));
        if (!t->fx) fprintf(stderr, "[ir] %s: %s\n", path, err);
    } else if (t->fx) {
        irfx_set_mix(t->fx, mix);
        if (gen != t->gen) irfx_reset(t->fx);
    }
    t->gen = gen;
    t->on = t->fx != NULL;
    t->skip = t->on ? irfx_latency(t->fx) : 0;
}

/* Drops what is left of the latency from the front of n frames. */
static int drop_head(IrTrack *t, float *lr, int n) {
    if (t->skip <= 0) return n;
    int d = t->skip < n ? t->skip : n;
    if (n > d) memmove(lr, lr + 2 * (size_t)d, (size_t)(n - d) * 2 * sizeof(float));
    t->skip -= d;
    return n - d;
}

int irtrack_render(IrTrack *t, float *lr, int n) {
    if (!t->on || n <= 0) return n;
    irfx_process(t->fx, lr, n);
    return drop_head(t, lr, n);
}

int irtrack_tail(IrTrack *t, float **lr) {
    if (!t->on) return 0;
    int n = irfx_latency(t->fx);
    if (n > t->tail_cap) {
        float *nb = realloc(t->tail, (size_t)n * 2 * sizeof(float));
        if (!nb) return 0;
        t->tail = nb;
        t->tail_cap = n;
    }
    n = irfx_tail(t->fx, t->tail, t->tail_cap);
    n = drop_head(t, t->tail, n);
    *lr = t->tail;
    return n;
}

void irtrack_free(IrTrack *t) {
    irfx_close(t->fx);
    free(t->tail);
    memset(t, 0, sizeof(*t));
}