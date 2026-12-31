#ifndef BRICK_PLATFORM_H
#define BRICK_PLATFORM_H

/*
 * libbrick_platform — Hardware & OS Abstraction Layer for TrimUI Brick (TG3040 / Allwinner A133P)
 *
 * Design invariants:
 * - ZERO <SDL.h> dependency in this public header (only forward-declared struct SDL_Renderer).
 * - Direct non-blocking /dev/input/js0 input (SDL_INIT_JOYSTICK is strictly forbidden).
 * - Safe screen-off via /dev/disp ioctl (0x103 / 0x102); never writes /sys/class/graphics/fb0/blank.
 * - Exclusive power key handling via EVIOCGRAB on axp2202-pek (< 1.5s screen-off, >= 1.5s poweroff prompt).
 * - Hard-clamped tcs4838 undervolting guardrails & AXP2202 OTG 900 mA / charger interlocks.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct SDL_Renderer;

/* =========================================================================
 * 1. Initialization, Lifecycle & System Helpers (bp_sys.c)
 * ========================================================================= */

enum {
    BP_INIT_NONE     = 0,
    BP_INIT_INPUT    = 1u << 0, /* Open /dev/input/js0 & load input config */
    BP_INIT_POWERKEY = 1u << 1, /* Grab axp2202-pek (EVIOCGRAB) */
    BP_INIT_DISPLAY  = 1u << 2, /* Backup initial /dev/disp brightness */
    BP_INIT_PMIC     = 1u << 3, /* Init AXP2202 & tcs4838 backup state */
    BP_INIT_LED      = 1u << 4, /* Init 14-LED controller (does not force-claim unless requested) */
    BP_INIT_SIGNALS  = 1u << 5, /* Ignore SIGPIPE & install async-safe crash handler */
    BP_INIT_ALL_UI   = BP_INIT_INPUT | BP_INIT_POWERKEY | BP_INIT_DISPLAY | BP_INIT_SIGNALS,
    BP_INIT_DAEMON   = BP_INIT_PMIC | BP_INIT_SIGNALS
};

typedef struct {
    int  bat_pct;       /* 0..100 */
    int  charging;      /* 1 if Charging / Full on USB */
    int  usb_online;    /* 1 if external USB power detected */
    int  wifi_up;       /* 1 if wl* operstate == up */
    int  wifi_blocked;  /* 1 if rfkill soft-blocked */
    int  bt_up;         /* 1 if hci0 present */
    int  clock_12h;     /* 1 if 12h display mode */
    char clock_str[16]; /* Formatted HH:MM */
} BpSysStatus;

int      bp_init(uint32_t flags);
void     bp_shutdown(void);
void     bp_install_signal_handlers(void);
uint32_t bp_now_ms(void);
void     bp_sleep_ms(long ms);
int      bp_pid_is_alive(int pid, const char *expected_substr);

void bp_poll_sys_status(BpSysStatus *out);
int  bp_wifi_is_connected(void);
void bp_wifi_set_blocked(int blocked);
int  bp_wifi_is_blocked(void);
void bp_system_poweroff(void);
void bp_system_reboot(void);
int  bp_system_deep_sleep(void);

/* Foreground / background handoff (releases/reacquires powerkey, display, optional LEDs) */
void bp_fg_enter(void);
void bp_fg_leave(void);

/* =========================================================================
 * 2. Direct /dev/input/js0 Input & Configurable FN/F1/F2 (bp_input.c)
 * ========================================================================= */

typedef enum {
    BP_BTN_UP = 0,
    BP_BTN_DOWN,
    BP_BTN_LEFT,
    BP_BTN_RIGHT,
    BP_BTN_A,       /* js0 btn 1 */
    BP_BTN_B,       /* js0 btn 0 */
    BP_BTN_X,       /* js0 btn 3 */
    BP_BTN_Y,       /* js0 btn 2 */
    BP_BTN_L1,      /* js0 btn 4 */
    BP_BTN_R1,      /* js0 btn 5 */
    BP_BTN_L2,      /* js0 axis 2 > 16000 */
    BP_BTN_R2,      /* js0 axis 5 > 16000 */
    BP_BTN_SELECT,  /* js0 btn 6 */
    BP_BTN_START,   /* js0 btn 7 */
    BP_BTN_MENU,    /* js0 btn 8 */
    BP_BTN_F1,      /* Auxiliary front key F1 */
    BP_BTN_F2,      /* Auxiliary front key F2 */
    BP_BTN_FN,      /* Physical FN toggle switch */
    BP_BTN_COUNT
} BpButton;

