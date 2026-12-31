#define _POSIX_C_SOURCE 200809L

/*
 * SonataBrick Platform Adapter backed by libbrick_platform & libbrick_ipc
 * Replaces legacy apps/sonata/src/platform/{cpu,display,led,power}.c
 */

#include "platform.h"
#include "i18n.h"
#include "brick_platform.h"
#include "brick_ipc.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TCS4838_REGMAP "/sys/kernel/debug/regmap/6-0041/registers"
#define PT_PID_PATH    "/tmp/powertuner_daemon.pid"
#define PT_CTL_PATH    "/tmp/powertuner.ctl"
#define PT_STATE_PATH  "/tmp/powertuner_state.json"

static int pt_daemon_alive(void) {
    FILE *fp = fopen(PT_PID_PATH, "r");
    if (!fp) return 0;
    long pid = 0;
    int ok = (fscanf(fp, "%ld", &pid) == 1);
    fclose(fp);
    if (!ok || pid <= 1) return 0;
    return (kill((pid_t)pid, 0) == 0 || errno == EPERM) ? 1 : 0;
}

static void pt_send_ctl(const char *cmd) {
    if (!cmd || !cmd[0] || !pt_daemon_alive()) return;
    int fd = open(PT_CTL_PATH, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return;
    size_t len = strlen(cmd);
    if (write(fd, cmd, len) < 0) {}
    close(fd);
}

static int pt_read_state_int(const char *key, int *out) {
    if (!key || !out) return -1;
    FILE *fp = fopen(PT_STATE_PATH, "r");
    if (!fp) return -1;
    char buf[384];
    size_t nr = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    buf[nr] = '\0';
    char pat[40];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(buf, pat);
    if (!p) return -1;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == ':') p++;
    if (*p < '0' || *p > '9') return -1;
    *out = atoi(p);
    return 0;
}

/*
 * While powertuner_daemon is alive it is the only process allowed to touch cpufreq, CPU hotplug and
 * tcs4838. Two writers each "restoring" their own idea of the stock voltage can under-volt a core
 * the other one just sped up. Players therefore ask for a session-only tune (khz=0 releases it).
 */
static int g_app_tune_sent = 0;
static void pt_request_app_tune(int khz, int cores, int uv_tier) {
    if (khz <= 0 && !g_app_tune_sent) return;
    char cmd[80];
    snprintf(cmd, sizeof(cmd), "app_tune %d %d %d %d\n", khz, cores, uv_tier, (int)getpid());
    pt_send_ctl(cmd);
    g_app_tune_sent = (khz > 0);
}

static int pt_read_eco_mode(int *out_mode) {
    int v = 0;
    if (!out_mode || pt_read_state_int("eco_mode", &v) != 0) return -1;
    if (v < 0 || v >= ECO_MODE_COUNT) return -1;
    *out_mode = v;
    return 0;
}

static int       g_bp_started = 0;
static int       g_in_fg = 1;
static int       g_dim_bl = 10;
static int       g_dim_alpha = 120;
static int       g_led_dim_pct = 20;
static int       g_keep_awake = 1;

static CpuMode   g_cpu_mode = CPU_MODE_DEFAULT;
static CpuUvMode g_uv_mode = CPU_UV_RECOMMENDED;
static int       g_applied_mhz = 0;

static LedMode   g_led_mode = LED_MODE_VU;
static int       g_led_screen_off_dark = 0;
static uint32_t  g_led_last_ms = 0;

static void ensure_bp(void) {
    if (g_bp_started) return;
    g_bp_started = 1;
    (void)bp_init(BP_INIT_DISPLAY | BP_INIT_POWERKEY | BP_INIT_LED | BP_INIT_PMIC);
    (void)bp_powerkey_grab_start();
    (void)bp_led_claim_owner("sonata", 40);
}

