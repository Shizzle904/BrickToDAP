#define _POSIX_C_SOURCE 200809L

/*
 * BrickToDAP Daemon 3: Headless PowerTuner & Global MENU+SELECT Overlay Daemon
 * - ZERO SDL_Window / SDL_INIT_VIDEO / libasound
 * - Does NOT grab Power key (BrickToDAP / player owns axp2202-pek)
 * - Global Screen-Off Eco monitor triggers automatically whenever backlight hits 0
 * - Applies active BrickToDAP skin, < > choice indicators, L1/R1 quick-switch & A-key submenus
 */

#include "brick_platform.h"
#include "brick_ipc.h"
#include "brick_ui.h"
#include "cJSON.h"
#include "osd_render.h"
#include "charge_limit.h"
#include "adaptive.h"

#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define PT_PID_PATH        "/tmp/powertuner_daemon.pid"
#define PT_STATE_PATH      "/tmp/powertuner_state.json"
#define PT_CTL_FIFO        "/tmp/powertuner.ctl"
#define PT_CONF_SD_DIR     "/mnt/SDCARD/System/bricktodap"
#define PT_CONF_SD_PATH    "/mnt/SDCARD/System/bricktodap/power.conf"
#define PT_CONF_TMP_PATH   "/tmp/bricktodap_power.conf"
/* Its own file: settings_ui rewrites power.conf from a fixed list of keys. */
#define PT_CHG_CONF_PATH   "/mnt/SDCARD/System/bricktodap/charge.conf"
/* On the card while the charger is switched off, so the next start (or daemon.sh) can undo it:
 * the PMIC is battery powered and keeps the bit across a reboot. */
#define PT_CHG_MARK_PATH   "/mnt/SDCARD/System/bricktodap/charge_hold.flag"
#define PT_CHG_UI_PATH     "/tmp/brick_charge_hold"
#define DAC_PID_PATH       "/tmp/brick_dac.pid"

static volatile sig_atomic_t g_running = 1;

static void on_sig(int sig) {
    (void)sig;
    g_running = 0;
}

static void sleep_ms(int ms) {
    if (ms <= 0) return;
    struct timespec ts;
    ts.tv_sec  = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR && g_running) {}
}

static int write_pid_file(void) {
    FILE *fp = fopen(PT_PID_PATH, "w");
    if (!fp) return -1;
    fprintf(fp, "%d\n", (int)getpid());
    fclose(fp);
    return 0;
}

typedef struct {
    int           osd_enabled;
    OsdPreset     osd_preset;
    OsdCorner     osd_corner;
    OsdAlphaLevel osd_alpha;
    int           bt_codec_idx;
    BpTunePreset  screen_on_preset;
    BpUvTier      uv_tier;
    int           has_custom_tune;
    int           has_manual_uv;
    int           custom_freq_step;
    int           custom_cores;
    int           custom_uv_steps;
    BpEcoMode     eco_mode;
    BpThermalMode thermal_mode;
    int           screen_is_off;
    int           bt_screen_on_boosted;
    /* Session-only CPU request from a foreground player ("app_tune"); never persisted */
    int           app_khz;
    int           app_cores;
    int           app_uv_tier;
    int           app_pid;
    /* Least CPU the playing app needs to keep up ("audio_floor"); only ever raises the tune above */
    int           au_khz;
    int           au_cores;
    int           au_pid;
    /* Adaptive clock: a switch on top of screen_on_preset, which stays the fallback */
    int           adaptive;
    int           ad_applied;       /* the adaptive clock owns the CPU right now */
    int           ad_khz, ad_cores; /* what was last written */
    AdState       ad;
    ChargeCfg     chg;
    int           chg_holding;      /* the charger is switched off by us */
    int           chg_broken;       /* hardware did not obey: leave it alone until restart */
    int           chg_ineffective;  /* ticks in a row still charging although switched off */
    BpPowerTelemetry tel;
    float         hist_pwr[BP_PMIC_HIST_CAP];
    float         hist_vbat[BP_PMIC_HIST_CAP];
    float         hist_cpu[BP_PMIC_HIST_CAP];
    int           hist_head;
    int           hist_count;
} DaemonCtx;

static int g_ctl_rd = -1;
static int g_ctl_wr = -1;

static void load_power_conf(DaemonCtx *ctx) {
    const char *path = (access(PT_CONF_SD_PATH, R_OK) == 0) ? PT_CONF_SD_PATH : PT_CONF_TMP_PATH;
    FILE *fp = fopen(path, "r");
    if (!fp) return;
    ctx->has_custom_tune = 0;
    ctx->has_manual_uv = 0;
    ctx->adaptive = 0;
    ctx->uv_tier = BP_UV_RECOMMENDED;
    ctx->custom_freq_step = 0;
    ctx->custom_cores = 4;
    ctx->custom_uv_steps = 0;
    char line[128];
    while (fgets(line, sizeof(line), fp)) {
        int val = 0;
        if (sscanf(line, "screen_on_preset=%d", &val) == 1) {
            if (val >= 0 && val <= BP_TUNE_CUSTOM) ctx->screen_on_preset = (BpTunePreset)val;
        } else if (sscanf(line, "uv_tier=%d", &val) == 1) {
            if (val >= 0 && val < BP_UV_TIER_COUNT) ctx->uv_tier = (BpUvTier)val;
        } else if (sscanf(line, "has_manual_uv=%d", &val) == 1) {
            ctx->has_manual_uv = (val != 0);
        } else if (sscanf(line, "eco_mode=%d", &val) == 1) {
            if (val >= 0 && val < BP_ECO_COUNT) ctx->eco_mode = (BpEcoMode)val;
        } else if (sscanf(line, "adaptive=%d", &val) == 1) {
            ctx->adaptive = (val != 0);
        } else if (sscanf(line, "thermal_mode=%d", &val) == 1) {
            if (val >= 0 && val < BP_THERMAL_COUNT) ctx->thermal_mode = (BpThermalMode)val;
        } else if (sscanf(line, "custom_freq_step=%d", &val) == 1) {
            if (val >= 0) {
                ctx->custom_freq_step = val;
                ctx->has_custom_tune = 1;
            }
        } else if (sscanf(line, "custom_cores=%d", &val) == 1) {
            if (val >= 1 && val <= 4) {
                ctx->custom_cores = val;
                ctx->has_custom_tune = 1;
            }
        } else if (sscanf(line, "custom_uv_steps=%d", &val) == 1) {
            if (val >= 0) {
                ctx->custom_uv_steps = val;
                ctx->has_custom_tune = 1;
            }
        }
    }
    fclose(fp);
    bp_eco_set_mode(ctx->eco_mode);
}

static void load_charge_conf(DaemonCtx *ctx) {
    charge_cfg_default(&ctx->chg);
    FILE *fp = fopen(PT_CHG_CONF_PATH, "r");
    if (!fp) return;
    char line[64];
    while (fgets(line, sizeof(line), fp)) charge_cfg_parse_line(&ctx->chg, line);
    fclose(fp);
}

static void save_charge_conf(const DaemonCtx *ctx) {
    char data[96];
    int n = snprintf(data, sizeof(data), "stop=%d\nresume=%d\nfloor=%d\ndac_stop=%d\n",
                     ctx->chg.stop_pct, ctx->chg.resume_pct, ctx->chg.floor_pct, ctx->chg.dac_stop_pct);
    if (n > 0 && (size_t)n < sizeof(data)) (void)bi_write_file_atomic(PT_CHG_CONF_PATH, data, (size_t)n);
}

static void write_powertuner_state_json(const DaemonCtx *ctx) {
    if (!ctx) return;
    char buf[512];
    int n = snprintf(buf, sizeof(buf),
                     "{\"preset\":%d,\"uv_tier\":%d,\"freq_step\":%d,\"cores\":%d,\"uv_steps\":%d,\"eco_mode\":%d,\"thermal_mode\":%d,"
                     "\"charge_stop\":%d,\"charge_hold\":%d,\"charge_ok\":%d,"
                     "\"adaptive\":%d,\"ad_active\":%d,\"ad_khz\":%d,\"ad_cores\":%d,\"ad_bump\":%d,\"xruns\":%d}\n",
                     (int)ctx->screen_on_preset,
                     (int)ctx->uv_tier,
                     bp_cpu_freq_get_step(),
                     bp_cpu_cores_get(),
                     bp_cpu_uv_get_steps(),
                     (int)ctx->eco_mode,
                     (int)ctx->thermal_mode,
                     ctx->chg.stop_pct,
                     ctx->chg_holding,
                     !ctx->chg_broken,
                     ctx->adaptive,
                     ctx->ad_applied,
                     ctx->ad_applied ? ctx->ad_khz : 0,
                     ctx->ad_applied ? ctx->ad_cores : 0,
                     ad_bump(&ctx->ad),
                     ctx->ad.xruns);
    if (n > 0 && (size_t)n < sizeof(buf)) {
        (void)bi_write_file_atomic(PT_STATE_PATH, buf, (size_t)n);
    }
}

/* ---------------- charge limit ---------------- */

static int read_int(const char *path, int fallback) {
    FILE *f = fopen(path, "r");
    if (!f) return fallback;
    int v = 0;
    int got = fscanf(f, "%d", &v);
    fclose(f);
    return got == 1 ? v : fallback;
}

static int dac_app_running(void) {
    int pid = read_int(DAC_PID_PATH, 0);
    return pid > 1 && kill((pid_t)pid, 0) == 0;
}

static void charge_release(DaemonCtx *ctx) {
    if (!ctx->chg_holding && access(PT_CHG_MARK_PATH, F_OK) != 0) return;
    if (bp_pmic_set_charge_enable(1) != 0) return; /* keep the marker: try again later */
    ctx->chg_holding = 0;
    ctx->chg_ineffective = 0;
    (void)unlink(PT_CHG_MARK_PATH);
    (void)unlink(PT_CHG_UI_PATH);
}

static void charge_hold(DaemonCtx *ctx) {
    /* No marker, no hold: without it a crash could leave the charger off for good. */
    if (bi_write_file_atomic(PT_CHG_MARK_PATH, "1\n", 2) != 0) return;
    if (bp_pmic_set_charge_enable(0) != 0) {
        ctx->chg_broken = 1;
        (void)bp_pmic_set_charge_enable(1);
        (void)unlink(PT_CHG_MARK_PATH);
        return;
    }
    ctx->chg_holding = 1;
    (void)bi_write_file_atomic(PT_CHG_UI_PATH, "1\n", 2);
}

static void charge_tick(DaemonCtx *ctx) {
    int was = ctx->chg_holding, was_broken = ctx->chg_broken;
    int cap = read_int("/sys/class/power_supply/axp2202-battery/capacity", -1);
    int usb = read_int("/sys/class/power_supply/axp2202-usb/online", 0);
    int want = !ctx->chg_broken &&
               charge_limit_step(&ctx->chg, ctx->chg_holding, cap, usb != 0, dac_app_running());
    if (want) {
        /* Ten ticks (50 s) still charging with the bit cleared: this register is not the switch. */
        if (ctx->chg_holding && bp_pmic_battery_is_charging() == 1) {
            if (++ctx->chg_ineffective >= 10) ctx->chg_broken = 1;
        } else {
            ctx->chg_ineffective = 0;
        }
        if (ctx->chg_broken) charge_release(ctx);
        else charge_hold(ctx); /* also re-asserts if the kernel switched it back on */
    } else {
        charge_release(ctx);
    }
    if (was != ctx->chg_holding || was_broken != ctx->chg_broken) write_powertuner_state_json(ctx);
}

static void charge_set_stop(DaemonCtx *ctx, int stop) {
    char line[24];
    snprintf(line, sizeof(line), "stop=%d", stop);
    charge_cfg_parse_line(&ctx->chg, line);
    ctx->chg.resume_pct = 0;
    save_charge_conf(ctx);
    charge_tick(ctx);
    write_powertuner_state_json(ctx);
}

static const int k_charge_stops[3] = { 0, 80, 60 };

static int charge_stop_index(const DaemonCtx *ctx) {
    for (int i = 0; i < 3; i++) if (k_charge_stops[i] == ctx->chg.stop_pct) return i;
    return 0;
}