/* Holding a direction key repeats it at the same pace in every app. */
#define BP_REPEAT_DELAY_MS 260u
#define BP_REPEAT_STEP_MS  65u

typedef enum {
    BP_EV_NONE = 0,
    BP_EV_PRESS,
    BP_EV_RELEASE,
    BP_EV_DIR_PRESS,
    BP_EV_DIR_RELEASE,
    BP_EV_FN_CHANGED,   /* value: 1 = FN ON, 0 = FN OFF */
    BP_EV_QUIT,
    BP_EV_MENU_START     /* START pressed while MENU is held (the sound panel chord) */
} BpInputEventKind;

typedef struct {
    BpInputEventKind kind;
    BpButton         btn;
    int              value;
} BpInputEvent;

/* Background global hotkeys. MENU + SELECT is also the stock OSD's shortcut: act on it only
 * while brick_osd has that OSD frozen. */
typedef enum {
    BP_HK_NONE = 0,
    BP_HK_OVERLAY_MENU /* MENU + SELECT */
} BpBgHotkey;

/* Decision A3: FN toggle switch & F1/F2 user-configurable actions */
typedef enum {
    BP_FN_HOLD = 0,     /* Lock input keys (DAP Hold switch) */
    BP_FN_SCREEN_OFF,   /* Toggle Dim Mode (low brightness + dim overlay / in-app dim mode) */
    BP_FN_BOTH,         /* Dim Mode + Hold lock together (Default) */
    BP_FN_NONE,         /* Disabled / passive state only */
    BP_FN_BLANK,        /* Screen off while ON (playback continues), wake when OFF */
    BP_FN_BLANK_HOLD,   /* Classic DAP hold: screen off + keys locked */
    BP_FN_PAUSE,        /* Pause the active player while ON, resume (if FN paused it) when OFF */
    BP_FN_ACTION_COUNT
} BpFnAction;

/* What an FN action does; every app's FN handler applies these the same way */
int bp_fn_action_holds(BpFnAction a);  /* Lock keys */
int bp_fn_action_dims(BpFnAction a);   /* Dim mode */
int bp_fn_action_blanks(BpFnAction a); /* Panel off */
int bp_fn_action_pauses(BpFnAction a); /* Pause / resume playback (bi_fn_pause_apply) */

typedef enum {
    BP_QK_NONE = 0,
    BP_QK_BRIGHTNESS_CYCLE, /* Default for F1 */
    BP_QK_ROUTE_CYCLE,
    BP_QK_DIM_TOGGLE,
    BP_QK_SKIN_CYCLE,       /* Cycle installed UI themes */
    BP_QK_PALETTE_CYCLE,    /* Cycle global colour palettes */
    BP_QK_PLAY_TOGGLE,      /* Play / pause the active player */
    BP_QK_NEXT_TRACK,
    BP_QK_PREV_TRACK,
    BP_QK_SCREEN_OFF,       /* Panel off, playback continues */
    BP_QK_RESUME_PLAYER,    /* Desktop: jump back into the playing app */
    BP_QK_QUICK_MENU,       /* Desktop: open the quick menu */
    BP_QK_MTP_TOGGLE,       /* Desktop: USB music transfer on/off */
    BP_QK_CUSTOM,
    BP_QK_ACTION_COUNT
} BpQuickKeyAction;

typedef struct {
    BpFnAction       fn_action;
    BpQuickKeyAction f1_action;
    BpQuickKeyAction f2_action;
} BpInputConfig;

void bp_input_config_default(BpInputConfig *cfg);
int  bp_input_config_load(const char *path, BpInputConfig *cfg);
int  bp_input_config_save(const char *path, const BpInputConfig *cfg);
void bp_input_set_config(const BpInputConfig *cfg);
void bp_input_get_config(BpInputConfig *out);

