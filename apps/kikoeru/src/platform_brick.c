#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "platform_brick.h"
#include "brick_ui.h"
#include "brick_ipc.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define LED_OWNER_NAME      "kikoeru"
#define LED_OWNER_PRIO      30
#define KEEP_AWAKE_TAG      "kikoeru"
#define DIR_REPEAT_DELAY_MS BP_REPEAT_DELAY_MS
#define DIR_REPEAT_INT_MS   BP_REPEAT_STEP_MS
#define PT_PID_PATH         "/tmp/powertuner_daemon.pid"
#define PT_CTL_PATH         "/tmp/powertuner.ctl"
#define PT_STATE_PATH       "/tmp/powertuner_state.json"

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

static int      g_inited = 0;
static int      g_keep_awake = 0;
static int      g_led_override = 1;
static int      g_led_hw_claimed = 0;
static int      g_led_screen_dark = 0;
static int      g_sampler_fast = 0;
static int      g_sampler_idle = 0;
static CpuMode  g_cpu_mode = CPU_MODE_DEFAULT;
static CpuUvMode g_cpu_uv = CPU_UV_OFF;

/* Directional auto-repeat state (0=UP, 1=DOWN, 2=LEFT, 3=RIGHT) */
static int      g_dir_held[4] = { 0, 0, 0, 0 };
static uint32_t g_dir_next_ms[4] = { 0, 0, 0, 0 };

/* glibc 2.27 compatibility wrapper for -Wl,--wrap=fcntl64 */
int __wrap_fcntl64(int fd, int cmd, ...) {
    va_list ap;
    va_start(ap, cmd);
    unsigned long arg = va_arg(ap, unsigned long);
    va_end(ap);
    return fcntl(fd, cmd, arg);
}

static BpTunePreset cpu_mode_to_tune(CpuMode m) {
    switch (m) {
    case CPU_MODE_ULTRA_LOW: return BP_TUNE_ULTRA_ECO;
    case CPU_MODE_LOW:       return BP_TUNE_RETRO;
    case CPU_MODE_BALANCED:  return BP_TUNE_BALANCED;
    case CPU_MODE_PERF:      return BP_TUNE_FULL_PERF;
    default:                 return BP_TUNE_STOCK;
    }
}

/* 0 = follow the system-wide preset */
static int cpu_mode_khz(CpuMode m, int *cores) {
    *cores = 4;
    switch (m) {
    case CPU_MODE_ULTRA_LOW: *cores = 2; return 600000;
    case CPU_MODE_LOW:       *cores = 2; return 1200000;
    case CPU_MODE_BALANCED:  return 1608000;
    case CPU_MODE_PERF:      return 2000000;
    default:                 return 0;
    }
}

/* A CPU mode the user picked on purpose stays the upper limit */
void platform_cpu_audio_floor(int need_khz) {
    int cores, cap = cpu_mode_khz(g_cpu_mode, &cores);
    if (cap > 0 && need_khz > cap) need_khz = cap;
    bi_powertuner_audio_floor(need_khz, cores);
}

/* Returns 1 when the running powertuner_daemon took the request */
static int route_cpu_mode_to_daemon(void) {
    if (!pt_daemon_alive()) return 0;
    int cores, khz = cpu_mode_khz(g_cpu_mode, &cores);
    pt_request_app_tune(khz, cores, (int)g_cpu_uv);
    return 1;
}

static void clear_dir_repeat(void) {
    for (int i = 0; i < 4; i++) {
        g_dir_held[i] = 0;
        g_dir_next_ms[i] = 0;
    }
}

int platform_init(void) {
    if (g_inited) return 0;
    bp_init(BP_INIT_ALL_UI | BP_INIT_PMIC | BP_INIT_LED);
    bp_pmic_sampler_set_context(128, 0, 0); /* 1 Hz full PMIC dumps only while SCR_HW is visible */
    bp_pmic_sampler_start();
    (void)bp_led_claim_owner(LED_OWNER_NAME, LED_OWNER_PRIO);
    g_led_hw_claimed = 1;
    clear_dir_repeat();
    g_inited = 1;
    return 0;
}

