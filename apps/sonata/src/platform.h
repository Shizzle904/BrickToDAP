#ifndef VIBE_PLATFORM_H
#define VIBE_PLATFORM_H

#include "brick_platform.h"   /* BpLedStatus */
#include <SDL.h>

/* Display / safe screen-off / dim night mode (/dev/disp ioctl, never fb0/blank) */
void platform_set_display_opts(int use_ioctl, int use_backlight, int default_bl);
void platform_set_dim_opts(int dim_bl, int overlay_alpha, int led_dim_pct);
void platform_disp_set_brightness(int v);
void platform_screen_off(SDL_Renderer *ren);
void platform_screen_wake(void);
int  platform_is_screen_off(void);
void platform_set_dim_mode(int on);
int  platform_is_dim_mode(void);
int  platform_dim_overlay_alpha(void);
void platform_restore_brightness(void);
typedef enum {
    QK_NONE = 0,
    QK_BRIGHTNESS_HANDLED,   /* brightness cycled and auto-repeat armed */
    QK_PLAY_TOGGLE,
    QK_NEXT_TRACK,
    QK_PREV_TRACK,
    QK_DIM_TOGGLE,
    QK_SCREEN_OFF
} QuickKeyAction;

int  platform_quick_key(int n);   /* F1 = 1, F2 = 2; returns QuickKeyAction */
int  platform_quick_key_repeat(void);   /* held brightness key: ms to the next step, -1 if none */

/* RGB LED synchronization & 23-slot stereo VU reactive lighting */
typedef enum {
    LED_MODE_OFF = 0,    /* 关闭 */
    LED_MODE_STATIC = 1, /* 静态跟随封面/主题色 */
    LED_MODE_VU = 2,     /* 音频律动 (立体声 VU) */
    LED_MODE_STATIC_ALL = 3, /* 同上两种，但整条覆盖分区设置 */
    LED_MODE_VU_ALL = 4,
    LED_MODE_COUNT = 5
} LedMode;

void        platform_led_shutdown(void);
void        platform_led_set_mode(LedMode mode);
LedMode     platform_led_get_mode(void);
const char *platform_led_mode_label(LedMode mode);
void        platform_led_note_key(void);
int         platform_led_screen_off_live(void);   /* the VU effect runs with the screen off */
int         platform_led_key_fading(void);
const char *platform_led_mode_hint(LedMode mode);
void        platform_led_set_screen_off_dark(int dark_on_screen_off);
int         platform_led_dark_on_screen_off(void);   /* any Eco tier, or led_screen_off=1 */
void        platform_led_set_status(const BpLedStatus *st);   /* for the status colours */
void        platform_led_update(SDL_Color accent, float vu_l, float vu_r, int playing,
                                int low_power_dim, int bat_pct, int charging, int in_bg);

/* CPU frequency & governor management (Allwinner A133P / BrickTools compatible) */
typedef enum {
    CPU_MODE_DEFAULT = 0,
    CPU_MODE_ULTRA_LOW,
    CPU_MODE_LOW,
    CPU_MODE_BALANCED,
    CPU_MODE_PERF,
    CPU_MODE_COUNT
} CpuMode;

void        platform_cpu_shutdown(void);
void platform_cpu_audio_floor(int need_khz); /* CPU the running playback needs, foreground or not; 0 = none */
void        platform_cpu_set_mode(CpuMode mode);
CpuMode     platform_cpu_get_mode(void);
const char *platform_cpu_mode_label(CpuMode mode);
/* Offered as one more entry after the modes while the system-wide adaptive clock is off */
int         platform_cpu_can_enable_adaptive(void);
/* The adaptive clock sizes the CPU for this player (on system-wide, no mode picked here) */
int         platform_cpu_is_adaptive(void);
void        platform_cpu_enable_adaptive(void);
int         platform_cpu_applied_mhz(void);

/* CPU independent undervolting (tcs4838 @ 6-0041 REG 0x00, 12.5 mV/step) */
typedef enum {
    CPU_UV_OFF = 0,          /* 关闭 (0 mV，原厂电压与动态调频) */
    CPU_UV_CONSERVATIVE,     /* 保守 (高安全裕量，锁频降压) */
    CPU_UV_RECOMMENDED,      /* 推荐 (实机满载稳压，锁频降压) */
    CPU_UV_AGGRESSIVE,       /* 激进 (低热极限裕量，锁频降压) */
    CPU_UV_COUNT
} CpuUvMode;

void        platform_cpu_uv_set_mode(CpuUvMode mode);
CpuUvMode   platform_cpu_uv_get_mode(void);
const char *platform_cpu_uv_mode_label(CpuUvMode mode);
int         platform_cpu_uv_available(void);
int         platform_cpu_uv_applied_mv_x10(void);
int         platform_cpu_vcpu_mv_x10(void);
int         platform_cpu_uv_steps_for_khz(int khz, CpuUvMode mode);

/* Screen-off power-saving profile (auto DVFS + CPU hotplug on screen off, auto restore on wake) */
typedef enum {
    ECO_MODE_OFF = 0,       /* 关闭（息屏不降频不关核） */
    ECO_MODE_LIGHT,         /* 轻度（816MHz 全核） */
    ECO_MODE_BALANCED,      /* 均衡（600MHz 3核） */
    ECO_MODE_EXTREME,       /* 极致（408MHz 双核）；任一非关闭档位息屏都会关灯 */
    ECO_MODE_COUNT
} EcoMode;

void        platform_eco_load_saved(EcoMode mode);
void        platform_eco_set_mode(EcoMode mode);
EcoMode     platform_eco_get_mode(void);
const char *platform_eco_mode_label(EcoMode mode);

/* Keep-awake (prevent Stock OS S3 suspend) & exclusive power-button interception */
typedef enum {
    PWRKEY_NONE = 0,
    PWRKEY_SHORT_PRESS,   /* Short press (< 1.5s): toggle safe screen-off / wake */
    PWRKEY_LONG_PRESS     /* Long press (>= 1.5s): prompt confirm poweroff modal */
} PowerKeyEvent;

int           platform_powerkey_fd(void);   /* For poll(); -1 when not grabbed */
int           platform_powerkey_is_down(void);
void          platform_keep_awake_set(int enabled);
int           platform_keep_awake_get(void);
void          platform_keep_awake_shutdown(void);
int           platform_powerkey_active(void);
PowerKeyEvent platform_powerkey_poll(unsigned int now_ms);

/* Foreground/background hardware handoff (yields CPU/LED/power-key/daemons to games in BG) */
void platform_enter_foreground(void);
void platform_leave_foreground(void);

/* Clean system poweroff */
void platform_poweroff(void);

#endif /* VIBE_PLATFORM_H */