int  bp_js0_open(void);
void bp_js0_close(void);
void bp_js0_drain(void);
int  bp_js0_poll_fg(BpInputEvent *out, int max_ev);
/* For apps that read js0 themselves: 1 if this F1/F2 press was the brightness key (and was done,
 * or swallowed because the screen is dimmed / off or the keys are locked).
 * bp_js0_poll_fg() already does this, so its callers never see that press. */
int  bp_quick_key_brightness(BpButton btn);
#define BP_QK_SUPPRESS_F1 (1u << 0)
#define BP_QK_SUPPRESS_F2 (1u << 1)
void bp_input_set_qk_suppress(unsigned int mask);
/* Holding the brightness key keeps stepping (no other F1/F2 action repeats). Does the step when
 * one is due and returns the ms until the next, or -1. bp_js0_poll_fg() and
 * bp_input_wait_timeout() already take care of it for their callers. */
int  bp_quick_key_repeat(void);
int  bp_input_wait_timeout(int timeout_ms);
int  bp_js0_get_fd(void);
BpBgHotkey bp_js0_poll_bg_hotkey(void);

int  bp_input_fn_state(void); /* 1 if physical FN switch is active, 0 otherwise */
int  bp_input_fn_poll(int *out_state); /* Returns 1 if changed (with *out_state=0/1), 0 if unchanged, -1 if unavailable */
int  bp_input_is_hold_active(void);
void bp_input_set_hold(int active);

/* Exclusive evdev grab on TRIMUI Player1 for DE2 hardware overlay menu */
int  bp_overlay_grab_start(void);
void bp_overlay_grab_stop(void);
int  bp_overlay_poll(BpInputEvent *out, int max_ev, int *out_combo_close);
int  bp_overlay_poll_wait(BpInputEvent *out, int max_ev, int *out_combo_close, int timeout_ms);

/* Decision A4: Non-blocking 500ms boot escape check (L2 + R2 > 16000) */
int  bp_boot_check_l2_r2_held(int timeout_ms);

/* =========================================================================
 * 3. Display, Safe Screen-Off & Power Key (bp_disp_power.c)
 * ========================================================================= */

typedef enum {
    BP_PWRKEY_NONE = 0,
    BP_PWRKEY_SHORT_PRESS, /* < 1.5s: safe /dev/disp screen-off / wake */
    BP_PWRKEY_LONG_PRESS   /* >= 1.5s: wake screen & open poweroff confirm modal */
} BpPowerKeyEvent;

int  bp_disp_get_brightness(void);
int  bp_disp_set_brightness(int val);
/* User-facing brightness levels, spaced by eye over the whole 1..255 backlight range */
#define BP_BL_LEVELS 14
int  bp_bl_level_value(int level);      /* level 0..BP_BL_LEVELS-1 -> raw backlight */
int  bp_bl_level_index(int raw);        /* nearest level */
/* An explicit choice by the user: screen wake-up gives it back even when it is very low */
int  bp_disp_set_user_brightness(int raw);
/* One level up or down (turns around at both ends) and show the system OSD bar */
int  bp_disp_cycle_brightness(void);
void bp_disp_restore_brightness(void);

void bp_screen_off(struct SDL_Renderer *ren_nullable);
void bp_screen_wake(void);
int  bp_is_screen_off(void);

void bp_dim_set(int enabled, int dim_brightness, int overlay_alpha);
int  bp_dim_is_active(void);
int  bp_dim_overlay_alpha(void);

int  bp_powerkey_grab_start(void);
void bp_powerkey_grab_stop(void);
int  bp_powerkey_is_grabbed(void);
BpPowerKeyEvent bp_powerkey_poll(uint32_t now_ms);
void bp_powerkey_drain(void);
int  bp_powerkey_is_down(void);   /* 1 while a press is pending its short/long decision */
int  bp_powerkey_get_fd(void);    /* For poll(); -1 when not grabbed */

/* Ref-counted /tmp/stay_awake & /tmp/stay_alive against Stock S3 sleep */
void bp_keep_awake_acquire(const char *owner_tag);
void bp_keep_awake_release(const char *owner_tag);
int  bp_keep_awake_is_active(void);

/* Idle auto-sleep ($BRICK_CONFIG_DIR/idle.conf), applied by the brick_idle daemon (bp_idle_conf.c) */
#define BP_IDLE_DEFAULT_DIM_MIN   5
#define BP_IDLE_DEFAULT_SLEEP_MIN 10

