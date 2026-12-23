#define _POSIX_C_SOURCE 200809L

#include "bp_internal.h"

#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <glob.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define TCS4838_REGMAP     "/sys/kernel/debug/regmap/6-0041/registers"
#define TCS4838_STOCK_PATH "/tmp/brick_tcs4838_stock.state"
#define THERMAL_TRIP0_PATH "/sys/class/thermal/thermal_zone0/trip_point_0_temp"
#define THERMAL_TRIP1_PATH "/sys/class/thermal/thermal_zone0/trip_point_1_temp"
#define CPU_UV_MAX_STEPS   9
#define CPU_UV_MIN_VSEL    5 /* Hard floor: >= 775 mV */
#define MAX_CPU_FREQS      16

#define AXP2202_REGMAP_PATH    "/sys/kernel/debug/regmap/6-0034/registers"
#define AXP2202_REG_STATUS1    0x00
#define AXP2202_REG_STATUS2    0x01
#define AXP2202_REG_COMMON_CFG 0x10
#define AXP2202_REG_DRIVEVBUS  0x13
#define AXP2202_REG_BOOST_EN   0x19
#define AXP2202_REG_BOOST_CTRL 0x1E
#define AXP2202_CHG_EN_BIT     0x02u
#define AXP2202_REG_CHGLED     0x70
#define AXP2202_REG_ADC_EN     0xC0
#define AXP2202_REG_VBUS_H     0xC6
#define AXP2202_REG_VSYS_H     0xC8

#define BAT_DIR "/sys/class/power_supply/axp2202-battery"
#define USB_DIR "/sys/class/power_supply/axp2202-usb"

static int           g_cpu_saved = 0;
static char          g_cpu_orig_gov[32] = "ondemand";
static int           g_cpu_orig_min = 408000;
static int           g_cpu_orig_max = 1800000;
static int           g_cpu_freqs[MAX_CPU_FREQS];
static int           g_cpu_freq_cnt = 0;
static int           g_cpu_freq_step = 0;
static int           g_cpu_online_target = 4;
static int           g_cpu_uv_steps = 0;
static uint8_t       g_cpu_stock_reg0 = 0;
static int           g_cpu_have_stock_reg0 = 0;
static int           g_trip_saved = 0;
static int           g_trip0_orig = 58000;
static int           g_trip1_orig = 63000;
static BpThermalMode g_thermal_mode = BP_THERMAL_STOCK;
static BpTunePreset  g_tune_preset  = BP_TUNE_STOCK;
static BpEcoMode     g_eco_mode     = BP_ECO_BALANCED;
static BpUvTier      g_uv_tier      = BP_UV_RECOMMENDED;

static uint8_t      g_orig_reg1e = 0x94;
static uint8_t      g_orig_reg70 = 0x00;
static uint8_t      g_orig_regc0 = 0x33;
static int          g_have_orig_1e = 0;
static int          g_have_orig_70 = 0;
static int          g_have_orig_c0 = 0;
static int          g_pmic_writable = 0;
static int          g_usbc0_orig_host = 0;
static int          g_usbc0_modified = 0;
static int          g_persist_on_exit = 0;
static BpChgLedMode g_chgled_mode = BP_CHGLED_AUTO;
static int          g_chgled_ov_active = 0;
static BpChgLedMode g_chgled_ov_mode = BP_CHGLED_AUTO;

static pthread_mutex_t       g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t        g_cv;
static int                   g_cv_ready = 0;
static pthread_t             g_tid;
static int                   g_thread_started = 0;
static volatile sig_atomic_t g_thread_run = 0;
static BpPowerTelemetry      g_tel;
static float                 g_hist_pwr[BP_PMIC_HIST_CAP];
static float                 g_hist_vbat[BP_PMIC_HIST_CAP];
static float                 g_hist_cpu[BP_PMIC_HIST_CAP];
static int                   g_hist_head = 0;
static int                   g_hist_count = 0;
static int                   g_ctx_bl = 128;
static int                   g_ctx_screen_off = 0;
static int                   g_ctx_fast = 1;

static int                   g_ema_init = 0;
static float                 g_ema_curr = 0.0f;
static float                 g_ema_pwr  = 0.0f;
static float                 g_ema_tte  = 0.0f;
static int                   g_slope_started = 0;
static int                   g_slope_start_cap = 0;
static uint32_t              g_slope_start_sec = 0;
static float                 g_slope_vbat_sum = 0.0f;
static int                   g_slope_vbat_n = 0;

static void cpu_write_str_all(const char *node, const char *val) {
    char p[96];
    snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpufreq/policy0/%s", node);
    (void)bp_sysfs_write(p, val);
    for (int i = 0; i < 4; i++) {
        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/cpufreq/%s", i, node);
        (void)bp_sysfs_write(p, val);
    }
}

static void cpu_write_int_all(const char *node, int val) {
    char v[32];
    snprintf(v, sizeof(v), "%d", val);
    cpu_write_str_all(node, v);
}

static void cpu_backup_state(void) {
    if (g_cpu_saved) return;
    char buf[512] = "";
    if (!bp_sysfs_read("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor",
                       g_cpu_orig_gov, sizeof(g_cpu_orig_gov))) {
        snprintf(g_cpu_orig_gov, sizeof(g_cpu_orig_gov), "ondemand");
    }
    (void)bp_sysfs_read_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_min_freq", &g_cpu_orig_min);
    (void)bp_sysfs_read_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq", &g_cpu_orig_max);

    g_cpu_freq_cnt = 0;
    if (bp_sysfs_read("/sys/devices/system/cpu/cpu0/cpufreq/scaling_available_frequencies",
                      buf, sizeof(buf))) {
        char *p = buf;
        while (*p && g_cpu_freq_cnt < MAX_CPU_FREQS) {
            while (*p == ' ' || *p == '\t') p++;
            if (!*p) break;
            int f = atoi(p);
            if (f > 100000) g_cpu_freqs[g_cpu_freq_cnt++] = f;
            while (*p && *p != ' ' && *p != '\t') p++;
        }
    }
    if (g_cpu_freq_cnt == 0) {
        static const int FALLBACK[] = {
            408000, 600000, 816000, 1008000, 1200000, 1416000, 1608000, 1800000, 2000000
        };
        g_cpu_freq_cnt = (int)(sizeof(FALLBACK) / sizeof(FALLBACK[0]));
        for (int i = 0; i < g_cpu_freq_cnt; i++) g_cpu_freqs[i] = FALLBACK[i];
    }
    for (int i = 0; i < g_cpu_freq_cnt; i++) {
        for (int j = i + 1; j < g_cpu_freq_cnt; j++) {
            if (g_cpu_freqs[j] < g_cpu_freqs[i]) {
                int tmp = g_cpu_freqs[i];
                g_cpu_freqs[i] = g_cpu_freqs[j];
                g_cpu_freqs[j] = tmp;
            }
        }
    }
    /*
     * Never adopt a *locked* state as "stock". If a previous owner died (or BrickTools'
     * cpumax_boot.sh ran first) we would otherwise capture performance@N MHz here and every later
     * "Stock Auto" restore would pin the SoC at that frequency forever.
     */
    if (strcmp(g_cpu_orig_gov, "performance") == 0 || strcmp(g_cpu_orig_gov, "userspace") == 0 ||
        g_cpu_orig_min >= g_cpu_orig_max) {
        char govs[160] = "";
        (void)bp_sysfs_read("/sys/devices/system/cpu/cpu0/cpufreq/scaling_available_governors",
                            govs, sizeof(govs));
        const char *pick = "ondemand";
        if (govs[0] && !strstr(govs, "ondemand")) {
            if (strstr(govs, "schedutil"))        pick = "schedutil";
            else if (strstr(govs, "interactive")) pick = "interactive";
        }
        snprintf(g_cpu_orig_gov, sizeof(g_cpu_orig_gov), "%s", pick);
        g_cpu_orig_min = g_cpu_freqs[0];
        g_cpu_orig_max = g_cpu_freqs[g_cpu_freq_cnt - 1];
    }
    g_cpu_saved = 1;
}

