#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "eq_common.h"
#include "brick_file.h"
#include "cJSON.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

const float USBEQ_DEFAULT_FREQS[USBEQ_MAX_BANDS] = {
    31.0f, 62.0f, 125.0f, 250.0f, 500.0f,
    1000.0f, 2000.0f, 4000.0f, 8000.0f, 16000.0f
};

static double clamp_d(double v, double lo, double hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static float clamp_f(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

const char *eq_type_short_name(int type) {
    switch (type) {
    case EQ_TYPE_LS: return "LS";
    case EQ_TYPE_HS: return "HS";
    default:         return "PK";
    }
}

const char *vol_curve_label(int curve) {
    switch (curve) {
    case VOL_CURVE_FULL_DB:       return "耳机全量程 dB";
    case VOL_CURVE_LINEAR:        return "硬件线性百分比";
    default:                      return "匹配扬声器 (-45~0dB)";
    }
}

/* Vicanek (2016) Matched Peaking Biquad: eliminates bilinear Nyquist cramping at 8/16 kHz
 * (44.1/48 kHz) at zero extra runtime cost; falls back to RBJ if discriminant < 0 at extremes. */
static int eq_calc_vicanek_peaking(double w0, double A, double q, BiquadCoeffs *out) {
    double G = A * A;
    double q_den = q * A;
    double q_val = 1.0 / (2.0 * q_den);
    double a2 = exp(-w0 / q_den);
    double a1;
    if (q_val <= 1.0) {
        a1 = -2.0 * exp(-w0 * q_val) * cos(w0 * sqrt(1.0 - q_val * q_val));
    } else {
        a1 = -2.0 * exp(-w0 * q_val) * cosh(w0 * sqrt(q_val * q_val - 1.0));
    }
    double s = sin(0.5 * w0);
    double phi1 = s * s;
    double phi0 = 1.0 - phi1;
    double phi2 = 4.0 * phi0 * phi1;
    if (phi2 < 1e-18) return 0;

    double A0 = (1.0 + a1 + a2) * (1.0 + a1 + a2);
    double A1 = (1.0 - a1 + a2) * (1.0 - a1 + a2);
    double A2 = -4.0 * a2;

    double u = M_PI / w0;
    double t1 = (1.0 - u * u) * (1.0 - u * u);
    double g_nyq_sq = (t1 + (u * A / q) * (u * A / q)) / (t1 + (u / q_den) * (u / q_den));
    double B0 = A0;
    double B1 = A1 * g_nyq_sq;
    double R_w0 = G * G * (A0 * phi0 + A1 * phi1 + A2 * phi2);
    double B2 = (R_w0 - B0 * phi0 - B1 * phi1) / phi2;

    double sqB0 = sqrt(B0 > 0.0 ? B0 : 0.0);
    double sqB1 = sqrt(B1 > 0.0 ? B1 : 0.0);
    double W = 0.5 * (sqB0 + sqB1);
    double disc = W * W + B2;
    if (disc < 0.0) return 0;

    double sdisc = sqrt(disc);
    out->b0 = 0.5 * (W + sdisc);
    out->b1 = 0.5 * (sqB0 - sqB1);
    out->b2 = 0.5 * (W - sdisc);
    out->a1 = a1;
    out->a2 = a2;
    return 1;
}

void eq_calc_biquad(const UsbEqBand *band, double sample_rate, BiquadCoeffs *out) {
    if (!out) return;
    if (!band || !band->enabled || sample_rate <= 0.0 || fabs((double)band->gain_db) < 0.05) {
        out->b0 = 1.0; out->b1 = 0.0; out->b2 = 0.0;
        out->a1 = 0.0; out->a2 = 0.0;
        return;
    }

    double sr = sample_rate;
    double fc = clamp_d((double)band->freq_hz, 10.0, 0.48 * sr);
    double gain = clamp_d((double)band->gain_db, -15.0, 15.0);
    double q = clamp_d((double)band->q, 0.3, 10.0);

    double A = pow(10.0, gain / 40.0);
    double w0 = 2.0 * M_PI * fc / sr;

    if (band->type != EQ_TYPE_LS && band->type != EQ_TYPE_HS) {
        if (eq_calc_vicanek_peaking(w0, A, q, out)) return;
    }

    double cos_w0 = cos(w0);
    double sin_w0 = sin(w0);

    double b0, b1, b2, a0, a1, a2;

    if (band->type == EQ_TYPE_LS) {
        double alpha = sin_w0 / (2.0 * q);
        double sq = 2.0 * sqrt(A) * alpha;
        b0 = A * ((A + 1.0) - (A - 1.0) * cos_w0 + sq);
        b1 = 2.0 * A * ((A - 1.0) - (A + 1.0) * cos_w0);
        b2 = A * ((A + 1.0) - (A - 1.0) * cos_w0 - sq);
        a0 = (A + 1.0) + (A - 1.0) * cos_w0 + sq;
        a1 = -2.0 * ((A - 1.0) + (A + 1.0) * cos_w0);
        a2 = (A + 1.0) + (A - 1.0) * cos_w0 - sq;
    } else if (band->type == EQ_TYPE_HS) {
        double alpha = sin_w0 / (2.0 * q);
        double sq = 2.0 * sqrt(A) * alpha;
        b0 = A * ((A + 1.0) + (A - 1.0) * cos_w0 + sq);
        b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * cos_w0);
        b2 = A * ((A + 1.0) + (A - 1.0) * cos_w0 - sq);
        a0 = (A + 1.0) - (A - 1.0) * cos_w0 + sq;
        a1 = 2.0 * ((A - 1.0) - (A + 1.0) * cos_w0);
        a2 = (A + 1.0) - (A - 1.0) * cos_w0 - sq;
    } else {
        /* Peaking EQ */
        double alpha = sin_w0 / (2.0 * q);
        b0 = 1.0 + alpha * A;
        b1 = -2.0 * cos_w0;
        b2 = 1.0 - alpha * A;
        a0 = 1.0 + alpha / A;
        a1 = -2.0 * cos_w0;
        a2 = 1.0 - alpha / A;
    }

    if (fabs(a0) < 1e-12) {
        out->b0 = 1.0; out->b1 = 0.0; out->b2 = 0.0;
        out->a1 = 0.0; out->a2 = 0.0;
        return;
    }

    out->b0 = b0 / a0;
    out->b1 = b1 / a0;
    out->b2 = b2 / a0;
    out->a1 = a1 / a0;
    out->a2 = a2 / a0;
}

static double eval_coeffs_gain_db(const BiquadCoeffs *coeffs, int nb, double freq_hz, double sr) {
    if (!coeffs || nb <= 0 || sr <= 0.0) return 0.0;
    double w = 2.0 * M_PI * clamp_d(freq_hz, 5.0, 0.49 * sr) / sr;
    double cw1 = cos(w), sw1 = sin(w);
    double cw2 = cos(2.0 * w), sw2 = sin(2.0 * w);

    double total_mag2 = 1.0;
    for (int i = 0; i < nb; i++) {
        const BiquadCoeffs *c = &coeffs[i];
        if (c->b0 == 1.0 && c->b1 == 0.0 && c->b2 == 0.0 && c->a1 == 0.0 && c->a2 == 0.0) {
            continue;
        }
        double nr = c->b0 + c->b1 * cw1 + c->b2 * cw2;
        double ni = -c->b1 * sw1 - c->b2 * sw2;
        double dr = 1.0 + c->a1 * cw1 + c->a2 * cw2;
        double di = -c->a1 * sw1 - c->a2 * sw2;
        double den = dr * dr + di * di;
        if (den > 1e-24) {
            total_mag2 *= (nr * nr + ni * ni) / den;
        }
    }
    if (total_mag2 < 1e-12) total_mag2 = 1e-12;
    return 10.0 * log10(total_mag2);
}

static double eval_bands_gain_db(const UsbEqShm *p, double freq_hz, double sr) {
    if (!p || sr <= 0.0) return 0.0;
    int nb = p->num_bands;
    if (nb < 0) nb = 0;
    if (nb > USBEQ_MAX_BANDS) nb = USBEQ_MAX_BANDS;
    BiquadCoeffs coeffs[USBEQ_MAX_BANDS];
    for (int i = 0; i < nb; i++) eq_calc_biquad(&p->bands[i], sr, &coeffs[i]);
    return eval_coeffs_gain_db(coeffs, nb, freq_hz, sr);
}

static uint64_t hash_eq_params(const UsbEqShm *p, double sr) {
    uint64_t h = 14695981039346656037ULL;
    const uint8_t *sr_b = (const uint8_t *)&sr;
    for (size_t i = 0; i < sizeof(sr); i++) h = (h ^ sr_b[i]) * 1099511628211ULL;
    h = (h ^ (uint64_t)(unsigned)p->num_bands) * 1099511628211ULL;
    const uint8_t *bb = (const uint8_t *)p->bands;
    for (size_t i = 0; i < sizeof(p->bands); i++) h = (h ^ bb[i]) * 1099511628211ULL;
    return h;
}

float eq_compute_effective_preamp_db_sr(const UsbEqShm *p, double sample_rate) {
    if (!p) return 0.0f;
    if (!p->auto_preamp) {
        return clamp_f(p->preamp_db, -15.0f, 6.0f);
    }
    double sr = (sample_rate > 8000.0) ? sample_rate : 48000.0;

    static int      s_pre_valid = 0;
    static uint64_t s_pre_hash  = 0;
    static float    s_pre_val   = 0.0f;
    uint64_t h = hash_eq_params(p, sr);
    if (s_pre_valid && s_pre_hash == h) return s_pre_val;

    int nb = p->num_bands;
    if (nb < 0) nb = 0;
    if (nb > USBEQ_MAX_BANDS) nb = USBEQ_MAX_BANDS;
    BiquadCoeffs coeffs[USBEQ_MAX_BANDS];
    for (int i = 0; i < nb; i++) eq_calc_biquad(&p->bands[i], sr, &coeffs[i]);

    double max_db = 0.0;
    double f_hi = 20000.0;
    if (f_hi > 0.48 * sr) f_hi = 0.48 * sr;
    const int steps = 96;
    double log_min = log(20.0);
    double log_max = log(f_hi);
    for (int i = 0; i <= steps; i++) {
        double f = exp(log_min + (log_max - log_min) * ((double)i / (double)steps));
        double g = eval_coeffs_gain_db(coeffs, nb, f, sr);
        if (g > max_db) max_db = g;
    }
    double preamp = -max_db;
    if (preamp > 0.0) preamp = 0.0;
    if (preamp < -15.0) preamp = -15.0;
    s_pre_val = (float)preamp;
    s_pre_hash = h;
    s_pre_valid = 1;
    return s_pre_val;
}

float eq_compute_effective_preamp_db(const UsbEqShm *p) {
    return eq_compute_effective_preamp_db_sr(p, 48000.0);
}

double eq_eval_response_db(const UsbEqShm *p, double freq_hz, double sample_rate) {
    if (!p || !p->enabled) return 0.0;
    return eval_bands_gain_db(p, freq_hz, sample_rate) + (double)eq_compute_effective_preamp_db_sr(p, sample_rate);
}

static void fill_preset_gains(EqPreset *p, const char *id, const char *name,
                              int is_custom, const float gains[USBEQ_MAX_BANDS]) {
    memset(p, 0, sizeof(*p));
    snprintf(p->id, sizeof(p->id), "%s", id);
    snprintf(p->name, sizeof(p->name), "%s", name);
    p->is_custom = is_custom;
    p->eq_mode = EQ_MODE_GEQ;
    p->auto_preamp = 1;
    p->preamp_db = 0.0f;
    for (int i = 0; i < USBEQ_MAX_BANDS; i++) {
        p->bands[i].type = EQ_TYPE_PK;
        p->bands[i].enabled = 1;
        p->bands[i].freq_hz = USBEQ_DEFAULT_FREQS[i];
        p->bands[i].gain_db = gains ? gains[i] : 0.0f;
        p->bands[i].q = 1.414f;
    }
}

void eq_init_builtin_presets(EqPreset *presets, int *out_count) {
    /*                        31     62    125    250    500     1k     2k     4k     8k    16k */
    static const float G_FLAT[10]   = {  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f };
    static const float G_HARMAN[10] = {  4.5f,  5.5f,  2.5f, -2.0f, -0.5f,  0.5f,  3.0f,  4.0f,  1.0f,  2.5f };
    static const float G_BASS[10]   = {  7.5f,  8.5f,  5.5f,  1.5f, -1.5f, -2.0f, -0.5f,  0.5f,  1.5f,  1.5f };
    static const float G_VOCAL[10]  = { -4.5f, -4.0f, -2.5f,  0.0f,  2.0f,  4.5f,  5.5f,  3.0f, -3.5f,  2.0f };
    static const float G_RETRO[10]  = {  3.5f,  5.0f,  4.5f,  3.0f,  1.5f,  0.0f, -2.5f, -5.0f, -6.5f, -7.0f };
    static const float G_BRIGHT[10] = { -3.5f, -3.0f, -2.0f, -1.5f, -0.5f,  1.0f,  3.5f,  5.5f,  6.5f,  7.0f };
    static const float G_NIGHT[10]  = {  5.5f,  6.0f,  3.0f,  1.0f, -0.5f, -1.0f, -2.5f, -3.5f, -1.5f, -2.5f };

    fill_preset_gains(&presets[0], "flat",   "平直原声 (Flat)",         0, G_FLAT);
    fill_preset_gains(&presets[1], "harman", "哈曼目标 (Harman IEM)",   0, G_HARMAN);
    fill_preset_gains(&presets[2], "bass",   "低频增强 (Bass Boost)",   0, G_BASS);
    fill_preset_gains(&presets[3], "vocal",  "人声清晰 (Vocal / ASMR)", 0, G_VOCAL);
    fill_preset_gains(&presets[4], "retro",  "复古暖声 (Retro Warm)",   0, G_RETRO);
    fill_preset_gains(&presets[5], "bright", "通透解析 (Bright Detail)",0, G_BRIGHT);
    fill_preset_gains(&presets[6], "night",  "深夜轻听 (Late Night)",   0, G_NIGHT);

    for (int c = 0; c < USBEQ_CUSTOM_SLOTS; c++) {
        char id[32], name[48];
        snprintf(id, sizeof(id), "custom%d", c + 1);
        snprintf(name, sizeof(name), "自定义 %d", c + 1);
        fill_preset_gains(&presets[USBEQ_BUILTIN_PRESETS + c], id, name, 1, G_FLAT);
    }

    if (out_count) *out_count = USBEQ_MAX_PRESETS;
}

void eq_profile_default(EqProfile *p, int enabled_default) {
    if (!p) return;
    memset(p, 0, sizeof(*p));
    p->eq_enabled = enabled_default ? 1 : 0;
    snprintf(p->active_preset_id, sizeof(p->active_preset_id), "flat");
    p->eq_mode = EQ_MODE_GEQ;
    p->auto_preamp = 1;
    p->preamp_db = 0.0f;
    for (int i = 0; i < USBEQ_MAX_BANDS; i++) {
        p->bands[i].type = EQ_TYPE_PK;
        p->bands[i].enabled = 1;
        p->bands[i].freq_hz = USBEQ_DEFAULT_FREQS[i];
        p->bands[i].gain_db = 0.0f;
        p->bands[i].q = 1.414f;
    }
}

void eq_apply_preset_to_profile(const EqPreset *preset, EqProfile *dst) {
    if (!preset || !dst) return;
    snprintf(dst->active_preset_id, sizeof(dst->active_preset_id), "%s", preset->id);
    dst->eq_mode = preset->eq_mode;
    dst->auto_preamp = preset->auto_preamp;
    dst->preamp_db = preset->preamp_db;
    for (int i = 0; i < USBEQ_MAX_BANDS; i++) {
        dst->bands[i] = preset->bands[i];
    }
}

void eq_profile_to_shm(const EqProfile *p, UsbEqShm *shm) {
    memset(shm, 0, sizeof(*shm));
    shm->magic = USBEQ_MAGIC;
    shm->abi_ver = USBEQ_ABI_VER;
    if (!p) return;
    shm->enabled = p->eq_enabled ? 1 : 0;
    shm->eq_mode = p->eq_mode;
    shm->auto_preamp = p->auto_preamp ? 1 : 0;
    shm->num_bands = USBEQ_MAX_BANDS;
    shm->preamp_db = clamp_f(p->preamp_db, -15.0f, 6.0f);
    for (int i = 0; i < USBEQ_MAX_BANDS; i++) {
        shm->bands[i].type = p->bands[i].type;
        shm->bands[i].enabled = p->bands[i].enabled ? 1 : 0;
        shm->bands[i].freq_hz = clamp_f(p->bands[i].freq_hz, 20.0f, 20000.0f);
        shm->bands[i].gain_db = clamp_f(p->bands[i].gain_db, -12.0f, 12.0f);
        shm->bands[i].q = clamp_f(p->bands[i].q, 0.3f, 10.0f);
    }
    shm->sw_vol_active = 0;
    shm->sw_vol_gain = 1.0f;
}

void eq_settings_default(UsbAudioSettings *s) {
    memset(s, 0, sizeof(*s));
    s->vol_curve = VOL_CURVE_MATCH_SPEAKER;
    s->eq_enabled = 1;
    s->eq_install_on_boot = 1;
    snprintf(s->active_preset_id, sizeof(s->active_preset_id), "flat");
    s->eq_mode = EQ_MODE_GEQ;
    s->auto_preamp = 1;
    s->preamp_db = 0.0f;
    for (int i = 0; i < USBEQ_MAX_BANDS; i++) {
        s->bands[i].type = EQ_TYPE_PK;
        s->bands[i].enabled = 1;
        s->bands[i].freq_hz = USBEQ_DEFAULT_FREQS[i];
        s->bands[i].gain_db = 0.0f;
        s->bands[i].q = 1.414f;
    }
    /* Built-in audiocodec & Bluetooth A2DP EQ default to disabled/flat so stock sound is untouched until enabled */
    eq_profile_default(&s->builtin_eq, 0);
    eq_profile_default(&s->bt_eq, 0);
}

void eq_settings_get_profile(const UsbAudioSettings *s, int target, EqProfile *out) {
    if (!s || !out) return;
    if (target == EQ_TARGET_BUILTIN) {
        *out = s->builtin_eq;
        return;
    }
    if (target == EQ_TARGET_BLUETOOTH) {
        *out = s->bt_eq;
        return;
    }
    memset(out, 0, sizeof(*out));
    out->eq_enabled = s->eq_enabled ? 1 : 0;
    snprintf(out->active_preset_id, sizeof(out->active_preset_id), "%s", s->active_preset_id);
    out->eq_mode = s->eq_mode;
    out->auto_preamp = s->auto_preamp ? 1 : 0;
    out->preamp_db = s->preamp_db;
    memcpy(out->bands, s->bands, sizeof(out->bands));
}

void eq_settings_set_profile(UsbAudioSettings *s, int target, const EqProfile *src) {
    if (!s || !src) return;
    if (target == EQ_TARGET_BUILTIN) {
        s->builtin_eq = *src;
        return;
    }
    if (target == EQ_TARGET_BLUETOOTH) {
        s->bt_eq = *src;
        return;
    }
    s->eq_enabled = src->eq_enabled ? 1 : 0;
    snprintf(s->active_preset_id, sizeof(s->active_preset_id), "%s", src->active_preset_id);
    s->eq_mode = src->eq_mode;
    s->auto_preamp = src->auto_preamp ? 1 : 0;
    s->preamp_db = src->preamp_db;
    memcpy(s->bands, src->bands, sizeof(s->bands));
}

void eq_apply_preset_to_settings(const EqPreset *p, UsbAudioSettings *s) {
    if (!p || !s) return;
    snprintf(s->active_preset_id, sizeof(s->active_preset_id), "%s", p->id);
    s->eq_mode = p->eq_mode;
    s->auto_preamp = p->auto_preamp;
    s->preamp_db = p->preamp_db;
    for (int i = 0; i < USBEQ_MAX_BANDS; i++) {
        s->bands[i] = p->bands[i];
    }
}

void eq_settings_to_shm(const UsbAudioSettings *s, UsbEqShm *shm) {
    EqProfile p;
    eq_settings_get_profile(s, EQ_TARGET_USB, &p);
    eq_profile_to_shm(&p, shm);
}

static int open_shm_rw_path(const char *shm_path, UsbEqShm **out_map, int *out_fd) {
    if (!shm_path || !shm_path[0] || !out_map || !out_fd) return -1;
    int fd = open(shm_path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    (void)flock(fd, LOCK_EX);
    struct stat st;
    if (fstat(fd, &st) != 0 || (size_t)st.st_size != sizeof(UsbEqShm)) {
        if (ftruncate(fd, (off_t)sizeof(UsbEqShm)) != 0) {
            (void)flock(fd, LOCK_UN);
            close(fd);
            return -1;
        }
    }
    void *p = mmap(NULL, sizeof(UsbEqShm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) {
        (void)flock(fd, LOCK_UN);
        close(fd);
        return -1;
    }
    *out_map = (UsbEqShm *)p;
    *out_fd = fd;
    return 0;
}

int eq_shm_write_path(const char *shm_path, const UsbEqShm *src, int preserve_sw_vol) {
    UsbEqShm *dst = NULL;
    int fd = -1;
    if (!src || open_shm_rw_path(shm_path, &dst, &fd) != 0) return -1;

    int have_cur = (dst->magic == USBEQ_MAGIC && dst->abi_ver == USBEQ_ABI_VER);
    uint32_t seq_v = have_cur ? dst->version : 0u;
    if (seq_v & 1u) seq_v++;
    uint32_t odd_v = seq_v + 1u;
    if (odd_v == 0u) odd_v = 1u;
    uint32_t even_v = odd_v + 1u;

    int32_t  sw_act = src->sw_vol_active;
    float    sw_gain = src->sw_vol_gain;
    if (have_cur && preserve_sw_vol) {
        sw_act = dst->sw_vol_active;
        sw_gain = dst->sw_vol_gain;
    }

    __atomic_store_n(&dst->version, odd_v, __ATOMIC_RELEASE);
    dst->magic = USBEQ_MAGIC;
    dst->abi_ver = USBEQ_ABI_VER;
    dst->enabled = src->enabled;
    dst->eq_mode = src->eq_mode;
    dst->auto_preamp = src->auto_preamp;
    dst->num_bands = src->num_bands;
    dst->preamp_db = src->preamp_db;
    memcpy(dst->bands, src->bands, sizeof(dst->bands));
    dst->sw_vol_active = sw_act;
    dst->sw_vol_gain = sw_gain;
    __atomic_store_n(&dst->version, even_v, __ATOMIC_RELEASE);

    munmap(dst, sizeof(UsbEqShm));
    (void)flock(fd, LOCK_UN);
    close(fd);
    return 0;
}

int eq_shm_write(const UsbEqShm *src, int preserve_sw_vol) {
    return eq_shm_write_path(USBEQ_SHM_PATH, src, preserve_sw_vol);
}

int eq_shm_write_builtin(const UsbEqShm *src) {
    if (!src) return -1;
    UsbEqShm clean = *src;
    clean.sw_vol_active = 0;
    clean.sw_vol_gain = 1.0f;
    return eq_shm_write_path(USBEQ_BUILTIN_SHM_PATH, &clean, 0);
}

int eq_shm_write_bt(const UsbEqShm *src) {
    if (!src) return -1;
    UsbEqShm clean = *src;
    clean.sw_vol_active = 0;
    clean.sw_vol_gain = 1.0f;
    return eq_shm_write_path(USBEQ_BT_SHM_PATH, &clean, 0);
}

int eq_shm_set_sw_vol(int active, float gain) {
    UsbEqShm *dst = NULL;
    int fd = -1;
    if (open_shm_rw_path(USBEQ_SHM_PATH, &dst, &fd) != 0) return -1;
    if (dst->magic != USBEQ_MAGIC || dst->abi_ver != USBEQ_ABI_VER) {
        UsbAudioSettings def;
        UsbEqShm tmp;
        eq_settings_default(&def);
        eq_settings_to_shm(&def, &tmp);
        memcpy(dst, &tmp, sizeof(UsbEqShm));
    }
    float g = clamp_f(gain, 0.0f, 1.0f);
    if (dst->sw_vol_active == (active ? 1 : 0) && fabsf(dst->sw_vol_gain - g) < 1e-4f) {
        munmap(dst, sizeof(UsbEqShm));
        (void)flock(fd, LOCK_UN);
        close(fd);
        return 0;
    }
    uint32_t seq_v = dst->version;
    if (seq_v & 1u) seq_v++;
    uint32_t odd_v = seq_v + 1u;
    if (odd_v == 0u) odd_v = 1u;
    uint32_t even_v = odd_v + 1u;
    __atomic_store_n(&dst->version, odd_v, __ATOMIC_RELEASE);
    dst->sw_vol_active = active ? 1 : 0;
    dst->sw_vol_gain = g;
    __atomic_store_n(&dst->version, even_v, __ATOMIC_RELEASE);
    munmap(dst, sizeof(UsbEqShm));
    (void)flock(fd, LOCK_UN);
    close(fd);
    return 0;
}

static char *read_whole_file(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz <= 0 || sz > 1024 * 1024) { fclose(fp); return NULL; }
    rewind(fp);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(fp); return NULL; }
    size_t n = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[n] = '\0';
    return buf;
}

static int write_file_atomic(const char *path, const char *data) {
    if (!path || !path[0] || !data) return -1;
    static unsigned s_eq_tmp_seq = 0;
    unsigned seq = __sync_fetch_and_add(&s_eq_tmp_seq, 1u);
    char tmp[320];
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld.%u", path, (long)getpid(), seq);
    FILE *fp = fopen(tmp, "wb");
    if (!fp) return -1;
    fputs(data, fp);
    return bi_file_commit(fp, tmp, path);
}

static void bands_from_json(const cJSON *arr, UsbEqBand *bands) {
    if (!cJSON_IsArray(arr)) return;
    int n = cJSON_GetArraySize(arr);
    if (n > USBEQ_MAX_BANDS) n = USBEQ_MAX_BANDS;
    for (int i = 0; i < n; i++) {
        cJSON *el = cJSON_GetArrayItem(arr, i);
        if (!cJSON_IsObject(el)) continue;
        cJSON *t = cJSON_GetObjectItemCaseSensitive(el, "type");
        cJSON *en = cJSON_GetObjectItemCaseSensitive(el, "enabled");
        cJSON *f = cJSON_GetObjectItemCaseSensitive(el, "freq");
        cJSON *g = cJSON_GetObjectItemCaseSensitive(el, "gain");
        cJSON *q = cJSON_GetObjectItemCaseSensitive(el, "q");
        if (cJSON_IsNumber(t)) bands[i].type = (int32_t)clamp_d(t->valuedouble, 0, 2);
        if (cJSON_IsBool(en)) bands[i].enabled = cJSON_IsTrue(en) ? 1 : 0;
        else if (cJSON_IsNumber(en)) bands[i].enabled = en->valueint ? 1 : 0;
        if (cJSON_IsNumber(f)) bands[i].freq_hz = clamp_f((float)f->valuedouble, 20.0f, 20000.0f);
        if (cJSON_IsNumber(g)) bands[i].gain_db = clamp_f((float)g->valuedouble, -12.0f, 12.0f);
        if (cJSON_IsNumber(q)) bands[i].q = clamp_f((float)q->valuedouble, 0.3f, 10.0f);
    }
}

static cJSON *bands_to_json(const UsbEqBand *bands) {
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < USBEQ_MAX_BANDS; i++) {
        cJSON *el = cJSON_CreateObject();
        cJSON_AddNumberToObject(el, "type", bands[i].type);
        cJSON_AddBoolToObject(el, "enabled", bands[i].enabled ? 1 : 0);
        cJSON_AddNumberToObject(el, "freq", (double)bands[i].freq_hz);
        cJSON_AddNumberToObject(el, "gain", (double)bands[i].gain_db);
        cJSON_AddNumberToObject(el, "q", (double)bands[i].q);
        cJSON_AddItemToArray(arr, el);
    }
    return arr;
}