typedef struct {
    int takeover;   /* 0 = leave the stock idle timer (keymon) in charge */
    int dim_min;    /* minutes without input before the screen dims; 0 = never */
    int sleep_min;  /* further minutes before deep sleep; 0 = never */
} BpIdleConfig;

void bp_idle_config_load(BpIdleConfig *cfg);            /* defaults when the file is missing */
int  bp_idle_config_save(const BpIdleConfig *cfg);

/* =========================================================================
 * 4. PMIC (AXP2202), CPU DVFS, tcs4838 UV & GPU Read-Only (bp_pmic_cpu.c)
 * ========================================================================= */

#define BP_PMIC_HIST_CAP 180

typedef enum {
    BP_THERMAL_STOCK = 0,  /* 58C / 63C (90C critical untouched) */
    BP_THERMAL_RELAXED,    /* 68C / 75C (90C critical untouched) */
    BP_THERMAL_AGGRESSIVE, /* 75C / 82C (90C critical untouched) */
    BP_THERMAL_COUNT
} BpThermalMode;

typedef enum {
    BP_UV_OFF = 0,          /* 关闭 (0 mV) */
    BP_UV_CONSERVATIVE,     /* 保守降压 (-25 ~ -62.5 mV) */
    BP_UV_RECOMMENDED,      /* 推荐稳压 (-50 ~ -100 mV) */
    BP_UV_AGGRESSIVE,       /* 激进降压 (-75 ~ -112.5 mV) */
    BP_UV_TIER_COUNT
} BpUvTier;

typedef enum {
    BP_TUNE_STOCK = 0,     /* Auto / 4c / 0mV */
    BP_TUNE_ULTRA_ECO,     /* 600MHz / 2c / -87.5mV */
    BP_TUNE_RETRO,         /* 1200MHz / 2c / -62.5mV */
    BP_TUNE_BALANCED,      /* 1608MHz / 4c / -62.5mV */
    BP_TUNE_FULL_PERF,     /* 2000MHz / 4c / -50.0mV */
    BP_TUNE_COUNT,
    BP_TUNE_CUSTOM = BP_TUNE_COUNT
} BpTunePreset;

typedef enum {
    BP_ECO_OFF = 0,
    BP_ECO_LIGHT,          /* 816MHz 4c on screen-off */
    BP_ECO_BALANCED,       /* 600MHz 3c on screen-off */
    BP_ECO_EXTREME,        /* 408MHz 2c + LEDs off on screen-off */
    BP_ECO_COUNT
} BpEcoMode;

typedef enum {
    BP_CHGLED_AUTO = 0,    /* 0x00: Stock default (MUST restore on exit) */
    BP_CHGLED_GREEN,       /* 0x06 */
    BP_CHGLED_RED,         /* 0x36 */
    BP_CHGLED_BLINK_1HZ,   /* 0x16 */
    BP_CHGLED_BLINK_4HZ,   /* 0x26 */
    BP_CHGLED_BREATH,      /* 0x43 */
    BP_CHGLED_COUNT
} BpChgLedMode;

typedef enum {
    BP_OTG_500MA = 0,      /* REG 0x1E = 0x94 */
    BP_OTG_900MA = 1       /* REG 0x1E = 0x95 (hard ceiling; 11b forbidden) */
} BpOtgLimit;

typedef struct {
    int  present;
    char port_label[16];
    char dev_id[16];
    char vid_pid[16];
    char product[64];
    char speed[16];
    int  max_power_ma;
    int  is_audio;
} BpUsbDevInfo;