static void cpu_set_freq_range(int min_khz, int max_khz) {
    int floor_khz = g_cpu_freqs[0];
    int ceil_khz  = g_cpu_freqs[g_cpu_freq_cnt - 1];
    if (min_khz < floor_khz) min_khz = floor_khz;
    if (max_khz > ceil_khz)  max_khz = ceil_khz;
    if (min_khz > max_khz)   min_khz = max_khz;

    /* Strict order: min -> max -> min */
    cpu_write_int_all("scaling_min_freq", floor_khz);
    cpu_write_int_all("scaling_max_freq", max_khz);
    if (min_khz != floor_khz) cpu_write_int_all("scaling_min_freq", min_khz);
}

static int tcs4838_read_reg0(uint8_t *out) {
    if (!out) return -1;
    /* A short read makes regmap debugfs fetch only the first register instead of the whole chip */
    char head[16] = "";
    unsigned int hr = 1, hv = 0;
    if (bp_sysfs_read_raw(TCS4838_REGMAP, head, sizeof(head)) &&
        sscanf(head, "%x: %2x", &hr, &hv) == 2 && hr == 0u) {
        *out = (uint8_t)(hv & 0xFFu);
        return 0;
    }
    FILE *f = fopen(TCS4838_REGMAP, "r");
    if (!f) return -1;
    char line[64];
    int found = 0;
    while (fgets(line, sizeof(line), f)) {
        unsigned int r = 0, v = 0;
        if (sscanf(line, "%x: %x", &r, &v) == 2 && r == 0u) {
            *out = (uint8_t)(v & 0xFFu);
            found = 1;
            break;
        }
    }
    fclose(f);
    return found ? 0 : -1;
}

static int tcs4838_write_reg0(uint8_t val) {
    FILE *f = fopen(TCS4838_REGMAP, "w");
    if (!f) return -1;
    int rc = fprintf(f, "00 %02x\n", (unsigned int)val);
    if (fclose(f) != 0 || rc < 0) return -1;
    return 0;
}

/*
 * Restore the stock voltage recorded for the frequency *we* locked. If anybody else has moved the
 * CPU to a faster OPP meanwhile, cpufreq already programmed a higher vsel; writing our lower value
 * would under-volt a fast core and hang the SoC, so only ever raise the voltage here.
 */
static void tcs4838_restore_stock(void) {
    if (!g_cpu_have_stock_reg0) return;
    uint8_t cur = 0;
    if (tcs4838_read_reg0(&cur) == 0 &&
        (cur & 0x3Fu) >= (g_cpu_stock_reg0 & 0x3Fu)) return;
    (void)tcs4838_write_reg0(g_cpu_stock_reg0);
}

/* 1 when the kernel limits still match the frequency this process locked */
static int cpu_lock_still_held(void) {
    if (g_cpu_freq_step <= 0 || g_cpu_freq_step > g_cpu_freq_cnt) return 0;
    int khz = g_cpu_freqs[g_cpu_freq_step - 1], mn = 0, mx = 0;
    if (bp_sysfs_read_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_min_freq", &mn) != 0 ||
        bp_sysfs_read_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq", &mx) != 0) {
        return 1; /* Node unreadable: keep previous behaviour */
    }
    return (mn <= khz && mx <= khz);
}

static void thermal_backup_once(void) {
    if (g_trip_saved) return;
    int v = 0;
    if (bp_sysfs_read_int(THERMAL_TRIP0_PATH, &v) == 0 && v >= 45000 && v <= 85000) g_trip0_orig = v;
    if (bp_sysfs_read_int(THERMAL_TRIP1_PATH, &v) == 0 && v >= 50000 && v <= 88000) g_trip1_orig = v;
    /* Relaxed/Aggressive walls left behind by a killed owner are ours, not stock */
    if (g_trip0_orig == 68000 || g_trip0_orig == 75000) g_trip0_orig = 58000;
    if (g_trip1_orig == 75000 || g_trip1_orig == 82000) g_trip1_orig = 63000;
    g_trip_saved = 1;
}

static void save_stock_reg0_state(int khz, uint8_t reg0) {
    char tmp[96];
    snprintf(tmp, sizeof(tmp), "%s.tmp.%d", TCS4838_STOCK_PATH, (int)getpid());
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "%d %u\n", khz, (unsigned)reg0);
    fclose(f);
    if (rename(tmp, TCS4838_STOCK_PATH) != 0) unlink(tmp);
}

static int load_stock_reg0_state(int khz, uint8_t *out_reg0) {
    if (!out_reg0) return -1;
    FILE *f = fopen(TCS4838_STOCK_PATH, "r");
    if (!f) return -1;
    int sk = -1;
    unsigned sv = 0;
    int ok = (fscanf(f, "%d %u", &sk, &sv) == 2 && sk == khz && sv <= 0xFFu);
    fclose(f);
    if (!ok) return -1;
    *out_reg0 = (uint8_t)sv;
    return 0;
}

static void apply_uv_internal(int steps) {
    if (steps > 0 && !cpu_lock_still_held()) {
        g_cpu_uv_steps = 0; /* Another owner raised the frequency: under-volting now is unsafe */
        return;
    }
    if (steps < 0) steps = 0;
    if (steps > CPU_UV_MAX_STEPS) steps = CPU_UV_MAX_STEPS;
    if (!g_cpu_have_stock_reg0) {
        if (tcs4838_read_reg0(&g_cpu_stock_reg0) == 0) g_cpu_have_stock_reg0 = 1;
        else return;
    }
    int stock_vsel  = (int)(g_cpu_stock_reg0 & 0x3Fu);
    if (stock_vsel < CPU_UV_MIN_VSEL) {
        g_cpu_uv_steps = 0;
        return;
    }
    int target_vsel = stock_vsel - steps;
    if (target_vsel < CPU_UV_MIN_VSEL) target_vsel = CPU_UV_MIN_VSEL;
    uint8_t val = (uint8_t)((g_cpu_stock_reg0 & 0xC0u) | (uint8_t)(target_vsel & 0x3Fu));
    if (tcs4838_write_reg0(val) == 0) {
        g_cpu_uv_steps = stock_vsel - target_vsel;
    }
}

