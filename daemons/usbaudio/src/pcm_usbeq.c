#define _POSIX_C_SOURCE 200809L

#include <eq_common.h>
#include "eq_override.h"
#include <hp_balance.h>

#include <alsa/asoundlib.h>
#include <alsa/pcm_external.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#define USBEQ_MAX_CH    8
#define USBEQ_CHUNK_FRM 256

typedef struct {
    double z1[USBEQ_MAX_CH];
    double z2[USBEQ_MAX_CH];
    BiquadCoeffs c;
    int32_t last_type;
} BandState;

typedef struct {
    snd_pcm_extplug_t ext;
    int               is_usb_card;
    int               sunxi_s24_msb_fix; /* Allwinner sun50iw10-codec TX_FIFO_MODE=00 reads TXDATA[31:8] */
    const char       *shm_path;
    const UsbEqShm   *shm;
    dev_t             shm_dev;
    ino_t             shm_ino;
    time_t            last_ino_check;
    uint32_t          last_ver;
    time_t            last_map_try;

    /* EQ of this process only: $BRICK_EQ_OVERRIDE names a block that replaces the shared EQ
     * (never the software volume) for as long as the file exists. */
    EqOverride        ovr;
    unsigned int      rate;
    unsigned int      channels;
    snd_pcm_format_t  format;

    int               eq_enabled;
    int               sw_vol_active;
    double            preamp_lin;
    double            sw_vol_lin;
    double            cur_gain;
    double            target_gain;
    double            gain_step;
    int               ramp_left;
    int               gain_inited;
    uint32_t          dither_rng;

    /* system-wide headphone attenuation and balance */
    int               hp_builtin;
    snd_pcm_uframes_t hp_due;          /* frames until the choice is read again */
    int               hp_primed;
    double            hp_target[2], hp_cur[2];

    int               num_bands;
    BandState         bands[USBEQ_MAX_BANDS];
    BandState        *active_bands[USBEQ_MAX_BANDS];
    int               n_active;
} UsbEqPriv;