int eq_load_settings_json(const char *path, UsbAudioSettings *s) {
    if (!s) return -1;
    eq_settings_default(s);
    if (!path || !path[0]) return -1;
    char *txt = read_whole_file(path);
    if (!txt) return -1;
    cJSON *root = cJSON_Parse(txt);
    free(txt);
    if (!root) return -1;

    cJSON *v;
    v = cJSON_GetObjectItemCaseSensitive(root, "vol_curve");
    if (cJSON_IsNumber(v)) s->vol_curve = (int)clamp_d(v->valuedouble, 0, VOL_CURVE_COUNT - 1);
    v = cJSON_GetObjectItemCaseSensitive(root, "eq_enabled");
    if (cJSON_IsBool(v)) s->eq_enabled = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) s->eq_enabled = v->valueint ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "eq_install_on_boot");
    if (cJSON_IsBool(v)) s->eq_install_on_boot = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) s->eq_install_on_boot = v->valueint ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "active_preset_id");
    if (cJSON_IsString(v) && v->valuestring) {
        snprintf(s->active_preset_id, sizeof(s->active_preset_id), "%s", v->valuestring);
    }
    v = cJSON_GetObjectItemCaseSensitive(root, "eq_mode");
    if (cJSON_IsNumber(v)) s->eq_mode = v->valueint ? EQ_MODE_PEQ : EQ_MODE_GEQ;
    v = cJSON_GetObjectItemCaseSensitive(root, "auto_preamp");
    if (cJSON_IsBool(v)) s->auto_preamp = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) s->auto_preamp = v->valueint ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "preamp_db");
    if (cJSON_IsNumber(v)) s->preamp_db = clamp_f((float)v->valuedouble, -15.0f, 6.0f);

    bands_from_json(cJSON_GetObjectItemCaseSensitive(root, "bands"), s->bands);

    /* Device-bound built-in audiocodec EQ profile (independent from USB DAC EQ) */
    cJSON *bi = cJSON_GetObjectItemCaseSensitive(root, "builtin_eq");
    if (cJSON_IsObject(bi)) {
        v = cJSON_GetObjectItemCaseSensitive(bi, "eq_enabled");
        if (cJSON_IsBool(v)) s->builtin_eq.eq_enabled = cJSON_IsTrue(v) ? 1 : 0;
        else if (cJSON_IsNumber(v)) s->builtin_eq.eq_enabled = v->valueint ? 1 : 0;
        v = cJSON_GetObjectItemCaseSensitive(bi, "active_preset_id");
        if (cJSON_IsString(v) && v->valuestring) {
            snprintf(s->builtin_eq.active_preset_id, sizeof(s->builtin_eq.active_preset_id), "%s", v->valuestring);
        }
        v = cJSON_GetObjectItemCaseSensitive(bi, "eq_mode");
        if (cJSON_IsNumber(v)) s->builtin_eq.eq_mode = v->valueint ? EQ_MODE_PEQ : EQ_MODE_GEQ;
        v = cJSON_GetObjectItemCaseSensitive(bi, "auto_preamp");
        if (cJSON_IsBool(v)) s->builtin_eq.auto_preamp = cJSON_IsTrue(v) ? 1 : 0;
        else if (cJSON_IsNumber(v)) s->builtin_eq.auto_preamp = v->valueint ? 1 : 0;
        v = cJSON_GetObjectItemCaseSensitive(bi, "preamp_db");
        if (cJSON_IsNumber(v)) s->builtin_eq.preamp_db = clamp_f((float)v->valuedouble, -15.0f, 6.0f);
        bands_from_json(cJSON_GetObjectItemCaseSensitive(bi, "bands"), s->builtin_eq.bands);
    }

    cJSON *bt = cJSON_GetObjectItemCaseSensitive(root, "bt_eq");
    if (cJSON_IsObject(bt)) {
        v = cJSON_GetObjectItemCaseSensitive(bt, "eq_enabled");
        if (cJSON_IsBool(v)) s->bt_eq.eq_enabled = cJSON_IsTrue(v) ? 1 : 0;
        else if (cJSON_IsNumber(v)) s->bt_eq.eq_enabled = v->valueint ? 1 : 0;
        v = cJSON_GetObjectItemCaseSensitive(bt, "active_preset_id");
        if (cJSON_IsString(v) && v->valuestring) {
            snprintf(s->bt_eq.active_preset_id, sizeof(s->bt_eq.active_preset_id), "%s", v->valuestring);
        }
        v = cJSON_GetObjectItemCaseSensitive(bt, "eq_mode");
        if (cJSON_IsNumber(v)) s->bt_eq.eq_mode = v->valueint ? EQ_MODE_PEQ : EQ_MODE_GEQ;
        v = cJSON_GetObjectItemCaseSensitive(bt, "auto_preamp");
        if (cJSON_IsBool(v)) s->bt_eq.auto_preamp = cJSON_IsTrue(v) ? 1 : 0;
        else if (cJSON_IsNumber(v)) s->bt_eq.auto_preamp = v->valueint ? 1 : 0;
        v = cJSON_GetObjectItemCaseSensitive(bt, "preamp_db");
        if (cJSON_IsNumber(v)) s->bt_eq.preamp_db = clamp_f((float)v->valuedouble, -15.0f, 6.0f);
        bands_from_json(cJSON_GetObjectItemCaseSensitive(bt, "bands"), s->bt_eq.bands);
    }

    cJSON_Delete(root);
    return 0;
}