typedef struct {
    int      capacity;
    int      charge_full_mah;
    int      vbat_mv;
    int      vbus_mv;
    int      vsys_mv;
    int      bat_temp_dc;
    int      cpu_temp_dc;
    int      tte_sec;
    int      ttf_sec;
    int      ichg_ma;
    int      usb_online;
    int      discharging;
    int      charging;
    char     status[24];

    float    eq_current_ma;
    float    eq_power_mw;
    float    ema_current_ma;
    float    ema_power_mw;
    float    ema_tte_sec;

    int      slope_valid;
    float    slope_power_mw;
    float    slope_tte_sec;
    int      slope_elapsed_s;
    int      slope_drop_pct;

    uint8_t  reg_00;
    uint8_t  reg_01;
    uint8_t  reg_10;
    uint8_t  reg_13;
    uint8_t  reg_19;
    uint8_t  reg_1e;
    uint8_t  reg_70;
    uint8_t  reg_c0;
    int      pmic_writable;

    int      cpu_cur_khz;
    int      cpu_online_cnt;
    int      cpu_uv_mv;
    char     cpu_gov[24];
    int      gpu_mhz;      /* Read-only from clk/pll_gpu */
    int      gpu_util_pct; /* Read-only from pvr/status */
    int      gpu_temp_dc;
    int      trip0_c;
    int      trip1_c;
    int      backlight;
    int      wifi_up;

    int      usb1_vbus_en;
    int      usbc0_axp5v;
    int      usbc0_vmid_en;
    int      usbc0_drivevbus_en;
    char     usbc0_role[24];
    int      usb_dev_count;
    BpUsbDevInfo usb_devs[4];
    uint32_t seq;
} BpPowerTelemetry;

int  bp_cpu_freq_step_count(void);
int  bp_cpu_freq_get_step(void);
void bp_cpu_freq_set_step(int step_idx); /* Enforces min -> max -> min order */
void bp_cpu_freq_step_label(int step_idx, char *out, size_t n);
int  bp_cpu_freq_step_khz(int step_idx);

int  bp_cpu_cores_get(void);
void bp_cpu_cores_set(int cores);

int      bp_cpu_uv_max_steps(void);
int      bp_cpu_uv_get_steps(void);
int      bp_cpu_uv_set_steps(int steps); /* Guardrails: locks freq, clamps vsel >= 5, restores V before freq up */
void     bp_cpu_uv_label(int steps, char *out, size_t n);
int      bp_cpu_uv_steps_for_tier(int freq_khz, BpUvTier tier);
BpUvTier bp_cpu_uv_get_tier(void);
int      bp_cpu_uv_set_tier(BpUvTier tier); /* Returns 0 if applied now, 1 if stored pending freq lock */
void     bp_cpu_uv_tier_label(BpUvTier tier, int freq_khz, int is_zh, char *out, size_t n);

BpThermalMode bp_thermal_get_mode(void);
void          bp_thermal_set_mode(BpThermalMode mode);
const char   *bp_thermal_mode_name(BpThermalMode mode);

BpTunePreset  bp_tune_get_preset(void);
void          bp_tune_apply_preset(BpTunePreset preset);
const char   *bp_tune_preset_name(BpTunePreset preset);

BpEcoMode     bp_eco_get_mode(void);
void          bp_eco_set_mode(BpEcoMode mode);
const char   *bp_eco_mode_name(BpEcoMode mode);
void          bp_eco_apply_screen_off(void);
void          bp_eco_restore_screen_on(BpTunePreset on_preset);
/* Least CPU a playing app needs; bp_eco_apply_screen_off() never goes below it (0 = none) */
void          bp_eco_set_audio_floor(int khz, int cores);
int           bp_bt_stream_floor_check(int *out_min_khz, int *out_min_cores);
void          bp_cpu_boost_floor(int min_khz, int min_cores, BpUvTier uv_tier);

int          bp_pmic_read_reg(uint8_t reg, uint8_t *out);
int          bp_pmic_write_reg(uint8_t reg, uint8_t val);
int          bp_pmic_set_chgled(BpChgLedMode mode);
BpChgLedMode bp_pmic_get_chgled(void);
int          bp_pmic_set_otg_limit(BpOtgLimit limit);
/* Battery charger on/off; the system keeps running from USB power while off. 0 = verified. */
int          bp_pmic_set_charge_enable(int enable);
/* 1 charging, 0 not, -1 unreadable (PMIC status, not the sysfs string). */
int          bp_pmic_battery_is_charging(void);
int          bp_pmic_set_usbc0_host_5v(int enable); /* Returns -2 if charger online */
void         bp_pmic_set_persist_on_exit(int persist);