static void cpu_freq_set_step_internal(int step_idx) {
    cpu_backup_state();
    int total = g_cpu_freq_cnt + 1;
    if (step_idx < 0) step_idx = 0;
    if (step_idx >= total) step_idx = total - 1;

    /* Guardrail: restore stock voltage before frequency transitions; never auto-apply old UV across OPPs */
    if (g_cpu_uv_steps > 0 && g_cpu_have_stock_reg0) {
        tcs4838_restore_stock();
        bp_sleep_ms(5);
    }

    g_cpu_uv_steps = 0;
    g_cpu_freq_step = step_idx;

    if (step_idx == 0) {
        cpu_write_str_all("scaling_governor", g_cpu_orig_gov);
        cpu_set_freq_range(g_cpu_orig_min, g_cpu_orig_max);
        bp_sleep_ms(15);
        if (tcs4838_read_reg0(&g_cpu_stock_reg0) == 0) {
            g_cpu_have_stock_reg0 = 1;
            save_stock_reg0_state(0, g_cpu_stock_reg0);
        }
    } else {
        int khz = g_cpu_freqs[step_idx - 1];
        cpu_write_str_all("scaling_governor", "performance");
        cpu_set_freq_range(khz, khz);
        bp_sleep_ms(15);
        uint8_t cur_reg0 = 0;
        if (tcs4838_read_reg0(&cur_reg0) == 0) {
            uint8_t saved_reg0 = 0;
            if (load_stock_reg0_state(khz, &saved_reg0) == 0 &&
                (saved_reg0 & 0x3Fu) > (cur_reg0 & 0x3Fu) &&
                (saved_reg0 & 0xC0u) == (cur_reg0 & 0xC0u)) {
                g_cpu_stock_reg0 = saved_reg0;
                (void)tcs4838_write_reg0(g_cpu_stock_reg0);
                bp_sleep_ms(5);
            } else {
                g_cpu_stock_reg0 = cur_reg0;
                save_stock_reg0_state(khz, g_cpu_stock_reg0);
            }
            g_cpu_have_stock_reg0 = 1;
        }
    }
}

static void cpu_cores_set_internal(int cores) {
    if (cores < 1) cores = 1;
    if (cores > 4) cores = 4;
    g_cpu_online_target = cores;
    for (int c = 1; c < 4; c++) {
        char p[64];
        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/online", c);
        int want = (c < cores) ? 1 : 0;
        int cur = -1;
        if (bp_sysfs_read_int(p, &cur) == 0 && cur == want) continue;
        (void)bp_sysfs_write(p, want ? "1" : "0");
    }
}

static void thermal_set_mode_internal(BpThermalMode mode) {
    thermal_backup_once();
    if (mode < 0 || mode >= BP_THERMAL_COUNT) mode = BP_THERMAL_STOCK;
    g_thermal_mode = mode;
    int t0 = g_trip0_orig, t1 = g_trip1_orig;
    if (mode == BP_THERMAL_RELAXED)         { t0 = 68000; t1 = 75000; }
    else if (mode == BP_THERMAL_AGGRESSIVE) { t0 = 75000; t1 = 82000; }
    char b0[16], b1[16];
    snprintf(b0, sizeof(b0), "%d", t0);
    snprintf(b1, sizeof(b1), "%d", t1);
    (void)bp_sysfs_write(THERMAL_TRIP0_PATH, b0);
    (void)bp_sysfs_write(THERMAL_TRIP1_PATH, b1);
}

static int find_freq_step_khz(int target_khz) {
    cpu_backup_state();
    for (int i = 0; i < g_cpu_freq_cnt; i++) {
        if (g_cpu_freqs[i] == target_khz) return i + 1;
    }
    int best = 1, best_d = 9999999;
    for (int i = 0; i < g_cpu_freq_cnt; i++) {
        int d = abs(g_cpu_freqs[i] - target_khz);
        if (d < best_d) { best_d = d; best = i + 1; }
    }
    return best;
}

int  bp_cpu_freq_step_count(void) { cpu_backup_state(); return g_cpu_freq_cnt + 1; }
int  bp_cpu_freq_get_step(void)   { return g_cpu_freq_step; }
void bp_cpu_freq_set_step(int step_idx) { cpu_freq_set_step_internal(step_idx); g_tune_preset = BP_TUNE_CUSTOM; }

void bp_cpu_freq_step_label(int step_idx, char *out, size_t n) {
    cpu_backup_state();
    if (!out || n == 0) return;
    if (step_idx <= 0 || step_idx > g_cpu_freq_cnt) snprintf(out, n, "Auto");
    else snprintf(out, n, "%d MHz", g_cpu_freqs[step_idx - 1] / 1000);
}

int bp_cpu_freq_step_khz(int step_idx) {
    cpu_backup_state();
    if (step_idx <= 0 || step_idx > g_cpu_freq_cnt) return 0;
    return g_cpu_freqs[step_idx - 1];
}

int  bp_cpu_cores_get(void) { return g_cpu_online_target; }
void bp_cpu_cores_set(int cores) { cpu_cores_set_internal(cores); g_tune_preset = BP_TUNE_CUSTOM; }
int  bp_cpu_uv_max_steps(void) { return CPU_UV_MAX_STEPS; }
int  bp_cpu_uv_get_steps(void) { return g_cpu_uv_steps; }

int bp_cpu_uv_set_steps(int steps) {
    if (steps < 0) steps = 0;
    if (steps > CPU_UV_MAX_STEPS) steps = CPU_UV_MAX_STEPS;
    if (steps > 0 && g_cpu_freq_step == 0) return -2; /* Must lock freq first */
    if (steps == 0) {
        tcs4838_restore_stock();
        g_cpu_uv_steps = 0;
        g_tune_preset = BP_TUNE_CUSTOM;
        return 0;
    }
    apply_uv_internal(steps);
    g_tune_preset = BP_TUNE_CUSTOM;
    return 0;
}

void bp_cpu_uv_label(int steps, char *out, size_t n) {
    if (!out || n == 0) return;
    if (steps <= 0) snprintf(out, n, "0 mV (Stock)");
    else if ((steps & 1) == 0) snprintf(out, n, "-%d mV", (steps * 25) / 2);
    else snprintf(out, n, "-%.1f mV", (double)steps * 12.5);
}

int bp_cpu_uv_steps_for_tier(int freq_khz, BpUvTier tier) {
    if (tier <= BP_UV_OFF || tier >= BP_UV_TIER_COUNT || freq_khz <= 0) return 0;
    if (tier == BP_UV_CONSERVATIVE) {
        if (freq_khz <= 450000)  return 5; /* -62.5 mV */
        if (freq_khz <= 650000)  return 4; /* -50.0 mV */
        if (freq_khz <= 900000)  return 3; /* -37.5 mV */
        if (freq_khz <= 1250000) return 3; /* -37.5 mV */
        if (freq_khz <= 1650000) return 3; /* -37.5 mV */
        return 2;                          /* -25.0 mV */
    }
    if (tier == BP_UV_AGGRESSIVE) {
        if (freq_khz <= 450000)  return 9; /* -112.5 mV */
        if (freq_khz <= 650000)  return 9; /* -112.5 mV */
        if (freq_khz <= 900000)  return 8; /* -100.0 mV */
        if (freq_khz <= 1250000) return 7; /* -87.5 mV */
        if (freq_khz <= 1650000) return 7; /* -87.5 mV */
        return 6;                          /* -75.0 mV */
    }
    /* BP_UV_RECOMMENDED (Tested full-load baseline) */
    if (freq_khz <= 450000)  return 8; /* -100.0 mV */
    if (freq_khz <= 650000)  return 7; /* -87.5 mV */
    if (freq_khz <= 900000)  return 6; /* -75.0 mV */
    if (freq_khz <= 1250000) return 5; /* -62.5 mV */
    if (freq_khz <= 1650000) return 5; /* -62.5 mV */
    return 4;                          /* -50.0 mV */
}

BpUvTier bp_cpu_uv_get_tier(void) {
    return g_uv_tier;
}