int eq_save_settings_json(const char *path, const UsbAudioSettings *s) {
    if (!path || !path[0] || !s) return -1;
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "vol_curve", s->vol_curve);
    cJSON_AddBoolToObject(root, "eq_enabled", s->eq_enabled ? 1 : 0);
    cJSON_AddBoolToObject(root, "eq_install_on_boot", s->eq_install_on_boot ? 1 : 0);
    cJSON_AddStringToObject(root, "active_preset_id", s->active_preset_id);
    cJSON_AddNumberToObject(root, "eq_mode", s->eq_mode);
    cJSON_AddBoolToObject(root, "auto_preamp", s->auto_preamp ? 1 : 0);
    cJSON_AddNumberToObject(root, "preamp_db", (double)s->preamp_db);
    cJSON_AddItemToObject(root, "bands", bands_to_json(s->bands));

    cJSON *bi = cJSON_CreateObject();
    cJSON_AddBoolToObject(bi, "eq_enabled", s->builtin_eq.eq_enabled ? 1 : 0);
    cJSON_AddStringToObject(bi, "active_preset_id", s->builtin_eq.active_preset_id);
    cJSON_AddNumberToObject(bi, "eq_mode", s->builtin_eq.eq_mode);
    cJSON_AddBoolToObject(bi, "auto_preamp", s->builtin_eq.auto_preamp ? 1 : 0);
    cJSON_AddNumberToObject(bi, "preamp_db", (double)s->builtin_eq.preamp_db);
    cJSON_AddItemToObject(bi, "bands", bands_to_json(s->builtin_eq.bands));
    cJSON_AddItemToObject(root, "builtin_eq", bi);

    cJSON *bt = cJSON_CreateObject();
    cJSON_AddBoolToObject(bt, "eq_enabled", s->bt_eq.eq_enabled ? 1 : 0);
    cJSON_AddStringToObject(bt, "active_preset_id", s->bt_eq.active_preset_id);
    cJSON_AddNumberToObject(bt, "eq_mode", s->bt_eq.eq_mode);
    cJSON_AddBoolToObject(bt, "auto_preamp", s->bt_eq.auto_preamp ? 1 : 0);
    cJSON_AddNumberToObject(bt, "preamp_db", (double)s->bt_eq.preamp_db);
    cJSON_AddItemToObject(bt, "bands", bands_to_json(s->bt_eq.bands));
    cJSON_AddItemToObject(root, "bt_eq", bt);

    char *out = cJSON_Print(root);
    cJSON_Delete(root);
    if (!out) return -1;
    int rc = write_file_atomic(path, out);
    free(out);
    return rc;
}