void bp_pmic_sampler_start(void);
void bp_pmic_sampler_stop(void);
void bp_pmic_sampler_set_context(int cur_backlight, int screen_off, int fast_1hz);
void bp_pmic_sampler_get_snapshot(BpPowerTelemetry *out_tel,
                                  float *out_hist_pwr,
                                  float *out_hist_vbat,
                                  float *out_hist_cpu_mhz,
                                  int *out_head,
                                  int *out_count);

/* =========================================================================
 * 5. 14-LED RGB Controller & Ownership Arbitration (bp_led.c)
 * ========================================================================= */

#define BP_RGB_LED_COUNT 14

typedef enum {
    BP_RGB_OFF = 0,
    BP_RGB_STATIC,
    BP_RGB_VU,
    BP_RGB_BAT_SOLID,
    BP_RGB_BAT_BAR,
    BP_RGB_MARQUEE,
    BP_RGB_CHASER,
    BP_RGB_KEY_REACTIVE,
    BP_RGB_MODE_COUNT
} BpRgbMode;

#define BP_LED_COLOR_COUNT 7

/* The three lamp groups. Each may run its own effect instead of the whole-strip one. */
typedef enum { BP_ZONE_TOP = 0, BP_ZONE_SHOULDER, BP_ZONE_F, BP_ZONE_COUNT } BpLedZone;

typedef enum {
    BP_ZFX_FOLLOW = 0,      /* same as the rest of the strip */
    BP_ZFX_OFF,
    BP_ZFX_STATIC,
    BP_ZFX_BREATHE,
    BP_ZFX_RUN,
    BP_ZFX_BAT,             /* battery level bar */
    BP_ZFX_COUNT
} BpZoneFx;

/* All zero means follow / status off, which is how the strip behaved before zones. */
typedef struct {
    BpRgbMode mode;
    int       bright_pct; /* 10..100 */
    int       color_idx;  /* 0..BP_LED_COLOR_COUNT-1 (0 = Theme Accent) */
    struct { BpZoneFx fx; int color_idx; } zone[BP_ZONE_COUNT];
    int       status;     /* 1 = status colours take over their zone when there is something to say */
    int       night_off;  /* 1 = dark whenever the screen is off, even where a glimmer would be allowed */
} BpLedConfig;

int  bp_led_claim_owner(const char *owner_name, int priority);
void bp_led_release_owner(const char *owner_name);
int  bp_led_current_owner(char *out_name, size_t n);

void bp_led_init(void);
void bp_led_shutdown(void);
void bp_led_write_frame_14(const uint8_t r[BP_RGB_LED_COUNT],
                           const uint8_t g[BP_RGB_LED_COUNT],
                           const uint8_t b[BP_RGB_LED_COUNT]);
void bp_led_update_vu(uint8_t accent_r, uint8_t accent_g, uint8_t accent_b,
                      float vu_l, float vu_r, int playing,
                      int low_power_dim, int bat_pct, int charging);
void bp_led_format_frame_23(const uint8_t r[BP_RGB_LED_COUNT],
                            const uint8_t g[BP_RGB_LED_COUNT],
                            const uint8_t b[BP_RGB_LED_COUNT],
                            char *out, size_t out_sz);

void bp_led_config_default(BpLedConfig *cfg);
int  bp_led_config_load(const char *path, BpLedConfig *cfg);
int  bp_led_config_save(const char *path, const BpLedConfig *cfg);
const char *bp_led_color_label(int color_idx, int is_zh);
void bp_led_resolve_color(int color_idx,
                          uint8_t theme_r, uint8_t theme_g, uint8_t theme_b,
                          uint8_t *out_r, uint8_t *out_g, uint8_t *out_b);
void bp_led_eval_effect(const BpLedConfig *cfg,
                        uint32_t now_ms,
                        uint32_t last_key_ms,
                        int bat_pct,
                        uint8_t theme_r, uint8_t theme_g, uint8_t theme_b,
                        uint8_t out_r[BP_RGB_LED_COUNT],
                        uint8_t out_g[BP_RGB_LED_COUNT],
                        uint8_t out_b[BP_RGB_LED_COUNT]);

/* ---- zones, status colours and screen-off (bp_led_zones.c) ---- */

