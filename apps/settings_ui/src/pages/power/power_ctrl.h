#ifndef SETTINGS_UI_POWER_CTRL_H
#define SETTINGS_UI_POWER_CTRL_H

#include "brick_platform.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    BpTunePreset  screen_on_preset;
    BpUvTier      uv_tier;
    BpEcoMode     eco_mode;
    BpThermalMode thermal_mode;
    int           has_custom_tune;
    int           has_manual_uv;
    int           custom_freq_step;
    int           custom_cores;
    int           custom_uv_steps;
    int           adaptive;        /* daemon picks the clock from app load; screen_on_preset is the fallback */
} PowerConf;

typedef struct {
    int        active;
    float      base_pwr_mw;
    float      base_curr_ma;
    float      base_tte_sec;
    int        base_vbat_mv;
    uint32_t   captured_ms;
} PowerBaseline;

typedef struct {
    int     rgb_mode;      /* BpRgbMode subset: OFF, STATIC, KEY_REACTIVE, BAT_SOLID, BAT_BAR, MARQUEE, CHASER */
    int     rgb_bright_pct;/* 10, 25, 50, 75, 100 */
    int     rgb_color_idx; /* 0..6 */
    int     stress_threads;/* 0..4 */
    int     otg_limit;     /* BP_OTG_500MA or BP_OTG_900MA */
    int     otg_kept_on;   /* 1 if user explicitly enabled OTG 5V or 900mA */
    int     powertuner_alive;
} PowerCtrlState;

void power_ctrl_init(void);
void power_ctrl_shutdown(void);
void power_ctrl_on_enter(void);
void power_ctrl_on_leave(void);

int  power_ctrl_powertuner_alive(void);
/* Charge protection is owned by powertuner_daemon (the only PMIC writer). state() returns -1 when
 * the daemon is not running; hold = the charger is off right now, ok = 0 if switching it off did nothing. */
int  power_ctrl_charge_state(int *stop_pct, int *hold, int *ok);
int  power_ctrl_set_charge_stop(int stop_pct); /* 0 = off */
void power_ctrl_conf_load(PowerConf *out);
int  power_ctrl_conf_save(const PowerConf *cfg);
void power_ctrl_sync_persist_flag(void);

void power_ctrl_apply_tune_preset(BpTunePreset p);
void power_ctrl_apply_adaptive(void); /* needs the daemon */
int  power_ctrl_get_adaptive(void);
void power_ctrl_apply_eco_mode(BpEcoMode m);
void power_ctrl_apply_thermal_mode(BpThermalMode m);
void power_ctrl_set_cpu_freq_step(int step);
void power_ctrl_set_cpu_cores(int cores);
int  power_ctrl_set_cpu_uv_steps(int steps);
int  power_ctrl_set_cpu_uv_tier(BpUvTier tier);

BpTunePreset  power_ctrl_get_tune_preset(void);
BpUvTier      power_ctrl_get_cpu_uv_tier(void);
BpEcoMode     power_ctrl_get_eco_mode(void);
BpThermalMode power_ctrl_get_thermal_mode(void);
int           power_ctrl_get_cpu_freq_step(void);
int           power_ctrl_get_cpu_cores(void);
int           power_ctrl_get_cpu_uv_steps(void);

int  power_ctrl_stress_get_threads(void);
void power_ctrl_stress_set_threads(int n);
uint32_t power_ctrl_stress_elapsed_sec(void);
void power_ctrl_stress_check_safety(const BpPowerTelemetry *tel, char *out_msg, size_t msg_sz);

int  power_ctrl_set_usbc0_host_5v(int enable);
int  power_ctrl_set_otg_limit(BpOtgLimit limit);
BpOtgLimit power_ctrl_get_otg_limit(const BpPowerTelemetry *tel);

/* Fallback USB device scanner when BpPowerTelemetry.usb_dev_count == 0 */
int  power_ctrl_fill_usb_devs(BpPowerTelemetry *tel);

/* 14-LED preview controller */
int  power_ctrl_rgb_mode_count(void);
const char *power_ctrl_rgb_mode_label(int mode_idx, int is_zh);
const char *power_ctrl_rgb_mode_name(int is_zh);   /* the current effect, without description */
int  power_ctrl_rgb_get_mode(void);
void power_ctrl_rgb_set_mode(int mode_idx);
int  power_ctrl_rgb_get_bright(void);
void power_ctrl_rgb_step_bright(int delta);
int  power_ctrl_rgb_color_count(void);
const char *power_ctrl_rgb_color_label(int idx, int is_zh);
int  power_ctrl_rgb_get_color_idx(void);
void power_ctrl_rgb_step_color(int delta);
void power_ctrl_led_preview(int on);
void power_ctrl_led_tick(uint32_t now_ms, const BpPowerTelemetry *tel);
void power_ctrl_led_notify_key(uint32_t now_ms);

/* Input config helpers */
const char *power_ctrl_fn_label(BpFnAction a, int is_zh);
const char *power_ctrl_qk_label(BpQuickKeyAction a, int is_zh);
int  power_ctrl_save_input_conf(const BpInputConfig *cfg);
/* Display order of the FN / F1-F2 choices (shared by the System and Power pages) */
int              power_ctrl_fn_count(void);
BpFnAction       power_ctrl_fn_at(int idx);
int              power_ctrl_fn_index(BpFnAction a);
int              power_ctrl_qk_count(void);
BpQuickKeyAction power_ctrl_qk_at(int idx);
int              power_ctrl_qk_index(BpQuickKeyAction a);

/* Stock MainUI session switch marker */
int  power_ctrl_request_stock_mainui(void);

#ifdef __cplusplus
}
#endif

#endif /* SETTINGS_UI_POWER_CTRL_H */