int bp_cpu_uv_set_tier(BpUvTier tier) {
    if (tier < 0 || tier >= BP_UV_TIER_COUNT) tier = BP_UV_RECOMMENDED;
    g_uv_tier = tier;
    if (g_cpu_freq_step <= 0) {
        if (g_cpu_uv_steps > 0 && g_cpu_have_stock_reg0) {
            tcs4838_restore_stock();
            g_cpu_uv_steps = 0;
        }
        return (tier == BP_UV_OFF) ? 0 : 1;
    }
    int khz = bp_cpu_freq_step_khz(g_cpu_freq_step);
    int steps = bp_cpu_uv_steps_for_tier(khz, tier);
    if (steps <= 0) {
        if (g_cpu_uv_steps > 0 && g_cpu_have_stock_reg0) {
            tcs4838_restore_stock();
        }
        g_cpu_uv_steps = 0;
        return 0;
    }
    apply_uv_internal(steps);
    return 0;
}

void bp_cpu_uv_tier_label(BpUvTier tier, int freq_khz, int is_zh, char *out, size_t n) {
    if (!out || n == 0) return;
    if (tier < 0 || tier >= BP_UV_TIER_COUNT) tier = BP_UV_RECOMMENDED;
    if (tier == BP_UV_OFF) {
        snprintf(out, n, "%s", is_zh ? "关闭 (0mV)" : "Off (0mV)");
        return;
    }
    const char *tname = (tier == BP_UV_CONSERVATIVE) ? (is_zh ? "保守" : "Safe")
                      : (tier == BP_UV_AGGRESSIVE)   ? (is_zh ? "激进" : "Aggr")
                                                     : (is_zh ? "推荐" : "Rec");
    if (freq_khz > 0) {
        int steps = bp_cpu_uv_steps_for_tier(freq_khz, tier);
        if ((steps & 1) == 0) snprintf(out, n, "%s (-%dmV)", tname, (steps * 25) / 2);
        else                  snprintf(out, n, "%s (-%.1fmV)", tname, (double)steps * 12.5);
    } else {
        const char *rng = (tier == BP_UV_CONSERVATIVE) ? "-25~-62.5mV"
                        : (tier == BP_UV_AGGRESSIVE)   ? "-75~-112.5mV"
                                                       : "-50~-100mV";
        snprintf(out, n, "%s (%s)", tname, rng);
    }
}

BpThermalMode bp_thermal_get_mode(void) { return g_thermal_mode; }
void bp_thermal_set_mode(BpThermalMode mode) { thermal_set_mode_internal(mode); g_tune_preset = BP_TUNE_CUSTOM; }
const char *bp_thermal_mode_name(BpThermalMode mode) {
    switch (mode) {
    case BP_THERMAL_RELAXED:    return "Relaxed (68/75C)";
    case BP_THERMAL_AGGRESSIVE: return "Aggressive (75/82C)";
    default:                    return "Stock (58/63C)";
    }
}

BpTunePreset bp_tune_get_preset(void) { return g_tune_preset; }
void bp_tune_apply_preset(BpTunePreset preset) {
    if (preset < 0 || preset >= BP_TUNE_COUNT) preset = BP_TUNE_STOCK;
    if (g_cpu_uv_steps > 0 && g_cpu_have_stock_reg0) {
        tcs4838_restore_stock();
        g_cpu_uv_steps = 0;
        bp_sleep_ms(5);
    }
    switch (preset) {
    case BP_TUNE_STOCK:
        cpu_cores_set_internal(4);
        cpu_freq_set_step_internal(0);
        thermal_set_mode_internal(BP_THERMAL_STOCK);
        break;
    case BP_TUNE_ULTRA_ECO: {
        cpu_cores_set_internal(2);
        int st = find_freq_step_khz(600000);
        cpu_freq_set_step_internal(st);
        int uv = bp_cpu_uv_steps_for_tier(bp_cpu_freq_step_khz(st), g_uv_tier);
        if (uv > 0) apply_uv_internal(uv);
        thermal_set_mode_internal(BP_THERMAL_STOCK);
        break;
    }
    case BP_TUNE_RETRO: {
        cpu_cores_set_internal(2);
        int st = find_freq_step_khz(1200000);
        cpu_freq_set_step_internal(st);
        int uv = bp_cpu_uv_steps_for_tier(bp_cpu_freq_step_khz(st), g_uv_tier);
        if (uv > 0) apply_uv_internal(uv);
        thermal_set_mode_internal(BP_THERMAL_STOCK);
        break;
    }
    case BP_TUNE_BALANCED: {
        cpu_cores_set_internal(4);
        int st = find_freq_step_khz(1608000);
        cpu_freq_set_step_internal(st);
        int uv = bp_cpu_uv_steps_for_tier(bp_cpu_freq_step_khz(st), g_uv_tier);
        if (uv > 0) apply_uv_internal(uv);
        thermal_set_mode_internal(BP_THERMAL_RELAXED);
        break;
    }
    case BP_TUNE_FULL_PERF: {
        cpu_cores_set_internal(4);
        int st = find_freq_step_khz(2000000);
        cpu_freq_set_step_internal(st);
        int uv = bp_cpu_uv_steps_for_tier(bp_cpu_freq_step_khz(st), g_uv_tier);
        if (uv > 0) apply_uv_internal(uv);
        thermal_set_mode_internal(BP_THERMAL_RELAXED);
        break;
    }
    default: break;
    }
    g_tune_preset = preset;
}

const char *bp_tune_preset_name(BpTunePreset preset) {
    switch (preset) {
    case BP_TUNE_ULTRA_ECO: return "Ultra Eco (600M/2C)";
    case BP_TUNE_RETRO:     return "Retro Sweet (1.2G/2C)";
    case BP_TUNE_BALANCED:  return "Balanced (1.6G/4C)";
    case BP_TUNE_FULL_PERF: return "Full Perf (2.0G/4C)";
    case BP_TUNE_CUSTOM:    return "Custom";
    default:                return "Stock Auto";
    }
}

static int          g_eco_applied = 0;
static int          g_eco_applied_khz = 0;
static int          g_eco_applied_cores = 0;
static int          g_audio_floor_khz = 0;
static int          g_audio_floor_cores = 0;
static int          g_eco_saved_valid = 0;
static BpTunePreset g_eco_saved_preset = BP_TUNE_STOCK;
static int          g_eco_saved_freq_step = 0;
static int          g_eco_saved_cores = 4;
static int          g_eco_saved_uv_steps = 0;
static BpUvTier     g_eco_saved_uv_tier = BP_UV_RECOMMENDED;
static BpThermalMode g_eco_saved_thermal = BP_THERMAL_STOCK;

static int ci_contains(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return 0;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) return 1;
    }
    return 0;
}

static const char *find_json_val(const char *json, const char *key) {
    if (!json || !key) return NULL;
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return NULL;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == ':') p++;
    return p;
}

static void read_bt_audio_floor_mode(int stream_only, int *out_min_khz, int *out_min_cores) {
    if (out_min_khz)   *out_min_khz = 0;
    if (out_min_cores) *out_min_cores = 0;
    FILE *fp = fopen("/tmp/btaudio_state.json", "r");
    if (!fp) return;
    char buf[1536];
    size_t nr = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    buf[nr] = '\0';

    const char *vc = find_json_val(buf, "connected");
    const char *vs = find_json_val(buf, "stream_running");
    int streaming = (vs && strncmp(vs, "true", 4) == 0);
    int connected = (vc && strncmp(vc, "true", 4) == 0);
    if (!streaming && (stream_only || !connected)) return;
    if (!streaming) {
        /* Headset linked but paused: a light floor is enough; btaudio_daemon pings check_screen
         * as soon as the stream starts and the full floor below takes over. */
        if (out_min_khz)   *out_min_khz = 600000;
        if (out_min_cores) *out_min_cores = 2;
        return;
    }

    int rate = 0;
    const char *vr = find_json_val(buf, "sample_rate");
    if (vr) rate = atoi(vr);

    char codec[40] = "";
    const char *vk = find_json_val(buf, "active_codec");
    if (vk && *vk == '"') {
        vk++;
        size_t i = 0;
        while (*vk && *vk != '"' && i + 1 < sizeof(codec)) {
            codec[i++] = *vk++;
        }
        codec[i] = '\0';
    }

    if (rate >= 88200 || ci_contains(codec, "LDAC") || ci_contains(codec, "aptX-HD")) {
        if (out_min_khz)   *out_min_khz = 816000;
        if (out_min_cores) *out_min_cores = 3;
    } else {
        if (out_min_khz)   *out_min_khz = 600000;
        if (out_min_cores) *out_min_cores = 2;
    }
}