void platform_shutdown(void) {
    if (!g_inited) return;
    g_inited = 0;
    platform_cpu_audio_floor(0);
    bi_powertuner_adapt(0, 0, 0);
    if (pt_daemon_alive()) pt_request_app_tune(0, 0, 0);
    clear_dir_repeat();
    if (g_keep_awake) {
        bp_keep_awake_release(KEEP_AWAKE_TAG);
        g_keep_awake = 0;
    }
    if (g_led_hw_claimed) {
        bp_led_shutdown();
        g_led_hw_claimed = 0;
    }
    bp_shutdown();
}

void platform_sampler_set_view(int hw_screen_visible, int idle) {
    int fast = (hw_screen_visible && !idle) ? 1 : 0;
    idle = idle ? 1 : 0;
    if (fast == g_sampler_fast && idle == g_sampler_idle) return;
    g_sampler_fast = fast;
    g_sampler_idle = idle;
    bp_pmic_sampler_set_context(128, idle, fast);
}

void platform_idle_wait(int timeout_ms) {
    (void)bp_input_wait_timeout(timeout_ms);
}

int platform_dir_is_held(void) {
    return g_dir_held[0] || g_dir_held[1] || g_dir_held[2] || g_dir_held[3];
}

void platform_fg_enter(void) {
    bp_fg_enter();
    bp_js0_drain();
    clear_dir_repeat();
    (void)bp_led_claim_owner(LED_OWNER_NAME, LED_OWNER_PRIO);
    g_led_hw_claimed = 1;
}

void platform_fg_leave(void) {
    clear_dir_repeat();
    if (g_led_hw_claimed) {
        bp_led_shutdown();
        g_led_hw_claimed = 0;
    }
    bp_fg_leave();
}

void platform_js0_pause(void) {
    clear_dir_repeat();
    bp_js0_close();
}

void platform_js0_resume(void) {
    clear_dir_repeat();
    (void)bp_js0_open();
    bp_js0_drain();
}

static Button map_bp_btn(BpButton b) {
    switch (b) {
    case BP_BTN_UP:     return BT_UP;
    case BP_BTN_DOWN:   return BT_DOWN;
    case BP_BTN_LEFT:   return BT_LEFT;
    case BP_BTN_RIGHT:  return BT_RIGHT;
    case BP_BTN_A:      return BT_A;
    case BP_BTN_B:      return BT_B;
    case BP_BTN_X:      return BT_X;
    case BP_BTN_Y:      return BT_Y;
    case BP_BTN_L1:     return BT_L1;
    case BP_BTN_R1:     return BT_R1;
    case BP_BTN_L2:     return BT_L2;
    case BP_BTN_R2:     return BT_R2;
    case BP_BTN_SELECT: return BT_SELECT;
    case BP_BTN_START:  return BT_START;
    case BP_BTN_MENU:   return BT_MENU;
    case BP_BTN_F1:     return BT_F1;
    case BP_BTN_F2:     return BT_F2;
    case BP_BTN_FN:     return BT_FN;
    default:            return BT_NONE;
    }
}

static int dir_btn_idx(Button bt) {
    switch (bt) {
    case BT_UP:    return 0;
    case BT_DOWN:  return 1;
    case BT_LEFT:  return 2;
    case BT_RIGHT: return 3;
    default:       return -1;
    }
}

static Button map_sdl_key(SDL_Keycode sym) {
    switch (sym) {
    case SDLK_UP:        return BT_UP;
    case SDLK_DOWN:      return BT_DOWN;
    case SDLK_LEFT:      return BT_LEFT;
    case SDLK_RIGHT:     return BT_RIGHT;
    case SDLK_RETURN:
    case SDLK_z:
    case SDLK_SPACE:     return BT_A;
    case SDLK_ESCAPE:
    case SDLK_BACKSPACE:
    case SDLK_x:         return BT_B;
    case SDLK_a:         return BT_X;
    case SDLK_s:         return BT_Y;
    case SDLK_q:         return BT_L1;
    case SDLK_w:         return BT_R1;
    case SDLK_1:         return BT_L2;
    case SDLK_2:         return BT_R2;
    case SDLK_TAB:       return BT_SELECT;
    case SDLK_p:         return BT_START;
    case SDLK_m:         return BT_MENU;
    default:             return BT_NONE;
    }
}