int eq_load_presets_json(const char *path, EqPreset *presets, int max_presets) {
    int count = 0;
    if (!presets || max_presets < USBEQ_MAX_PRESETS) return -1;
    eq_init_builtin_presets(presets, &count);

    char *txt = read_whole_file(path);
    if (!txt) return count;
    cJSON *root = cJSON_Parse(txt);
    free(txt);
    if (!root) return count;

    cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "custom_presets");
    if (cJSON_IsArray(arr)) {
        int n = cJSON_GetArraySize(arr);
        for (int i = 0; i < n; i++) {
            cJSON *item = cJSON_GetArrayItem(arr, i);
            if (!cJSON_IsObject(item)) continue;
            cJSON *id = cJSON_GetObjectItemCaseSensitive(item, "id");
            if (!cJSON_IsString(id) || !id->valuestring) continue;
            for (int k = USBEQ_BUILTIN_PRESETS; k < count; k++) {
                if (strcmp(presets[k].id, id->valuestring) == 0) {
                    cJSON *nm = cJSON_GetObjectItemCaseSensitive(item, "name");
                    cJSON *md = cJSON_GetObjectItemCaseSensitive(item, "eq_mode");
                    cJSON *ap = cJSON_GetObjectItemCaseSensitive(item, "auto_preamp");
                    cJSON *pa = cJSON_GetObjectItemCaseSensitive(item, "preamp_db");
                    if (cJSON_IsString(nm) && nm->valuestring && nm->valuestring[0]) {
                        snprintf(presets[k].name, sizeof(presets[k].name), "%s", nm->valuestring);
                    }
                    if (cJSON_IsNumber(md)) presets[k].eq_mode = md->valueint ? EQ_MODE_PEQ : EQ_MODE_GEQ;
                    if (cJSON_IsBool(ap)) presets[k].auto_preamp = cJSON_IsTrue(ap) ? 1 : 0;
                    else if (cJSON_IsNumber(ap)) presets[k].auto_preamp = ap->valueint ? 1 : 0;
                    if (cJSON_IsNumber(pa)) presets[k].preamp_db = clamp_f((float)pa->valuedouble, -15.0f, 6.0f);
                    bands_from_json(cJSON_GetObjectItemCaseSensitive(item, "bands"), presets[k].bands);
                    break;
                }
            }
        }
    }
    cJSON_Delete(root);
    return count;
}

int eq_save_presets_json(const char *path, const EqPreset *presets, int count) {
    if (!path || !path[0] || !presets || count < 0) return -1;
    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < count; i++) {
        if (!presets[i].is_custom) continue;
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "id", presets[i].id);
        cJSON_AddStringToObject(item, "name", presets[i].name);
        cJSON_AddNumberToObject(item, "eq_mode", presets[i].eq_mode);
        cJSON_AddBoolToObject(item, "auto_preamp", presets[i].auto_preamp ? 1 : 0);
        cJSON_AddNumberToObject(item, "preamp_db", (double)presets[i].preamp_db);
        cJSON_AddItemToObject(item, "bands", bands_to_json(presets[i].bands));
        cJSON_AddItemToArray(arr, item);
    }
    cJSON_AddItemToObject(root, "custom_presets", arr);
    char *out = cJSON_Print(root);
    cJSON_Delete(root);
    if (!out) return -1;
    int rc = write_file_atomic(path, out);
    free(out);
    return rc;
}