static void read_bt_audio_floor(int *out_min_khz, int *out_min_cores) {
    read_bt_audio_floor_mode(0, out_min_khz, out_min_cores);
}

int bp_bt_stream_floor_check(int *out_min_khz, int *out_min_cores) {
    int khz = 0, cores = 0;
    read_bt_audio_floor_mode(1, &khz, &cores);
    if (out_min_khz)   *out_min_khz = khz;
    if (out_min_cores) *out_min_cores = cores;
    return (khz > 0 || cores > 0) ? 1 : 0;
}

void bp_cpu_boost_floor(int min_khz, int min_cores, BpUvTier uv_tier) {
    cpu_backup_state();
    int tgt_cores = (min_cores > g_cpu_online_target) ? min_cores : g_cpu_online_target;
    if (tgt_cores < 1) tgt_cores = 1;
    if (tgt_cores > 4) tgt_cores = 4;

    int need_freq = 0;
    int tgt_step = g_cpu_freq_step;
    if (g_cpu_freq_step > 0 && min_khz > 0) {
        int cur_khz = bp_cpu_freq_step_khz(g_cpu_freq_step);
        if (min_khz > cur_khz) {
            tgt_step = find_freq_step_khz(min_khz);
            if (tgt_step != g_cpu_freq_step) need_freq = 1;
        }
    }

    if (!need_freq && tgt_cores == g_cpu_online_target) return;

    /* Guardrail: restore stock voltage before raising frequency or cores */
    if (g_cpu_uv_steps > 0 && g_cpu_have_stock_reg0) {
        tcs4838_restore_stock();
        g_cpu_uv_steps = 0;
        bp_sleep_ms(5);
    }

    if (tgt_cores != g_cpu_online_target) {
        cpu_cores_set_internal(tgt_cores);
    }
    if (need_freq) {
        cpu_freq_set_step_internal(tgt_step);
    }
    if (g_cpu_freq_step > 0 && uv_tier > BP_UV_OFF && uv_tier < BP_UV_TIER_COUNT) {
        int uv = bp_cpu_uv_steps_for_tier(bp_cpu_freq_step_khz(g_cpu_freq_step), uv_tier);
        if (uv > 0) apply_uv_internal(uv);
    }
}

BpEcoMode bp_eco_get_mode(void) { return g_eco_mode; }
void bp_eco_set_mode(BpEcoMode mode) {
    if (mode < 0 || mode >= BP_ECO_COUNT) mode = BP_ECO_OFF;
    g_eco_mode = mode;
}
const char *bp_eco_mode_name(BpEcoMode mode) {
    switch (mode) {
    case BP_ECO_LIGHT:    return "Light (816M/4C)";
    case BP_ECO_BALANCED: return "Balanced (600M/3C)";
    case BP_ECO_EXTREME:  return "Extreme (408M/2C)";
    default:              return "Off";
    }
}

void bp_eco_set_audio_floor(int khz, int cores) {
    g_audio_floor_khz = khz;
    g_audio_floor_cores = cores;
}

void bp_eco_apply_screen_off(void) {
    if (g_eco_mode == BP_ECO_OFF) return;

    int target_khz = 600000;
    int target_cores = 3;
    if (g_eco_mode == BP_ECO_LIGHT) {
        target_khz = 816000;
        target_cores = 4;
    } else if (g_eco_mode == BP_ECO_EXTREME) {
        target_khz = 408000;
        target_cores = 2;
    }

    int bt_khz = 0, bt_cores = 0;
    read_bt_audio_floor(&bt_khz, &bt_cores);
    if (bt_khz > target_khz)     target_khz = bt_khz;
    if (bt_cores > target_cores) target_cores = bt_cores;
    if (g_audio_floor_khz > target_khz)     target_khz = g_audio_floor_khz;
    if (g_audio_floor_cores > target_cores) target_cores = g_audio_floor_cores;

    if (g_eco_applied && g_eco_applied_khz == target_khz && g_eco_applied_cores == target_cores) {
        return;
    }

    if (!g_eco_applied) {
        g_eco_saved_preset    = g_tune_preset;
        g_eco_saved_freq_step = g_cpu_freq_step;
        g_eco_saved_cores     = g_cpu_online_target;
        g_eco_saved_uv_steps  = g_cpu_uv_steps;
        g_eco_saved_uv_tier   = g_uv_tier;
        g_eco_saved_thermal   = g_thermal_mode;
        g_eco_saved_valid     = 1;
    }
    /* Redline: restore stock voltage before reducing frequency/cores */
    if (g_cpu_uv_steps > 0 && g_cpu_have_stock_reg0) {
        tcs4838_restore_stock();
        g_cpu_uv_steps = 0;
        bp_sleep_ms(5);
    }
    g_eco_applied = 1;
    g_eco_applied_khz = target_khz;
    g_eco_applied_cores = target_cores;

    cpu_cores_set_internal(target_cores);
    int st = find_freq_step_khz(target_khz);
    cpu_freq_set_step_internal(st);
    int uv = bp_cpu_uv_steps_for_tier(bp_cpu_freq_step_khz(st), g_uv_tier);
    if (uv > 0) apply_uv_internal(uv);
}

void bp_eco_restore_screen_on(BpTunePreset on_preset) {
    if (!g_eco_applied) return;
    g_eco_applied = 0;
    g_eco_applied_khz = 0;
    g_eco_applied_cores = 0;
    if (on_preset == BP_TUNE_CUSTOM && g_eco_saved_valid) {
        g_eco_saved_valid = 0;
        if (g_cpu_uv_steps > 0 && g_cpu_have_stock_reg0) {
            tcs4838_restore_stock();
            g_cpu_uv_steps = 0;
            bp_sleep_ms(5);
        }
        cpu_cores_set_internal(g_eco_saved_cores);
        cpu_freq_set_step_internal(g_eco_saved_freq_step);
        g_uv_tier = g_eco_saved_uv_tier;
        if (g_eco_saved_freq_step > 0 && g_eco_saved_uv_steps > 0) {
            apply_uv_internal(g_eco_saved_uv_steps);
        }
        thermal_set_mode_internal(g_eco_saved_thermal);
        g_tune_preset = BP_TUNE_CUSTOM;
        return;
    }
    g_eco_saved_valid = 0;
    bp_tune_apply_preset(on_preset);
}

/* ---------------- AXP2202 PMIC ---------------- */

int bp_pmic_read_reg(uint8_t reg, uint8_t *out) {
    if (!out) return -1;
    FILE *f = fopen(AXP2202_REGMAP_PATH, "r");
    if (!f) return -1;
    char line[64];
    int found = 0;
    while (fgets(line, sizeof(line), f)) {
        unsigned int r = 0, v = 0;
        if (sscanf(line, "%x: %x", &r, &v) == 2 && r == (unsigned int)reg) {
            *out = (uint8_t)(v & 0xFFu);
            found = 1;
            break;
        }
    }
    fclose(f);
    return found ? 0 : -1;
}