int platform_poll_buttons(Button *out, int max_ev, int is_repeat_mask[4]) {
    if (is_repeat_mask) {
        is_repeat_mask[0] = is_repeat_mask[1] = is_repeat_mask[2] = is_repeat_mask[3] = 0;
    }
    if (!out || max_ev <= 0) return 0;

    int cnt = 0;
    uint32_t now = bp_now_ms();

    BpInputEvent evs[24];
    int n = bp_js0_poll_fg(evs, 24);
    for (int i = 0; i < n && cnt < max_ev; i++) {
        if (evs[i].kind == BP_EV_QUIT) {
            out[cnt++] = BT_QUIT;
        } else if (evs[i].kind == BP_EV_PRESS) {
            Button bt = map_bp_btn(evs[i].btn);
            if (bt != BT_NONE) out[cnt++] = bt;
        } else if (evs[i].kind == BP_EV_DIR_PRESS) {
            Button bt = map_bp_btn(evs[i].btn);
            int di = dir_btn_idx(bt);
            if (di >= 0) {
                g_dir_held[di] = 1;
                g_dir_next_ms[di] = now + DIR_REPEAT_DELAY_MS;
                out[cnt++] = bt;
            }
        } else if (evs[i].kind == BP_EV_DIR_RELEASE) {
            Button bt = map_bp_btn(evs[i].btn);
            int di = dir_btn_idx(bt);
            if (di >= 0) g_dir_held[di] = 0;
        } else if (evs[i].kind == BP_EV_FN_CHANGED) {
            out[cnt++] = BT_FN;
        } else if (evs[i].kind == BP_EV_MENU_START) {
            out[cnt++] = BT_SOUND;
        }
    }

    SDL_Event sev;
    while (SDL_PollEvent(&sev) && cnt < max_ev) {
        if (sev.type == SDL_QUIT) {
            out[cnt++] = BT_QUIT;
        } else if (sev.type == SDL_KEYDOWN && !sev.key.repeat) {
            Button bt = map_sdl_key(sev.key.keysym.sym);
            if (bt != BT_NONE) {
                int di = dir_btn_idx(bt);
                if (di >= 0) {
                    g_dir_held[di] = 1;
                    g_dir_next_ms[di] = now + DIR_REPEAT_DELAY_MS;
                }
                out[cnt++] = bt;
            }
        } else if (sev.type == SDL_KEYUP) {
            Button bt = map_sdl_key(sev.key.keysym.sym);
            int di = dir_btn_idx(bt);
            if (di >= 0) g_dir_held[di] = 0;
        }
    }

    static const Button DIR_BTNS[4] = { BT_UP, BT_DOWN, BT_LEFT, BT_RIGHT };
    for (int di = 0; di < 4 && cnt < max_ev; di++) {
        if (g_dir_held[di] && now >= g_dir_next_ms[di]) {
            g_dir_next_ms[di] = now + DIR_REPEAT_INT_MS;
            if (is_repeat_mask) is_repeat_mask[di] = 1;
            out[cnt++] = DIR_BTNS[di];
        }
    }

    if (cnt > 0) bp_led_note_key(bp_now_ms());
    return cnt;
}

void platform_drain_buttons(void) {
    clear_dir_repeat();
    bp_js0_drain();
    SDL_Event sev;
    while (SDL_PollEvent(&sev)) {}
}

PowerKeyEvent platform_poll_powerkey(uint32_t now_ms) {
    BpPowerKeyEvent ev = bp_powerkey_poll(now_ms);
    if (ev == BP_PWRKEY_SHORT_PRESS) return PK_SHORT;
    if (ev == BP_PWRKEY_LONG_PRESS)  return PK_LONG;
    return PK_NONE;
}

void platform_screen_off(SDL_Renderer *ren) {
    clear_dir_repeat();
    bp_screen_off(ren);
    if (pt_daemon_alive()) {
        pt_send_ctl("check_screen\n");
    } else {
        bp_eco_apply_screen_off();
    }
}