static const char *charge_stop_name(int idx) {
    switch (idx) {
    case 1:  return bu_tr("80% 护电池", "Stop at 80%");
    case 2:  return bu_tr("60% 长期台机", "Stop at 60%");
    default: return bu_tr("关 (充满)", "OFF (100%)");
    }
}

static int nearest_freq_step(int khz) {
    int best = 0, best_d = 0;
    int cnt = bp_cpu_freq_step_count();
    for (int i = 1; i < cnt; i++) {
        int d = abs(bp_cpu_freq_step_khz(i) - khz);
        if (best == 0 || d < best_d) { best = i; best_d = d; }
    }
    return best;
}

static void apply_screen_on_tune(DaemonCtx *ctx) {
    if (ctx->ad_applied) return;
    if (ctx->app_khz > 0) {
        int st = nearest_freq_step(ctx->app_khz);
        (void)bp_cpu_uv_set_steps(0);
        bp_cpu_cores_set(ctx->app_cores);
        bp_cpu_freq_set_step(st);
        int uv = bp_cpu_uv_steps_for_tier(bp_cpu_freq_step_khz(st), (BpUvTier)ctx->app_uv_tier);
        if (uv > 0) (void)bp_cpu_uv_set_steps(uv);
        if (bp_thermal_get_mode() != ctx->thermal_mode) bp_thermal_set_mode(ctx->thermal_mode);
        write_powertuner_state_json(ctx);
        return;
    }
    (void)bp_cpu_uv_set_tier(ctx->uv_tier);
    if (ctx->screen_on_preset >= 0 && ctx->screen_on_preset < BP_TUNE_COUNT) {
        ctx->has_custom_tune = 0;
        ctx->has_manual_uv = 0;
        bp_tune_apply_preset(ctx->screen_on_preset);
        if (bp_thermal_get_mode() != ctx->thermal_mode) {
            bp_thermal_set_mode(ctx->thermal_mode);
        }
    } else if (ctx->screen_on_preset == BP_TUNE_CUSTOM && ctx->has_custom_tune) {
        (void)bp_cpu_uv_set_steps(0);
        bp_cpu_cores_set(ctx->custom_cores);
        bp_cpu_freq_set_step(ctx->custom_freq_step);
        int khz = bp_cpu_freq_step_khz(ctx->custom_freq_step);
        int steps = ctx->has_manual_uv ? ctx->custom_uv_steps : bp_cpu_uv_steps_for_tier(khz, ctx->uv_tier);
        if (steps > 0 && ctx->custom_freq_step > 0) {
            (void)bp_cpu_uv_set_steps(steps);
        }
        ctx->custom_uv_steps = bp_cpu_uv_get_steps();
        bp_thermal_set_mode(ctx->thermal_mode);
    }
    write_powertuner_state_json(ctx);
}

static void save_power_conf(const DaemonCtx *ctx) {
    const char *path = PT_CONF_TMP_PATH;
    if (access("/mnt/SDCARD/System", F_OK) == 0) {
        (void)mkdir(PT_CONF_SD_DIR, 0755);
        path = PT_CONF_SD_PATH;
    }
    char data[380];
    int n;
    if (ctx->screen_on_preset == BP_TUNE_CUSTOM && ctx->has_custom_tune) {
        n = snprintf(data, sizeof(data),
                     "screen_on_preset=%d\nuv_tier=%d\nhas_manual_uv=%d\neco_mode=%d\nthermal_mode=%d\n"
                     "custom_freq_step=%d\ncustom_cores=%d\ncustom_uv_steps=%d\n",
                     (int)ctx->screen_on_preset, (int)ctx->uv_tier, ctx->has_manual_uv ? 1 : 0,
                     (int)ctx->eco_mode, (int)ctx->thermal_mode,
                     ctx->custom_freq_step, ctx->custom_cores, ctx->custom_uv_steps);
    } else {
        n = snprintf(data, sizeof(data),
                     "screen_on_preset=%d\nuv_tier=%d\neco_mode=%d\nthermal_mode=%d\n",
                     (int)ctx->screen_on_preset, (int)ctx->uv_tier, (int)ctx->eco_mode, (int)ctx->thermal_mode);
    }
    if (n <= 0 || (size_t)n >= sizeof(data)) return;
    if (ctx->adaptive) {
        int m = snprintf(data + n, sizeof(data) - (size_t)n, "adaptive=1\n");
        if (m <= 0 || (size_t)(n + m) >= sizeof(data)) return;
        n += m;
    }
    if (bi_write_file_atomic(path, data, (size_t)n) != 0 && strcmp(path, PT_CONF_TMP_PATH) != 0) {
        (void)bi_write_file_atomic(PT_CONF_TMP_PATH, data, (size_t)n);
    }
    write_powertuner_state_json(ctx);
}

static void preset_base_floor(const DaemonCtx *ctx, int *out_khz, int *out_cores) {
    int khz = 2000000, cores = 4;
    if (ctx->app_khz > 0) {
        if (out_khz)   *out_khz = ctx->app_khz;
        if (out_cores) *out_cores = ctx->app_cores;
        return;
    }
    switch (ctx->screen_on_preset) {
    case BP_TUNE_ULTRA_ECO: khz = 600000;  cores = 2; break;
    case BP_TUNE_RETRO:     khz = 1200000; cores = 2; break;
    case BP_TUNE_BALANCED:  khz = 1608000; cores = 4; break;
    case BP_TUNE_FULL_PERF: khz = 2000000; cores = 4; break;
    case BP_TUNE_CUSTOM:
        if (ctx->has_custom_tune) {
            khz = (ctx->custom_freq_step > 0) ? bp_cpu_freq_step_khz(ctx->custom_freq_step) : 2000000;
            if (khz <= 0) khz = 2000000;
            cores = (ctx->custom_cores >= 1 && ctx->custom_cores <= 4) ? ctx->custom_cores : 4;
        }
        break;
    default: /* BP_TUNE_STOCK */
        break;
    }
    if (out_khz)   *out_khz = khz;
    if (out_cores) *out_cores = cores;
}

static void sync_screen_on_bt_floor(DaemonCtx *ctx, int force_check) {
    static time_t s_on_bt_mtime = 0;
    static off_t  s_on_bt_size  = -1;
    if (ctx->ad_applied) return; /* adapt_step() takes the stream floor itself */
    struct stat bst;
    time_t mt = 0;
    off_t  sz = -1;
    if (stat("/tmp/btaudio_state.json", &bst) == 0) {
        mt = bst.st_mtime;
        sz = bst.st_size;
    }
    if (!force_check && mt == s_on_bt_mtime && sz == s_on_bt_size && !ctx->bt_screen_on_boosted && ctx->au_khz <= 0) {
        return;
    }
    s_on_bt_mtime = mt;
    s_on_bt_size  = sz;

    int bt_khz = 0, bt_cores = 0;
    int streaming = bp_bt_stream_floor_check(&bt_khz, &bt_cores);
    if (ctx->au_khz > 0) {
        streaming = 1;
        if (ctx->au_khz > bt_khz)     bt_khz = ctx->au_khz;
        if (ctx->au_cores > bt_cores) bt_cores = ctx->au_cores;
    }
    int base_khz = 0, base_cores = 4;
    preset_base_floor(ctx, &base_khz, &base_cores);

    if (streaming && (bt_khz > base_khz || bt_cores > base_cores)) {
        int cur_step = bp_cpu_freq_get_step();
        int cur_khz = (cur_step > 0) ? bp_cpu_freq_step_khz(cur_step) : 2000000;
        int cur_cores = bp_cpu_cores_get();
        if (!ctx->bt_screen_on_boosted || cur_khz < bt_khz || cur_cores < bt_cores) {
            bp_cpu_boost_floor(bt_khz, bt_cores, ctx->app_khz > 0 ? (BpUvTier)ctx->app_uv_tier : ctx->uv_tier);
            ctx->bt_screen_on_boosted = 1;
            write_powertuner_state_json(ctx);
        }
    } else if (ctx->bt_screen_on_boosted) {
        ctx->bt_screen_on_boosted = 0;
        apply_screen_on_tune(ctx);
    }
}

static void check_screen_eco(DaemonCtx *ctx, int bl) {
    if (bl < 0) return; /* Ignore transient sysfs read glitch */
    static time_t s_bt_mtime = 0;
    static off_t  s_bt_size  = -1;
    int now_off = (bl == 0);
    if (ctx->ad_applied) {
        ctx->screen_is_off = now_off;
        return;
    }
    if (now_off && !ctx->screen_is_off) {
        ctx->screen_is_off = 1;
        ctx->bt_screen_on_boosted = 0;
        if (ctx->eco_mode != BP_ECO_OFF) {
            bp_eco_apply_screen_off();
        }
        struct stat bst;
        if (stat("/tmp/btaudio_state.json", &bst) == 0) {
            s_bt_mtime = bst.st_mtime;
            s_bt_size = bst.st_size;
        } else {
            s_bt_mtime = 0;
            s_bt_size = -1;
        }
        write_powertuner_state_json(ctx);
    } else if (now_off && ctx->screen_is_off && ctx->eco_mode != BP_ECO_OFF) {
        struct stat bst;
        time_t mt = 0;
        off_t sz = -1;
        if (stat("/tmp/btaudio_state.json", &bst) == 0) {
            mt = bst.st_mtime;
            sz = bst.st_size;
        }
        if (mt != s_bt_mtime || sz != s_bt_size) {
            s_bt_mtime = mt;
            s_bt_size = sz;
            bp_eco_apply_screen_off();
            write_powertuner_state_json(ctx);
        }
    } else if (!now_off && ctx->screen_is_off) {
        ctx->screen_is_off = 0;
        ctx->bt_screen_on_boosted = 0;
        if (ctx->app_khz > 0 ||
            (ctx->screen_on_preset == BP_TUNE_CUSTOM && ctx->has_custom_tune)) {
            bp_eco_restore_screen_on(BP_TUNE_CUSTOM);
            apply_screen_on_tune(ctx);
        } else {
            bp_eco_restore_screen_on(ctx->screen_on_preset);
            if (bp_thermal_get_mode() != ctx->thermal_mode) {
                bp_thermal_set_mode(ctx->thermal_mode);
            }
            write_powertuner_state_json(ctx);
        }
        sync_screen_on_bt_floor(ctx, 1);
    } else if (!now_off && !ctx->screen_is_off) {
        sync_screen_on_bt_floor(ctx, 0);
    }
}

/* Screen-on tuning can be (re)applied now, or must wait for wake while Eco owns the SoC */
static int can_apply_tune_now(const DaemonCtx *ctx) {
    return !ctx->screen_is_off || ctx->eco_mode == BP_ECO_OFF;
}

static void set_app_tune(DaemonCtx *ctx, int khz, int cores, int tier, int pid) {
    if (khz <= 0) {
        /* Only the requesting player may release; a late message from another one is ignored */
        if (ctx->app_khz <= 0 || (pid > 1 && pid != ctx->app_pid)) return;
        ctx->app_khz = 0;
        ctx->app_pid = 0;
    } else {
        if (pid <= 1 || khz < 400000 || khz > 2100000) return;
        ctx->app_khz     = khz;
        ctx->app_cores   = (cores >= 1 && cores <= 4) ? cores : 4;
        ctx->app_uv_tier = (tier >= 0 && tier < BP_UV_TIER_COUNT) ? tier : (int)BP_UV_OFF;
        ctx->app_pid     = pid;
    }
    if (can_apply_tune_now(ctx)) {
        ctx->bt_screen_on_boosted = 0;
        apply_screen_on_tune(ctx);
        if (!ctx->screen_is_off) sync_screen_on_bt_floor(ctx, 1);
    }
}

static void set_audio_floor(DaemonCtx *ctx, int khz, int cores, int pid) {
    if (khz <= 0) {
        if (ctx->au_khz <= 0 || pid != ctx->au_pid) return;
        khz = cores = pid = 0;
    } else {
        if (pid <= 1 || khz < 400000 || khz > 2100000) return;
        if (cores < 1 || cores > 4) cores = 4;
    }
    ctx->au_pid = pid;
    if (khz == ctx->au_khz && cores == ctx->au_cores) return; /* Players repeat it in case we restarted */
    ctx->au_khz   = khz;
    ctx->au_cores = cores;
    bp_eco_set_audio_floor(khz, cores);
    if (ctx->ad_applied) return;
    if (can_apply_tune_now(ctx)) {
        ctx->bt_screen_on_boosted = 0;
        apply_screen_on_tune(ctx);
        sync_screen_on_bt_floor(ctx, 1);
    } else {
        bp_eco_apply_screen_off();
        write_powertuner_state_json(ctx);
    }
}

