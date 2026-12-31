#ifndef PLATFORM_BRICK_H
#define PLATFORM_BRICK_H

#include "brick_platform.h"
#include <SDL.h>
#include <stdint.h>

typedef enum {
    BT_NONE = 0,
    BT_UP,
    BT_DOWN,
    BT_LEFT,
    BT_RIGHT,
    BT_A,
    BT_B,
    BT_X,
    BT_Y,
    BT_L1,
    BT_R1,
    BT_L2,
    BT_R2,
    BT_SELECT,
    BT_START,
    BT_MENU,
    BT_F1,
    BT_F2,
    BT_FN,
    BT_SOUND,   /* MENU+START */
    BT_QUIT
} Button;

typedef enum {
    PK_NONE = 0,
    PK_SHORT,
    PK_LONG
} PowerKeyEvent;

typedef enum {
    ECO_MODE_OFF      = BP_ECO_OFF,
    ECO_MODE_LIGHT    = BP_ECO_LIGHT,
    ECO_MODE_BALANCED = BP_ECO_BALANCED,
    ECO_MODE_EXTREME  = BP_ECO_EXTREME,
    ECO_MODE_COUNT    = BP_ECO_COUNT
} EcoMode;

typedef enum {
    CPU_MODE_DEFAULT   = 0,
    CPU_MODE_ULTRA_LOW = 1,
    CPU_MODE_LOW       = 2,
    CPU_MODE_BALANCED  = 3,
    CPU_MODE_PERF      = 4,
    CPU_MODE_COUNT     = 5
} CpuMode;

typedef enum {
    CPU_UV_OFF          = 0,
    CPU_UV_CONSERVATIVE = 1,
    CPU_UV_RECOMMENDED  = 2,
    CPU_UV_AGGRESSIVE   = 3,
    CPU_UV_COUNT        = 4
} CpuUvMode;

typedef struct {
    int       bat_pct;
    int       charging;
    int       usb_online;
    int       wifi_on;
    int       bt_on;
    char      clock_str[16];
    int       cpu_mhz;
    int       cpu_cores;
    int       screen_off;
    int       dim_mode;
    EcoMode   eco_mode;
    CpuMode   cpu_mode;
    CpuUvMode cpu_uv_mode;
    int       keep_awake;
    int       led_override;
    int       vbat_mv;
    int       power_mw;
} PlatformStatus;

int           platform_init(void);
void          platform_shutdown(void);
void          platform_fg_enter(void);
void          platform_fg_leave(void);
void          platform_js0_pause(void);
void          platform_js0_resume(void);

int           platform_poll_buttons(Button *out, int max_ev, int is_repeat_mask[4]);
void          platform_drain_buttons(void);
PowerKeyEvent platform_poll_powerkey(uint32_t now_ms);

void          platform_screen_off(SDL_Renderer *ren);
void          platform_screen_wake(void);
int           platform_is_screen_off(void);

void          platform_set_dim_mode(int on);
int           platform_is_dim_mode(void);
int           platform_dim_overlay_alpha(void);

void          platform_keep_awake(int on);
int           platform_is_keep_awake(void);

/* Power: telemetry cadence, event-driven idle wait, D-pad repeat state */
void          platform_sampler_set_view(int hw_screen_visible, int idle);
void          platform_idle_wait(int timeout_ms);
int           platform_dir_is_held(void);

void          platform_led_claim(void);
void          platform_led_release(void);
int           platform_led_get_override(void);
void          platform_led_set_override(int on);
void          platform_led_set_status(const BpLedStatus *st);   /* for the status colours */
void          platform_led_update_vu(uint8_t r, uint8_t g, uint8_t b,
                                     float vu_l, float vu_r, int playing,
                                     int bat_pct, int charging);

void          platform_eco_load_saved(EcoMode m);
EcoMode       platform_eco_get_mode(void);
void          platform_eco_set_mode(EcoMode m);
const char   *platform_eco_mode_label(EcoMode m);

CpuMode       platform_cpu_get_mode(void);
void          platform_cpu_set_mode(CpuMode m);
void platform_cpu_audio_floor(int need_khz); /* CPU the running playback needs, foreground or not; 0 = none */
const char   *platform_cpu_mode_label(CpuMode m);

int           platform_cpu_uv_available(void);
CpuUvMode     platform_cpu_uv_get_mode(void);
void          platform_cpu_uv_set_mode(CpuUvMode m);
const char   *platform_cpu_uv_mode_label(CpuUvMode m);
int           platform_cpu_applied_mhz(void);
int           platform_cpu_vcpu_mv_x10(void);
int           platform_cpu_uv_applied_mv_x10(void);

void          platform_get_status(PlatformStatus *out);
void          platform_system_poweroff(void);

#endif