int bp_pmic_write_reg(uint8_t reg, uint8_t val) {
    FILE *f = fopen(AXP2202_REGMAP_PATH, "w");
    if (!f) return -1;
    int rc = fprintf(f, "%02x %02x\n", (unsigned int)reg, (unsigned int)val);
    if (fclose(f) != 0 || rc < 0) return -1;
    return 0;
}

static uint8_t chgled_to_reg(BpChgLedMode mode) {
    switch (mode) {
    case BP_CHGLED_GREEN:     return 0x06;
    case BP_CHGLED_RED:       return 0x36;
    case BP_CHGLED_BLINK_1HZ: return 0x16;
    case BP_CHGLED_BLINK_4HZ: return 0x26;
    case BP_CHGLED_BREATH:    return 0x43;
    default:                  return g_orig_reg70;
    }
}

int bp_pmic_set_chgled(BpChgLedMode mode) {
    if (!g_pmic_writable) return -1;
    if (mode < 0 || mode >= BP_CHGLED_COUNT) mode = BP_CHGLED_AUTO;
    uint8_t val = chgled_to_reg(mode);
    int rc = bp_pmic_write_reg(AXP2202_REG_CHGLED, val);
    if (rc == 0) {
        g_chgled_mode = mode;
        g_chgled_ov_active = 0;
        pthread_mutex_lock(&g_mu);
        g_tel.reg_70 = val;
        pthread_mutex_unlock(&g_mu);
    }
    return rc;
}

BpChgLedMode bp_pmic_get_chgled(void) { return g_chgled_mode; }

int bp_pmic_set_chgled_override(int active, BpChgLedMode temp_mode) {
    if (!g_pmic_writable) return -1;
    if (active) {
        if (temp_mode < 0 || temp_mode >= BP_CHGLED_COUNT) temp_mode = BP_CHGLED_AUTO;
        if (g_chgled_ov_active && g_chgled_ov_mode == temp_mode) return 0;
        uint8_t val = chgled_to_reg(temp_mode);
        if (bp_pmic_write_reg(AXP2202_REG_CHGLED, val) == 0) {
            g_chgled_ov_active = 1;
            g_chgled_ov_mode = temp_mode;
            return 0;
        }
        return -1;
    }
    if (!g_chgled_ov_active) return 0;
    g_chgled_ov_active = 0;
    return bp_pmic_write_reg(AXP2202_REG_CHGLED, chgled_to_reg(g_chgled_mode));
}

/* AXP2202 charger enable is REG 0x19 bit1 (same layout as the mainline AXP717 driver).
 * The other bits in this register drive the boost converter, so only ever touch bit1. */
int bp_pmic_set_charge_enable(int enable) {
    if (!g_pmic_writable) return -1;
    uint8_t cur = 0;
    if (bp_pmic_read_reg(AXP2202_REG_BOOST_EN, &cur) != 0) return -1;
    uint8_t next = enable ? (uint8_t)(cur | AXP2202_CHG_EN_BIT) : (uint8_t)(cur & ~AXP2202_CHG_EN_BIT);
    if (next != cur && bp_pmic_write_reg(AXP2202_REG_BOOST_EN, next) != 0) return -1;
    if (bp_pmic_read_reg(AXP2202_REG_BOOST_EN, &cur) != 0) return -1;
    return ((cur & AXP2202_CHG_EN_BIT) != 0) == (enable != 0) ? 0 : -1;
}

int bp_pmic_battery_is_charging(void) {
    uint8_t st = 0;
    if (bp_pmic_read_reg(AXP2202_REG_STATUS2, &st) != 0) return -1;
    return ((st >> 5) & 0x03u) == 1u;
}

int bp_pmic_set_otg_limit(BpOtgLimit limit) {
    if (!g_pmic_writable) return -1;
    /* Hardware guardrail: ONLY 500mA (00b) or 900mA (01b); 11b strictly forbidden */
    if (limit != BP_OTG_500MA && limit != BP_OTG_900MA) return -1;
    uint8_t cur = 0;
    if (bp_pmic_read_reg(AXP2202_REG_BOOST_CTRL, &cur) != 0) return -1;
    uint8_t next = (uint8_t)((cur & ~0x03u) | ((uint8_t)limit & 0x03u));
    int rc = bp_pmic_write_reg(AXP2202_REG_BOOST_CTRL, next);
    if (rc == 0) {
        pthread_mutex_lock(&g_mu);
        g_tel.reg_1e = next;
        pthread_mutex_unlock(&g_mu);
    }
    return rc;
}

static void trigger_read_once(const char *path) {
    char tmp[64];
    (void)bp_sysfs_read(path, tmp, sizeof(tmp));
}

int bp_pmic_set_usbc0_host_5v(int enable) {
    if (enable) {
        int usb_on = 0;
        if (bp_sysfs_read_int(USB_DIR "/online", &usb_on) == 0 && usb_on != 0) {
            return -2; /* Charger plugged in — refuse HOST 5V */
        }
        trigger_read_once("/sys/devices/platform/soc/usbc0/usb_host");
        bp_sleep_ms(250);
        if (bp_sysfs_write("/sys/devices/platform/soc/usbc0/axp_5v", "1") != 0) return -1;
        g_usbc0_modified = 1;
        return 0;
    }
    (void)bp_sysfs_write("/sys/devices/platform/soc/usbc0/axp_5v", "0");
    bp_sleep_ms(150);
    trigger_read_once("/sys/devices/platform/soc/usbc0/usb_device");
    g_usbc0_modified = 1;
    return 0;
}

static void read_regmap_snapshot(uint8_t regs[256], uint8_t valid[256]) {
    memset(valid, 0, 256);
    FILE *f = fopen(AXP2202_REGMAP_PATH, "r");
    if (!f) return;
    char line[64];
    while (fgets(line, sizeof(line), f)) {
        unsigned int r = 0, v = 0;
        if (sscanf(line, "%x: %x", &r, &v) == 2 && r < 256u) {
            regs[r] = (uint8_t)(v & 0xFFu);
            valid[r] = 1;
        }
    }
    fclose(f);
}