/* Validated undervolt points only; the clocks in between run at stock voltage */
static int uv_tested_khz(int khz) {
    return khz == 408000 || khz == 600000 || khz == 816000 || khz == 1200000 || khz == 2000000;
}

static void adapt_apply(DaemonCtx *ctx, int khz, int cores) {
    int st = nearest_freq_step(khz);
    (void)bp_cpu_uv_set_steps(0);      /* back to stock voltage before the clock moves */
    bp_cpu_cores_set(cores);
    bp_cpu_freq_set_step(st);
    int real = bp_cpu_freq_step_khz(st);
    if (uv_tested_khz(real)) {
        int uv = bp_cpu_uv_steps_for_tier(real, ctx->uv_tier);
        if (uv > 0) (void)bp_cpu_uv_set_steps(uv);
    }
}

/* Hand the CPU back to the preset / eco / floor logic */
static void adapt_release(DaemonCtx *ctx) {
    ctx->ad_applied = 0;
    ctx->ad.khz = ctx->ad.cores = 0;
    ctx->bt_screen_on_boosted = 0;
    if (ctx->screen_is_off && ctx->eco_mode != BP_ECO_OFF) {
        bp_eco_apply_screen_off();
    } else {
        apply_screen_on_tune(ctx);
        if (ctx->screen_on_preset == BP_TUNE_CUSTOM && !ctx->has_custom_tune) bp_tune_apply_preset(BP_TUNE_STOCK);
        sync_screen_on_bt_floor(ctx, 1);
    }
    if (bp_thermal_get_mode() != ctx->thermal_mode) bp_thermal_set_mode(ctx->thermal_mode);
    write_powertuner_state_json(ctx);
}

static void adapt_step(DaemonCtx *ctx) {
    int khz = 0, cores = 0, on = 0;
    /* A clock the user picked inside a player wins over the automatic one */
    if (ctx->adaptive && ctx->app_khz <= 0) {
        int dark = ctx->screen_is_off || bp_dim_is_active();
        int bt_khz = 0, bt_cores = 0;
        if (!bp_bt_stream_floor_check(&bt_khz, &bt_cores)) bt_khz = bt_cores = 0;
        /* A player that only knows audio_floor keeps its floor */
        if (ctx->au_khz > 0 && !ad_has_pid(&ctx->ad, ctx->au_pid)) {
            if (ctx->au_khz > bt_khz)     bt_khz = ctx->au_khz;
            if (ctx->au_cores > bt_cores) bt_cores = ctx->au_cores;
        }
        on = ad_step(&ctx->ad, dark, bt_khz, bt_cores, bp_now_ms(), &khz, &cores);
    }
    if (!on) {
        if (ctx->ad_applied) adapt_release(ctx);
        return;
    }
    if (!ctx->ad_applied) {
        /* Eco keeps a saved copy of the old settings: give it back before writing our own */
        bp_eco_restore_screen_on(ctx->screen_on_preset);
        ctx->ad_applied = 1;
        ctx->ad_khz = ctx->ad_cores = 0;
    }
    if (khz == ctx->ad_khz && cores == ctx->ad_cores) return;
    ctx->ad_khz = khz;
    ctx->ad_cores = cores;
    adapt_apply(ctx, khz, cores);
    write_powertuner_state_json(ctx);
}

static void set_adaptive(DaemonCtx *ctx, int on) {
    ctx->adaptive = on != 0;
    adapt_step(ctx);
    save_power_conf(ctx);
    write_powertuner_state_json(ctx);
}

/* Picking a preset anywhere turns the adaptive mode off */
static void leave_adaptive(DaemonCtx *ctx) {
    if (!ctx->adaptive && !ctx->ad_applied) return;
    ctx->adaptive = 0;
    if (ctx->ad_applied) adapt_release(ctx);
}

/* OSD preset list: the five presets, then the adaptive mode as one more entry */
#define OSD_TUNE_ADAPTIVE ((int)BP_TUNE_COUNT)
#define OSD_TUNE_CHOICES  (OSD_TUNE_ADAPTIVE + 1)

static int osd_tune_index(const DaemonCtx *ctx) {
    if (ctx->adaptive) return OSD_TUNE_ADAPTIVE;
    int cur = (int)ctx->screen_on_preset;
    return (cur < 0 || cur >= BP_TUNE_COUNT) ? 0 : cur;
}

static void osd_pick_tune(DaemonCtx *ctx, int idx) {
    if (idx == OSD_TUNE_ADAPTIVE) {
        ctx->app_khz = 0;
        set_adaptive(ctx, 1);
        return;
    }
    leave_adaptive(ctx);
    ctx->screen_on_preset = (BpTunePreset)idx;
    ctx->app_khz = 0;
    ctx->has_custom_tune = 0;
    ctx->has_manual_uv = 0;
    (void)bp_cpu_uv_set_tier(ctx->uv_tier);
    bp_tune_apply_preset(ctx->screen_on_preset);
    ctx->thermal_mode = bp_thermal_get_mode();
    save_power_conf(ctx);
}

/* A player that crashed or was killed cannot send its release */
static void reap_app_tune(DaemonCtx *ctx) {
    for (int i = 0; i < AD_SLOTS; i++) {
        int pid = ctx->ad.decl[i].pid;
        if (pid > 1 && kill((pid_t)pid, 0) != 0 && errno == ESRCH) ad_declare(&ctx->ad, pid, 0, 0, 0, 0);
    }
    if (ctx->au_khz > 0 && kill((pid_t)ctx->au_pid, 0) != 0 && errno == ESRCH) {
        set_audio_floor(ctx, 0, 0, ctx->au_pid);
    }
    if (ctx->app_khz > 0 && kill((pid_t)ctx->app_pid, 0) != 0 && errno == ESRCH) {
        set_app_tune(ctx, 0, 0, 0, ctx->app_pid);
    }
}