static void try_map_shm(UsbEqPriv *priv) {
    if (priv->shm || !priv->shm_path || !priv->shm_path[0]) return;
    time_t now = time(NULL);
    if (now - priv->last_map_try < 2) return;
    priv->last_map_try = now;

    int fd = open(priv->shm_path, O_RDONLY);
    if (fd < 0) return;
    struct stat st;
    if (fstat(fd, &st) != 0 || (size_t)st.st_size < sizeof(UsbEqShm)) {
        close(fd);
        return;
    }
    void *p = mmap(NULL, sizeof(UsbEqShm), PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (p != MAP_FAILED) {
        priv->shm = (const UsbEqShm *)p;
        priv->shm_dev = st.st_dev;
        priv->shm_ino = st.st_ino;
        priv->last_ino_check = now;
    }
}

static void set_target_gain(UsbEqPriv *priv, double new_target) {
    priv->target_gain = new_target;
    if (!priv->gain_inited) {
        priv->cur_gain = new_target;
        priv->gain_step = 0.0;
        priv->ramp_left = 0;
        priv->gain_inited = 1;
        return;
    }
    double diff = new_target - priv->cur_gain;
    if (fabs(diff) <= 1e-5) {
        priv->cur_gain = new_target;
        priv->gain_step = 0.0;
        priv->ramp_left = 0;
    } else {
        int rframes = (int)((priv->rate > 0 ? (double)priv->rate : 48000.0) * 0.008);
        if (rframes < 16) rframes = 16;
        priv->ramp_left = rframes;
        priv->gain_step = diff / (double)rframes;
    }
}

static void update_params_if_needed(UsbEqPriv *priv, int force) {
    if (priv->ext.rate > 0 && priv->ext.rate != priv->rate) {
        priv->rate = priv->ext.rate;
        force = 1;
    }
    if (priv->shm && priv->shm_path && priv->shm_path[0]) {
        time_t now = time(NULL);
        if (force || (now - priv->last_ino_check >= 1)) {
            priv->last_ino_check = now;
            struct stat st;
            if (stat(priv->shm_path, &st) == 0 &&
                (st.st_dev != priv->shm_dev || st.st_ino != priv->shm_ino ||
                 (size_t)st.st_size < sizeof(UsbEqShm))) {
                munmap((void *)priv->shm, sizeof(UsbEqShm));
                priv->shm = NULL;
                priv->shm_dev = 0;
                priv->shm_ino = 0;
                priv->last_map_try = 0;
                priv->last_ver = 0;
                force = 1;
            }
        }
    }
    try_map_shm(priv);
    if (eq_override_refresh(&priv->ovr, force)) force = 1;
    if (!priv->shm && !priv->ovr.shm) {
        priv->eq_enabled = 0;
        priv->sw_vol_active = 0;
        priv->preamp_lin = 1.0;
        priv->sw_vol_lin = 1.0;
        priv->n_active = 0;
        set_target_gain(priv, 1.0);
        return;
    }
    if (!force && !(priv->shm && eq_block_changed(priv->shm, priv->last_ver)) &&
        !(priv->ovr.shm && eq_block_changed(priv->ovr.shm, priv->ovr.ver)))
        return;

    UsbEqShm snap;
    if (!eq_block_merge(priv->shm, &priv->last_ver, &priv->ovr, &snap)) return;
    priv->eq_enabled = snap.enabled ? 1 : 0;
    /* Built-in audiocodec uses native hardware mixer (keymon); never apply USB sw_vol fallback */
    priv->sw_vol_active = (priv->is_usb_card && snap.sw_vol_active) ? 1 : 0;
    double sw_g = (double)snap.sw_vol_gain;
    if (!isfinite(sw_g)) sw_g = 1.0;
    priv->sw_vol_lin = priv->sw_vol_active ? sw_g : 1.0;
    if (priv->sw_vol_lin < 0.0) priv->sw_vol_lin = 0.0;
    if (priv->sw_vol_lin > 1.0) priv->sw_vol_lin = 1.0;

    if (!isfinite(snap.preamp_db)) snap.preamp_db = 0.0f;
    int nb = snap.num_bands;
    if (nb < 0) nb = 0;
    if (nb > USBEQ_MAX_BANDS) nb = USBEQ_MAX_BANDS;
    for (int b = 0; b < nb; b++) {
        if (!isfinite(snap.bands[b].freq_hz)) snap.bands[b].freq_hz = 1000.0f;
        if (!isfinite(snap.bands[b].gain_db)) snap.bands[b].gain_db = 0.0f;
        if (!isfinite(snap.bands[b].q) || snap.bands[b].q <= 0.0f) snap.bands[b].q = 1.41f;
    }

    double sr = (priv->rate > 0) ? (double)priv->rate : 48000.0;
    float preamp_db = eq_compute_effective_preamp_db_sr(&snap, sr);
    if (!isfinite(preamp_db)) preamp_db = 0.0f;
    priv->preamp_lin = priv->eq_enabled ? pow(10.0, (double)preamp_db / 20.0) : 1.0;

    double tgt_gain = (priv->eq_enabled ? priv->preamp_lin : 1.0) *
                      (priv->sw_vol_active ? priv->sw_vol_lin : 1.0);
    set_target_gain(priv, tgt_gain);

    priv->num_bands = nb;

    int na = 0;
    for (int b = 0; b < nb; b++) {
        if (priv->bands[b].last_type != snap.bands[b].type) {
            memset(priv->bands[b].z1, 0, sizeof(priv->bands[b].z1));
            memset(priv->bands[b].z2, 0, sizeof(priv->bands[b].z2));
            priv->bands[b].last_type = snap.bands[b].type;
        }
        eq_calc_biquad(&snap.bands[b], sr, &priv->bands[b].c);
        if (priv->eq_enabled && snap.bands[b].enabled &&
            fabs((double)snap.bands[b].gain_db) >= 0.05) {
            priv->active_bands[na++] = &priv->bands[b];
        } else {
            /* Keep bypassed band delay lines clean */
            memset(priv->bands[b].z1, 0, sizeof(priv->bands[b].z1));
            memset(priv->bands[b].z2, 0, sizeof(priv->bands[b].z2));
        }
    }
    priv->n_active = na;
}

static int usbeq_init(snd_pcm_extplug_t *ext) {
    UsbEqPriv *priv = (UsbEqPriv *)ext;
    priv->rate = ext->rate;
    priv->channels = ext->channels;
    priv->format = ext->format;
    priv->gain_inited = 0;
    priv->hp_due = 0;
    priv->hp_primed = 0;
    priv->ramp_left = 0;
    priv->cur_gain = 1.0;
    priv->target_gain = 1.0;
    priv->gain_step = 0.0;
    if (priv->dither_rng == 0) priv->dither_rng = 0x2468ACE1u;
    for (int b = 0; b < USBEQ_MAX_BANDS; b++) {
        memset(priv->bands[b].z1, 0, sizeof(priv->bands[b].z1));
        memset(priv->bands[b].z2, 0, sizeof(priv->bands[b].z2));
        priv->bands[b].last_type = -1;
    }
    priv->n_active = 0;
    update_params_if_needed(priv, 1);
    return 0;
}

static inline uint32_t xorshift32(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

/* Triangular PDF dither in [-1.0, +1.0] LSB for S16_LE output */
static inline double tpdf_lsb(uint32_t *rng) {
    double r1 = (double)(xorshift32(rng) & 0xFFFFu) * (1.0 / 65536.0);
    double r2 = (double)(xorshift32(rng) & 0xFFFFu) * (1.0 / 65536.0);
    return r1 - r2;
}

/* Smooth soft-knee limiter above |x| = 0.995 (-0.043 dBFS) to prevent harsh digital clipping
 * while leaving clean mastered peaks below -0.043 dBFS completely untouched. */
static inline double soft_limit(double x) {
    if (x <= 0.995 && x >= -0.995) return x;
    double ax = fabs(x);
    double y = 0.995 + 0.005 * tanh((ax - 0.995) / 0.005);
    return (x < 0.0) ? -y : y;
}

static inline double flush_denormal(double v) {
    return (fabs(v) < 1e-18) ? 0.0 : v;
}

static inline double read_sample(snd_pcm_format_t fmt, const uint8_t *p) {
    switch (fmt) {
    case SND_PCM_FORMAT_S16_LE: {
        int16_t v;
        memcpy(&v, p, 2);
        return (double)v / 32768.0;
    }
    case SND_PCM_FORMAT_S24_3LE: {
        int32_t v = (int32_t)(p[0] | (p[1] << 8) | (p[2] << 16));
        if (v & 0x800000) v |= ~0xffffff;
        return (double)v / 8388608.0;
    }
    case SND_PCM_FORMAT_S24_LE: {
        int32_t v;
        memcpy(&v, p, 4);
        v = (v << 8) >> 8;
        return (double)v / 8388608.0;
    }
    case SND_PCM_FORMAT_S32_LE: {
        int32_t v;
        memcpy(&v, p, 4);
        return (double)v / 2147483648.0;
    }
    case SND_PCM_FORMAT_FLOAT_LE: {
        float v;
        memcpy(&v, p, 4);
        return (double)v;
    }
    default:
        return 0.0;
    }
}

static inline void write_sample(snd_pcm_format_t fmt, uint8_t *p, double x,
                                uint32_t *rng, int apply_dsp_limit, int sunxi_s24_msb_fix) {
    if (apply_dsp_limit) {
        x = soft_limit(x);
    }

    switch (fmt) {
    case SND_PCM_FORMAT_S16_LE: {
        long v = lrint(x * 32768.0 + (apply_dsp_limit ? tpdf_lsb(rng) : 0.0));
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        int16_t s = (int16_t)v;
        memcpy(p, &s, 2);
        break;
    }
    case SND_PCM_FORMAT_S24_3LE: {
        long v = lrint(x * 8388608.0);
        if (v > 8388607) v = 8388607;
        if (v < -8388608) v = -8388608;
        p[0] = (uint8_t)(v & 0xff);
        p[1] = (uint8_t)((v >> 8) & 0xff);
        p[2] = (uint8_t)((v >> 16) & 0xff);
        break;
    }
    case SND_PCM_FORMAT_S24_LE: {
        long v = lrint(x * 8388608.0);
        if (v > 8388607) v = 8388607;
        if (v < -8388608) v = -8388608;
        int32_t s = sunxi_s24_msb_fix
                    ? (int32_t)((uint32_t)v << 8)
                    : (int32_t)(v & 0x00ffffff);
        memcpy(p, &s, 4);
        break;
    }
    case SND_PCM_FORMAT_S32_LE: {
        double scaled = x * 2147483648.0;
        if (scaled >= 2147483647.0) scaled = 2147483647.0;
        if (scaled <= -2147483648.0) scaled = -2147483648.0;
        int32_t s = (int32_t)llrint(scaled);
        memcpy(p, &s, 4);
        break;
    }
    case SND_PCM_FORMAT_FLOAT_LE: {
        float s = (float)x;
        memcpy(p, &s, 4);
        break;
    }
    default:
        break;
    }
}

static inline int is_interleaved_stereo(const snd_pcm_channel_area_t *areas, unsigned int sample_bits) {
    return (areas[0].addr == areas[1].addr &&
            areas[0].step == sample_bits * 2 &&
            areas[1].step == sample_bits * 2 &&
            areas[1].first == areas[0].first + sample_bits &&
            (areas[0].first & 7u) == 0);
}

static void process_stereo_chunk_biquads(UsbEqPriv *priv, double *buf_l, double *buf_r, size_t n) {
    const int na = priv->n_active;
    for (int bi = 0; bi < na; bi++) {
        BandState *bs = priv->active_bands[bi];
        const double b0 = bs->c.b0;
        const double b1 = bs->c.b1;
        const double b2 = bs->c.b2;
        const double a1 = bs->c.a1;
        const double a2 = bs->c.a2;
#if defined(__aarch64__)
        float64x2_t z1 = vcombine_f64(vdup_n_f64(bs->z1[0]), vdup_n_f64(bs->z1[1]));
        float64x2_t z2 = vcombine_f64(vdup_n_f64(bs->z2[0]), vdup_n_f64(bs->z2[1]));
        for (size_t i = 0; i < n; i++) {
            float64x2_t x = vcombine_f64(vdup_n_f64(buf_l[i]), vdup_n_f64(buf_r[i]));
            float64x2_t y = vfmaq_n_f64(z1, x, b0);
            z1 = vfmsq_n_f64(vfmaq_n_f64(z2, x, b1), y, a1);
            z2 = vfmsq_n_f64(vmulq_n_f64(x, b2), y, a2);
            buf_l[i] = vgetq_lane_f64(y, 0);
            buf_r[i] = vgetq_lane_f64(y, 1);
        }
        bs->z1[0] = flush_denormal(vgetq_lane_f64(z1, 0));
        bs->z2[0] = flush_denormal(vgetq_lane_f64(z2, 0));
        bs->z1[1] = flush_denormal(vgetq_lane_f64(z1, 1));
        bs->z2[1] = flush_denormal(vgetq_lane_f64(z2, 1));
#else
        double z1l = bs->z1[0], z2l = bs->z2[0];
        double z1r = bs->z1[1], z2r = bs->z2[1];

        for (size_t i = 0; i < n; i++) {
            double xl = buf_l[i];
            double yl = b0 * xl + z1l;
            z1l = b1 * xl - a1 * yl + z2l;
            z2l = b2 * xl - a2 * yl;
            buf_l[i] = yl;

            double xr = buf_r[i];
            double yr = b0 * xr + z1r;
            z1r = b1 * xr - a1 * yr + z2r;
            z2r = b2 * xr - a2 * yr;
            buf_r[i] = yr;
        }
        bs->z1[0] = flush_denormal(z1l);
        bs->z2[0] = flush_denormal(z2l);
        bs->z1[1] = flush_denormal(z1r);
        bs->z2[1] = flush_denormal(z2r);
#endif
    }
}

static void transfer_stereo_interleaved(UsbEqPriv *priv,
                                        snd_pcm_format_t fmt,
                                        uint8_t *dp,
                                        const uint8_t *sp,
                                        snd_pcm_uframes_t size) {
    double buf_l[USBEQ_CHUNK_FRM];
    double buf_r[USBEQ_CHUNK_FRM];
    uint32_t rng = priv->dither_rng;
    double g = priv->cur_gain;
    const double tgt = priv->target_gain;
    const double step = priv->gain_step;
    int rleft = priv->ramp_left;

    snd_pcm_uframes_t done = 0;
    while (done < size) {
        size_t chunk = (size - done > USBEQ_CHUNK_FRM) ? USBEQ_CHUNK_FRM : (size_t)(size - done);

        /* 1. Read & apply gain (with anti-zipper ramp) */
        if (fmt == SND_PCM_FORMAT_S16_LE) {
            const int16_t *s16 = (const int16_t *)sp;
            const double inv = 1.0 / 32768.0;
            if (rleft == 0) {
                const double scale = inv * g;
                for (size_t i = 0; i < chunk; i++) {
                    buf_l[i] = (double)s16[i * 2] * scale;
                    buf_r[i] = (double)s16[i * 2 + 1] * scale;
                }
            } else {
                for (size_t i = 0; i < chunk; i++) {
                    if (rleft > 0) {
                        g += step;
                        if (--rleft == 0) g = tgt;
                    }
                    double scale = inv * g;
                    buf_l[i] = (double)s16[i * 2] * scale;
                    buf_r[i] = (double)s16[i * 2 + 1] * scale;
                }
            }
            sp += chunk * 4;
        } else if (fmt == SND_PCM_FORMAT_S24_LE) {
            const int32_t *s24 = (const int32_t *)sp;
            const double inv = 1.0 / 8388608.0;
            if (rleft == 0) {
                const double scale = inv * g;
                for (size_t i = 0; i < chunk; i++) {
                    int32_t vl = (s24[i * 2] << 8) >> 8;
                    int32_t vr = (s24[i * 2 + 1] << 8) >> 8;
                    buf_l[i] = (double)vl * scale;
                    buf_r[i] = (double)vr * scale;
                }
            } else {
                for (size_t i = 0; i < chunk; i++) {
                    if (rleft > 0) {
                        g += step;
                        if (--rleft == 0) g = tgt;
                    }
                    double scale = inv * g;
                    int32_t vl = (s24[i * 2] << 8) >> 8;
                    int32_t vr = (s24[i * 2 + 1] << 8) >> 8;
                    buf_l[i] = (double)vl * scale;
                    buf_r[i] = (double)vr * scale;
                }
            }
            sp += chunk * 8;
        } else if (fmt == SND_PCM_FORMAT_S32_LE) {
            const int32_t *s32 = (const int32_t *)sp;
            const double inv = 1.0 / 2147483648.0;
            if (rleft == 0) {
                const double scale = inv * g;
                for (size_t i = 0; i < chunk; i++) {
                    buf_l[i] = (double)s32[i * 2] * scale;
                    buf_r[i] = (double)s32[i * 2 + 1] * scale;
                }
            } else {
                for (size_t i = 0; i < chunk; i++) {
                    if (rleft > 0) {
                        g += step;
                        if (--rleft == 0) g = tgt;
                    }
                    double scale = inv * g;
                    buf_l[i] = (double)s32[i * 2] * scale;
                    buf_r[i] = (double)s32[i * 2 + 1] * scale;
                }
            }
            sp += chunk * 8;
        } else { /* SND_PCM_FORMAT_FLOAT_LE */
            const float *sf = (const float *)sp;
            if (rleft == 0) {
                for (size_t i = 0; i < chunk; i++) {
                    buf_l[i] = (double)sf[i * 2] * g;
                    buf_r[i] = (double)sf[i * 2 + 1] * g;
                }
            } else {
                for (size_t i = 0; i < chunk; i++) {
                    if (rleft > 0) {
                        g += step;
                        if (--rleft == 0) g = tgt;
                    }
                    buf_l[i] = (double)sf[i * 2] * g;
                    buf_r[i] = (double)sf[i * 2 + 1] * g;
                }
            }
            sp += chunk * 8;
        }

        /* 2. Active compacted biquad filter cascade */
        if (priv->n_active > 0) {
            process_stereo_chunk_biquads(priv, buf_l, buf_r, chunk);
        }

        /* 3. Soft limit + quantize + write */
        if (fmt == SND_PCM_FORMAT_S16_LE) {
            int16_t *d16 = (int16_t *)dp;
            for (size_t i = 0; i < chunk; i++) {
                double xl = soft_limit(buf_l[i]);
                double xr = soft_limit(buf_r[i]);
                long vl = lrint(xl * 32768.0 + tpdf_lsb(&rng));
                long vr = lrint(xr * 32768.0 + tpdf_lsb(&rng));
                if (vl > 32767) vl = 32767; else if (vl < -32768) vl = -32768;
                if (vr > 32767) vr = 32767; else if (vr < -32768) vr = -32768;
                d16[i * 2]     = (int16_t)vl;
                d16[i * 2 + 1] = (int16_t)vr;
            }
            dp += chunk * 4;
        } else if (fmt == SND_PCM_FORMAT_S24_LE) {
            int32_t *d24 = (int32_t *)dp;
            if (priv->sunxi_s24_msb_fix) {
                for (size_t i = 0; i < chunk; i++) {
                    long vl = lrint(soft_limit(buf_l[i]) * 8388608.0);
                    long vr = lrint(soft_limit(buf_r[i]) * 8388608.0);
                    if (vl > 8388607) vl = 8388607; else if (vl < -8388608) vl = -8388608;
                    if (vr > 8388607) vr = 8388607; else if (vr < -8388608) vr = -8388608;
                    d24[i * 2]     = (int32_t)((uint32_t)vl << 8);
                    d24[i * 2 + 1] = (int32_t)((uint32_t)vr << 8);
                }
            } else {
                for (size_t i = 0; i < chunk; i++) {
                    long vl = lrint(soft_limit(buf_l[i]) * 8388608.0);
                    long vr = lrint(soft_limit(buf_r[i]) * 8388608.0);
                    if (vl > 8388607) vl = 8388607; else if (vl < -8388608) vl = -8388608;
                    if (vr > 8388607) vr = 8388607; else if (vr < -8388608) vr = -8388608;
                    d24[i * 2]     = (int32_t)(vl & 0x00ffffff);
                    d24[i * 2 + 1] = (int32_t)(vr & 0x00ffffff);
                }
            }
            dp += chunk * 8;
        } else if (fmt == SND_PCM_FORMAT_S32_LE) {
            int32_t *d32 = (int32_t *)dp;
            for (size_t i = 0; i < chunk; i++) {
                double xl = soft_limit(buf_l[i]) * 2147483648.0;
                double xr = soft_limit(buf_r[i]) * 2147483648.0;
                if (xl >= 2147483647.0) xl = 2147483647.0; else if (xl <= -2147483648.0) xl = -2147483648.0;
                if (xr >= 2147483647.0) xr = 2147483647.0; else if (xr <= -2147483648.0) xr = -2147483648.0;
                d32[i * 2]     = (int32_t)llrint(xl);
                d32[i * 2 + 1] = (int32_t)llrint(xr);
            }
            dp += chunk * 8;
        } else { /* SND_PCM_FORMAT_FLOAT_LE */
            float *df = (float *)dp;
            for (size_t i = 0; i < chunk; i++) {
                df[i * 2]     = (float)soft_limit(buf_l[i]);
                df[i * 2 + 1] = (float)soft_limit(buf_r[i]);
            }
            dp += chunk * 8;
        }

        done += chunk;
    }

    priv->dither_rng = rng;
    priv->cur_gain = g;
    priv->ramp_left = rleft;
}

static snd_pcm_sframes_t usbeq_transfer(snd_pcm_extplug_t *ext,
                                        const snd_pcm_channel_area_t *dst_areas,
                                        snd_pcm_uframes_t dst_offset,
                                        const snd_pcm_channel_area_t *src_areas,
                                        snd_pcm_uframes_t src_offset,
                                        snd_pcm_uframes_t size) {
    UsbEqPriv *priv = (UsbEqPriv *)ext;
    update_params_if_needed(priv, 0);

    if (size == 0) return 0;

    const snd_pcm_format_t sfmt = ext->format;
    const snd_pcm_format_t dfmt = ext->slave_format;

    /* Never touch raw Native DSD bitstreams (bit-exact passthrough) */
    if (sfmt == SND_PCM_FORMAT_DSD_U32_BE || sfmt == SND_PCM_FORMAT_DSD_U32_LE ||
        sfmt == SND_PCM_FORMAT_DSD_U16_BE || sfmt == SND_PCM_FORMAT_DSD_U16_LE ||
        sfmt == SND_PCM_FORMAT_DSD_U8) {
        snd_pcm_areas_copy(dst_areas, dst_offset, src_areas, src_offset,
                           ext->channels, size, sfmt);
        return (snd_pcm_sframes_t)size;
    }

    const int dsp_active = (priv->eq_enabled || priv->sw_vol_active ||
                            priv->ramp_left > 0 || fabs(priv->cur_gain - 1.0) > 1e-5) ? 1 : 0;
    const int sunxi_s24_shift = (priv->sunxi_s24_msb_fix && dfmt == SND_PCM_FORMAT_S24_LE) ? 1 : 0;

    /* Zero-cost bypass when EQ off, no sw_vol, same format, and gain ramp settled at 1.0.
     * For Allwinner sun50iw10-codec hw S24_LE (TX_FIFO_MODE=00), left-shift [23:0] -> [31:8] losslessly. */
    if (!dsp_active && sfmt == dfmt) {
        if (sunxi_s24_shift) {
            if (ext->channels == 2 &&
                is_interleaved_stereo(src_areas, 32u) &&
                is_interleaved_stereo(dst_areas, 32u)) {
                const uint32_t *sp32 = (const uint32_t *)((const uint8_t *)src_areas[0].addr +
                                       (src_areas[0].first + src_offset * src_areas[0].step) / 8);
                uint32_t *dp32 = (uint32_t *)((uint8_t *)dst_areas[0].addr +
                                 (dst_areas[0].first + dst_offset * dst_areas[0].step) / 8);
                size_t n = (size_t)size * 2;
                for (size_t i = 0; i < n; i++) {
                    dp32[i] = sp32[i] << 8;
                }
                return (snd_pcm_sframes_t)size;
            }
            for (unsigned int ch = 0; ch < ext->channels; ch++) {
                const uint8_t *sp = (const uint8_t *)src_areas[ch].addr +
                                    (src_areas[ch].first + src_offset * src_areas[ch].step) / 8;
                uint8_t *dp = (uint8_t *)dst_areas[ch].addr +
                              (dst_areas[ch].first + dst_offset * dst_areas[ch].step) / 8;
                const size_t sstep = src_areas[ch].step / 8;
                const size_t dstep = dst_areas[ch].step / 8;
                for (snd_pcm_uframes_t f = 0; f < size; f++) {
                    uint32_t w;
                    memcpy(&w, sp, 4);
                    w <<= 8;
                    memcpy(dp, &w, 4);
                    sp += sstep;
                    dp += dstep;
                }
            }
            return (snd_pcm_sframes_t)size;
        }
        snd_pcm_areas_copy(dst_areas, dst_offset, src_areas, src_offset,
                           ext->channels, size, sfmt);
        return (snd_pcm_sframes_t)size;
    }

    /* Fast path: interleaved stereo with matching S16_LE / S24_LE / S32_LE / FLOAT_LE format */
    if (ext->channels == 2 && sfmt == dfmt &&
        (sfmt == SND_PCM_FORMAT_S16_LE || sfmt == SND_PCM_FORMAT_S24_LE ||
         sfmt == SND_PCM_FORMAT_S32_LE || sfmt == SND_PCM_FORMAT_FLOAT_LE)) {
        unsigned int sbits = (sfmt == SND_PCM_FORMAT_S16_LE) ? 16u : 32u;
        if (is_interleaved_stereo(src_areas, sbits) &&
            is_interleaved_stereo(dst_areas, sbits)) {
            const uint8_t *sp = (const uint8_t *)src_areas[0].addr +
                                (src_areas[0].first + src_offset * src_areas[0].step) / 8;
            uint8_t *dp = (uint8_t *)dst_areas[0].addr +
                          (dst_areas[0].first + dst_offset * dst_areas[0].step) / 8;
            transfer_stereo_interleaved(priv, sfmt, dp, sp, size);
            return (snd_pcm_sframes_t)size;
        }
    }

    unsigned int nch = ext->channels;
    if (nch > USBEQ_MAX_CH) nch = USBEQ_MAX_CH;

    const int na = priv->n_active;
    const double start_gain = priv->cur_gain;
    const double tgt_gain = priv->target_gain;
    const double gstep = priv->gain_step;
    const int start_rleft = priv->ramp_left;
    double end_gain = start_gain;
    int end_rleft = start_rleft;

    for (unsigned int ch = 0; ch < nch; ch++) {
        const uint8_t *sp = (const uint8_t *)src_areas[ch].addr +
                            (src_areas[ch].first + src_offset * src_areas[ch].step) / 8;
        uint8_t *dp = (uint8_t *)dst_areas[ch].addr +
                      (dst_areas[ch].first + dst_offset * dst_areas[ch].step) / 8;
        const size_t sstep = src_areas[ch].step / 8;
        const size_t dstep = dst_areas[ch].step / 8;

        double g = start_gain;
        int rleft = start_rleft;

        for (snd_pcm_uframes_t f = 0; f < size; f++) {
            if (rleft > 0) {
                g += gstep;
                if (--rleft == 0) g = tgt_gain;
            }
            double x = read_sample(sfmt, sp) * g;
            for (int bi = 0; bi < na; bi++) {
                BandState *bs = priv->active_bands[bi];
                const BiquadCoeffs *c = &bs->c;
                double y = c->b0 * x + bs->z1[ch];
                bs->z1[ch] = c->b1 * x - c->a1 * y + bs->z2[ch];
                bs->z2[ch] = c->b2 * x - c->a2 * y;
                x = y;
            }
            write_sample(dfmt, dp, x, &priv->dither_rng, dsp_active, priv->sunxi_s24_msb_fix);
            sp += sstep;
            dp += dstep;
        }

        for (int bi = 0; bi < na; bi++) {
            BandState *bs = priv->active_bands[bi];
            bs->z1[ch] = flush_denormal(bs->z1[ch]);
            bs->z2[ch] = flush_denormal(bs->z2[ch]);
        }

        if (ch == 0) {
            end_gain = g;
            end_rleft = rleft;
        }
    }
    priv->cur_gain = end_gain;
    priv->ramp_left = end_rleft;

    if (ext->channels > USBEQ_MAX_CH) {
        if (sfmt == dfmt) {
            snd_pcm_areas_copy(dst_areas + USBEQ_MAX_CH, dst_offset,
                               src_areas + USBEQ_MAX_CH, src_offset,
                               ext->channels - USBEQ_MAX_CH, size, sfmt);
        } else {
            for (unsigned int ch = USBEQ_MAX_CH; ch < ext->channels; ch++) {
                const uint8_t *sp = (const uint8_t *)src_areas[ch].addr +
                                    (src_areas[ch].first + src_offset * src_areas[ch].step) / 8;
                uint8_t *dp = (uint8_t *)dst_areas[ch].addr +
                              (dst_areas[ch].first + dst_offset * dst_areas[ch].step) / 8;
                const size_t sstep = src_areas[ch].step / 8;
                const size_t dstep = dst_areas[ch].step / 8;
                for (snd_pcm_uframes_t f = 0; f < size; f++) {
                    write_sample(dfmt, dp, read_sample(sfmt, sp), &priv->dither_rng, 0, priv->sunxi_s24_msb_fix);
                    sp += sstep;
                    dp += dstep;
                }
            }
        }
    }

    return (snd_pcm_sframes_t)size;
}

static int usbeq_close(snd_pcm_extplug_t *ext) {
    UsbEqPriv *priv = (UsbEqPriv *)ext;
    eq_override_unmap(&priv->ovr);
    if (priv->shm) {
        munmap((void *)priv->shm, sizeof(UsbEqShm));
        priv->shm = NULL;
    }
    free(priv);
    return 0;
}

/* Attenuation and balance work on what the EQ stage wrote, so they cover its bypass paths too. */
static void apply_hp(UsbEqPriv *priv, const snd_pcm_channel_area_t *dst, snd_pcm_uframes_t dst_off,
                     const snd_pcm_channel_area_t *src, snd_pcm_uframes_t src_off, snd_pcm_uframes_t size) {
    snd_pcm_extplug_t *ext = &priv->ext;
    if (!priv->shm_path || ext->channels > 2) return;          /* passthrough instance */
    if (priv->hp_due <= size) {          /* five times a second of audio */
        priv->hp_due = priv->rate / 5;
        hp_read(HP_BAL_FILE, priv->hp_builtin, priv->hp_target);
        if (!priv->hp_primed) memcpy(priv->hp_cur, priv->hp_target, sizeof(priv->hp_cur));
        priv->hp_primed = 1;
    } else {
        priv->hp_due -= size;
    }
    if (priv->hp_target[0] == 1.0 && priv->hp_target[1] == 1.0 &&
        priv->hp_cur[0] == 1.0 && priv->hp_cur[1] == 1.0) return;

    HpFmt fmt, in;
    switch (ext->slave_format) {
    case SND_PCM_FORMAT_S16_LE:   fmt = HP_S16; break;
    case SND_PCM_FORMAT_S24_3LE:  fmt = HP_S24_3; break;
    case SND_PCM_FORMAT_S24_LE:   fmt = HP_S24; break;
    case SND_PCM_FORMAT_S32_LE:   fmt = HP_S32; break;
    case SND_PCM_FORMAT_FLOAT_LE: fmt = HP_FLOAT; break;
    default: return;                                          /* native DSD stays bit-exact */
    }
    in = ext->format == SND_PCM_FORMAT_S32_LE ? HP_S32 : ext->format == SND_PCM_FORMAT_S24_LE ? HP_S24
       : ext->format == SND_PCM_FORMAT_S24_3LE ? HP_S24_3 : HP_S16;
    if (hp_is_dop((const uint8_t *)src[0].addr + (src[0].first + src_off * src[0].step) / 8,
                  src[0].step / 8, in, size)) return;

    double mono = priv->hp_target[0] > priv->hp_target[1] ? priv->hp_target[0] : priv->hp_target[1];
    for (unsigned int ch = 0; ch < ext->channels; ch++) {
        hp_scale((uint8_t *)dst[ch].addr + (dst[ch].first + dst_off * dst[ch].step) / 8, dst[ch].step / 8,
                 fmt, priv->sunxi_s24_msb_fix, size, &priv->hp_cur[ch],
                 ext->channels == 1 ? mono : priv->hp_target[ch], hp_ramp(priv->rate), &priv->dither_rng);
    }
}

static snd_pcm_sframes_t usbeq_transfer_hp(snd_pcm_extplug_t *ext,
                                           const snd_pcm_channel_area_t *dst_areas,
                                           snd_pcm_uframes_t dst_offset,
                                           const snd_pcm_channel_area_t *src_areas,
                                           snd_pcm_uframes_t src_offset,
                                           snd_pcm_uframes_t size) {
    snd_pcm_sframes_t n = usbeq_transfer(ext, dst_areas, dst_offset, src_areas, src_offset, size);
    if (n > 0) apply_hp((UsbEqPriv *)ext, dst_areas, dst_offset, src_areas, src_offset, (snd_pcm_uframes_t)n);
    return n;
}

static const snd_pcm_extplug_callback_t usbeq_callback = {
    .transfer = usbeq_transfer_hp,
    .close    = usbeq_close,
    .init     = usbeq_init,
};

static int resolve_card_index(snd_config_t *n) {
    long card_num = -1;
    const char *card_str = NULL;
    if (snd_config_get_integer(n, &card_num) == 0) {
        return (int)card_num;
    }
    if (snd_config_get_string(n, &card_str) == 0 && card_str && card_str[0]) {
        char *endp = NULL;
        long v = strtol(card_str, &endp, 10);
        if (endp && *endp == '\0') return (int)v;
        return snd_card_get_index(card_str);
    }
    return -1;
}

static int is_usb_audio_card(int card_idx) {
    if (card_idx < 0) return 0;
    char p[64];
    snprintf(p, sizeof(p), "/proc/asound/card%d/usbid", card_idx);
    if (access(p, F_OK) == 0) return 1;
    snprintf(p, sizeof(p), "/proc/asound/card%d/stream0", card_idx);
    return (access(p, F_OK) == 0) ? 1 : 0;
}

static int is_builtin_audiocodec(int card_idx) {
    if (card_idx < 0) return 0;
    char p[64];
    snprintf(p, sizeof(p), "/proc/asound/card%d/id", card_idx);
    FILE *fp = fopen(p, "r");
    if (!fp) return 0;
    char id[64] = "";
    int match = 0;
    if (fgets(id, (int)sizeof(id), fp)) {
        size_t l = strlen(id);
        while (l > 0 && (id[l - 1] == '\n' || id[l - 1] == '\r' || id[l - 1] == ' ')) id[--l] = '\0';
        if (strcmp(id, "audiocodec") == 0) match = 1;
    }
    fclose(fp);
    return match;
}

static int slave_is_hw_pcm(snd_config_t *pcm_conf) {
    if (!pcm_conf || snd_config_get_type(pcm_conf) != SND_CONFIG_TYPE_COMPOUND) return 0;
    snd_config_t *tconf = NULL;
    const char *tstr = NULL;
    if (snd_config_search(pcm_conf, "type", &tconf) == 0 &&
        snd_config_get_string(tconf, &tstr) == 0 && tstr && strcmp(tstr, "hw") == 0) {
        return 1;
    }
    return 0;
}

extern int _snd_pcm_hw_open(snd_pcm_t **pcmp, const char *name,
                            snd_config_t *root, snd_config_t *conf,
                            snd_pcm_stream_t stream, int mode);
extern int snd_pcm_extplug_set_param_link(snd_pcm_extplug_t *extplug,
                                          int type, int keep_link);

SND_PCM_PLUGIN_DEFINE_FUNC(usbeq) {
    snd_config_iterator_t i, next;
    snd_config_t *sconf = NULL;
    snd_config_t *pcm_conf = NULL;
    int card_idx = -1;
    int is_bt = 0;
    int err;

    snd_config_for_each(i, next, conf) {
        snd_config_t *n = snd_config_iterator_entry(i);
        const char *id = NULL;
        if (snd_config_get_id(n, &id) < 0 || !id) continue;
        if (strcmp(id, "comment") == 0 || strcmp(id, "type") == 0 || strcmp(id, "hint") == 0)
            continue;
        if (strcmp(id, "slave") == 0) {
            sconf = n;
            continue;
        }
        if (strcmp(id, "card") == 0) {
            const char *cs = NULL;
            if (snd_config_get_string(n, &cs) == 0 && cs &&
                (strcasecmp(cs, "bluetooth") == 0 || strcasecmp(cs, "bt") == 0)) {
                is_bt = 1;
            } else {
                card_idx = resolve_card_index(n);
            }
            continue;
        }
        if (strcmp(id, "device") == 0 || strcmp(id, "subdevice") == 0) {
            continue;
        }
    }

    if (!sconf) {
        SNDERR("usbeq: slave is not defined");
        return -EINVAL;
    }

    int is_usb = (!is_bt && is_usb_audio_card(card_idx));
    int is_builtin = (!is_bt && !is_usb && is_builtin_audiocodec(card_idx));
    int is_hw_slave = (snd_config_search(sconf, "pcm", &pcm_conf) == 0 &&
                       pcm_conf && slave_is_hw_pcm(pcm_conf)) ? 1 : 0;

    /* Passthrough directly to hw for capture streams or unknown non-USB/non-audiocodec cards */
    if (stream != SND_PCM_STREAM_PLAYBACK || (!is_usb && !is_builtin && !is_bt)) {
        if (is_hw_slave) {
            return _snd_pcm_hw_open(pcmp, name, root, pcm_conf, stream, mode);
        }
        /* Non-hw slave fallback: create a passthrough extplug with no SHM mapping */
        UsbEqPriv *pass = calloc(1, sizeof(*pass));
        if (!pass) return -ENOMEM;
        pass->is_usb_card = 0;
        pass->shm_path = NULL;
        pass->ext.version = SND_PCM_EXTPLUG_VERSION;
        pass->ext.name = "USB Audio EQ Passthrough";
        pass->ext.callback = &usbeq_callback;
        pass->ext.private_data = pass;
        err = snd_pcm_extplug_create(&pass->ext, name, root, sconf, stream, mode);
        if (err < 0) {
            free(pass);
            return err;
        }
        *pcmp = pass->ext.pcm;
        return 0;
    }

    UsbEqPriv *priv = calloc(1, sizeof(*priv));
    if (!priv) return -ENOMEM;

    priv->is_usb_card = is_usb;
    priv->hp_builtin = is_builtin;
    priv->sunxi_s24_msb_fix = (is_builtin && is_hw_slave) ? 1 : 0;
    priv->shm_path = is_usb ? USBEQ_SHM_PATH : (is_bt ? USBEQ_BT_SHM_PATH : USBEQ_BUILTIN_SHM_PATH);
    const char *ovr = getenv("BRICK_EQ_OVERRIDE");
    if (ovr && strlen(ovr) < sizeof(priv->ovr.path)) memcpy(priv->ovr.path, ovr, strlen(ovr) + 1);
    priv->ext.version  = SND_PCM_EXTPLUG_VERSION;
    priv->ext.name     = is_usb ? "USB Audio Global EQ"
                                : (is_bt ? "Bluetooth Audio Global EQ" : "Built-in Audio Global EQ");
    priv->ext.callback = &usbeq_callback;
    priv->ext.private_data = priv;

    err = snd_pcm_extplug_create(&priv->ext, name, root, sconf, stream, mode);
    if (err < 0) {
        free(priv);
        return err;
    }

    /* Link client & slave formats so ALSA extplug NEVER downgrades S32_LE/S24_3LE
     * streams to S16_LE (lowest ALSA format enum value) on multi-altset USB DACs.
     * Include DSD formats for transparent bit-exact Native DSD passthrough. */
    static const unsigned int fmts[] = {
        SND_PCM_FORMAT_S32_LE,
        SND_PCM_FORMAT_S24_3LE,
        SND_PCM_FORMAT_S24_LE,
        SND_PCM_FORMAT_S16_LE,
        SND_PCM_FORMAT_FLOAT_LE,
        SND_PCM_FORMAT_DSD_U32_BE,
        SND_PCM_FORMAT_DSD_U32_LE,
        SND_PCM_FORMAT_DSD_U16_BE,
        SND_PCM_FORMAT_DSD_U16_LE,
        SND_PCM_FORMAT_DSD_U8
    };
    snd_pcm_extplug_set_param_list(&priv->ext, SND_PCM_EXTPLUG_HW_FORMAT,
                                   (unsigned int)(sizeof(fmts) / sizeof(fmts[0])), fmts);
    snd_pcm_extplug_set_slave_param_list(&priv->ext, SND_PCM_EXTPLUG_HW_FORMAT,
                                         (unsigned int)(sizeof(fmts) / sizeof(fmts[0])), fmts);
    snd_pcm_extplug_set_param_link(&priv->ext, SND_PCM_EXTPLUG_HW_FORMAT, 1);
    snd_pcm_extplug_set_param_minmax(&priv->ext, SND_PCM_EXTPLUG_HW_CHANNELS, 1, USBEQ_MAX_CH);
    snd_pcm_extplug_set_slave_param_minmax(&priv->ext, SND_PCM_EXTPLUG_HW_CHANNELS, 1, USBEQ_MAX_CH);
    snd_pcm_extplug_set_param_link(&priv->ext, SND_PCM_EXTPLUG_HW_CHANNELS, 1);

    try_map_shm(priv);
    *pcmp = priv->ext.pcm;
    return 0;
}

SND_PCM_PLUGIN_SYMBOL(usbeq);