static void collect_sample(BpPowerTelemetry *t, int cur_bl, int screen_off, int full_hw,
                           const BpPowerTelemetry *prev) {
    memset(t, 0, sizeof(*t));
    if (prev) {
        t->reg_00 = prev->reg_00; t->reg_01 = prev->reg_01;
        t->reg_10 = prev->reg_10; t->reg_13 = prev->reg_13;
        t->reg_19 = prev->reg_19; t->reg_1e = prev->reg_1e;
        t->reg_70 = prev->reg_70; t->reg_c0 = prev->reg_c0;
        t->vbus_mv = prev->vbus_mv; t->vsys_mv = prev->vsys_mv;
        t->gpu_util_pct = prev->gpu_util_pct;
    }
    t->charge_full_mah = 3000;
    t->pmic_writable = g_pmic_writable;
    t->backlight = screen_off ? 0 : cur_bl;

    (void)bp_sysfs_read_int(BAT_DIR "/capacity", &t->capacity);
    (void)bp_sysfs_read_int(BAT_DIR "/charge_full", &t->charge_full_mah);
    if (t->charge_full_mah <= 0) t->charge_full_mah = 3000;
    int v_uv = 0;
    if (bp_sysfs_read_int(BAT_DIR "/voltage_now", &v_uv) == 0) t->vbat_mv = v_uv / 1000;
    (void)bp_sysfs_read_int(BAT_DIR "/temp", &t->bat_temp_dc);
    (void)bp_sysfs_read_int(BAT_DIR "/time_to_empty_now", &t->tte_sec);
    (void)bp_sysfs_read_int(BAT_DIR "/time_to_full_now", &t->ttf_sec);
    (void)bp_sysfs_read_int(BAT_DIR "/constant_charge_current", &t->ichg_ma);
    if (!bp_sysfs_read(BAT_DIR "/status", t->status, sizeof(t->status))) {
        snprintf(t->status, sizeof(t->status), "Unknown");
    }
    (void)bp_sysfs_read_int(USB_DIR "/online", &t->usb_online);
    t->discharging = (strcmp(t->status, "Discharging") == 0);
    t->charging    = (strcmp(t->status, "Charging") == 0);

    if (full_hw) {
        uint8_t regs[256], valid[256];
        read_regmap_snapshot(regs, valid);
        if (valid[AXP2202_REG_STATUS1])    t->reg_00 = regs[AXP2202_REG_STATUS1];
        if (valid[AXP2202_REG_STATUS2])    t->reg_01 = regs[AXP2202_REG_STATUS2];
        if (valid[AXP2202_REG_COMMON_CFG]) t->reg_10 = regs[AXP2202_REG_COMMON_CFG];
        if (valid[AXP2202_REG_DRIVEVBUS])  t->reg_13 = regs[AXP2202_REG_DRIVEVBUS];
        if (valid[AXP2202_REG_BOOST_EN])   t->reg_19 = regs[AXP2202_REG_BOOST_EN];
        if (valid[AXP2202_REG_BOOST_CTRL]) t->reg_1e = regs[AXP2202_REG_BOOST_CTRL];
        if (valid[AXP2202_REG_CHGLED])     t->reg_70 = regs[AXP2202_REG_CHGLED];
        if (valid[AXP2202_REG_ADC_EN])     t->reg_c0 = regs[AXP2202_REG_ADC_EN];
        if (valid[AXP2202_REG_VBUS_H] && valid[AXP2202_REG_VBUS_H + 1]) {
            t->vbus_mv = (((int)regs[AXP2202_REG_VBUS_H] << 8) | regs[AXP2202_REG_VBUS_H + 1]) & 0x3FFF;
        }
        if (valid[AXP2202_REG_VSYS_H] && valid[AXP2202_REG_VSYS_H + 1]) {
            t->vsys_mv = (((int)regs[AXP2202_REG_VSYS_H] << 8) | regs[AXP2202_REG_VSYS_H + 1]) & 0x3FFF;
        }
    }

    if (t->tte_sec > 60 && t->capacity > 0 && t->vbat_mv > 2500) {
        float rem_mah = (float)t->charge_full_mah * ((float)t->capacity / 100.0f);
        t->eq_current_ma = rem_mah / ((float)t->tte_sec / 3600.0f);
        t->eq_power_mw   = ((float)t->vbat_mv / 1000.0f) * t->eq_current_ma;
        if (!g_ema_init) {
            g_ema_curr = t->eq_current_ma;
            g_ema_pwr  = t->eq_power_mw;
            g_ema_tte  = (float)t->tte_sec;
            g_ema_init = 1;
        } else {
            const float alpha = 0.22f;
            g_ema_curr = g_ema_curr * (1.0f - alpha) + t->eq_current_ma * alpha;
            g_ema_pwr  = g_ema_pwr  * (1.0f - alpha) + t->eq_power_mw   * alpha;
            g_ema_tte  = g_ema_tte  * (1.0f - alpha) + (float)t->tte_sec * alpha;
        }
        t->ema_current_ma = g_ema_curr;
        t->ema_power_mw   = g_ema_pwr;
        t->ema_tte_sec    = g_ema_tte;
    }

    struct timespec mts;
    clock_gettime(CLOCK_MONOTONIC, &mts);
    uint32_t now_s = (uint32_t)mts.tv_sec;
    if (t->discharging && t->capacity > 0 && t->vbat_mv > 2500) {
        if (!g_slope_started) {
            g_slope_started = 1;
            g_slope_start_cap = t->capacity;
            g_slope_start_sec = now_s;
            g_slope_vbat_sum = (float)t->vbat_mv / 1000.0f;
            g_slope_vbat_n = 1;
        } else {
            g_slope_vbat_sum += (float)t->vbat_mv / 1000.0f;
            g_slope_vbat_n++;
            int elapsed = (int)(now_s - g_slope_start_sec);
            int drop = g_slope_start_cap - t->capacity;
            t->slope_elapsed_s = elapsed;
            t->slope_drop_pct  = drop;
            if (elapsed >= 180 && drop >= 1) {
                float hrs = (float)elapsed / 3600.0f;
                float avg_ma = ((float)t->charge_full_mah * ((float)drop / 100.0f)) / hrs;
                t->slope_power_mw = avg_ma * (g_slope_vbat_sum / (float)g_slope_vbat_n);
                t->slope_tte_sec = (float)t->capacity / ((float)drop / (float)elapsed);
                t->slope_valid = 1;
            }
        }
    } else {
        g_slope_started = 0;
    }

    (void)bp_sysfs_read_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", &t->cpu_cur_khz);
    if (!bp_sysfs_read("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", t->cpu_gov, sizeof(t->cpu_gov))) {
        snprintf(t->cpu_gov, sizeof(t->cpu_gov), "unknown");
    }
    t->cpu_online_cnt = 1;
    for (int i = 1; i < 4; i++) {
        char p[64];
        int v = 0;
        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/online", i);
        if (bp_sysfs_read_int(p, &v) == 0 && v > 0) t->cpu_online_cnt++;
    }

    int ct = 0, gt = 0, t0 = 58000, t1 = 63000, gpu_hz = 0;
    if (bp_sysfs_read_int("/sys/class/thermal/thermal_zone0/temp", &ct) == 0) t->cpu_temp_dc = ct / 100;
    if (bp_sysfs_read_int("/sys/class/thermal/thermal_zone1/temp", &gt) == 0) t->gpu_temp_dc = gt / 100;
    if (bp_sysfs_read_int(THERMAL_TRIP0_PATH, &t0) == 0) t->trip0_c = t0 / 1000;
    if (bp_sysfs_read_int(THERMAL_TRIP1_PATH, &t1) == 0) t->trip1_c = t1 / 1000;

    /* GPU read-only (NEVER write sunxi_gpu frequency!) */
    if (bp_sysfs_read_int("/sys/kernel/debug/clk/pll_gpu/clk_rate", &gpu_hz) == 0) t->gpu_mhz = gpu_hz / 1000000;
    if (full_hw) {
        char pbuf[512];
        if (bp_sysfs_read_raw("/sys/kernel/debug/pvr/status", pbuf, sizeof(pbuf))) {
            const char *p = strstr(pbuf, "GPU Utilisation:");
            if (p) t->gpu_util_pct = atoi(p + 16);
        }
    }
    t->wifi_up = bp_wifi_is_connected();

    int uv = 0;
    if (bp_sysfs_read_int("/sys/class/regulator/regulator.2/microvolts", &uv) == 0) t->cpu_uv_mv = uv / 1000;
    (void)bp_sysfs_read_int("/sys/devices/platform/soc/usbc0/axp_5v", &t->usbc0_axp5v);
    if (!bp_sysfs_read("/sys/devices/platform/soc/usbc0/otg_role", t->usbc0_role, sizeof(t->usbc0_role))) {
        snprintf(t->usbc0_role, sizeof(t->usbc0_role), "unknown");
    }
}