static int find_freq_step_approx(int target_khz) {
    int cnt = bp_cpu_freq_step_count();
    int best = 0;
    int best_d = 99999999;
    for (int i = 1; i < cnt; i++) {
        char lbl[32] = "";
        bp_cpu_freq_step_label(i, lbl, sizeof(lbl));
        int mhz = atoi(lbl);
        if (mhz <= 0) continue;
        int d = abs(mhz * 1000 - target_khz);
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    return best;
}

static int step_khz(int step_idx) {
    if (step_idx <= 0) return 0;
    char lbl[32] = "";
    bp_cpu_freq_step_label(step_idx, lbl, sizeof(lbl));
    return atoi(lbl) * 1000;
}

static int cpu_mode_khz(CpuMode m) {
    switch (m) {
    case CPU_MODE_ULTRA_LOW: return 600000;
    case CPU_MODE_LOW:       return 816000;
    case CPU_MODE_BALANCED:  return 1200000;
    case CPU_MODE_PERF:      return 2000000;
    default:                 return 0;
    }
}

/* A CPU mode the user picked on purpose stays the upper limit */
void platform_cpu_audio_floor(int need_khz) {
    int cap = cpu_mode_khz(g_cpu_mode);
    if (cap > 0 && need_khz > cap) need_khz = cap;
    bi_powertuner_audio_floor(need_khz, 4);
}

static void apply_cpu_and_uv(void) {
    ensure_bp();
    if (!g_in_fg || bp_is_screen_off()) return;

    int target_khz = cpu_mode_khz(g_cpu_mode);

    if (target_khz == 0) {
        /* "System Default" means: leave the system-wide preset chosen in SettingsUI alone */
        if (pt_daemon_alive()) pt_request_app_tune(0, 0, 0);
        else bp_tune_apply_preset(BP_TUNE_STOCK);
        g_applied_mhz = 0;
        return;
    }

    if (pt_daemon_alive()) {
        pt_request_app_tune(target_khz, 4, (int)g_uv_mode);
        g_applied_mhz = target_khz / 1000;
        return;
    }

    int st = find_freq_step_approx(target_khz);
    int real_khz = step_khz(st);
    int uv_steps = platform_cpu_uv_steps_for_khz(real_khz, g_uv_mode);

    bp_cpu_cores_set(4);
    (void)bp_cpu_uv_set_steps(0);
    bp_cpu_freq_set_step(st);
    if (uv_steps > 0 && platform_cpu_uv_available()) {
        (void)bp_cpu_uv_set_steps(uv_steps);
    }
    g_applied_mhz = real_khz / 1000;
}

/* ---------------- Display / Screen-Off / Dim Mode ---------------- */

void platform_set_display_opts(int use_ioctl, int use_backlight, int default_bl) {
    (void)use_ioctl;
    (void)use_backlight;
    (void)default_bl;
    ensure_bp();
}

void platform_set_dim_opts(int dim_bl, int overlay_alpha, int led_dim_pct) {
    g_dim_bl = dim_bl;
    g_dim_alpha = overlay_alpha;
    if (led_dim_pct >= 0 && led_dim_pct <= 100) g_led_dim_pct = led_dim_pct;
}

void platform_disp_set_brightness(int v) {
    ensure_bp();
    (void)bp_disp_set_brightness(v);
}

void platform_screen_off(SDL_Renderer *ren) {
    ensure_bp();
    bp_screen_off(ren);
    if (pt_daemon_alive()) {
        pt_send_ctl("check_screen\n");
    } else if (bp_eco_get_mode() != BP_ECO_OFF) {
        bp_eco_apply_screen_off();
    }
}

void platform_screen_wake(void) {
    ensure_bp();
    bp_screen_wake();
    if (pt_daemon_alive()) {
        pt_send_ctl("check_screen\n");
    } else if (bp_eco_get_mode() != BP_ECO_OFF) {
        bp_eco_restore_screen_on(BP_TUNE_STOCK);
        apply_cpu_and_uv();
    }
}

int platform_is_screen_off(void) {
    return bp_is_screen_off();
}

void platform_set_dim_mode(int on) {
    ensure_bp();
    bp_dim_set(on, g_dim_bl, g_dim_alpha);
}

int platform_is_dim_mode(void) {
    return bp_dim_is_active();
}

int platform_dim_overlay_alpha(void) {
    return bp_dim_overlay_alpha();
}

int platform_quick_key(int n) {
    BpButton btn = (n == 1) ? BP_BTN_F1 : BP_BTN_F2;
    BpInputConfig icfg;
    if (bp_input_config_load(NULL, &icfg) == 0) bp_input_set_config(&icfg);
    if (bp_quick_key_brightness(btn)) return QK_BRIGHTNESS_HANDLED;
    bp_input_get_config(&icfg);
    BpQuickKeyAction act = (btn == BP_BTN_F1) ? icfg.f1_action : icfg.f2_action;
    switch (act) {
    case BP_QK_PLAY_TOGGLE: return QK_PLAY_TOGGLE;
    case BP_QK_NEXT_TRACK:  return QK_NEXT_TRACK;
    case BP_QK_PREV_TRACK:  return QK_PREV_TRACK;
    case BP_QK_DIM_TOGGLE:  return QK_DIM_TOGGLE;
    case BP_QK_SCREEN_OFF:  return QK_SCREEN_OFF;
    default:                return QK_NONE;
    }
}

int platform_quick_key_repeat(void) {
    return bp_quick_key_repeat();
}

void platform_restore_brightness(void) {
    bp_disp_restore_brightness();
}

/* ---------------- RGB LED & Stereo VU ---------------- */

void platform_led_shutdown(void) {
    bp_led_shutdown();
}

int platform_led_screen_off_live(void) {
    return (g_led_mode == LED_MODE_VU || g_led_mode == LED_MODE_VU_ALL) &&
           !platform_led_dark_on_screen_off() && !bp_led_night_off();
}

void platform_led_note_key(void) {
    bp_led_note_key(bp_now_ms());
    g_led_last_ms = 0;
}

int platform_led_key_fading(void) {
    return g_led_mode == LED_MODE_OFF && bp_led_key_fading();
}

void platform_led_set_mode(LedMode mode) {
    if ((int)mode < 0 || mode >= LED_MODE_COUNT) mode = LED_MODE_VU;
    g_led_mode = mode;
    g_led_last_ms = 0;      /* draw the new choice on the next tick */
}

LedMode platform_led_get_mode(void) {
    return g_led_mode;
}

static BpLedStatus g_led_status;
static char g_led_format[32], g_led_output[32];

void platform_led_set_status(const BpLedStatus *st) {
    snprintf(g_led_format, sizeof g_led_format, "%s", st->format ? st->format : "");
    snprintf(g_led_output, sizeof g_led_output, "%s", st->output ? st->output : "");
    g_led_status = *st;
    g_led_status.format = g_led_format;
    g_led_status.output = g_led_output;
}

/* The effect without its override flag. */
static LedMode led_effect(void) {
    return g_led_mode == LED_MODE_STATIC_ALL ? LED_MODE_STATIC
         : g_led_mode == LED_MODE_VU_ALL ? LED_MODE_VU : g_led_mode;
}

const char *platform_led_mode_label(LedMode mode) {
    switch (mode) {
    case LED_MODE_OFF: {
        static char desk[80];
        snprintf(desk, sizeof desk, TR("跟随桌面（%s）", "Desktop (%s)"),
                 bp_led_mode_short(bp_led_desktop_mode(), g_ui_lang == LANG_ZH));
        return desk;
    }
    case LED_MODE_STATIC: return TR("常亮·保留分区（封面色）", "Static, keep zones (art color)");
    case LED_MODE_VU:     return TR("律动·保留分区（随音量）", "VU, keep zones (by level)");
    case LED_MODE_STATIC_ALL: return TR("常亮·全部灯区（忽略分区）", "Static, all (ignore zones)");
    case LED_MODE_VU_ALL:     return TR("律动·全部灯区（忽略分区）", "VU, all (ignore zones)");
    default:              return TR("律动·保留分区（随音量）", "VU, keep zones (by level)");
    }
}

const char *platform_led_mode_hint(LedMode mode) {
    switch (mode) {
    case LED_MODE_OFF:
        return TR("灯光和桌面的设置一样", "Lights follow the desktop settings");
    case LED_MODE_STATIC:
    case LED_MODE_VU:
        return TR("单独设过效果的灯区不变，其余灯区用本效果",
                  "Zones with their own effect keep it");
    default:
        return TR("所有灯区都用本效果，忽略分区设置", "All zones use this, zone settings ignored");
    }
}

void platform_led_set_screen_off_dark(int dark_on_screen_off) {
    g_led_screen_off_dark = (dark_on_screen_off != 0);
}

/* Screen-off goes dark under every Eco tier, whatever frequency the SoC really ends up at
 * (BT / oversampling floors may keep it above 408 MHz), or with buttons.ini led_screen_off=1. */
int platform_led_dark_on_screen_off(void) {
    return g_led_screen_off_dark || platform_eco_get_mode() != ECO_MODE_OFF;
}

void platform_led_update(SDL_Color accent, float vu_l, float vu_r, int playing,
                         int low_power_dim, int bat_pct, int charging, int in_bg) {
    ensure_bp();
    if (in_bg) {
        bp_led_release_owner("sonata");
        return;
    }
    /* Screen-off wins over the ambient setting: with LED_MODE_OFF the early return below
     * would hand the strip to the stock firmware effect, which stays lit. All dark under an
     * Eco tier; otherwise a faint glow, unless the ambient light is off. */
    int low_bat = !charging && bat_pct > 0 && bat_pct <= 10;
    if (bp_is_screen_off()) {
        /* Low battery while discharging: yield to the system's warning light */
        if (low_bat) {
            bp_led_shutdown();
            return;
        }
        int dark = platform_led_dark_on_screen_off() || g_led_mode == LED_MODE_OFF;
        if (!dark && playing && led_effect() == LED_MODE_VU)
            bp_led_screen_vu("sonata", 40, accent.r, accent.g, accent.b, vu_l, vu_r);
        else
            bp_led_screen_off("sonata", 40, dark, accent.r, accent.g, accent.b);
        g_led_last_ms = 0;
        return;
    }
    LedMode effect = led_effect();
    uint32_t now = bp_now_ms();
    uint32_t min_iv = (effect == LED_MODE_STATIC || (low_power_dim && !playing)) ? 120u : 40u;
    if (g_led_last_ms && (now - g_led_last_ms) < min_iv) return;
    g_led_last_ms = now;

    if ((effect == LED_MODE_VU || effect == LED_MODE_OFF) && low_bat) {
        bp_led_shutdown();
        return;
    }
    if (bp_led_claim_owner("sonata", 40) < 0) return;

    g_led_status.bat_pct = bat_pct;
    g_led_status.charging = charging;
    if (effect == LED_MODE_OFF) {
        bp_led_write_desktop(&g_led_status, low_power_dim ? (float)g_led_dim_pct / 100.0f : 1.0f,
                             accent.r, accent.g, accent.b);
        return;
    }

    uint8_t r[BP_RGB_LED_COUNT], g[BP_RGB_LED_COUNT], b[BP_RGB_LED_COUNT];
    float dim = 1.0f;
    if (effect == LED_MODE_STATIC) {
        if (low_power_dim) dim = (float)g_led_dim_pct / 100.0f;
        for (int i = 0; i < BP_RGB_LED_COUNT; i++) {
            r[i] = accent.r; g[i] = accent.g; b[i] = accent.b;
        }
    } else {
        if (low_power_dim) dim = 0.15f;
        bp_led_vu_frame(accent.r, accent.g, accent.b, vu_l, vu_r, playing, r, g, b);
    }
    bp_led_write_composed(&g_led_status, g_led_mode == effect, dim,
                          accent.r, accent.g, accent.b, r, g, b);
}

/* ---------------- CPU DVFS, Undervolting & Eco Mode ---------------- */

void platform_cpu_shutdown(void) {
    bi_powertuner_adapt(0, 0, 0);
    if (!g_bp_started) return;
    if (pt_daemon_alive()) {
        pt_request_app_tune(0, 0, 0);
    } else {
        bp_eco_restore_screen_on(BP_TUNE_STOCK);
        bp_tune_apply_preset(BP_TUNE_STOCK);
    }
    /* Keep g_cpu_mode: it is the user's saved choice and is re-applied on the next foreground entry */
    g_applied_mhz = 0;
}

void platform_cpu_set_mode(CpuMode mode) {
    if ((int)mode < 0 || mode >= CPU_MODE_COUNT) mode = CPU_MODE_DEFAULT;
    g_cpu_mode = mode;
    apply_cpu_and_uv();
}

CpuMode platform_cpu_get_mode(void) {
    return g_cpu_mode;
}

/* "System Default" means little on its own: say what the system is set to */
static const char *system_default_label(void) {
    static char buf[64];
    int preset = -1, eco = 0;
    const char *now_is = NULL;
    if (bi_powertuner_adaptive_read() == 1) {
        now_is = TR("自适应", "Adaptive");
    } else if (bi_powertuner_state_read(&preset, &eco) == 0) {
        switch (preset) {
        case BP_TUNE_STOCK:     now_is = TR("原厂", "Stock"); break;
        case BP_TUNE_ULTRA_ECO: now_is = "600M"; break;
        case BP_TUNE_RETRO:     now_is = "1.2G"; break;
        case BP_TUNE_BALANCED:  now_is = "1.6G"; break;
        case BP_TUNE_FULL_PERF: now_is = "2.0G"; break;
        case BP_TUNE_CUSTOM:    now_is = TR("自定义", "Custom"); break;
        default: break;
        }
    }
    if (!now_is) return TR("系统默认", "System Default");
    snprintf(buf, sizeof(buf), "%s (%s)", TR("系统默认", "System Default"), now_is);
    return buf;
}

int platform_cpu_can_enable_adaptive(void) { return bi_powertuner_adaptive_read() == 0; }

int platform_cpu_is_adaptive(void) {
    return g_cpu_mode == CPU_MODE_DEFAULT && bi_powertuner_adaptive_read() == 1;
}

/* Adaptive is a system-wide setting; the player then has to stay out of its way */
void platform_cpu_enable_adaptive(void) {
    platform_cpu_set_mode(CPU_MODE_DEFAULT);
    (void)bi_powertuner_send_cmd("adaptive 1");
    /* the menu redraws right away: wait for the daemon to confirm, or it shows the old setting */
    for (int i = 0; i < 25 && bi_powertuner_adaptive_read() == 0; i++) SDL_Delay(20);
}

const char *platform_cpu_mode_label(CpuMode mode) {
    switch (mode) {
    case CPU_MODE_DEFAULT:   return system_default_label();
    case CPU_MODE_ULTRA_LOW: return TR("极度省电 600M", "Ultra Low 600M");
    case CPU_MODE_LOW:       return TR("省电降温 816M", "Low Power 816M");
    case CPU_MODE_BALANCED:  return TR("均衡模式 1.2G", "Balanced 1.2G");
    case CPU_MODE_PERF:      return TR("高性能 (最高频)", "Performance (Max)");
    default:                 return system_default_label();
    }
}

int platform_cpu_applied_mhz(void) {
    return g_applied_mhz;
}

int platform_cpu_uv_steps_for_khz(int khz, CpuUvMode mode) {
    return bp_cpu_uv_steps_for_tier(khz, (BpUvTier)mode);
}

void platform_cpu_uv_set_mode(CpuUvMode mode) {
    if ((int)mode < 0 || mode >= CPU_UV_COUNT) mode = CPU_UV_RECOMMENDED;
    g_uv_mode = mode;
    (void)bp_cpu_uv_set_tier((BpUvTier)mode);
    apply_cpu_and_uv();
}

CpuUvMode platform_cpu_uv_get_mode(void) {
    return g_uv_mode;
}

const char *platform_cpu_uv_mode_label(CpuUvMode mode) {
    static char bufs[CPU_UV_COUNT][48];
    int idx = ((int)mode >= 0 && mode < CPU_UV_COUNT) ? (int)mode : (int)CPU_UV_RECOMMENDED;
    int khz = bp_cpu_freq_step_khz(bp_cpu_freq_get_step());
    int is_zh = (strcmp(TR("中", "en"), "中") == 0);
    bp_cpu_uv_tier_label((BpUvTier)idx, khz, is_zh, bufs[idx], sizeof(bufs[idx]));
    return bufs[idx];
}

int platform_cpu_uv_available(void) {
    return access(TCS4838_REGMAP, R_OK | W_OK) == 0;
}

int platform_cpu_uv_applied_mv_x10(void) {
    int steps = 0;
    if (pt_daemon_alive() && pt_read_state_int("uv_steps", &steps) == 0) return steps * 125;
    return bp_cpu_uv_get_steps() * 125;
}

int platform_cpu_vcpu_mv_x10(void) {
    FILE *f = fopen(TCS4838_REGMAP, "r");
    if (!f) return 0;
    char line[64];
    int mv_x10 = 0;
    while (fgets(line, sizeof(line), f)) {
        unsigned int r = 0, v = 0;
        if (sscanf(line, "%x: %x", &r, &v) == 2 && r == 0u) {
            mv_x10 = 7125 + (int)(v & 0x3Fu) * 125;
            break;
        }
    }
    fclose(f);
    return mv_x10;
}

void platform_eco_load_saved(EcoMode mode) {
    ensure_bp();
    if ((int)mode < 0 || mode >= ECO_MODE_COUNT) mode = ECO_MODE_BALANCED;
    bp_eco_set_mode((BpEcoMode)mode);
}

void platform_eco_set_mode(EcoMode mode) {
    ensure_bp();
    if ((int)mode < 0 || mode >= ECO_MODE_COUNT) mode = ECO_MODE_BALANCED;
    bp_eco_set_mode((BpEcoMode)mode);
    if (pt_daemon_alive()) {
        char cmd[32];
        snprintf(cmd, sizeof(cmd), "eco %d\n", (int)mode);
        pt_send_ctl(cmd);
    }
}

EcoMode platform_eco_get_mode(void) {
    if (pt_daemon_alive()) {
        int m = 0;
        if (pt_read_eco_mode(&m) == 0) return (EcoMode)m;
    }
    return (EcoMode)bp_eco_get_mode();
}

const char *platform_eco_mode_label(EcoMode mode) {
    switch (mode) {
    case ECO_MODE_OFF:      return TR("关闭", "Off");
    case ECO_MODE_LIGHT:    return TR("轻度 (816M·4核·关灯)", "Light (816M·4C·NoLED)");
    case ECO_MODE_BALANCED: return TR("均衡 (600M·3核·关灯)", "Balanced (600M·3C·NoLED)");
    case ECO_MODE_EXTREME:  return TR("极致 (408M·双核·关灯)", "Extreme (408M·2C·NoLED)");
    default:                return TR("均衡 (600M·3核·关灯)", "Balanced (600M·3C·NoLED)");
    }
}

/* ---------------- Keep-Awake, Power Key & Foreground Handoff ---------------- */

int platform_powerkey_fd(void) {
    return bp_powerkey_get_fd();
}

int platform_powerkey_is_down(void) {
    return bp_powerkey_is_down();
}

void platform_keep_awake_set(int enabled) {
    ensure_bp();
    g_keep_awake = (enabled != 0);
    if (g_keep_awake) bp_keep_awake_acquire("sonata");
    else              bp_keep_awake_release("sonata");
}

int platform_keep_awake_get(void) {
    return g_keep_awake;
}

void platform_keep_awake_shutdown(void) {
    bp_keep_awake_release("sonata");
}

int platform_powerkey_active(void) {
    return bp_powerkey_is_grabbed();
}

PowerKeyEvent platform_powerkey_poll(unsigned int now_ms) {
    BpPowerKeyEvent ev = bp_powerkey_poll((uint32_t)now_ms);
    if (ev == BP_PWRKEY_SHORT_PRESS) return PWRKEY_SHORT_PRESS;
    if (ev == BP_PWRKEY_LONG_PRESS)  return PWRKEY_LONG_PRESS;
    return PWRKEY_NONE;
}

void platform_enter_foreground(void) {
    ensure_bp();
    g_in_fg = 1;
    bp_fg_enter();
    (void)bp_powerkey_grab_start();
    (void)bp_led_claim_owner("sonata", 40);
    apply_cpu_and_uv();
}

void platform_leave_foreground(void) {
    g_in_fg = 0;
    bp_led_shutdown();
    bp_led_release_owner("sonata");
    bp_powerkey_grab_stop();
    bp_fg_leave();
    platform_cpu_shutdown();
}

void platform_poweroff(void) {
    bp_system_poweroff();
}

#if defined(__aarch64__) && defined(__GLIBC__)
/*
 * Prebuilt FFmpeg static archives (compiled with _FILE_OFFSET_BITS=64 against
 * tg5040-toolchain glibc 2.28 sysroot) reference fcntl64@GLIBC_2.28.
 * On aarch64 LP64 Linux, fcntl and fcntl64 are ABI-identical; wrap fcntl64
 * via -Wl,--wrap=fcntl64 and forward to fcntl@GLIBC_2.17 to keep <= GLIBC_2.27.
 */
extern int __brick_fcntl_217(int fd, int cmd, ...);
__asm__(".symver __brick_fcntl_217,fcntl@GLIBC_2.17");

__attribute__((used))
int __wrap_fcntl64(int fd, int cmd, ...) {
    va_list ap;
    void *arg = NULL;
    va_start(ap, cmd);
    arg = va_arg(ap, void *);
    va_end(ap);
    return __brick_fcntl_217(fd, cmd, arg);
}
#endif