void platform_screen_wake(void) {
    if (pt_daemon_alive()) {
        bp_screen_wake();
        pt_send_ctl("check_screen\n");
    } else {
        bp_eco_restore_screen_on(cpu_mode_to_tune(g_cpu_mode));
        bp_screen_wake();
    }
    bp_js0_drain();
    clear_dir_repeat();
}

int platform_is_screen_off(void) {
    return bp_is_screen_off();
}

void platform_set_dim_mode(int on) {
    bp_dim_set(on ? 1 : 0, 2, 165);
}

int platform_is_dim_mode(void) {
    return bp_dim_is_active();
}

int platform_dim_overlay_alpha(void) {
    return bp_dim_overlay_alpha();
}

void platform_keep_awake(int on) {
    int want = on ? 1 : 0;
    if (want == g_keep_awake) return;
    g_keep_awake = want;
    if (want) bp_keep_awake_acquire(KEEP_AWAKE_TAG);
    else      bp_keep_awake_release(KEEP_AWAKE_TAG);
}

int platform_is_keep_awake(void) {
    return g_keep_awake;
}

void platform_led_claim(void) {
    (void)bp_led_claim_owner(LED_OWNER_NAME, LED_OWNER_PRIO);
    g_led_hw_claimed = 1;
}

void platform_led_release(void) {
    if (g_led_hw_claimed) {
        bp_led_shutdown();
        g_led_hw_claimed = 0;
    }
}

int platform_led_get_override(void) {
    return g_led_override;
}

static uint32_t g_led_last_ms = 0;