static void sampler_cv_init(void) {
    if (g_cv_ready) return;
    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&g_cv, &ca);
    pthread_condattr_destroy(&ca);
    g_cv_ready = 1;
}

/* 1 Hz while a telemetry view is visible, 8 s with the screen on, 60 s with the screen off */
static int sampler_period_s(int fast, int screen_off) {
    return screen_off ? 60 : (fast ? 1 : 8);
}

static void *sampler_worker(void *arg) {
    (void)arg;
    uint32_t seq = 1;
    while (g_thread_run) {
        pthread_mutex_lock(&g_mu);
        int bl = g_ctx_bl, soff = g_ctx_screen_off, fast = g_ctx_fast;
        BpPowerTelemetry prev = g_tel;
        pthread_mutex_unlock(&g_mu);

        BpPowerTelemetry tmp;
        collect_sample(&tmp, bl, soff, fast, &prev);
        tmp.seq = ++seq;

        pthread_mutex_lock(&g_mu);
        g_tel = tmp;
        g_hist_pwr[g_hist_head]  = tmp.ema_power_mw;
        g_hist_vbat[g_hist_head] = (float)tmp.vbat_mv;
        g_hist_cpu[g_hist_head]  = (float)tmp.cpu_cur_khz / 1000.0f;
        g_hist_head = (g_hist_head + 1) % BP_PMIC_HIST_CAP;
        if (g_hist_count < BP_PMIC_HIST_CAP) g_hist_count++;
        pthread_mutex_unlock(&g_mu);

        /* Sleep the whole period in one go; set_context()/stop() signal when we must react early */
        int period = sampler_period_s(fast, soff);
        struct timespec dl;
        clock_gettime(CLOCK_MONOTONIC, &dl);
        dl.tv_sec += period;
        pthread_mutex_lock(&g_mu);
        while (g_thread_run && sampler_period_s(g_ctx_fast, g_ctx_screen_off) >= period) {
            if (pthread_cond_timedwait(&g_cv, &g_mu, &dl) != 0) break;
        }
        pthread_mutex_unlock(&g_mu);
    }
    return NULL;
}

void bp_pmic_sampler_start(void) {
    if (g_thread_started) return;
    sampler_cv_init();
    BpPowerTelemetry init_t;
    collect_sample(&init_t, g_ctx_bl, g_ctx_screen_off, 1, NULL);
    init_t.seq = 1;
    pthread_mutex_lock(&g_mu);
    g_tel = init_t;
    g_hist_pwr[0] = init_t.ema_power_mw;
    g_hist_vbat[0] = (float)init_t.vbat_mv;
    g_hist_cpu[0] = (float)init_t.cpu_cur_khz / 1000.0f;
    g_hist_head = 1;
    g_hist_count = 1;
    pthread_mutex_unlock(&g_mu);

    g_thread_run = 1;
    if (pthread_create(&g_tid, NULL, sampler_worker, NULL) == 0) g_thread_started = 1;
}

void bp_pmic_sampler_stop(void) {
    if (!g_thread_started) return;
    pthread_mutex_lock(&g_mu);
    g_thread_run = 0;
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mu);
    pthread_join(g_tid, NULL);
    g_thread_started = 0;
}

void bp_pmic_sampler_set_context(int cur_backlight, int screen_off, int fast_1hz) {
    pthread_mutex_lock(&g_mu);
    int old_p = sampler_period_s(g_ctx_fast, g_ctx_screen_off);
    g_ctx_bl = cur_backlight;
    g_ctx_screen_off = screen_off;
    g_ctx_fast = fast_1hz;
    if (g_cv_ready && sampler_period_s(fast_1hz, screen_off) < old_p) pthread_cond_signal(&g_cv);
    pthread_mutex_unlock(&g_mu);
}

void bp_pmic_sampler_get_snapshot(BpPowerTelemetry *out_tel,
                                  float *out_hist_pwr, float *out_hist_vbat,
                                  float *out_hist_cpu_mhz, int *out_head, int *out_count) {
    pthread_mutex_lock(&g_mu);
    if (out_tel)          *out_tel = g_tel;
    if (out_hist_pwr)     memcpy(out_hist_pwr, g_hist_pwr, sizeof(g_hist_pwr));
    if (out_hist_vbat)    memcpy(out_hist_vbat, g_hist_vbat, sizeof(g_hist_vbat));
    if (out_hist_cpu_mhz) memcpy(out_hist_cpu_mhz, g_hist_cpu, sizeof(g_hist_cpu));
    if (out_head)         *out_head = g_hist_head;
    if (out_count)        *out_count = g_hist_count;
    pthread_mutex_unlock(&g_mu);
}

void bp_pmic_internal_init(void) {
    cpu_backup_state();
    thermal_backup_once();
    if (bp_pmic_read_reg(AXP2202_REG_BOOST_CTRL, &g_orig_reg1e) == 0) g_have_orig_1e = 1;
    if (bp_pmic_read_reg(AXP2202_REG_CHGLED, &g_orig_reg70) == 0)     g_have_orig_70 = 1;
    if (bp_pmic_read_reg(AXP2202_REG_ADC_EN, &g_orig_regc0) == 0)     g_have_orig_c0 = 1;
    if (g_have_orig_c0 && bp_pmic_write_reg(AXP2202_REG_ADC_EN, (uint8_t)(g_orig_regc0 | 0x0Cu)) == 0) {
        g_pmic_writable = 1;
    }
    char role[24] = "";
    if (bp_sysfs_read("/sys/devices/platform/soc/usbc0/otg_role", role, sizeof(role)) &&
        strcmp(role, "usb_host") == 0) {
        g_usbc0_orig_host = 1;
    }
}

void bp_pmic_set_persist_on_exit(int persist) {
    g_persist_on_exit = (persist != 0);
}

void bp_pmic_internal_shutdown(void) {
    bp_pmic_sampler_stop();
    if (g_persist_on_exit) {
        if (g_eco_applied) {
            bp_eco_restore_screen_on(g_eco_saved_valid ? g_eco_saved_preset : g_tune_preset);
        }
        if (g_pmic_writable) {
            (void)bp_pmic_write_reg(AXP2202_REG_CHGLED, 0x00); /* Unconditional 0x00 restore */
        }
        return;
    }
    if (g_cpu_uv_steps > 0 && g_cpu_have_stock_reg0) {
        tcs4838_restore_stock();
        g_cpu_uv_steps = 0;
        bp_sleep_ms(5);
    }
    if (g_cpu_online_target != 4) cpu_cores_set_internal(4);
    if (g_cpu_freq_step != 0)     cpu_freq_set_step_internal(0);
    if (g_thermal_mode != BP_THERMAL_STOCK) thermal_set_mode_internal(BP_THERMAL_STOCK);
    g_tune_preset = BP_TUNE_STOCK;

    if (g_usbc0_modified && !g_usbc0_orig_host) (void)bp_pmic_set_usbc0_host_5v(0);
    if (!g_pmic_writable) return;
    (void)bp_pmic_write_reg(AXP2202_REG_CHGLED, 0x00); /* Unconditional 0x00 restore */
    if (g_have_orig_1e) (void)bp_pmic_write_reg(AXP2202_REG_BOOST_CTRL, g_orig_reg1e);
    if (g_have_orig_c0) (void)bp_pmic_write_reg(AXP2202_REG_ADC_EN, g_orig_regc0);
}