/* What the status colours can talk about. Zero what is unknown. */
typedef struct {
    const char *format;        /* "FLAC 96k/24b", "DSD256", "MP3" */
    const char *output;        /* "LDAC", "SPK", "USB-UAC2" */
    int         sample_rate;
    int         playing;
    uint32_t    sleep_rem_ms;  /* sleep timer time left, 0 = no timer */
    int         charge_hold;   /* charging is being held by the charge limit */
    int         bat_pct;
    int         charging;
} BpLedStatus;

/* Paints the zones that have their own effect over a finished frame. */
void bp_led_apply_zones(const BpLedConfig *cfg, uint32_t now_ms, int bat_pct,
                        uint8_t theme_r, uint8_t theme_g, uint8_t theme_b,
                        uint8_t r[BP_RGB_LED_COUNT], uint8_t g[BP_RGB_LED_COUNT],
                        uint8_t b[BP_RGB_LED_COUNT]);
/* Top bar: codec or file quality. Shoulders: last 5 minutes of the sleep timer.
 * F keys: low battery, or charge being held. Does nothing unless cfg->status. */
void bp_led_apply_status(const BpLedConfig *cfg, const BpLedStatus *st, uint32_t now_ms,
                         uint8_t r[BP_RGB_LED_COUNT], uint8_t g[BP_RGB_LED_COUNT],
                         uint8_t b[BP_RGB_LED_COUNT]);
/* Longest frame interval that still animates the zones and status colours; 0 = static. */
uint32_t bp_led_zones_interval(const BpLedConfig *cfg, const BpLedStatus *st);

/* The strip bp_led_update_vu() would write, without writing it (low battery is the caller's). */
void bp_led_vu_frame(uint8_t accent_r, uint8_t accent_g, uint8_t accent_b,
                     float vu_l, float vu_r, int playing,
                     uint8_t r[BP_RGB_LED_COUNT], uint8_t g[BP_RGB_LED_COUNT],
                     uint8_t b[BP_RGB_LED_COUNT]);
/* Finishes a player's frame with the zones and status colours from led.conf, dims and writes it.
 * use_zones = 0 lets the player's own effect keep the whole strip. st may be NULL. */
/* The desktop's own lighting (led.conf: mode, zones, status), for an app that is not driving
 * the LEDs itself. Key-reactive mode stays dark here. */
/* Apps report key presses (bp_now_ms clock) so "same as desktop" can react to them. */
void bp_led_note_key(uint32_t now_ms);
int  bp_led_key_fading(void);   /* 1 while a key flash is still fading: keep drawing */
/* Screen-off level meter: the VU effect at about the glow level. */
#define BP_LED_SCREEN_OFF_VU_MS 200
int  bp_led_screen_vu(const char *owner, int priority, uint8_t accent_r, uint8_t accent_g,
                      uint8_t accent_b, float vu_l, float vu_r);
int  bp_led_night_off(void);   /* the user wants every lamp dark while the screen is off */
const char *bp_led_mode_short(BpRgbMode mode, int is_zh);
BpRgbMode bp_led_desktop_mode(void);

void bp_led_write_desktop(const BpLedStatus *st, float dim,
                          uint8_t theme_r, uint8_t theme_g, uint8_t theme_b);

void bp_led_write_composed(const BpLedStatus *st, int use_zones, float dim,
                           uint8_t theme_r, uint8_t theme_g, uint8_t theme_b,
                           uint8_t r[BP_RGB_LED_COUNT], uint8_t g[BP_RGB_LED_COUNT],
                           uint8_t b[BP_RGB_LED_COUNT]);

/* Holds the strip while the screen is off: all dark, or a faint even glow when all_dark is 0.
 * Writing a frame (not bp_led_shutdown) keeps the stock firmware effect from lighting up.
 * Returns 0 if this owner holds the strip. */
int bp_led_screen_off(const char *owner, int priority, int all_dark,
                      uint8_t accent_r, uint8_t accent_g, uint8_t accent_b);

/* For apps that never draw the strip: holds it dark (or glimmering) while the screen is off
 * and hands it back afterwards. Call once per loop pass. Returns 1 when it has just let go.
 * Battery at 10 % or less on discharge is left to the system warning light. */
int bp_led_screen_follow(const char *owner, int priority, int all_dark);

#ifdef __cplusplus
}
#endif

#endif /* BRICK_PLATFORM_H */