static void ctl_fifo_init(void) {
    unlink(PT_CTL_FIFO);
    if (mkfifo(PT_CTL_FIFO, 0666) == 0 || errno == EEXIST) {
        g_ctl_rd = open(PT_CTL_FIFO, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        g_ctl_wr = open(PT_CTL_FIFO, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    }
}

static void ctl_fifo_shutdown(void) {
    if (g_ctl_rd >= 0) { close(g_ctl_rd); g_ctl_rd = -1; }
    if (g_ctl_wr >= 0) { close(g_ctl_wr); g_ctl_wr = -1; }
    unlink(PT_CTL_FIFO);
}

static void push_live_osd(DaemonCtx *ctx) {
    bp_pmic_sampler_get_snapshot(&ctx->tel, ctx->hist_pwr, ctx->hist_vbat, ctx->hist_cpu,
                                 &ctx->hist_head, &ctx->hist_count);
    osd_render_push(&ctx->tel, ctx->hist_pwr, ctx->hist_cpu,
                    ctx->hist_head, ctx->hist_count,
                    ctx->osd_preset, ctx->osd_corner, ctx->osd_alpha, 2600);
}

static int parse_strict_int(const char *s, int *out) {
    if (!s || !*s || !out) return -1;
    while (*s == ' ' || *s == '\t') s++;
    if (!*s) return -1;
    char *endp = NULL;
    errno = 0;
    long v = strtol(s, &endp, 10);
    if (errno != 0 || endp == s) return -1;
    while (*endp == ' ' || *endp == '\t') endp++;
    if (*endp != '\0') return -1;
    *out = (int)v;
    return 0;
}

static void handle_ctl_line(DaemonCtx *ctx, char *line) {
    size_t n = strlen(line);
    while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r' || line[n - 1] == ' ')) {
        line[--n] = '\0';
    }
    if (!line[0]) return;

    int iv = 0;
    if (strcmp(line, "quit") == 0) {
        g_running = 0;
    } else if (strcmp(line, "reload") == 0) {
        bu_lang_reload();
        if (bu_theme_reload_if_changed() > 0) osd_render_invalidate_fonts();
        load_power_conf(ctx);
        ctx->ad_khz = 0; /* adaptive: write the clock again in case the UV tier changed */
        load_charge_conf(ctx);
        charge_tick(ctx);
        if (!ctx->screen_is_off) {
            apply_screen_on_tune(ctx);
        } else {
            write_powertuner_state_json(ctx);
        }
    } else if (strcmp(line, "osd_toggle") == 0) {
        ctx->osd_enabled = !ctx->osd_enabled;
        if (ctx->osd_enabled) push_live_osd(ctx);
        else {
            osd_render_hide();
            osd_render_release_menu_buffers();
            malloc_trim(0);
        }
    } else if (strncmp(line, "osd_preset ", 11) == 0) {
        if (parse_strict_int(line + 11, &iv) == 0 && iv >= 0 && iv < OSD_PRESET_COUNT) {
            ctx->osd_preset = (OsdPreset)iv;
            if (ctx->osd_enabled) push_live_osd(ctx);
        }
    } else if (strncmp(line, "osd_corner ", 11) == 0) {
        if (parse_strict_int(line + 11, &iv) == 0 && iv >= 0 && iv < OSD_CORNER_COUNT) {
            ctx->osd_corner = (OsdCorner)iv;
            if (ctx->osd_enabled) push_live_osd(ctx);
        }
    } else if (strncmp(line, "osd_alpha ", 10) == 0) {
        if (parse_strict_int(line + 10, &iv) == 0 && iv >= 0 && iv < OSD_ALPHA_COUNT) {
            ctx->osd_alpha = (OsdAlphaLevel)iv;
            if (ctx->osd_enabled) push_live_osd(ctx);
        }
    } else if (strncmp(line, "tune ", 5) == 0 || strncmp(line, "on_preset ", 10) == 0) {
        const char *sp = strchr(line, ' ');
        if (sp && parse_strict_int(sp + 1, &iv) == 0 && iv >= 0 && iv < BP_TUNE_COUNT) {
            leave_adaptive(ctx);
            ctx->screen_on_preset = (BpTunePreset)iv;
            ctx->app_khz = 0;
            ctx->has_custom_tune = 0;
            ctx->has_manual_uv = 0;
            ctx->bt_screen_on_boosted = 0;
            if (!ctx->screen_is_off) {
                (void)bp_cpu_uv_set_tier(ctx->uv_tier);
                bp_tune_apply_preset(ctx->screen_on_preset);
                ctx->thermal_mode = bp_thermal_get_mode();
                sync_screen_on_bt_floor(ctx, 1);
            }
            save_power_conf(ctx);
        }
    } else if (strncmp(line, "uv_tier ", 8) == 0) {
        if (parse_strict_int(line + 8, &iv) == 0 && iv >= 0 && iv < BP_UV_TIER_COUNT) {
            ctx->uv_tier = (BpUvTier)iv;
            ctx->has_manual_uv = 0;
            ctx->ad_khz = 0; /* adaptive: write the clock again with the new tier */
            if (!ctx->screen_is_off && !ctx->ad_applied) {
                (void)bp_cpu_uv_set_tier(ctx->uv_tier);
                ctx->custom_uv_steps = bp_cpu_uv_get_steps();
            }
            save_power_conf(ctx);
        }
    } else if (strncmp(line, "uv ", 3) == 0) {
        if (parse_strict_int(line + 3, &iv) == 0 && iv >= 0 && iv <= bp_cpu_uv_max_steps()) {
            leave_adaptive(ctx);
            if (!ctx->screen_is_off && bp_cpu_uv_set_steps(iv) == 0) {
                ctx->screen_on_preset = BP_TUNE_CUSTOM;
                ctx->has_custom_tune = 1;
                ctx->has_manual_uv = 1;
                ctx->custom_freq_step = bp_cpu_freq_get_step();
                ctx->custom_cores = bp_cpu_cores_get();
                ctx->custom_uv_steps = bp_cpu_uv_get_steps();
                save_power_conf(ctx);
            }
        }
    } else if (strncmp(line, "app_tune ", 9) == 0) {
        int khz = 0, cores = 0, tier = 0, pid = 0;
        if (sscanf(line + 9, "%d %d %d %d", &khz, &cores, &tier, &pid) == 4) {
            set_app_tune(ctx, khz, cores, tier, pid);
        }
    } else if (strncmp(line, "audio_floor ", 12) == 0) {
        int khz = 0, cores = 0, pid = 0;
        if (sscanf(line + 12, "%d %d %d", &khz, &cores, &pid) == 3) set_audio_floor(ctx, khz, cores, pid);
    } else if (strncmp(line, "adapt ", 6) == 0) {
        int pid = 0, fg = 0, khz = 0, cores = 0, steady = 0;
        if (sscanf(line + 6, "%d %d %d %d %d", &pid, &fg, &khz, &cores, &steady) >= 4 && khz <= 2100000) {
            (steady ? ad_declare_steady : ad_declare)(&ctx->ad, pid, fg, khz, cores, bp_now_ms());
        }
    } else if (strncmp(line, "adapt_xrun ", 11) == 0) {
        int pid = 0, count = 0;
        if (sscanf(line + 11, "%d %d", &pid, &count) == 2 && count > 0 && count < 1000000) {
            ad_xrun(&ctx->ad, pid, count, bp_now_ms());
            write_powertuner_state_json(ctx);
        }
    } else if (strncmp(line, "adapt_boost ", 12) == 0) {
        int khz = 0, ms = 0;
        if (sscanf(line + 12, "%d %d", &khz, &ms) == 2 && khz <= 2000000) ad_boost(&ctx->ad, khz, ms, bp_now_ms());
    } else if (strncmp(line, "adaptive ", 9) == 0) {
        if (parse_strict_int(line + 9, &iv) == 0) set_adaptive(ctx, iv);
    } else if (strcmp(line, "check_screen") == 0) {
        int bl = bp_disp_get_brightness();
        check_screen_eco(ctx, bl);
        if (ctx->ad_applied) {
            /* adapt_step() runs right after the control pipe is drained */
        } else if (!ctx->screen_is_off) {
            sync_screen_on_bt_floor(ctx, 1);
        } else if (ctx->eco_mode != BP_ECO_OFF) {
            bp_eco_apply_screen_off();
            write_powertuner_state_json(ctx);
        }
    } else if (strncmp(line, "eco ", 4) == 0) {
        if (parse_strict_int(line + 4, &iv) == 0 && iv >= 0 && iv < BP_ECO_COUNT) {
            ctx->eco_mode = (BpEcoMode)iv;
            bp_eco_set_mode(ctx->eco_mode);
            if (ctx->ad_applied) {
                /* kept for when the adaptive clock lets go */
            } else if (ctx->eco_mode == BP_ECO_OFF && ctx->screen_is_off) {
                bp_eco_restore_screen_on(ctx->screen_on_preset);
                if (ctx->app_khz > 0 ||
                    (ctx->screen_on_preset == BP_TUNE_CUSTOM && ctx->has_custom_tune)) {
                    apply_screen_on_tune(ctx);
                } else if (bp_thermal_get_mode() != ctx->thermal_mode) {
                    bp_thermal_set_mode(ctx->thermal_mode);
                }
            } else if (ctx->screen_is_off) {
                bp_eco_apply_screen_off();
            }
            save_power_conf(ctx);
        }
    } else if (strncmp(line, "thermal ", 8) == 0) {
        if (parse_strict_int(line + 8, &iv) == 0 && iv >= 0 && iv < BP_THERMAL_COUNT) {
            ctx->thermal_mode = (BpThermalMode)iv;
            bp_thermal_set_mode(ctx->thermal_mode);
            save_power_conf(ctx);
        }
    } else if (strncmp(line, "charge_limit ", 13) == 0) {
        if (parse_strict_int(line + 13, &iv) == 0 && iv >= 0 && iv < 100) charge_set_stop(ctx, iv);
    } else if (strncmp(line, "otg ", 4) == 0) {
        if (parse_strict_int(line + 4, &iv) == 0) {
            (void)bp_pmic_set_usbc0_host_5v(iv ? 1 : 0);
        }
    }
}

static void poll_ctl_fifo(DaemonCtx *ctx) {
    static char   s_acc[512];
    static size_t s_acc_len = 0;
    if (g_ctl_rd < 0) return;

    for (;;) {
        char buf[256];
        ssize_t r = read(g_ctl_rd, buf, sizeof(buf));
        if (r <= 0) break;
        for (ssize_t i = 0; i < r; i++) {
            char ch = buf[i];
            if (ch == '\n') {
                s_acc[s_acc_len] = '\0';
                handle_ctl_line(ctx, s_acc);
                s_acc_len = 0;
            } else if (s_acc_len + 1 < sizeof(s_acc)) {
                s_acc[s_acc_len++] = ch;
            } else {
                s_acc_len = 0; /* Discard overlong malformed line */
            }
        }
    }
}

static const char *chgled_label(BpChgLedMode m) {
    switch (m) {
    case BP_CHGLED_AUTO:      return bu_tr("自动 (默认)", "Auto (Stock)");
    case BP_CHGLED_GREEN:     return bu_tr("常亮绿灯", "Solid Green");
    case BP_CHGLED_RED:       return bu_tr("常亮红灯", "Solid Red");
    case BP_CHGLED_BLINK_1HZ: return bu_tr("慢闪 1Hz", "Blink 1Hz");
    case BP_CHGLED_BLINK_4HZ: return bu_tr("快闪 4Hz", "Blink 4Hz");
    case BP_CHGLED_BREATH:    return bu_tr("呼吸灯", "Breathe");
    default:                  return "--";
    }
}

static const char *route_disp_name(BiAudioRoute r) {
    switch (r) {
    case BI_ROUTE_USB:     return "USB DAC";
    case BI_ROUTE_BT:      return bu_tr("蓝牙", "BT");
    case BI_ROUTE_BUILTIN:
    default:               return bu_tr("本机", "Builtin");
    }
}

static const char *thermal_disp_name(BpThermalMode m) {
    switch (m) {
    case BP_THERMAL_STOCK:      return bu_tr("原厂 (58/63C)", "Stock (58/63C)");
    case BP_THERMAL_RELAXED:    return bu_tr("放宽 (68/75C)", "Relaxed (68/75C)");
    case BP_THERMAL_AGGRESSIVE: return bu_tr("激进 (75/82C)", "Aggr (75/82C)");
    default:                    return "--";
    }
}

static void tune_disp_name(BpTunePreset p, BpUvTier tier, char *out, size_t n) {
    if (!out || n == 0) return;
    int khz = 0;
    const char *zh_pre = NULL, *en_pre = NULL;
    switch (p) {
    case BP_TUNE_STOCK:
        snprintf(out, n, "%s", bu_tr("原厂默认 (0mV)", "Stock Auto (0mV)"));
        return;
    case BP_TUNE_ULTRA_ECO: khz = 600000;  zh_pre = "极致省电 600M"; en_pre = "UltraEco 600M"; break;
    case BP_TUNE_RETRO:     khz = 1200000; zh_pre = "怀旧甜点 1.2G"; en_pre = "Retro 1.2G";    break;
    case BP_TUNE_BALANCED:  khz = 1608000; zh_pre = "低热均衡 1.6G"; en_pre = "Balanced 1.6G"; break;
    case BP_TUNE_FULL_PERF: khz = 2000000; zh_pre = "满血释能 2.0G"; en_pre = "FullPerf 2.0G"; break;
    default:
        snprintf(out, n, "%s", bu_tr("自定义 (Custom)", "Custom"));
        return;
    }
    int steps = bp_cpu_uv_steps_for_tier(khz, tier);
    const char *prefix = (bu_lang_get() == BU_LANG_ZH) ? zh_pre : en_pre;
    if (steps <= 0) snprintf(out, n, "%s/0mV", prefix);
    else if ((steps & 1) == 0) snprintf(out, n, "%s/-%dmV", prefix, (steps * 25) / 2);
    else snprintf(out, n, "%s/-%.1fmV", prefix, (double)steps * 12.5);
}

static const char *eco_disp_name(BpEcoMode m) {
    switch (m) {
    case BP_ECO_OFF:      return bu_tr("关 (保持亮屏模式)", "OFF");
    case BP_ECO_LIGHT:    return bu_tr("轻度省电 (816M)", "Light (816M)");
    case BP_ECO_BALANCED: return bu_tr("平衡锁屏 (600M/3核)", "Balanced (600M/3c)");
    case BP_ECO_EXTREME:  return bu_tr("极致息屏 (408M/2核)", "Extreme (408M/2c)");
    default:              return "--";
    }
}

typedef struct {
    const char *token;
    const char *label;
} BtCodecOpt;

static const BtCodecOpt k_bt_codecs[6] = {
    { "auto",     "Auto" },
    { "ldac_hq",  "LDAC HQ 990k" },
    { "ldac_abr", "LDAC ABR" },
    { "aptxhd",   "aptX-HD" },
    { "aac",      "AAC" },
    { "sbcxq",    "SBC-XQ" }
};

#define PT_OV_ROWS 15

static const char *eq_shm_path_for_route(BiAudioRoute r) {
    if (r == BI_ROUTE_BT)      return "/tmp/usbeq_bt_params.bin";
    if (r == BI_ROUTE_BUILTIN) return "/tmp/usbeq_builtin_params.bin";
    return "/tmp/usbeq_params.bin";
}

static const char *eq_cmd_target_for_route(BiAudioRoute r) {
    if (r == BI_ROUTE_BT)      return "bt";
    if (r == BI_ROUTE_BUILTIN) return "builtin";
    return "usb";
}

static void apply_global_eq_toggle(BiAudioRoute eq_r, int new_enabled) {
    const char *shm_p = eq_shm_path_for_route(eq_r);
    BiEqShm eq;
    if (bi_eq_shm_read(shm_p, &eq) == 0) {
        eq.enabled = new_enabled ? 1 : 0;
        (void)bi_eq_shm_write(shm_p, &eq, (eq_r == BI_ROUTE_USB) ? 1 : 0);
    }
    char cmd[48];
    snprintf(cmd, sizeof(cmd), "eq_set %s %d", eq_cmd_target_for_route(eq_r), new_enabled ? 1 : 0);
    (void)bi_usbaudio_send_cmd(cmd);
}

static int sync_bt_codec_idx_from_conf(DaemonCtx *ctx) {
    static time_t s_mtime = 0;
    static off_t  s_size = 0;
    const char *p = "/mnt/SDCARD/System/bricktodap/daemons/btaudio/settings.json";
    struct stat st;
    if (stat(p, &st) != 0) {
        p = "/mnt/SDCARD/Apps/BtAudio/settings.json";
        if (stat(p, &st) != 0) return 0;
    }
    if (st.st_mtime == s_mtime && st.st_size == s_size) return 0;
    s_mtime = st.st_mtime;
    s_size = st.st_size;

    FILE *fp = fopen(p, "rb");
    if (!fp) return 0;
    char buf[1024];
    size_t nr = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    buf[nr] = '\0';

    cJSON *root = cJSON_Parse(buf);
    if (!root) return 0;
    const cJSON *cp = cJSON_GetObjectItemCaseSensitive(root, "codec_policy");
    const cJSON *lq = cJSON_GetObjectItemCaseSensitive(root, "ldac_quality");
    const cJSON *la = cJSON_GetObjectItemCaseSensitive(root, "ldac_abr");
    int pol = cJSON_IsNumber(cp) ? cp->valueint : 0;
    int qual = cJSON_IsNumber(lq) ? lq->valueint : 0;
    int abr = cJSON_IsBool(la) ? (cJSON_IsTrue(la) ? 1 : 0) : (cJSON_IsNumber(la) ? (la->valueint ? 1 : 0) : 1);
    cJSON_Delete(root);

    int nxt = 0;
    if (pol == 0) nxt = 0;
    else if (pol == 1) nxt = (qual == 1 && !abr) ? 1 : 2;
    else if (pol == 2 || pol == 3) nxt = 3;
    else if (pol == 4) nxt = 4;
    else if (pol == 5) nxt = 5;

    if (nxt != ctx->bt_codec_idx) {
        ctx->bt_codec_idx = nxt;
        return 1;
    }
    return 0;
}

static void build_overlay_rows(const DaemonCtx *ctx,
                               const BiAudioRouteState *route, int rok,
                               const BiBtState *bt, int btok,
                               OsdMenuRow rows[PT_OV_ROWS]) {
    memset(rows, 0, sizeof(OsdMenuRow) * PT_OV_ROWS);

    /* 0. Audio Route */
    rows[0].label = bu_tr("音频路由", "Audio Route");
    rows[0].is_choice = 1;
    if (rok && route && route->manual_override) {
        if (route->effective != route->manual_route) {
            snprintf(rows[0].value, sizeof(rows[0].value), "%s: %s (%s)",
                     bu_tr("手动", "Manual"), route_disp_name(route->manual_route),
                     bu_tr("未接入", "N/A"));
            rows[0].tone = 3;
        } else {
            snprintf(rows[0].value, sizeof(rows[0].value), "%s: %s",
                     bu_tr("手动", "Manual"), route_disp_name(route->manual_route));
            rows[0].tone = 2;
        }
    } else {
        snprintf(rows[0].value, sizeof(rows[0].value), "%s (%s)",
                 bu_tr("自动", "Auto"),
                 route_disp_name((rok && route) ? route->effective : BI_ROUTE_BUILTIN));
        rows[0].tone = 1;
    }

    /* 1. Bluetooth Headset / Switching */
    int bt_ready = (btok && bt && bt->daemon_running);
    rows[1].label = bu_tr("蓝牙耳机", "BT Headset");
    rows[1].is_choice = 1;
    if (bt_ready && bt->connected) {
        const char *nm = bt->dev_name[0] ? bt->dev_name : (bt->dev_mac[0] ? bt->dev_mac : "BT");
        snprintf(rows[1].value, sizeof(rows[1].value), "%s (%.18s)",
                 bu_tr("已连", "On"), nm);
        rows[1].tone = 1;
    } else if (bt_ready && bt->paired_count > 0) {
        snprintf(rows[1].value, sizeof(rows[1].value), "%s (%d %s)",
                 bu_tr("未连", "Off"), bt->paired_count, bu_tr("已配对", "paired"));
        rows[1].tone = 3;
    } else {
        snprintf(rows[1].value, sizeof(rows[1].value), "%s",
                 bu_tr("未连接 (按A连接)", "Disconnected"));
        rows[1].tone = 5;
    }

    /* 2. BT Codec */
    rows[2].label = bu_tr("蓝牙编码", "BT Codec");
    rows[2].is_choice = 1;
    if (bt_ready && bt->connected && bt->active_codec[0]) {
        snprintf(rows[2].value, sizeof(rows[2].value), "%s [%s]",
                 k_bt_codecs[ctx->bt_codec_idx].label, bt->active_codec);
        rows[2].tone = 2;
    } else {
        snprintf(rows[2].value, sizeof(rows[2].value), "%s",
                 k_bt_codecs[ctx->bt_codec_idx].label);
        rows[2].tone = 0;
    }

    /* 3. Global 10-Band EQ (active effective route) */
    BiAudioRoute eq_r = (rok && route) ? route->effective : BI_ROUTE_BUILTIN;
    BiEqShm eq;
    int eqok = (bi_eq_shm_read(eq_shm_path_for_route(eq_r), &eq) == 0);
    rows[3].label = bu_tr("全局 10段 EQ", "Global EQ");
    rows[3].is_choice = 1;
    if (eqok) {
        snprintf(rows[3].value, sizeof(rows[3].value), "%s (%s)",
                 eq.enabled ? bu_tr("开", "ON") : bu_tr("关", "OFF"),
                 route_disp_name(eq_r));
        rows[3].tone = eq.enabled ? 1 : 5;
    } else {
        snprintf(rows[3].value, sizeof(rows[3].value), "%s", bu_tr("未初始化", "N/A"));
        rows[3].tone = 5;
    }

    /* 4. SoC Undervolt Preset */
    BpTunePreset tp = ctx->screen_on_preset;
    rows[4].label = bu_tr("SoC 稳压预设", "SoC UV Preset");
    rows[4].is_choice = 1;
    tune_disp_name(tp, ctx->uv_tier, rows[4].value, sizeof(rows[4].value));
    rows[4].tone = (tp == BP_TUNE_STOCK) ? 0 : 1;
    if (ctx->adaptive) {
        if (ctx->ad_applied) {
            snprintf(rows[4].value, sizeof(rows[4].value), "%s · %dM×%d",
                     bu_tr("自适应", "Adaptive"), ctx->ad_khz / 1000, ctx->ad_cores);
        } else {
            snprintf(rows[4].value, sizeof(rows[4].value), "%s", bu_tr("自适应", "Adaptive"));
        }
        rows[4].tone = 1;
    }

    /* 5. SoC Undervolt Tier (Tested Conservative / Recommended / Aggressive) */
    int uvs = bp_cpu_uv_get_steps();
    rows[5].label = bu_tr("SoC 降压挡位", "SoC UV Tier");
    rows[5].is_choice = 1;
    {
        char uv_lbl[40];
        int cur_khz = bp_cpu_freq_step_khz(bp_cpu_freq_get_step());
        bp_cpu_uv_tier_label(ctx->uv_tier, cur_khz, (bu_lang_get() == BU_LANG_ZH), uv_lbl, sizeof(uv_lbl));
        if (ctx->tel.cpu_uv_mv > 0) {
            snprintf(rows[5].value, sizeof(rows[5].value), "%s · %dmV", uv_lbl, ctx->tel.cpu_uv_mv);
        } else {
            snprintf(rows[5].value, sizeof(rows[5].value), "%s", uv_lbl);
        }
    }
    rows[5].tone = (uvs > 0) ? 1 : ((ctx->uv_tier == BP_UV_OFF) ? 5 : 3);

    /* 6. Screen-Off Eco Mode */
    rows[6].label = bu_tr("锁屏省电", "Screen-Off Eco");
    rows[6].is_choice = 1;
    snprintf(rows[6].value, sizeof(rows[6].value), "%s", eco_disp_name(ctx->eco_mode));
    rows[6].tone = (ctx->eco_mode == BP_ECO_OFF) ? 5 : 2;

    /* 7. Thermal Wall */
    BpThermalMode tm = bp_thermal_get_mode();
    rows[7].label = bu_tr("温控墙", "Thermal Wall");
    rows[7].is_choice = 1;
    snprintf(rows[7].value, sizeof(rows[7].value), "%s", thermal_disp_name(tm));
    rows[7].tone = (tm == BP_THERMAL_STOCK) ? 0 : 3;

    /* 8. Brightness */
    int bl = bp_disp_get_brightness();
    if (bl < 0) bl = ctx->tel.backlight;
    rows[8].label = bu_tr("屏幕亮度", "Brightness");
    rows[8].is_choice = 1;
    snprintf(rows[8].value, sizeof(rows[8].value), "%d / 255", bl);
    rows[8].tone = 0;

    /* 9. Screen Dim */
    int dim = bp_dim_is_active();
    rows[9].label = bu_tr("夜间降暗", "Screen Dim");
    rows[9].is_choice = 1;
    snprintf(rows[9].value, sizeof(rows[9].value), "%s",
             dim ? bu_tr("开", "ON") : bu_tr("关", "OFF"));
    rows[9].tone = dim ? 3 : 5;

    /* 10. Perf OSD */
    rows[10].label = bu_tr("性能悬浮窗", "Perf OSD");
    rows[10].is_choice = 1;
    if (!ctx->osd_enabled) {
        snprintf(rows[10].value, sizeof(rows[10].value), "%s", bu_tr("关", "OFF"));
        rows[10].tone = 5;
    } else {
        snprintf(rows[10].value, sizeof(rows[10].value), "%s", osd_preset_name(ctx->osd_preset));
        rows[10].tone = 2;
    }

    /* 11. Bottom OTG 5V */
    int boost_on = ((ctx->tel.reg_19 & 0x10u) && (ctx->tel.reg_13 & 0x01u)) ||
                   (ctx->tel.usbc0_vmid_en && ctx->tel.usbc0_drivevbus_en);
    rows[11].label = bu_tr("底部 OTG 5V", "OTG 5V");
    rows[11].is_choice = 1;
    snprintf(rows[11].value, sizeof(rows[11].value), "%s",
             boost_on ? bu_tr("HOST 5V 开", "HOST 5V ON") : bu_tr("充电输入", "Device"));
    rows[11].tone = boost_on ? 1 : 3;

    /* 12. Power LED */
    BpChgLedMode lm = bp_pmic_get_chgled();
    rows[12].label = bu_tr("电源指示灯", "Power LED");
    rows[12].is_choice = 1;
    snprintf(rows[12].value, sizeof(rows[12].value), "%s", chgled_label(lm));
    rows[12].tone = (lm == BP_CHGLED_RED) ? 4 : ((lm == BP_CHGLED_GREEN) ? 1 : 0);

    /* 13. Charge limit */
    rows[13].label = bu_tr("充电上限", "Charge Limit");
    rows[13].is_choice = 1;
    {
        const char *st = ctx->chg_broken  ? bu_tr(" · 不支持", " · unsupported")
                       : ctx->chg_holding ? bu_tr(" · 已停充", " · holding") : "";
        snprintf(rows[13].value, sizeof(rows[13].value), "%s%s", charge_stop_name(charge_stop_index(ctx)), st);
        rows[13].tone = ctx->chg_broken ? 4 : ctx->chg_holding ? 2 : ctx->chg.stop_pct ? 1 : 5;
    }

    /* 14. Exit Daemon */
    rows[14].label = bu_tr("退出守护", "Exit Daemon");
    rows[14].is_choice = 0;
    snprintf(rows[14].value, sizeof(rows[14].value), "%s", bu_tr("按 A 复原并退出", "Press A to exit"));
    rows[14].tone = 4;
}

static void adjust_overlay_row(DaemonCtx *ctx, int idx, int delta, int is_press_a) {
    switch (idx) {
    case 0: { /* Audio Route */
        BiAudioRouteState st;
        memset(&st, 0, sizeof(st));
        (void)bi_audio_route_read(&st, NULL);
        int cur_mode = st.manual_override ? (1 + (int)st.manual_route) : 0;
        int nxt = (cur_mode + delta + 4) % 4;
        if (nxt == 0) {
            st.manual_override = 0;
        } else {
            st.manual_override = 1;
            st.manual_route = (BiAudioRoute)(nxt - 1);
            st.effective = st.manual_route;
        }
        st.updated_ms = (uint64_t)bp_now_ms();
        (void)bi_audio_route_write(&st);
        break;
    }
    case 1: { /* BT Headset quick-switch across paired list, or toggle when <= 1 */
        BiBtState bt;
        if (bi_bt_state_read(&bt, NULL) == 0 && bt.paired_count >= 2) {
            int cur_i = 0;
            for (int i = 0; i < bt.paired_count; i++) {
                if (bt.paired[i].connected ||
                    (bt.dev_mac[0] && strcasecmp(bt.paired[i].mac, bt.dev_mac) == 0)) {
                    cur_i = i;
                    break;
                }
            }
            int nxt = (cur_i + delta + bt.paired_count) % bt.paired_count;
            char cmd[64];
            snprintf(cmd, sizeof(cmd), "switch %s", bt.paired[nxt].mac);
            (void)bi_bt_send_cmd(cmd);
        } else if (bi_bt_state_read(&bt, NULL) == 0 && bt.connected) {
            (void)bi_bt_send_cmd("disconnect");
        } else {
            (void)bi_bt_send_cmd("connect");
        }
        break;
    }
    case 2: { /* BT Codec */
        ctx->bt_codec_idx = (ctx->bt_codec_idx + delta + 6) % 6;
        char cmd[48];
        snprintf(cmd, sizeof(cmd), "codec_preset %s", k_bt_codecs[ctx->bt_codec_idx].token);
        (void)bi_bt_send_cmd(cmd);
        break;
    }
    case 3: { /* Global 10-Band EQ */
        BiAudioRouteState rst;
        memset(&rst, 0, sizeof(rst));
        BiAudioRoute eq_r = (bi_audio_route_read(&rst, NULL) == 0) ? rst.effective : BI_ROUTE_BUILTIN;
        const char *shm_p = eq_shm_path_for_route(eq_r);
        BiEqShm eq;
        if (bi_eq_shm_read(shm_p, &eq) == 0) {
            apply_global_eq_toggle(eq_r, eq.enabled ? 0 : 1);
        } else {
            char cmd[48];
            snprintf(cmd, sizeof(cmd), "eq_toggle %s", eq_cmd_target_for_route(eq_r));
            (void)bi_usbaudio_send_cmd(cmd);
        }
        break;
    }
    case 4: { /* SoC Undervolt Preset */
        osd_pick_tune(ctx, (osd_tune_index(ctx) + delta + OSD_TUNE_CHOICES) % OSD_TUNE_CHOICES);
        break;
    }
    case 5: { /* SoC Undervolt Tier (Tested Off / Conservative / Recommended / Aggressive) */
        BpUvTier nxt = (BpUvTier)(((int)ctx->uv_tier + delta + BP_UV_TIER_COUNT) % BP_UV_TIER_COUNT);
        ctx->uv_tier = nxt;
        ctx->has_manual_uv = 0;
        int rc = bp_cpu_uv_set_tier(nxt);
        ctx->custom_uv_steps = bp_cpu_uv_get_steps();
        ctx->ad_khz = 0; /* adaptive: adapt_step() writes clock and voltage again */
        save_power_conf(ctx);
        if (rc == 1) {
            osd_render_notice(bu_tr("已设降压挡位，选稳压预设后生效", "Tier saved; pick SoC preset to apply"), 1800);
        }
        break;
    }
    case 6: { /* Screen-Off Eco Mode */
        int cur = (int)ctx->eco_mode;
        ctx->eco_mode = (BpEcoMode)((cur + delta + BP_ECO_COUNT) % BP_ECO_COUNT);
        bp_eco_set_mode(ctx->eco_mode);
        save_power_conf(ctx);
        break;
    }
    case 7: { /* Thermal Wall */
        int cur = (int)bp_thermal_get_mode();
        ctx->thermal_mode = (BpThermalMode)((cur + delta + BP_THERMAL_COUNT) % BP_THERMAL_COUNT);
        bp_thermal_set_mode(ctx->thermal_mode);
        save_power_conf(ctx);
        break;
    }
    case 8: { /* Brightness */
        int cur = bp_disp_get_brightness();
        if (cur < 0) cur = 128;
        int nxt = cur + delta * 25;
        if (nxt < 10) nxt = 10;
        if (nxt > 255) nxt = 255;
        (void)bp_disp_set_brightness(nxt);
        break;
    }
    case 9: { /* Screen Dim */
        int dim = bp_dim_is_active();
        bp_dim_set(!dim, 10, 120);
        break;
    }
    case 10: { /* Perf OSD */
        int cur = ctx->osd_enabled ? (1 + (int)ctx->osd_preset) : 0;
        int total = 1 + OSD_PRESET_COUNT;
        int nxt = (cur + delta + total) % total;
        if (nxt == 0) {
            ctx->osd_enabled = 0;
            osd_render_hide();
        } else {
            ctx->osd_enabled = 1;
            ctx->osd_preset = (OsdPreset)(nxt - 1);
            osd_render_hide();
            push_live_osd(ctx);
        }
        break;
    }
    case 11: { /* OTG 5V */
        int boost_on = ((ctx->tel.reg_19 & 0x10u) && (ctx->tel.reg_13 & 0x01u)) ||
                       (ctx->tel.usbc0_vmid_en && ctx->tel.usbc0_drivevbus_en);
        (void)bp_pmic_set_usbc0_host_5v(!boost_on);
        break;
    }
    case 12: { /* Power LED */
        int nxt = ((int)bp_pmic_get_chgled() + delta + BP_CHGLED_COUNT) % BP_CHGLED_COUNT;
        (void)bp_pmic_set_chgled((BpChgLedMode)nxt);
        break;
    }
    case 13: { /* Charge limit */
        int nxt = (charge_stop_index(ctx) + delta + 3) % 3;
        charge_set_stop(ctx, k_charge_stops[nxt]);
        break;
    }
    case 14: /* Exit Daemon */
        if (is_press_a) g_running = 0;
        break;
    default:
        break;
    }
}

static int run_subpopup_menu(const char *title,
                             const char *const *options, int opt_count,
                             int init_sel, int active_idx,
                             int *out_close_all) {
    if (!options || opt_count <= 0) return -1;
    int sel = (init_sel >= 0 && init_sel < opt_count) ? init_sel : 0;
    int redraw = 1;
    uint32_t last_push_ms = 0;

    while (g_running) {
        if (bp_disp_get_brightness() == 0) {
            if (out_close_all) *out_close_all = 1;
            return -1;
        }
        uint32_t now = bp_now_ms();
        if (redraw || (now - last_push_ms) >= 1200u) {
            osd_render_subpopup_push(title, options, opt_count, sel, active_idx,
                                     bu_tr("上下选择  A 确认  B 返回", "Up/Dn Pick  A Confirm  B Back"),
                                     2600);
            last_push_ms = now;
            redraw = 0;
        }

        BpInputEvent evs[16];
        int combo_close = 0;
        int n = bp_overlay_poll_wait(evs, 16, &combo_close, 80);
        if (combo_close) {
            if (out_close_all) *out_close_all = 1;
            return -1;
        }
        for (int i = 0; i < n; i++) {
            BpButton b = evs[i].btn;
            if (b == BP_BTN_UP || b == BP_BTN_L2) {
                sel = (sel + opt_count - 1) % opt_count;
                redraw = 1;
            } else if (b == BP_BTN_DOWN || b == BP_BTN_R2) {
                sel = (sel + 1) % opt_count;
                redraw = 1;
            } else if (b == BP_BTN_A) {
                return sel;
            } else if (b == BP_BTN_B) {
                return -1;
            }
        }
    }
    return -1;
}

static void open_row_subpopup(DaemonCtx *ctx, int row_idx, int *out_close_all) {
    switch (row_idx) {
    case 0: { /* Audio Route */
        BiAudioRouteState st;
        memset(&st, 0, sizeof(st));
        (void)bi_audio_route_read(&st, NULL);
        int cur = st.manual_override ? (1 + (int)st.manual_route) : 0;
        const char *opts[4] = {
            bu_tr("自动优先 (USB > 蓝牙 > 本机)", "Auto (USB > BT > Builtin)"),
            bu_tr("手动: 本机扬声器/耳机",        "Manual: Builtin"),
            bu_tr("手动: 蓝牙音频",               "Manual: Bluetooth"),
            bu_tr("手动: USB DAC",               "Manual: USB DAC")
        };
        int ch = run_subpopup_menu(bu_tr("选择音频路由", "Select Audio Route"),
                                   opts, 4, cur, cur, out_close_all);
        if (ch >= 0) {
            if (ch == 0) st.manual_override = 0;
            else {
                st.manual_override = 1;
                st.manual_route = (BiAudioRoute)(ch - 1);
                st.effective = st.manual_route;
            }
            st.updated_ms = (uint64_t)bp_now_ms();
            (void)bi_audio_route_write(&st);
        }
        break;
    }
    case 1: { /* BT Headset switching popup */
        BiBtState bt;
        memset(&bt, 0, sizeof(bt));
        (void)bi_bt_state_read(&bt, NULL);

        const char *opts[BI_BT_MAX_PAIRED + 2];
        char bufs[BI_BT_MAX_PAIRED + 2][96];
        int cnt = 0;
        int active_i = -1;

        for (int i = 0; i < bt.paired_count && i < BI_BT_MAX_PAIRED; i++) {
            const char *nm = bt.paired[i].name[0] ? bt.paired[i].name : bt.paired[i].mac;
            const char *tail = (strlen(bt.paired[i].mac) >= 5)
                               ? (bt.paired[i].mac + strlen(bt.paired[i].mac) - 5)
                               : bt.paired[i].mac;
            snprintf(bufs[cnt], sizeof(bufs[cnt]), "%.48s [%s]", nm, tail);
            opts[cnt] = bufs[cnt];
            if (bt.paired[i].connected ||
                (bt.connected && bt.dev_mac[0] && strcasecmp(bt.paired[i].mac, bt.dev_mac) == 0)) {
                active_i = cnt;
            }
            cnt++;
        }

        int act_idx = cnt;
        snprintf(bufs[cnt], sizeof(bufs[cnt]), "%s",
                 bt.connected ? bu_tr("断开当前耳机", "Disconnect Headset")
                              : bu_tr("重连默认耳机", "Connect Default Headset"));
        opts[cnt] = bufs[cnt];
        cnt++;

        int init_sel = (active_i >= 0) ? active_i : 0;
        int ch = run_subpopup_menu(bu_tr("蓝牙耳机选择/切换", "Select BT Headset"),
                                   opts, cnt, init_sel, active_i, out_close_all);
        if (ch >= 0) {
            if (ch == act_idx) {
                (void)bi_bt_send_cmd(bt.connected ? "disconnect" : "connect");
            } else if (ch < bt.paired_count) {
                char cmd[64];
                snprintf(cmd, sizeof(cmd), "switch %s", bt.paired[ch].mac);
                (void)bi_bt_send_cmd(cmd);
            }
        }
        break;
    }
    case 2: { /* BT Codec */
        const char *opts[6];
        for (int i = 0; i < 6; i++) opts[i] = k_bt_codecs[i].label;
        int ch = run_subpopup_menu(bu_tr("选择蓝牙编码", "Select BT Codec"),
                                   opts, 6, ctx->bt_codec_idx, ctx->bt_codec_idx, out_close_all);
        if (ch >= 0) {
            ctx->bt_codec_idx = ch;
            char cmd[48];
            snprintf(cmd, sizeof(cmd), "codec_preset %s", k_bt_codecs[ch].token);
            (void)bi_bt_send_cmd(cmd);
        }
        break;
    }
    case 3: { /* Global 10-Band EQ */
        BiAudioRouteState rst;
        memset(&rst, 0, sizeof(rst));
        BiAudioRoute eq_r = (bi_audio_route_read(&rst, NULL) == 0) ? rst.effective : BI_ROUTE_BUILTIN;
        const char *shm_p = eq_shm_path_for_route(eq_r);
        BiEqShm eq;
        if (bi_eq_shm_read(shm_p, &eq) == 0) {
            const char *opts[2] = { bu_tr("关 (直通)", "OFF (Bypass)"), bu_tr("开 (10段EQ生效)", "ON (10-Band EQ)") };
            int cur = eq.enabled ? 1 : 0;
            char title[64];
            snprintf(title, sizeof(title), "%s (%s)", bu_tr("全局 10段 EQ", "Global EQ"), route_disp_name(eq_r));
            int ch = run_subpopup_menu(title, opts, 2, cur, cur, out_close_all);
            if (ch >= 0 && ch != cur) {
                apply_global_eq_toggle(eq_r, ch);
            }
        }
        break;
    }
    case 4: { /* SoC Undervolt Preset */
        char bufs[BP_TUNE_COUNT][64];
        const char *opts[OSD_TUNE_CHOICES];
        for (int i = 0; i < BP_TUNE_COUNT; i++) {
            tune_disp_name((BpTunePreset)i, ctx->uv_tier, bufs[i], sizeof(bufs[i]));
            opts[i] = bufs[i];
        }
        opts[OSD_TUNE_ADAPTIVE] = bu_tr("自适应 (按应用负载)", "Adaptive (by app load)");
        int cur = osd_tune_index(ctx);
        int ch = run_subpopup_menu(bu_tr("SoC 稳压预设 (含 tcs4838 降压)", "SoC Undervolt Presets"),
                                   opts, OSD_TUNE_CHOICES, cur, cur, out_close_all);
        if (ch >= 0) osd_pick_tune(ctx, ch);
        break;
    }
    case 5: { /* SoC Undervolt Tier (Tested Off / Conservative / Recommended / Aggressive) */
        int cur_khz = bp_cpu_freq_step_khz(bp_cpu_freq_get_step());
        int is_zh = (bu_lang_get() == BU_LANG_ZH);
        char bufs[BP_UV_TIER_COUNT][48];
        const char *opts[BP_UV_TIER_COUNT];
        for (int i = 0; i < BP_UV_TIER_COUNT; i++) {
            bp_cpu_uv_tier_label((BpUvTier)i, cur_khz, is_zh, bufs[i], sizeof(bufs[i]));
            opts[i] = bufs[i];
        }
        int cur = (int)ctx->uv_tier;
        if (cur < 0 || cur >= BP_UV_TIER_COUNT) cur = BP_UV_RECOMMENDED;
        int ch = run_subpopup_menu(bu_tr("SoC 降压挡位 (实测分频表)", "SoC Undervolt Tier (Tested)"),
                                   opts, BP_UV_TIER_COUNT, cur, cur, out_close_all);
        if (ch >= 0) {
            ctx->uv_tier = (BpUvTier)ch;
            ctx->has_manual_uv = 0;
            int rc = bp_cpu_uv_set_tier(ctx->uv_tier);
            ctx->custom_uv_steps = bp_cpu_uv_get_steps();
            ctx->ad_khz = 0; /* adaptive: adapt_step() writes clock and voltage again */
            save_power_conf(ctx);
            if (rc == 1) {
                osd_render_notice(bu_tr("已设降压挡位，选稳压预设后生效", "Tier saved; pick SoC preset to apply"), 1800);
            }
        }
        break;
    }
    case 6: { /* Screen-Off Eco Mode */
        const char *opts[BP_ECO_COUNT];
        for (int i = 0; i < BP_ECO_COUNT; i++) opts[i] = eco_disp_name((BpEcoMode)i);
        int cur = (int)ctx->eco_mode;
        int ch = run_subpopup_menu(bu_tr("锁屏低功耗模式", "Screen-Off Eco Mode"),
                                   opts, BP_ECO_COUNT, cur, cur, out_close_all);
        if (ch >= 0) {
            ctx->eco_mode = (BpEcoMode)ch;
            bp_eco_set_mode(ctx->eco_mode);
            save_power_conf(ctx);
        }
        break;
    }
    case 7: { /* Thermal Wall */
        const char *opts[BP_THERMAL_COUNT];
        for (int i = 0; i < BP_THERMAL_COUNT; i++) opts[i] = thermal_disp_name((BpThermalMode)i);
        int cur = (int)bp_thermal_get_mode();
        int ch = run_subpopup_menu(bu_tr("温控墙模式", "Thermal Wall Mode"),
                                   opts, BP_THERMAL_COUNT, cur, cur, out_close_all);
        if (ch >= 0) {
            ctx->thermal_mode = (BpThermalMode)ch;
            bp_thermal_set_mode(ctx->thermal_mode);
            save_power_conf(ctx);
        }
        break;
    }
    case 8: { /* Brightness Presets */
        static const int k_bls[8] = { 20, 50, 85, 120, 155, 190, 225, 255 };
        const char *opts[8];
        char bufs[8][32];
        int cur = bp_disp_get_brightness();
        int best = 0, best_d = 9999;
        for (int i = 0; i < 8; i++) {
            snprintf(bufs[i], sizeof(bufs[i]), "%d / 255 (%d%%)", k_bls[i], (k_bls[i] * 100) / 255);
            opts[i] = bufs[i];
            int d = abs(cur - k_bls[i]);
            if (d < best_d) { best_d = d; best = i; }
        }
        int ch = run_subpopup_menu(bu_tr("屏幕亮度预设", "Brightness Presets"),
                                   opts, 8, best, best, out_close_all);
        if (ch >= 0) (void)bp_disp_set_brightness(k_bls[ch]);
        break;
    }
    case 9: { /* Screen Dim */
        const char *opts[2] = { bu_tr("关 (恢复原亮度)", "OFF"), bu_tr("开 (夜间低亮降暗)", "ON (Night Dim)") };
        int cur = bp_dim_is_active() ? 1 : 0;
        int ch = run_subpopup_menu(bu_tr("夜间降暗", "Screen Dim"),
                                   opts, 2, cur, cur, out_close_all);
        if (ch >= 0 && ch != cur) bp_dim_set(ch, 10, 120);
        break;
    }
    case 10: { /* Perf OSD Preset */
        const char *opts[1 + OSD_PRESET_COUNT];
        opts[0] = bu_tr("关 (隐藏悬浮窗)", "OFF");
        for (int i = 0; i < OSD_PRESET_COUNT; i++) opts[1 + i] = osd_preset_name((OsdPreset)i);
        int cur = ctx->osd_enabled ? (1 + (int)ctx->osd_preset) : 0;
        int ch = run_subpopup_menu(bu_tr("性能悬浮窗样式", "Perf OSD Style"),
                                   opts, 1 + OSD_PRESET_COUNT, cur, cur, out_close_all);
        if (ch >= 0) {
            if (ch == 0) {
                ctx->osd_enabled = 0;
                osd_render_hide();
            } else {
                ctx->osd_enabled = 1;
                ctx->osd_preset = (OsdPreset)(ch - 1);
                osd_render_hide();
                push_live_osd(ctx);
            }
        }
        break;
    }
    case 11: { /* OTG 5V */
        const char *opts[2] = { bu_tr("充电输入模式 (Device)", "Device Input"), bu_tr("对外供电 5V (HOST)", "HOST 5V Output") };
        int cur = (((ctx->tel.reg_19 & 0x10u) && (ctx->tel.reg_13 & 0x01u)) ||
                   (ctx->tel.usbc0_vmid_en && ctx->tel.usbc0_drivevbus_en)) ? 1 : 0;
        int ch = run_subpopup_menu(bu_tr("底部 USB-C OTG 5V", "Bottom OTG 5V"),
                                   opts, 2, cur, cur, out_close_all);
        if (ch >= 0 && ch != cur) (void)bp_pmic_set_usbc0_host_5v(ch);
        break;
    }
    case 12: { /* Power LED */
        const char *opts[BP_CHGLED_COUNT];
        for (int i = 0; i < BP_CHGLED_COUNT; i++) opts[i] = chgled_label((BpChgLedMode)i);
        int cur = (int)bp_pmic_get_chgled();
        int ch = run_subpopup_menu(bu_tr("电源指示灯模式", "Power LED Mode"),
                                   opts, BP_CHGLED_COUNT, cur, cur, out_close_all);
        if (ch >= 0) (void)bp_pmic_set_chgled((BpChgLedMode)ch);
        break;
    }
    case 13: { /* Charge limit */
        const char *opts[3];
        for (int i = 0; i < 3; i++) opts[i] = charge_stop_name(i);
        int cur = charge_stop_index(ctx);
        int ch = run_subpopup_menu(bu_tr("插电时的充电上限", "Charge Limit While Plugged In"),
                                   opts, 3, cur, cur, out_close_all);
        if (ch >= 0) charge_set_stop(ctx, k_charge_stops[ch]);
        break;
    }
    case 14:
        g_running = 0;
        break;
    default:
        break;
    }
}

static int poll_overlay_ipc(DaemonCtx *ctx,
                            BiBtState *bt, int *bt_ok, BiFileCache *bt_c,
                            BiAudioRouteState *rt, int *rt_ok, BiFileCache *rt_c,
                            uint32_t *eq_ver, int *eq_en,
                            int force) {
    int changed = 0;
    if (force) {
        bt_c->valid = 0;
        rt_c->valid = 0;
    }
    if (ctx && sync_bt_codec_idx_from_conf(ctx)) changed = 1;

    BiBtState tmp_bt;
    int brc = bi_bt_state_read(&tmp_bt, bt_c);
    if (brc == 0) {
        if (!*bt_ok ||
            tmp_bt.connected != bt->connected ||
            tmp_bt.daemon_running != bt->daemon_running ||
            tmp_bt.paired_count != bt->paired_count ||
            strcmp(tmp_bt.dev_mac, bt->dev_mac) != 0 ||
            strcmp(tmp_bt.dev_name, bt->dev_name) != 0 ||
            strcmp(tmp_bt.active_codec, bt->active_codec) != 0) {
            changed = 1;
        }
        *bt = tmp_bt;
        *bt_ok = 1;
    } else if (brc < 0 && *bt_ok) {
        memset(bt, 0, sizeof(*bt));
        *bt_ok = 0;
        changed = 1;
    }

    BiAudioRouteState tmp_rt;
    int rrc = bi_audio_route_read(&tmp_rt, rt_c);
    if (rrc == 0) {
        if (!*rt_ok ||
            tmp_rt.effective != rt->effective ||
            tmp_rt.auto_route != rt->auto_route ||
            tmp_rt.manual_override != rt->manual_override ||
            tmp_rt.manual_route != rt->manual_route) {
            changed = 1;
        }
        *rt = tmp_rt;
        *rt_ok = 1;
    } else if (rrc < 0 && *rt_ok) {
        memset(rt, 0, sizeof(*rt));
        *rt_ok = 0;
        changed = 1;
    }

    if (eq_ver && eq_en) {
        BiAudioRoute eq_r = (*rt_ok) ? rt->effective : BI_ROUTE_BUILTIN;
        BiEqShm eq;
        if (bi_eq_shm_read(eq_shm_path_for_route(eq_r), &eq) == 0) {
            uint32_t nv = eq.version;
            int ne = eq.enabled ? 1 : 0;
            if (nv != *eq_ver || ne != *eq_en) {
                *eq_ver = nv;
                *eq_en = ne;
                changed = 1;
            }
        }
    }

    return changed;
}

/* MENU+SELECT is the stock OSD's panel shortcut. It is free only while brick_osd is running
 * (it freezes trimui_osdd); otherwise stay silent so two panels never stack. */
static int stock_osd_replaced(void) {
    FILE *f = fopen("/tmp/brick_osd.pid", "r");
    if (!f) return 0;
    int pid = 0;
    int got = fscanf(f, "%d", &pid);
    fclose(f);
    if (got != 1 || pid <= 0) return 0;
    char path[48], comm[32] = "";
    snprintf(path, sizeof(path), "/proc/%d/comm", pid);
    f = fopen(path, "r");
    if (!f) return 0;
    if (!fgets(comm, sizeof(comm), f)) comm[0] = '\0';
    fclose(f);
    return strncmp(comm, "brick_osd", 9) == 0;
}

static void run_overlay_menu(DaemonCtx *ctx) {
    bu_lang_reload();
    if (bu_theme_reload_if_changed() > 0) osd_render_invalidate_fonts();
    load_power_conf(ctx);
    load_charge_conf(ctx);
    (void)sync_bt_codec_idx_from_conf(ctx);

    BiFileCache route_cache, bt_cache;
    memset(&route_cache, 0, sizeof(route_cache));
    memset(&bt_cache, 0, sizeof(bt_cache));

    BiBtState cur_bt;
    BiAudioRouteState cur_route;
    memset(&cur_bt, 0, sizeof(cur_bt));
    memset(&cur_route, 0, sizeof(cur_route));
    int bt_ok = 0;
    int route_ok = 0;
    uint32_t eq_ver = 0;
    int eq_en = -1;
    (void)poll_overlay_ipc(ctx, &cur_bt, &bt_ok, &bt_cache,
                           &cur_route, &route_ok, &route_cache,
                           &eq_ver, &eq_en, 1);

    int sel = 0;
    int bl0 = bp_disp_get_brightness();
    if (bl0 == 0) {
        check_screen_eco(ctx, bl0);
        return;
    }
    if (bp_overlay_grab_start() < 0) {
        return;
    }
    bp_pmic_sampler_set_context(bl0 >= 0 ? bl0 : 128, 0, 1);
    bp_pmic_sampler_get_snapshot(&ctx->tel, ctx->hist_pwr, ctx->hist_vbat, ctx->hist_cpu,
                                 &ctx->hist_head, &ctx->hist_count);
    OsdMenuRow rows[PT_OV_ROWS];
    build_overlay_rows(ctx, &cur_route, route_ok, &cur_bt, bt_ok, rows);
    {
        const char *ftr = bu_tr("方向键选  L2/R2快切  A子菜单  B关闭",
                                "D-Pad Nav  L2/R2 Quick  A Submenu  B Close");
        osd_render_menu_push(&ctx->tel, rows, PT_OV_ROWS, sel, ftr, 3000);
    }

    int menu_open = 1;
    int need_redraw = 0;
    int rows_dirty = 0;
    uint32_t last_menu_ms = bp_now_ms();
    uint32_t last_osd_ms  = 0;
    uint32_t last_ipc_ms  = bp_now_ms();
    uint32_t last_bl_ms   = last_ipc_ms;
    int bl = bl0;

    while (menu_open && g_running) {
        uint32_t loop_now = bp_now_ms();
        if ((loop_now - last_bl_ms) >= 250u) {
            bl = bp_disp_get_brightness();
            last_bl_ms = loop_now;
            if (bl == 0) {
                menu_open = 0;
                check_screen_eco(ctx, bl);
                break;
            }
            bp_pmic_sampler_set_context(bl >= 0 ? bl : 128, 0, 1);
        }

        if (need_redraw) {
            if (rows_dirty) {
                bp_pmic_sampler_get_snapshot(&ctx->tel, ctx->hist_pwr, ctx->hist_vbat, ctx->hist_cpu,
                                             &ctx->hist_head, &ctx->hist_count);
                build_overlay_rows(ctx, &cur_route, route_ok, &cur_bt, bt_ok, rows);
                rows_dirty = 0;
            }
            const char *ftr = (sel == 10)
                ? bu_tr("方向键选  L2/R2快切  A子菜单  X位置 Y透明度  B关闭",
                        "D-Pad Nav  L2/R2 Quick  A Sub  X Pos Y Alpha  B Close")
                : bu_tr("方向键选  L2/R2快切  A子菜单  B关闭",
                        "D-Pad Nav  L2/R2 Quick  A Submenu  B Close");
            osd_render_menu_push(&ctx->tel, rows, PT_OV_ROWS, sel, ftr, 3000);
            last_menu_ms = bp_now_ms();
            need_redraw = 0;
        }

        BpInputEvent evs[16];
        int combo_close = 0;
        int n = bp_overlay_poll_wait(evs, 16, &combo_close, 50);
        if (combo_close) {
            menu_open = 0;
            break;
        }
        int left_n = (PT_OV_ROWS + 1) / 2;
        int right_n = PT_OV_ROWS - left_n;
        int pending_l2r2 = 0;
        for (int i = 0; i < n && menu_open && g_running; i++) {
            BpButton b = evs[i].btn;
            if (b == BP_BTN_L2) { pending_l2r2--; continue; }
            if (b == BP_BTN_R2) { pending_l2r2++; continue; }
            if (pending_l2r2 != 0) {
                adjust_overlay_row(ctx, sel, pending_l2r2, 0);
                pending_l2r2 = 0;
                (void)poll_overlay_ipc(ctx, &cur_bt, &bt_ok, &bt_cache,
                                       &cur_route, &route_ok, &route_cache, &eq_ver, &eq_en, 1);
                rows_dirty = 1;
                need_redraw = 1;
            }
            if (b == BP_BTN_B) {
                menu_open = 0;
                break;
            } else if (b == BP_BTN_UP) {
                if (sel < left_n) {
                    sel = (sel + left_n - 1) % left_n;
                } else {
                    int r = sel - left_n;
                    r = (r + right_n - 1) % right_n;
                    sel = left_n + r;
                }
                need_redraw = 1;
            } else if (b == BP_BTN_DOWN) {
                if (sel < left_n) {
                    sel = (sel + 1) % left_n;
                } else {
                    int r = sel - left_n;
                    r = (r + 1) % right_n;
                    sel = left_n + r;
                }
                need_redraw = 1;
            } else if (b == BP_BTN_LEFT || b == BP_BTN_RIGHT) {
                if (sel < left_n) {
                    int r = sel;
                    if (r >= right_n) r = right_n - 1;
                    sel = left_n + r;
                } else {
                    int r = sel - left_n;
                    sel = r;
                }
                need_redraw = 1;
            } else if (b == BP_BTN_A) {
                int close_all = 0;
                open_row_subpopup(ctx, sel, &close_all);
                if (close_all || !g_running) {
                    menu_open = 0;
                    break;
                }
                (void)poll_overlay_ipc(ctx, &cur_bt, &bt_ok, &bt_cache,
                                       &cur_route, &route_ok, &route_cache, &eq_ver, &eq_en, 1);
                rows_dirty = 1;
                need_redraw = 1;
            } else if (b == BP_BTN_X && sel == 10) {
                ctx->osd_corner = (OsdCorner)(((int)ctx->osd_corner + 1) % OSD_CORNER_COUNT);
                if (ctx->osd_enabled) push_live_osd(ctx);
                rows_dirty = 1;
                need_redraw = 1;
            } else if (b == BP_BTN_Y && sel == 10) {
                ctx->osd_alpha = (OsdAlphaLevel)(((int)ctx->osd_alpha + 1) % OSD_ALPHA_COUNT);
                if (ctx->osd_enabled) push_live_osd(ctx);
                rows_dirty = 1;
                need_redraw = 1;
            }
        }
        if (pending_l2r2 != 0 && menu_open && g_running) {
            adjust_overlay_row(ctx, sel, pending_l2r2, 0);
            (void)poll_overlay_ipc(ctx, &cur_bt, &bt_ok, &bt_cache,
                                   &cur_route, &route_ok, &route_cache, &eq_ver, &eq_en, 1);
            rows_dirty = 1;
            need_redraw = 1;
        }

        uint32_t now = bp_now_ms();
        if (menu_open && g_running && (now - last_ipc_ms) >= 250u) {
            if (poll_overlay_ipc(ctx, &cur_bt, &bt_ok, &bt_cache,
                                 &cur_route, &route_ok, &route_cache, &eq_ver, &eq_en, 0)) {
                rows_dirty = 1;
                need_redraw = 1;
            }
            last_ipc_ms = now;
        }

        if (ctx->osd_enabled && (now - last_osd_ms) >= 1000u) {
            push_live_osd(ctx);
            last_osd_ms = now;
        }
        if (!need_redraw && (now - last_menu_ms) >= 1000u) {
            rows_dirty = 1;
            need_redraw = 1;
        }

        poll_ctl_fifo(ctx);
    }

    osd_render_menu_hide();
    bp_overlay_grab_stop();
    osd_render_release_menu_buffers();
    malloc_trim(0);
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

    (void)setsid();
    for (int fd = 3; fd < 256; fd++) close(fd);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sig;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    /* Never pass BP_INIT_POWERKEY: BrickToDAP shell owns the power key exclusively! */
    if (bp_init(BP_INIT_PMIC | BP_INIT_DISPLAY | BP_INIT_LED | BP_INIT_SIGNALS | BP_INIT_INPUT) != 0) {
        return 1;
    }
    write_pid_file();
    ctl_fifo_init();
    bp_pmic_sampler_start();
    bu_lang_reload();
    (void)bu_theme_reload_if_changed();
    osd_render_prewarm();
    bp_js0_drain();
    malloc_trim(0);

    DaemonCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.osd_enabled      = 0;
    ctx.osd_preset       = OSD_PRESET_RTSS;
    ctx.osd_corner       = OSD_CORNER_TL;
    ctx.osd_alpha        = OSD_ALPHA_HIGH;
    ctx.bt_codec_idx     = 0;
    ctx.screen_on_preset = BP_TUNE_STOCK;
    ctx.uv_tier          = BP_UV_RECOMMENDED;
    ctx.eco_mode         = BP_ECO_BALANCED; /* a dark panel alone does not slow the SoC */
    ctx.thermal_mode     = BP_THERMAL_STOCK;

    load_power_conf(&ctx);
    load_charge_conf(&ctx);
    charge_release(&ctx);       /* undo whatever a killed predecessor left behind */
    charge_tick(&ctx);
    int init_bl = bp_disp_get_brightness();
    ctx.screen_is_off = (init_bl == 0) ? 1 : 0;
    if (ctx.thermal_mode != BP_THERMAL_STOCK) bp_thermal_set_mode(ctx.thermal_mode);
    if (ctx.screen_is_off && ctx.eco_mode != BP_ECO_OFF) {
        bp_eco_apply_screen_off();
        write_powertuner_state_json(&ctx);
    } else if (!ctx.screen_is_off && ctx.screen_on_preset != BP_TUNE_STOCK) {
        apply_screen_on_tune(&ctx);
    } else {
        write_powertuner_state_json(&ctx);
    }

    uint32_t last_osd_ms = 0;
    uint32_t last_shell_chk_ms = 0;
    uint32_t last_eco_chk_ms = 0;
    uint32_t last_chg_ms = 0;
    int shell_active = 0;
    int js_was_masked = 0;

    while (g_running) {
        uint32_t now = bp_now_ms();
        if (last_eco_chk_ms == 0 || (now - last_eco_chk_ms) >= 500u) {
            int bl = bp_disp_get_brightness();
            check_screen_eco(&ctx, bl);
            bp_pmic_sampler_set_context(bl >= 0 ? bl : 128, (bl == 0), ctx.osd_enabled);
            last_eco_chk_ms = now;
        }
        if ((now - last_chg_ms) >= 5000u) {
            charge_tick(&ctx);
            last_chg_ms = now;
        }
        if ((now - last_shell_chk_ms) >= 1000u) {
            reap_app_tune(&ctx);
            shell_active = bi_is_shell_active();
            /* Passive background LED telemetry only when shell/players haven't claimed LEDs */
            if (!shell_active) {
                char owner[32] = "";
                if (!bp_led_current_owner(owner, sizeof(owner))) {
                    bp_pmic_sampler_get_snapshot(&ctx.tel, NULL, NULL, NULL, NULL, NULL);
                }
            }
            last_shell_chk_ms = now;
        }

        /* Buttons pressed while the panel was dark are only queued in the kernel: forget them on wake */
        if (js_was_masked && !ctx.screen_is_off) {
            bp_js0_drain();
            js_was_masked = 0;
        }
        if (!ctx.screen_is_off && bp_js0_poll_bg_hotkey() == BP_HK_OVERLAY_MENU && stock_osd_replaced()) {
            run_overlay_menu(&ctx);
            last_eco_chk_ms = 0;
            if (!g_running) break;
            if (ctx.osd_enabled) {
                push_live_osd(&ctx);
                last_osd_ms = bp_now_ms();
            } else {
                osd_render_hide();
                osd_render_release_menu_buffers();
                malloc_trim(0);
            }
        }

        poll_ctl_fifo(&ctx);
        adapt_step(&ctx);

        now = bp_now_ms();
        osd_render_tick(now);
        if (ctx.osd_enabled && !ctx.screen_is_off && (now - last_osd_ms) >= 1000u) {
            push_live_osd(&ctx);
            last_osd_ms = now;
        }

        {
            struct pollfd pfds[2];
            nfds_t nfds = 0;
            /*
             * The hotkey reader above is skipped while the screen is off, so js0 must not be in the
             * poll set either: one pocket press would leave it readable forever and turn this loop
             * into a 100% CPU spin until the screen comes back on.
             */
            int jfd = ctx.screen_is_off ? -1 : bp_js0_get_fd();
            int wait_ms = ctx.screen_is_off ? 1000 : 500;
            if (ctx.screen_is_off) js_was_masked = 1;
            if (g_ctl_rd >= 0) { pfds[nfds].fd = g_ctl_rd; pfds[nfds].events = POLLIN; pfds[nfds].revents = 0; nfds++; }
            if (jfd >= 0)      { pfds[nfds].fd = jfd;      pfds[nfds].events = POLLIN; pfds[nfds].revents = 0; nfds++; }
            if (nfds > 0) (void)poll(pfds, nfds, wait_ms);
            else sleep_ms(wait_ms);
        }
    }

    /* Clean restore on exit */
    osd_render_hide();
    osd_render_menu_hide();
    osd_render_shutdown();
    ctl_fifo_shutdown();
    bp_pmic_sampler_stop();
    charge_release(&ctx);
    (void)bp_cpu_uv_set_steps(0);
    bp_tune_apply_preset(BP_TUNE_STOCK);
    bp_thermal_set_mode(BP_THERMAL_STOCK);
    (void)bp_pmic_set_chgled(BP_CHGLED_AUTO);
    if (bp_disp_get_brightness() != 0) bp_dim_set(0, 0, 0);   /* stopped for deep sleep: stay dark */
    bp_shutdown();
    unlink(PT_STATE_PATH);
    unlink(PT_PID_PATH);
    return 0;
}
