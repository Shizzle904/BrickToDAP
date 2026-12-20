#ifndef EQ_COMMON_H
#define EQ_COMMON_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define USBEQ_SHM_PATH         "/tmp/usbeq_params.bin"
#define USBEQ_BUILTIN_SHM_PATH "/tmp/usbeq_builtin_params.bin"
#define USBEQ_BT_SHM_PATH      "/tmp/usbeq_bt_params.bin"
#define USBEQ_STATE_PATH       "/tmp/usbaudio_state.json"
#define USBEQ_DAEMON_PID      "/tmp/usbaudio_daemon.pid"
#define USBEQ_DAEMON_LOG      "/tmp/usbaudio_daemon.log"
#define USBEQ_RELOAD_FLAG     "/tmp/usbaudio_reload"
#define USBEQ_PLUGIN_DST      "/usr/lib/alsa-lib/libasound_module_pcm_usbeq.so"
#define USBEQ_BOOT_FILE       "/mnt/SDCARD/System/starts/usbaudio_boot.sh"
#define USBEQ_BOOT_DIR        "/mnt/SDCARD/System/starts"

#define USBEQ_MAGIC           0x55534245u /* "USBE" */
#define USBEQ_ABI_VER         1u
#define USBEQ_MAX_BANDS       10
#define USBEQ_BUILTIN_PRESETS 7
#define USBEQ_CUSTOM_SLOTS    4
#define USBEQ_MAX_PRESETS     (USBEQ_BUILTIN_PRESETS + USBEQ_CUSTOM_SLOTS)

enum {
    EQ_TYPE_PK = 0, /* Peaking EQ */
    EQ_TYPE_LS = 1, /* Low Shelf */
    EQ_TYPE_HS = 2  /* High Shelf */
};

enum {
    EQ_MODE_GEQ = 0,
    EQ_MODE_PEQ = 1
};

enum {
    VOL_CURVE_MATCH_SPEAKER = 0, /* -45 dB .. 0 dB */
    VOL_CURVE_FULL_DB       = 1, /* DAC full dB range */
    VOL_CURVE_LINEAR        = 2, /* Linear hardware % */
    VOL_CURVE_COUNT         = 3
};

typedef struct {
    int32_t type;      /* EQ_TYPE_PK / LS / HS */
    int32_t enabled;   /* 0 or 1 */
    float   freq_hz;   /* 20.0 .. 20000.0 */
    float   gain_db;   /* -12.0 .. +12.0 */
    float   q;         /* 0.3 .. 10.0 */
} UsbEqBand;

typedef struct {
    uint32_t  magic;
    uint32_t  abi_ver;
    uint32_t  version;
    int32_t   enabled;
    int32_t   eq_mode;
    int32_t   auto_preamp;
    int32_t   num_bands;
    float     preamp_db;
    UsbEqBand bands[USBEQ_MAX_BANDS];
    int32_t   sw_vol_active; /* 1 if card 1 has no hardware mixer */
    float     sw_vol_gain;   /* linear multiplier 0.0 .. 1.0 */
} UsbEqShm;

typedef struct {
    char      id[32];
    char      name[48];
    int       is_custom;
    int       eq_mode;
    int       auto_preamp;
    float     preamp_db;
    UsbEqBand bands[USBEQ_MAX_BANDS];
} EqPreset;

enum {
    EQ_TARGET_USB       = 0,
    EQ_TARGET_BUILTIN   = 1,
    EQ_TARGET_BLUETOOTH = 2,
    EQ_TARGET_COUNT     = 3
};

typedef struct {
    int       eq_enabled;
    char      active_preset_id[32];
    int       eq_mode;
    int       auto_preamp;
    float     preamp_db;
    UsbEqBand bands[USBEQ_MAX_BANDS];
} EqProfile;

typedef struct {
    int       vol_curve;
    int       eq_enabled;
    int       eq_install_on_boot;
    char      active_preset_id[32];
    int       eq_mode;
    int       auto_preamp;
    float     preamp_db;
    UsbEqBand bands[USBEQ_MAX_BANDS];
    EqProfile builtin_eq;
    EqProfile bt_eq;
} UsbAudioSettings;

typedef struct {
    double b0, b1, b2;
    double a1, a2; /* normalized: a0 == 1.0 */
} BiquadCoeffs;

extern const float USBEQ_DEFAULT_FREQS[USBEQ_MAX_BANDS];

void   eq_calc_biquad(const UsbEqBand *band, double sample_rate, BiquadCoeffs *out);
double eq_eval_response_db(const UsbEqShm *p, double freq_hz, double sample_rate);
float  eq_compute_effective_preamp_db_sr(const UsbEqShm *p, double sample_rate);
float  eq_compute_effective_preamp_db(const UsbEqShm *p);

void   eq_init_builtin_presets(EqPreset *presets, int *out_count);
void   eq_profile_default(EqProfile *p, int enabled_default);
void   eq_apply_preset_to_profile(const EqPreset *preset, EqProfile *dst);
void   eq_profile_to_shm(const EqProfile *p, UsbEqShm *shm);
void   eq_settings_default(UsbAudioSettings *s);
void   eq_apply_preset_to_settings(const EqPreset *p, UsbAudioSettings *s);
void   eq_settings_to_shm(const UsbAudioSettings *s, UsbEqShm *shm);
void   eq_settings_get_profile(const UsbAudioSettings *s, int target, EqProfile *out);
void   eq_settings_set_profile(UsbAudioSettings *s, int target, const EqProfile *src);

int    eq_shm_write_path(const char *shm_path, const UsbEqShm *src, int preserve_sw_vol);
int    eq_shm_write(const UsbEqShm *src, int preserve_sw_vol);
int    eq_shm_write_builtin(const UsbEqShm *src);
int    eq_shm_write_bt(const UsbEqShm *src);
int    eq_shm_set_sw_vol(int active, float gain);

int    eq_load_settings_json(const char *path, UsbAudioSettings *s);
int    eq_save_settings_json(const char *path, const UsbAudioSettings *s);
int    eq_load_presets_json(const char *path, EqPreset *presets, int max_presets);
int    eq_save_presets_json(const char *path, const EqPreset *presets, int count);

const char *eq_type_short_name(int type);
const char *vol_curve_label(int curve);

#ifdef __cplusplus
}
#endif

#endif /* EQ_COMMON_H */