void platform_led_set_override(int on) {
    g_led_override = on <= 0 ? 0 : on >= 2 ? 2 : 1;   /* 2 = also over the zone settings */
    g_led_last_ms = 0;
    (void)bp_led_claim_owner(LED_OWNER_NAME, LED_OWNER_PRIO);
    g_led_hw_claimed = 1;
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

void platform_led_update_vu(uint8_t r, uint8_t g, uint8_t b,
                            float vu_l, float vu_r, int playing,
                            int bat_pct, int charging) {
    uint32_t now = bp_now_ms();
    int screen_off = platform_is_screen_off();
    int low_bat = (!charging && bat_pct > 0 && bat_pct <= 10);
    uint32_t min_iv = screen_off ? (playing ? (uint32_t)BP_LED_SCREEN_OFF_VU_MS : 500u)
                                 : ((g_led_override && playing) ? 33u : 120u);
    if (g_led_last_ms && (now - g_led_last_ms) < min_iv) return;
    g_led_last_ms = now ? now : 1u;

    /* 熄屏：省电模式开着时三个灯区全灭，关着时留一点均匀微光。自己写帧而不是交还原厂，
     * 原厂灯效不会自己灭。低电量放电时让给系统告警灯。 */
    if (screen_off && !low_bat) {
        int dark = (platform_eco_get_mode() != ECO_MODE_OFF) || !g_led_override;
        int rc = (!dark && playing)
                     ? bp_led_screen_vu(LED_OWNER_NAME, LED_OWNER_PRIO, r, g, b, vu_l, vu_r)
                     : bp_led_screen_off(LED_OWNER_NAME, LED_OWNER_PRIO, dark, r, g, b);
        if (rc != 0) return;
        g_led_hw_claimed = 1;
        g_led_screen_dark = 1;
        return;
    }
    g_led_screen_dark = 0;
    if (low_bat) {
        bp_led_shutdown();
        g_led_hw_claimed = 0;
        return;
    }
    if (bp_led_claim_owner(LED_OWNER_NAME, LED_OWNER_PRIO) != 0) return;
    g_led_hw_claimed = 1;
    g_led_status.playing = playing;
    g_led_status.bat_pct = bat_pct;
    g_led_status.charging = charging;
    float dim = platform_is_dim_mode() ? 0.15f : 1.0f;
    if (!g_led_override) {      /* 跟随桌面 */
        bp_led_write_desktop(&g_led_status, dim, r, g, b);
        return;
    }
    uint8_t fr[BP_RGB_LED_COUNT], fg[BP_RGB_LED_COUNT], fb[BP_RGB_LED_COUNT];
    bp_led_vu_frame(r, g, b, vu_l, vu_r, playing, fr, fg, fb);
    bp_led_write_composed(&g_led_status, g_led_override == 1, dim, r, g, b, fr, fg, fb);
}
void platform_eco_load_saved(EcoMode m) {
    if ((int)m < 0 || m >= ECO_MODE_COUNT) m = ECO_MODE_OFF;
    bp_eco_set_mode((BpEcoMode)m);
}

EcoMode platform_eco_get_mode(void) {
    if (pt_daemon_alive()) {
        int m = 0;
        if (pt_read_eco_mode(&m) == 0) return (EcoMode)m;
    }
    return (EcoMode)bp_eco_get_mode();
}

void platform_eco_set_mode(EcoMode m) {
    if ((int)m < 0 || m >= ECO_MODE_COUNT) m = ECO_MODE_OFF;
    bp_eco_set_mode((BpEcoMode)m);
    if (pt_daemon_alive()) {
        char cmd[32];
        snprintf(cmd, sizeof(cmd), "eco %d\n", (int)m);
        pt_send_ctl(cmd);
    }
}

const char *platform_eco_mode_label(EcoMode m) {
    switch (m) {
    case ECO_MODE_LIGHT:    return bu_tr("轻度省电 (816M·4核)", "Light (816M·4C)");
    case ECO_MODE_BALANCED: return bu_tr("均衡省电 (600M·3核)", "Balanced (600M·3C)");
    case ECO_MODE_EXTREME:  return bu_tr("极限省电 (408M·2核)", "Extreme (408M·2C)");
    default:                return bu_tr("关闭 (保持当前)", "Off");
    }
}

CpuMode platform_cpu_get_mode(void) {
    return g_cpu_mode;
}

void platform_cpu_set_mode(CpuMode m) {
    if ((int)m < 0 || m >= CPU_MODE_COUNT) m = CPU_MODE_DEFAULT;
    g_cpu_mode = m;
    if (route_cpu_mode_to_daemon()) return;
    (void)bp_cpu_uv_set_tier((BpUvTier)g_cpu_uv);
    bp_tune_apply_preset(cpu_mode_to_tune(m));
}

const char *platform_cpu_mode_label(CpuMode m) {
    switch (m) {
    case CPU_MODE_ULTRA_LOW: return bu_tr("超低功耗 (600M·2核)", "Ultra Eco (600M·2C)");
    case CPU_MODE_LOW:       return bu_tr("节能模式 (1.2G·2核)", "Retro (1.2G·2C)");
    case CPU_MODE_BALANCED:  return bu_tr("均衡模式 (1.6G·4核)", "Balanced (1.6G·4C)");
    case CPU_MODE_PERF:      return bu_tr("高性能 (2.0G·4核)", "Full Perf (2.0G·4C)");
    default:                 return bu_tr("默认自动 (ondemand)", "Stock Auto");
    }
}

int platform_cpu_uv_available(void) {
    return access("/sys/kernel/debug/regmap/6-0041/registers", F_OK) == 0 ? 1 : 0;
}

CpuUvMode platform_cpu_uv_get_mode(void) {
    return g_cpu_uv;
}

void platform_cpu_uv_set_mode(CpuUvMode m) {
    if ((int)m < 0 || m >= CPU_UV_COUNT) m = CPU_UV_OFF;
    g_cpu_uv = m;
    if (route_cpu_mode_to_daemon()) return;
    (void)bp_cpu_uv_set_tier((BpUvTier)m);
    if (m != CPU_UV_OFF && bp_cpu_freq_get_step() == 0 && g_cpu_mode == CPU_MODE_DEFAULT) {
        /* Locking frequency is required by tcs4838 UV guardrail */
        g_cpu_mode = CPU_MODE_BALANCED;
        bp_tune_apply_preset(BP_TUNE_BALANCED);
    }
}

const char *platform_cpu_uv_mode_label(CpuUvMode m) {
    static char bufs[CPU_UV_COUNT][48];
    int idx = ((int)m >= 0 && m < CPU_UV_COUNT) ? (int)m : (int)CPU_UV_OFF;
    int khz = bp_cpu_freq_step_khz(bp_cpu_freq_get_step());
    bp_cpu_uv_tier_label((BpUvTier)idx, khz, (bu_lang_get() == BU_LANG_ZH), bufs[idx], sizeof(bufs[idx]));
    return bufs[idx];
}

int platform_cpu_applied_mhz(void) {
    BpPowerTelemetry tel;
    bp_pmic_sampler_get_snapshot(&tel, NULL, NULL, NULL, NULL, NULL);
    if (tel.cpu_cur_khz > 0) return (int)(tel.cpu_cur_khz / 1000);
    FILE *f = fopen("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", "r");
    int mhz = 0;
    if (f) {
        int khz = 0;
        if (fscanf(f, "%d", &khz) == 1) mhz = khz / 1000;
        fclose(f);
    }
    return mhz;
}

int platform_cpu_vcpu_mv_x10(void) {
    FILE *f = fopen("/sys/kernel/debug/regmap/6-0041/registers", "r");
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

int platform_cpu_uv_applied_mv_x10(void) {
    int steps = bp_cpu_uv_get_steps();
    if (pt_daemon_alive()) (void)pt_read_state_int("uv_steps", &steps);
    return steps > 0 ? steps * 125 : 0;
}

static void fill_live_status(PlatformStatus *out) {
    out->screen_off = platform_is_screen_off();
    out->dim_mode = platform_is_dim_mode();
    out->cpu_mode = g_cpu_mode;
    out->cpu_uv_mode = g_cpu_uv;
    out->keep_awake = g_keep_awake;
    out->led_override = g_led_override;
}

void platform_get_status(PlatformStatus *out) {
    if (!out) return;

    /* ~15 sysfs opens plus a rfkill glob: once per second is plenty for a status bar */
    static PlatformStatus s_cache;
    static uint32_t s_cache_ms = 0;
    uint32_t now_ms = bp_now_ms();
    uint32_t iv = platform_is_screen_off() ? 10000u : 1000u;
    if (s_cache_ms != 0 && (uint32_t)(now_ms - s_cache_ms) < iv) {
        *out = s_cache;
        fill_live_status(out);
        return;
    }
    memset(out, 0, sizeof(*out));

    BpSysStatus sys;
    bp_poll_sys_status(&sys);
    out->bat_pct = sys.bat_pct;
    out->charging = sys.charging;
    out->usb_online = sys.usb_online;
    out->wifi_on = sys.wifi_up;
    out->bt_on = sys.bt_up;
    snprintf(out->clock_str, sizeof(out->clock_str), "%s", sys.clock_str);

    BpPowerTelemetry tel;
    bp_pmic_sampler_get_snapshot(&tel, NULL, NULL, NULL, NULL, NULL);
    out->cpu_mhz = tel.cpu_cur_khz > 0 ? (int)(tel.cpu_cur_khz / 1000) : 0;
    if (out->cpu_mhz <= 0) {
        FILE *f = fopen("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", "r");
        if (f) {
            int khz = 0;
            if (fscanf(f, "%d", &khz) == 1) out->cpu_mhz = khz / 1000;
            fclose(f);
        }
    }
    int cores = 0;
    for (int i = 0; i < 4; i++) {
        char p[64];
        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/online", i);
        int on = (i == 0) ? 1 : 0;
        FILE *f = fopen(p, "r");
        if (f) {
            if (fscanf(f, "%d", &on) != 1) on = (i == 0) ? 1 : 0;
            fclose(f);
        }
        if (on) cores++;
    }
    out->cpu_cores = cores > 0 ? cores : 4;
    out->vbat_mv = tel.vbat_mv;
    out->power_mw = (int)(tel.ema_power_mw + 0.5f);
    out->eco_mode = platform_eco_get_mode();
    fill_live_status(out);

    s_cache = *out;
    s_cache_ms = now_ms ? now_ms : 1u;
}

void platform_system_poweroff(void) {
    platform_keep_awake(0);
    platform_led_release();
    bp_system_poweroff();
}
