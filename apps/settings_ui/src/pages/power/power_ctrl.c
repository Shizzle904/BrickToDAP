#define _POSIX_C_SOURCE 200809L

#include "power_ctrl.h"
#include "brick_ipc.h"
#include "brick_ui.h"
#include "cJSON.h"

#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PT_PID_PATH      "/tmp/powertuner_daemon.pid"
#define PT_STATE_PATH    "/tmp/powertuner_state.json"
#define PT_CONF_SD_DIR   "/mnt/SDCARD/System/bricktodap"
#define PT_CONF_SD_PATH  "/mnt/SDCARD/System/bricktodap/power.conf"
#define PT_CONF_TMP_PATH "/tmp/bricktodap_power.conf"
#define INPUT_CONF_PATH  "/mnt/SDCARD/System/bricktodap/input.conf"
#define STOCK_MODE_PATH  "/tmp/bricktodap_stock_mode"

static const BpRgbMode k_rgb_modes[] = {
    BP_RGB_OFF,
    BP_RGB_STATIC,
    BP_RGB_KEY_REACTIVE,
    BP_RGB_BAT_SOLID,
    BP_RGB_BAT_BAR,
    BP_RGB_MARQUEE,
    BP_RGB_CHASER
};
#define RGB_MODE_CNT ((int)(sizeof(k_rgb_modes) / sizeof(k_rgb_modes[0])))

static const int k_bright_steps[] = { 10, 25, 50, 75, 100 };
#define BRIGHT_CNT ((int)(sizeof(k_bright_steps) / sizeof(k_bright_steps[0])))

static PowerCtrlState g_st = {
    .rgb_mode = 1, /* Default: BP_RGB_STATIC (non-key-reactive) */
    .rgb_bright_pct = 50,
    .rgb_color_idx = 0,
    .stress_threads = 0,
    .otg_limit = BP_OTG_500MA,
    .otg_kept_on = 0,
    .powertuner_alive = 0
};

static PowerConf g_conf = {
    .screen_on_preset = BP_TUNE_STOCK,
    .uv_tier = BP_UV_RECOMMENDED,
    .eco_mode = BP_ECO_BALANCED,
    .thermal_mode = BP_THERMAL_STOCK,
    .has_custom_tune = 0,
    .custom_freq_step = 0,
    .custom_cores = 4,
    .custom_uv_steps = 0
};

static int g_active_on_page = 0;
static uint32_t g_led_last_ms = 0;
static uint32_t g_led_last_key_ms = 0;
static int g_led_off_sent = 0;
static int g_led_preview = 0; /* the Keys & LEDs view is on screen */

static void led_conf_load_state(void) {
    BpLedConfig lcfg;
    (void)bp_led_config_load(NULL, &lcfg);
    int midx = 1;
    for (int i = 0; i < RGB_MODE_CNT; i++) {
        if (k_rgb_modes[i] == lcfg.mode) { midx = i; break; }
    }
    g_st.rgb_mode = midx;
    g_st.rgb_bright_pct = lcfg.bright_pct;
    g_st.rgb_color_idx = lcfg.color_idx;
    g_led_off_sent = 0;
}

static void led_conf_save_state(void) {
    BpLedConfig lcfg;
    (void)bp_led_config_load(NULL, &lcfg);   /* keep the zone settings */
    lcfg.mode = k_rgb_modes[g_st.rgb_mode % RGB_MODE_CNT];
    lcfg.bright_pct = g_st.rgb_bright_pct;
    lcfg.color_idx = g_st.rgb_color_idx;
    (void)bp_led_config_save(NULL, &lcfg);
}

/* CPU stress worker pool */
static pthread_t g_stress_tids[4];
static int g_stress_started[4];
static volatile sig_atomic_t g_stress_run = 0;
static uint32_t g_stress_start_ms = 0;

static void *stress_worker(void *arg) {
    int idx = (int)(intptr_t)arg;
    volatile uint64_t acc = (uint64_t)(0x123456789ABCDEF0ULL ^ (uint64_t)(idx + 1));
    volatile double f = 1.00001 + (double)idx * 0.00013;
    while (__atomic_load_n(&g_stress_run, __ATOMIC_ACQUIRE)) {
        for (int i = 0; i < 4096; i++) {
            acc = acc * 6364136223846793005ULL + 1442695040888963407ULL;
            f = f * 1.0000001 + 0.0000003;
            if (f > 1000.0) f = 1.00001;
        }
    }
    return NULL;
}

int power_ctrl_stress_get_threads(void) {
    return g_st.stress_threads;
}

void power_ctrl_stress_set_threads(int n) {
    if (n < 0) n = 0;
    if (n > 4) n = 4;

    if (g_st.stress_threads > 0 || n == 0) {
        __atomic_store_n(&g_stress_run, 0, __ATOMIC_RELEASE);
        for (int i = 0; i < 4; i++) {
            if (g_stress_started[i]) {
                pthread_join(g_stress_tids[i], NULL);
                g_stress_started[i] = 0;
            }
        }
    }

    g_st.stress_threads = 0;
    g_stress_start_ms = 0;
    if (n == 0) return;

    __atomic_store_n(&g_stress_run, 1, __ATOMIC_RELEASE);
    g_stress_start_ms = bp_now_ms();
    for (int i = 0; i < n; i++) {
        if (pthread_create(&g_stress_tids[i], NULL, stress_worker, (void *)(intptr_t)i) == 0) {
            g_stress_started[i] = 1;
            g_st.stress_threads++;
        }
    }
}

uint32_t power_ctrl_stress_elapsed_sec(void) {
    if (g_st.stress_threads <= 0 || g_stress_start_ms == 0) return 0;
    return (bp_now_ms() - g_stress_start_ms) / 1000u;
}

void power_ctrl_stress_check_safety(const BpPowerTelemetry *tel, char *out_msg, size_t msg_sz) {
    if (out_msg && msg_sz > 0) out_msg[0] = '\0';
    if (!tel || g_st.stress_threads <= 0) return;
    if (tel->vbat_mv > 0 && tel->vbat_mv < 3350 && !tel->usb_online) {
        power_ctrl_stress_set_threads(0);
        if (out_msg && msg_sz > 0) {
            snprintf(out_msg, msg_sz, "%s",
                     bu_tr("电池电压过低 (<3.35V)，已自动停止 CPU 压测",
                           "Low VBAT (<3.35V) — CPU stress stopped"));
        }
        return;
    }
    if (tel->cpu_temp_dc >= 850) {
        power_ctrl_stress_set_threads(0);
        if (out_msg && msg_sz > 0) {
            snprintf(out_msg, msg_sz, "%s",
                     bu_tr("SoC 温度过高 (>=85°C)，已自动停止 CPU 压测",
                           "High SoC Temp (>=85C) — CPU stress stopped"));
        }
    }
}

int power_ctrl_powertuner_alive(void) {
    FILE *fp = fopen(PT_PID_PATH, "r");
    if (!fp) return 0;
    int pid = 0;
    if (fscanf(fp, "%d", &pid) != 1) pid = 0;
    fclose(fp);
    return bp_pid_is_alive(pid, "powertuner");
}

static int json_field(const char *json, const char *key, int fallback) {
    const char *p = strstr(json, key);
    return p ? atoi(p + strlen(key)) : fallback;
}

int power_ctrl_charge_state(int *stop_pct, int *hold, int *ok) {
    if (!power_ctrl_powertuner_alive()) return -1;
    char buf[512];
    FILE *fp = fopen(PT_STATE_PATH, "r");
    if (!fp) return -1;
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    buf[n] = '\0';
    int stop = json_field(buf, "\"charge_stop\":", -1);
    if (stop < 0) return -1; /* a daemon without this feature */
    if (stop_pct) *stop_pct = stop;
    if (hold) *hold = json_field(buf, "\"charge_hold\":", 0);
    if (ok) *ok = json_field(buf, "\"charge_ok\":", 1);
    return 0;
}

int power_ctrl_set_charge_stop(int stop_pct) {
    char cmd[32];
    snprintf(cmd, sizeof(cmd), "charge_limit %d", stop_pct);
    return bi_powertuner_send_cmd(cmd);
}

static int find_freq_step_by_mhz(int target_mhz) {
    if (target_mhz <= 0) return 0;
    int cnt = bp_cpu_freq_step_count();
    int best = 0;
    int best_d = 999999;
    for (int i = 1; i < cnt; i++) {
        char lbl[32];
        bp_cpu_freq_step_label(i, lbl, sizeof(lbl));
        int mhz = atoi(lbl);
        if (mhz > 0) {
            int d = abs(mhz - target_mhz);
            if (d < best_d) { best_d = d; best = i; }
        }
    }
    return best;
}

static void preset_defaults(BpTunePreset p, BpUvTier tier, int *out_freq_step, int *out_cores, int *out_uv_steps, BpThermalMode *out_tm) {
    int fs = 0, cores = 4, khz = 0;
    BpThermalMode tm = BP_THERMAL_STOCK;
    switch (p) {
    case BP_TUNE_ULTRA_ECO: khz = 600000;  fs = find_freq_step_by_mhz(600);  cores = 2; tm = BP_THERMAL_STOCK;   break;
    case BP_TUNE_RETRO:     khz = 1200000; fs = find_freq_step_by_mhz(1200); cores = 2; tm = BP_THERMAL_STOCK;   break;
    case BP_TUNE_BALANCED:  khz = 1608000; fs = find_freq_step_by_mhz(1608); cores = 4; tm = BP_THERMAL_RELAXED; break;
    case BP_TUNE_FULL_PERF: khz = 2000000; fs = find_freq_step_by_mhz(2000); cores = 4; tm = BP_THERMAL_RELAXED; break;
    default:                khz = 0;       fs = 0;                           cores = 4; tm = BP_THERMAL_STOCK;   break;
    }
    if (out_freq_step) *out_freq_step = fs;
    if (out_cores)     *out_cores = cores;
    if (out_uv_steps)  *out_uv_steps = bp_cpu_uv_steps_for_tier(khz, tier);
    if (out_tm)        *out_tm = tm;
}

void power_ctrl_conf_load(PowerConf *out) {
    PowerConf cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.screen_on_preset = bp_tune_get_preset();
    if (cfg.screen_on_preset < 0 || cfg.screen_on_preset > BP_TUNE_CUSTOM) cfg.screen_on_preset = BP_TUNE_STOCK;
    cfg.uv_tier = bp_cpu_uv_get_tier();
    if (cfg.uv_tier < 0 || cfg.uv_tier >= BP_UV_TIER_COUNT) cfg.uv_tier = BP_UV_RECOMMENDED;
    cfg.eco_mode = bp_eco_get_mode();
    cfg.thermal_mode = bp_thermal_get_mode();
    cfg.custom_freq_step = bp_cpu_freq_get_step();
    cfg.custom_cores = bp_cpu_cores_get();
    cfg.custom_uv_steps = bp_cpu_uv_get_steps();

    const char *path = (access(PT_CONF_SD_PATH, R_OK) == 0) ? PT_CONF_SD_PATH : PT_CONF_TMP_PATH;
    FILE *fp = fopen(path, "r");
    if (fp) {
        char line[128];
        while (fgets(line, sizeof(line), fp)) {
            int val = 0;
            if (sscanf(line, "screen_on_preset=%d", &val) == 1) {
                if (val >= 0 && val <= BP_TUNE_CUSTOM) cfg.screen_on_preset = (BpTunePreset)val;
            } else if (sscanf(line, "uv_tier=%d", &val) == 1) {
                if (val >= 0 && val < BP_UV_TIER_COUNT) cfg.uv_tier = (BpUvTier)val;
            } else if (sscanf(line, "eco_mode=%d", &val) == 1) {
                if (val >= 0 && val < BP_ECO_COUNT) cfg.eco_mode = (BpEcoMode)val;
            } else if (sscanf(line, "thermal_mode=%d", &val) == 1) {
                if (val >= 0 && val < BP_THERMAL_COUNT) cfg.thermal_mode = (BpThermalMode)val;
            } else if (sscanf(line, "adaptive=%d", &val) == 1) {
                cfg.adaptive = (val != 0);
            } else if (sscanf(line, "has_manual_uv=%d", &val) == 1) {
                cfg.has_manual_uv = (val != 0);
            } else if (sscanf(line, "custom_freq_step=%d", &val) == 1) {
                if (val >= 0) { cfg.custom_freq_step = val; cfg.has_custom_tune = 1; }
            } else if (sscanf(line, "custom_cores=%d", &val) == 1) {
                if (val >= 1 && val <= 4) { cfg.custom_cores = val; cfg.has_custom_tune = 1; }
            } else if (sscanf(line, "custom_uv_steps=%d", &val) == 1) {
                if (val >= 0) { cfg.custom_uv_steps = val; cfg.has_custom_tune = 1; }
            }
        }
        fclose(fp);
    }

    if (cfg.screen_on_preset < BP_TUNE_COUNT) {
        preset_defaults(cfg.screen_on_preset, cfg.uv_tier, &cfg.custom_freq_step, &cfg.custom_cores, &cfg.custom_uv_steps, NULL);
        cfg.has_custom_tune = 0;
    }

    if (power_ctrl_powertuner_alive()) {
        char jbuf[1024];
        if (bi_read_file_cached(PT_STATE_PATH, NULL, jbuf, sizeof(jbuf), NULL) == 0) {
            cJSON *root = cJSON_Parse(jbuf);
            if (root) {
                cJSON *jp  = cJSON_GetObjectItemCaseSensitive(root, "preset");
                cJSON *jut = cJSON_GetObjectItemCaseSensitive(root, "uv_tier");
                cJSON *jf  = cJSON_GetObjectItemCaseSensitive(root, "freq_step");
                cJSON *jc  = cJSON_GetObjectItemCaseSensitive(root, "cores");
                cJSON *ju  = cJSON_GetObjectItemCaseSensitive(root, "uv_steps");
                cJSON *je  = cJSON_GetObjectItemCaseSensitive(root, "eco_mode");
                cJSON *jt  = cJSON_GetObjectItemCaseSensitive(root, "thermal_mode");
                if (cJSON_IsNumber(jp) && jp->valueint >= 0 && jp->valueint <= BP_TUNE_CUSTOM) {
                    cfg.screen_on_preset = (BpTunePreset)jp->valueint;
                    cfg.has_custom_tune = (cfg.screen_on_preset == BP_TUNE_CUSTOM);
                }
                if (cJSON_IsNumber(jut) && jut->valueint >= 0 && jut->valueint < BP_UV_TIER_COUNT) {
                    cfg.uv_tier = (BpUvTier)jut->valueint;
                }
                if (cJSON_IsNumber(jf) && jf->valueint >= 0) cfg.custom_freq_step = jf->valueint;
                if (cJSON_IsNumber(jc) && jc->valueint >= 1 && jc->valueint <= 4) cfg.custom_cores = jc->valueint;
                if (cJSON_IsNumber(ju) && ju->valueint >= 0) cfg.custom_uv_steps = ju->valueint;
                cJSON *ja  = cJSON_GetObjectItemCaseSensitive(root, "adaptive");
                if (cJSON_IsNumber(ja)) cfg.adaptive = (ja->valueint != 0);
                cJSON *jmu = cJSON_GetObjectItemCaseSensitive(root, "has_manual_uv");
                if (cJSON_IsBool(jmu)) cfg.has_manual_uv = cJSON_IsTrue(jmu) ? 1 : 0;
                else if (cJSON_IsNumber(jmu)) cfg.has_manual_uv = (jmu->valueint != 0);
                if (cJSON_IsNumber(je) && je->valueint >= 0 && je->valueint < BP_ECO_COUNT) cfg.eco_mode = (BpEcoMode)je->valueint;
                if (cJSON_IsNumber(jt) && jt->valueint >= 0 && jt->valueint < BP_THERMAL_COUNT) cfg.thermal_mode = (BpThermalMode)jt->valueint;
                cJSON_Delete(root);
            }
        }
    }

    g_conf = cfg;
    if (out) *out = cfg;
}

int power_ctrl_conf_save(const PowerConf *cfg) {
    if (!cfg) return -1;
    PowerConf c = *cfg;
    if (c.screen_on_preset < 0 || c.screen_on_preset > BP_TUNE_CUSTOM) c.screen_on_preset = BP_TUNE_STOCK;
    if (c.uv_tier < 0 || c.uv_tier >= BP_UV_TIER_COUNT) c.uv_tier = BP_UV_RECOMMENDED;
    if (c.eco_mode < 0 || c.eco_mode >= BP_ECO_COUNT) c.eco_mode = BP_ECO_OFF;
    if (c.thermal_mode < 0 || c.thermal_mode >= BP_THERMAL_COUNT) c.thermal_mode = BP_THERMAL_STOCK;
    g_conf = c;

    const char *path = PT_CONF_TMP_PATH;
    if (access("/mnt/SDCARD/System", F_OK) == 0) {
        (void)mkdir(PT_CONF_SD_DIR, 0755);
        path = PT_CONF_SD_PATH;
    }
    char data[320];
    int n;
    if (c.screen_on_preset == BP_TUNE_CUSTOM && c.has_custom_tune) {
        n = snprintf(data, sizeof(data),
                     "screen_on_preset=%d\nuv_tier=%d\neco_mode=%d\nthermal_mode=%d\n"
                     "has_manual_uv=%d\ncustom_freq_step=%d\ncustom_cores=%d\ncustom_uv_steps=%d\n",
                     (int)c.screen_on_preset, (int)c.uv_tier, (int)c.eco_mode, (int)c.thermal_mode,
                     c.has_manual_uv ? 1 : 0, c.custom_freq_step, c.custom_cores, c.custom_uv_steps);
    } else {
        n = snprintf(data, sizeof(data),
                     "screen_on_preset=%d\nuv_tier=%d\neco_mode=%d\nthermal_mode=%d\n",
                     (int)c.screen_on_preset, (int)c.uv_tier, (int)c.eco_mode, (int)c.thermal_mode);
    }
    if (n <= 0 || (size_t)n >= sizeof(data)) return -1;
    if (c.adaptive) {
        int m = snprintf(data + n, sizeof(data) - (size_t)n, "adaptive=1\n");
        if (m <= 0 || (size_t)(n + m) >= sizeof(data)) return -1;
        n += m;
    }
    int rc = bi_write_file_atomic(path, data, (size_t)n);
    if (rc != 0 && strcmp(path, PT_CONF_TMP_PATH) != 0) {
        rc = bi_write_file_atomic(PT_CONF_TMP_PATH, data, (size_t)n);
    }
    if (rc == 0 && power_ctrl_powertuner_alive()) {
        (void)bi_powertuner_send_cmd("reload");
    }
    return rc;
}

void power_ctrl_sync_persist_flag(void) {
    int pt_alive = power_ctrl_powertuner_alive();
    g_st.powertuner_alive = pt_alive;

    int otg_on = 0;
    int axp5 = 0;
    char role[24] = "";
    FILE *f = fopen("/sys/devices/platform/soc/usbc0/axp_5v", "r");
    if (f) {
        if (fscanf(f, "%d", &axp5) != 1) axp5 = 0;
        fclose(f);
    }
    f = fopen("/sys/devices/platform/soc/usbc0/otg_role", "r");
    if (f) {
        if (fgets(role, sizeof(role), f)) role[strcspn(role, "\r\n")] = '\0';
        fclose(f);
    }
    if (axp5 > 0 || strcmp(role, "usb_host") == 0) otg_on = 1;

    bp_pmic_set_persist_on_exit((pt_alive || g_st.otg_kept_on || otg_on) ? 1 : 0);
}

void power_ctrl_init(void) {
    g_st.powertuner_alive = power_ctrl_powertuner_alive();
    power_ctrl_conf_load(&g_conf);
    led_conf_load_state();
    uint8_t r1e = 0x94;
    if (bp_pmic_read_reg(0x1Eu, &r1e) == 0 && (r1e & 0x03u) == 0x01u) {
        g_st.otg_limit = BP_OTG_900MA;
    } else {
        g_st.otg_limit = BP_OTG_500MA;
    }
    power_ctrl_sync_persist_flag();
}

void power_ctrl_on_enter(void) {
    g_active_on_page = 1;
    g_led_last_ms = 0;
    g_led_off_sent = 0;
    g_st.powertuner_alive = power_ctrl_powertuner_alive();
    power_ctrl_conf_load(&g_conf);
    led_conf_load_state();
    bp_pmic_sampler_set_context(bp_disp_get_brightness(), 0, 1);
    bp_pmic_sampler_start();
    power_ctrl_sync_persist_flag();
}

void power_ctrl_on_leave(void) {
    if (!g_active_on_page) return;
    g_active_on_page = 0;

    power_ctrl_stress_set_threads(0);
    bp_pmic_sampler_stop();
    (void)bp_pmic_set_chgled(BP_CHGLED_AUTO);
    bp_led_release_owner("settings_ui");

    power_ctrl_sync_persist_flag();
    if (power_ctrl_powertuner_alive()) {
        (void)bi_powertuner_send_cmd("reload");
    } else if (!g_st.otg_kept_on) {
        bp_tune_apply_preset(BP_TUNE_STOCK);
    }
}

void power_ctrl_shutdown(void) {
    power_ctrl_stress_set_threads(0);
    bp_pmic_sampler_stop();
    (void)bp_pmic_set_chgled(BP_CHGLED_AUTO);
    bp_led_release_owner("settings_ui");
    g_active_on_page = 0;
    power_ctrl_sync_persist_flag();
    if (power_ctrl_powertuner_alive()) {
        (void)bi_powertuner_send_cmd("reload");
    }
}

void power_ctrl_apply_tune_preset(BpTunePreset p) {
    if (p < 0 || p >= BP_TUNE_COUNT) return;
    g_conf.screen_on_preset = p;
    g_conf.has_custom_tune = 0;
    g_conf.adaptive = 0;
    preset_defaults(p, g_conf.uv_tier, &g_conf.custom_freq_step, &g_conf.custom_cores, &g_conf.custom_uv_steps, &g_conf.thermal_mode);
    if (power_ctrl_powertuner_alive()) {
        (void)power_ctrl_conf_save(&g_conf);
    } else {
        (void)bp_cpu_uv_set_tier(g_conf.uv_tier);
        bp_tune_apply_preset(p);
        g_conf.thermal_mode = bp_thermal_get_mode();
        (void)power_ctrl_conf_save(&g_conf);
    }
    power_ctrl_sync_persist_flag();
}

void power_ctrl_apply_adaptive(void) {
    if (!power_ctrl_powertuner_alive()) return;
    g_conf.adaptive = 1;
    (void)power_ctrl_conf_save(&g_conf);
    power_ctrl_sync_persist_flag();
}

int power_ctrl_get_adaptive(void) { return g_conf.adaptive; }

void power_ctrl_apply_eco_mode(BpEcoMode m) {
    if (m < 0 || m >= BP_ECO_COUNT) return;
    g_conf.eco_mode = m;
    if (!power_ctrl_powertuner_alive()) bp_eco_set_mode(m);
    (void)power_ctrl_conf_save(&g_conf);
    power_ctrl_sync_persist_flag();
}

void power_ctrl_apply_thermal_mode(BpThermalMode m) {
    if (m < 0 || m >= BP_THERMAL_COUNT) return;
    g_conf.thermal_mode = m;
    if (!power_ctrl_powertuner_alive()) bp_thermal_set_mode(m);
    (void)power_ctrl_conf_save(&g_conf);
    power_ctrl_sync_persist_flag();
}

void power_ctrl_set_cpu_freq_step(int step) {
    if (step < 0) step = 0;
    if (power_ctrl_powertuner_alive()) {
        g_conf.screen_on_preset = BP_TUNE_CUSTOM;
        g_conf.adaptive = 0;
        g_conf.has_custom_tune = 1;
        g_conf.custom_freq_step = step;
        g_conf.custom_uv_steps = (step > 0) ? bp_cpu_uv_steps_for_tier(bp_cpu_freq_step_khz(step), g_conf.uv_tier) : 0;
        (void)power_ctrl_conf_save(&g_conf);
    } else {
        bp_cpu_freq_set_step(step);
        if (step > 0) (void)bp_cpu_uv_set_tier(g_conf.uv_tier);
        g_conf.screen_on_preset = bp_tune_get_preset();
        g_conf.custom_freq_step = bp_cpu_freq_get_step();
        g_conf.custom_uv_steps = bp_cpu_uv_get_steps();
    }
    power_ctrl_sync_persist_flag();
}

void power_ctrl_set_cpu_cores(int cores) {
    if (cores < 1) cores = 1;
    if (cores > 4) cores = 4;
    if (power_ctrl_powertuner_alive()) {
        g_conf.screen_on_preset = BP_TUNE_CUSTOM;
        g_conf.adaptive = 0;
        g_conf.has_custom_tune = 1;
        g_conf.custom_cores = cores;
        (void)power_ctrl_conf_save(&g_conf);
    } else {
        bp_cpu_cores_set(cores);
        g_conf.screen_on_preset = bp_tune_get_preset();
        g_conf.custom_cores = bp_cpu_cores_get();
    }
    power_ctrl_sync_persist_flag();
}

int power_ctrl_set_cpu_uv_steps(int steps) {
    int maxs = bp_cpu_uv_max_steps();
    if (steps < 0) steps = 0;
    if (steps > maxs) steps = maxs;
    if (power_ctrl_powertuner_alive()) {
        if (steps > 0 && g_conf.custom_freq_step == 0) return -2;
        g_conf.screen_on_preset = BP_TUNE_CUSTOM;
        g_conf.adaptive = 0;
        g_conf.has_custom_tune = 1;
        g_conf.has_manual_uv = 1;
        g_conf.custom_uv_steps = steps;
        (void)power_ctrl_conf_save(&g_conf);
        power_ctrl_sync_persist_flag();
        return 0;
    }
    int rc = bp_cpu_uv_set_steps(steps);
    if (rc == 0) {
        g_conf.screen_on_preset = bp_tune_get_preset();
        g_conf.has_manual_uv = 1;
        g_conf.custom_uv_steps = bp_cpu_uv_get_steps();
    }
    power_ctrl_sync_persist_flag();
    return rc;
}

int power_ctrl_set_cpu_uv_tier(BpUvTier tier) {
    if (tier < 0 || tier >= BP_UV_TIER_COUNT) tier = BP_UV_RECOMMENDED;
    g_conf.uv_tier = tier;
    g_conf.has_manual_uv = 0;
    if (power_ctrl_powertuner_alive()) {
        int khz = bp_cpu_freq_step_khz(g_conf.custom_freq_step);
        g_conf.custom_uv_steps = bp_cpu_uv_steps_for_tier(khz, tier);
        (void)power_ctrl_conf_save(&g_conf);
        power_ctrl_sync_persist_flag();
        return (g_conf.custom_freq_step == 0 && tier != BP_UV_OFF) ? 1 : 0;
    }
    int rc = bp_cpu_uv_set_tier(tier);
    g_conf.custom_uv_steps = bp_cpu_uv_get_steps();
    (void)power_ctrl_conf_save(&g_conf);
    power_ctrl_sync_persist_flag();
    return rc;
}

BpTunePreset  power_ctrl_get_tune_preset(void)   { return g_conf.screen_on_preset; }
BpUvTier      power_ctrl_get_cpu_uv_tier(void)   { return g_conf.uv_tier; }
BpEcoMode     power_ctrl_get_eco_mode(void)      { return g_conf.eco_mode; }
BpThermalMode power_ctrl_get_thermal_mode(void)  { return g_conf.thermal_mode; }
int           power_ctrl_get_cpu_freq_step(void) { return power_ctrl_powertuner_alive() ? g_conf.custom_freq_step : bp_cpu_freq_get_step(); }
int           power_ctrl_get_cpu_cores(void)     { return power_ctrl_powertuner_alive() ? g_conf.custom_cores : bp_cpu_cores_get(); }
int           power_ctrl_get_cpu_uv_steps(void)  { return power_ctrl_powertuner_alive() ? g_conf.custom_uv_steps : bp_cpu_uv_get_steps(); }

int power_ctrl_set_usbc0_host_5v(int enable) {
    int rc = bp_pmic_set_usbc0_host_5v(enable);
    if (rc == 0) {
        g_st.otg_kept_on = enable ? 1 : (g_st.otg_limit == BP_OTG_900MA ? 1 : 0);
        power_ctrl_sync_persist_flag();
    }
    return rc;
}

int power_ctrl_set_otg_limit(BpOtgLimit limit) {
    int rc = bp_pmic_set_otg_limit(limit);
    if (rc == 0) {
        g_st.otg_limit = (int)limit;
        if (limit == BP_OTG_900MA) g_st.otg_kept_on = 1;
        power_ctrl_sync_persist_flag();
    }
    return rc;
}

BpOtgLimit power_ctrl_get_otg_limit(const BpPowerTelemetry *tel) {
    if (tel && tel->reg_1e != 0) {
        return ((tel->reg_1e & 0x03u) == 0x01u) ? BP_OTG_900MA : BP_OTG_500MA;
    }
    return (BpOtgLimit)g_st.otg_limit;
}

static int read_small_sysfs(const char *path, char *out, size_t sz) {
    if (!out || sz == 0) return 0;
    out[0] = '\0';
    FILE *fp = fopen(path, "r");
    if (!fp) return 0;
    if (!fgets(out, (int)sz, fp)) {
        fclose(fp);
        out[0] = '\0';
        return 0;
    }
    fclose(fp);
    out[strcspn(out, "\r\n")] = '\0';
    return out[0] != '\0';
}

int power_ctrl_fill_usb_devs(BpPowerTelemetry *tel) {
    if (!tel) return 0;
    if (tel->usb_dev_count > 0) return tel->usb_dev_count;

    DIR *d = opendir("/sys/bus/usb/devices");
    if (!d) return 0;
    struct dirent *de;
    int cnt = 0;
    while ((de = readdir(d)) != NULL && cnt < 4) {
        if (de->d_name[0] == '.' || strchr(de->d_name, ':') != NULL) continue;
        if (strncmp(de->d_name, "usb", 3) == 0) continue;

        char base[280], vid[16] = "", pid[16] = "", prod[64] = "", spd[16] = "", mp[24] = "";
        snprintf(base, sizeof(base), "/sys/bus/usb/devices/%.240s", de->d_name);
        char p[320];
        snprintf(p, sizeof(p), "%s/idVendor", base);
        if (!read_small_sysfs(p, vid, sizeof(vid))) continue;
        snprintf(p, sizeof(p), "%s/idProduct", base);
        if (!read_small_sysfs(p, pid, sizeof(pid))) continue;

        BpUsbDevInfo *u = &tel->usb_devs[cnt];
        memset(u, 0, sizeof(*u));
        u->present = 1;
        snprintf(u->port_label, sizeof(u->port_label), "%s",
                 (de->d_name[0] == '1') ? "USB-C/OTG" : "USB");
        snprintf(u->dev_id, sizeof(u->dev_id), "%.15s", de->d_name);
        snprintf(u->vid_pid, sizeof(u->vid_pid), "%.4s:%.4s", vid, pid);
        snprintf(p, sizeof(p), "%s/product", base);
        if (read_small_sysfs(p, prod, sizeof(prod))) {
            snprintf(u->product, sizeof(u->product), "%.63s", prod);
        } else {
            snprintf(u->product, sizeof(u->product), "USB Device");
        }
        snprintf(p, sizeof(p), "%s/speed", base);
        if (read_small_sysfs(p, spd, sizeof(spd))) {
            snprintf(u->speed, sizeof(u->speed), "%.14sM", spd);
        }
        snprintf(p, sizeof(p), "%s/bMaxPower", base);
        if (read_small_sysfs(p, mp, sizeof(mp))) {
            u->max_power_ma = atoi(mp);
        }
        cnt++;
    }
    closedir(d);
    tel->usb_dev_count = cnt;
    return cnt;
}

int power_ctrl_rgb_mode_count(void) { return RGB_MODE_CNT; }

const char *power_ctrl_rgb_mode_label(int mode_idx, int is_zh) {
    if (mode_idx < 0 || mode_idx >= RGB_MODE_CNT) mode_idx = 0;
    switch (k_rgb_modes[mode_idx]) {
    case BP_RGB_STATIC:       return is_zh ? "静态常亮（单色常亮）" : "Static (one color)";
    case BP_RGB_KEY_REACTIVE: return is_zh ? "按键反应（按键时亮一下）" : "Key Reactive (flash on press)";
    case BP_RGB_BAT_SOLID:    return is_zh ? "电量指示色（颜色表示电量）" : "Bat Color (color = level)";
    case BP_RGB_BAT_BAR:      return is_zh ? "电量进度条（颗数表示电量）" : "Bat Bar (count = level)";
    case BP_RGB_MARQUEE:      return is_zh ? "环形跑马灯（光点转圈）" : "Marquee (circling dot)";
    case BP_RGB_CHASER:       return is_zh ? "流光追逐（明暗流动）" : "Chaser (flowing wave)";
    default:                  return is_zh ? "关闭（全部熄灭）" : "Off (all dark)";
    }
}

int power_ctrl_rgb_get_mode(void) { return g_st.rgb_mode; }

const char *power_ctrl_rgb_mode_name(int is_zh) {
    return bp_led_mode_short(k_rgb_modes[g_st.rgb_mode % RGB_MODE_CNT], is_zh);
}

void power_ctrl_rgb_set_mode(int mode_idx) {
    if (mode_idx < 0) mode_idx = RGB_MODE_CNT - 1;
    if (mode_idx >= RGB_MODE_CNT) mode_idx = 0;
    g_st.rgb_mode = mode_idx;
    g_led_last_ms = 0;
    g_led_off_sent = 0;
    if (k_rgb_modes[mode_idx] == BP_RGB_KEY_REACTIVE) {
        g_led_last_key_ms = bp_now_ms();
    }
    led_conf_save_state();
}

int power_ctrl_rgb_get_bright(void) { return g_st.rgb_bright_pct; }

void power_ctrl_rgb_step_bright(int delta) {
    int cur = 2;
    for (int i = 0; i < BRIGHT_CNT; i++) {
        if (k_bright_steps[i] == g_st.rgb_bright_pct) { cur = i; break; }
    }
    cur = (cur + delta % BRIGHT_CNT + BRIGHT_CNT) % BRIGHT_CNT;
    g_st.rgb_bright_pct = k_bright_steps[cur];
    g_led_last_ms = 0;
    g_led_off_sent = 0;
    if (k_rgb_modes[g_st.rgb_mode % RGB_MODE_CNT] == BP_RGB_KEY_REACTIVE) {
        g_led_last_key_ms = bp_now_ms();
    }
    led_conf_save_state();
}

int power_ctrl_rgb_color_count(void) { return BP_LED_COLOR_COUNT; }

const char *power_ctrl_rgb_color_label(int idx, int is_zh) {
    return bp_led_color_label(idx, is_zh);
}

int power_ctrl_rgb_get_color_idx(void) { return g_st.rgb_color_idx; }

void power_ctrl_rgb_step_color(int delta) {
    g_st.rgb_color_idx = (g_st.rgb_color_idx + delta % BP_LED_COLOR_COUNT + BP_LED_COLOR_COUNT) % BP_LED_COLOR_COUNT;
    g_led_last_ms = 0;
    g_led_off_sent = 0;
    if (k_rgb_modes[g_st.rgb_mode % RGB_MODE_CNT] == BP_RGB_KEY_REACTIVE) {
        g_led_last_key_ms = bp_now_ms();
    }
    led_conf_save_state();
}

void power_ctrl_led_notify_key(uint32_t now_ms) {
    g_led_last_key_ms = now_ms;
    g_led_last_ms = 0;
}

void power_ctrl_led_tick(uint32_t now_ms, const BpPowerTelemetry *tel) {
    if (!g_active_on_page && !g_led_preview) return;
    BpRgbMode m = k_rgb_modes[g_st.rgb_mode % RGB_MODE_CNT];
    BpLedConfig lcfg;
    (void)bp_led_config_load(NULL, &lcfg);
    /* The LED preview on the Keys view has no telemetry: read the battery itself, or the
     * battery-bar effects would be drawn half full. */
    static BpSysStatus sys;
    static uint32_t sys_ms;
    if (!tel && (!sys_ms || now_ms - sys_ms >= 5000u)) {
        bp_poll_sys_status(&sys);
        sys_ms = now_ms ? now_ms : 1u;
    }
    const int cap = tel ? tel->capacity : sys.bat_pct;
    const BpLedStatus st = { .bat_pct = cap, .charging = 0,
                             .charge_hold = access("/tmp/brick_charge_hold", F_OK) == 0 };
    uint32_t zone_iv = bp_led_zones_interval(&lcfg, &st);
    int zoned = lcfg.zone[0].fx || lcfg.zone[1].fx || lcfg.zone[2].fx;
    if (m == BP_RGB_OFF && !zoned) {
        if (!g_led_off_sent && bp_led_claim_owner("settings_ui", 35) == 0) {
            uint8_t z[BP_RGB_LED_COUNT];
            memset(z, 0, sizeof(z));
            bp_led_write_frame_14(z, z, z);
            g_led_off_sent = 1;
        }
        return;
    }
    g_led_off_sent = 0;

    uint32_t min_iv = (m == BP_RGB_MARQUEE || m == BP_RGB_CHASER || m == BP_RGB_KEY_REACTIVE) ? 33u : 220u;
    if (zone_iv && zone_iv < min_iv) min_iv = zone_iv;
    if (g_led_last_ms && (now_ms - g_led_last_ms) < min_iv) return;
    g_led_last_ms = now_ms;

    if (bp_led_claim_owner("settings_ui", 35) < 0) return;

    const BuTheme *th = bu_theme_get_active();
    uint8_t tr = th ? th->colors[BU_COL_ACCENT].r : 90;
    uint8_t tg = th ? th->colors[BU_COL_ACCENT].g : 200;
    uint8_t tb = th ? th->colors[BU_COL_ACCENT].b : 250;
    lcfg.mode = m;
    lcfg.bright_pct = g_st.rgb_bright_pct;
    lcfg.color_idx = g_st.rgb_color_idx;
    uint8_t r[BP_RGB_LED_COUNT], g[BP_RGB_LED_COUNT], b[BP_RGB_LED_COUNT];
    bp_led_eval_effect(&lcfg, now_ms, g_led_last_key_ms, cap, tr, tg, tb, r, g, b);
    bp_led_apply_zones(&lcfg, now_ms, cap, tr, tg, tb, r, g, b);
    bp_led_write_frame_14(r, g, b);
}

void power_ctrl_led_preview(int on) {
    if (on == g_led_preview) return;
    g_led_preview = on;
    if (on) {
        g_led_last_ms = 0;
        g_led_off_sent = 0;
        led_conf_load_state();
    } else {
        bp_led_release_owner("settings_ui");
    }
}

const char *power_ctrl_fn_label(BpFnAction a, int is_zh) {
    switch (a) {
    case BP_FN_HOLD:       return is_zh ? "仅锁定按键 (Hold)" : "Hold Keys Only";
    case BP_FN_SCREEN_OFF: return is_zh ? "仅暗屏模式 (Dim)" : "Dim Mode Only";
    case BP_FN_BOTH:       return is_zh ? "暗屏 + 锁定按键 (推荐)" : "Dim Mode + Hold";
    case BP_FN_NONE:       return is_zh ? "禁用 / 仅记录状态" : "Disabled";
    case BP_FN_BLANK:      return is_zh ? "熄屏 (音乐继续)" : "Screen Off (Keep Playing)";
    case BP_FN_BLANK_HOLD: return is_zh ? "熄屏 + 锁定按键 (DAP Hold)" : "Screen Off + Hold";
    case BP_FN_PAUSE:      return is_zh ? "暂停播放 (拨回继续)" : "Pause (Resume When Off)";
    default:               return "--";
    }
}

const char *power_ctrl_qk_label(BpQuickKeyAction a, int is_zh) {
    switch (a) {
    case BP_QK_BRIGHTNESS_CYCLE: return is_zh ? "循环调节屏幕亮度" : "Cycle Brightness";
    case BP_QK_ROUTE_CYCLE:      return is_zh ? "循环切换音频路由" : "Cycle Audio Route";
    case BP_QK_DIM_TOGGLE:       return is_zh ? "开关夜间暗屏" : "Toggle Night Dim";
    case BP_QK_SKIN_CYCLE:       return is_zh ? "轮换主题 (布局)" : "Cycle Theme";
    case BP_QK_PALETTE_CYCLE:    return is_zh ? "轮换全局配色" : "Cycle Palette";
    case BP_QK_PLAY_TOGGLE:      return is_zh ? "播放 / 暂停" : "Play / Pause";
    case BP_QK_NEXT_TRACK:       return is_zh ? "下一曲" : "Next Track";
    case BP_QK_PREV_TRACK:       return is_zh ? "上一曲" : "Previous Track";
    case BP_QK_SCREEN_OFF:       return is_zh ? "熄屏 (音乐继续)" : "Screen Off";
    case BP_QK_RESUME_PLAYER:    return is_zh ? "回到正在播放 (桌面)" : "Resume Player (Desktop)";
    case BP_QK_QUICK_MENU:       return is_zh ? "打开快捷菜单 (桌面)" : "Quick Menu (Desktop)";
    case BP_QK_MTP_TOGGLE:       return is_zh ? "USB 传歌开关 (桌面)" : "USB Music On/Off (Desktop)";
    case BP_QK_CUSTOM:           return is_zh ? "自定义预留" : "Custom";
    default:                     return is_zh ? "无动作" : "None";
    }
}

static const BpFnAction FN_ORDER[] = {
    BP_FN_BOTH, BP_FN_HOLD, BP_FN_SCREEN_OFF, BP_FN_BLANK_HOLD, BP_FN_BLANK, BP_FN_PAUSE, BP_FN_NONE
};
static const BpQuickKeyAction QK_ORDER[] = {
    BP_QK_NONE, BP_QK_BRIGHTNESS_CYCLE, BP_QK_DIM_TOGGLE, BP_QK_SCREEN_OFF,
    BP_QK_PLAY_TOGGLE, BP_QK_NEXT_TRACK, BP_QK_PREV_TRACK, BP_QK_RESUME_PLAYER,
    BP_QK_ROUTE_CYCLE, BP_QK_SKIN_CYCLE, BP_QK_PALETTE_CYCLE, BP_QK_QUICK_MENU, BP_QK_MTP_TOGGLE
};
#define FN_ORDER_N ((int)(sizeof(FN_ORDER) / sizeof(FN_ORDER[0])))
#define QK_ORDER_N ((int)(sizeof(QK_ORDER) / sizeof(QK_ORDER[0])))

int power_ctrl_fn_count(void) { return FN_ORDER_N; }
BpFnAction power_ctrl_fn_at(int idx) {
    return (idx >= 0 && idx < FN_ORDER_N) ? FN_ORDER[idx] : BP_FN_BOTH;
}
int power_ctrl_fn_index(BpFnAction a) {
    for (int i = 0; i < FN_ORDER_N; i++) if (FN_ORDER[i] == a) return i;
    return 0;
}
int power_ctrl_qk_count(void) { return QK_ORDER_N; }
BpQuickKeyAction power_ctrl_qk_at(int idx) {
    return (idx >= 0 && idx < QK_ORDER_N) ? QK_ORDER[idx] : BP_QK_NONE;
}
int power_ctrl_qk_index(BpQuickKeyAction a) {
    for (int i = 0; i < QK_ORDER_N; i++) if (QK_ORDER[i] == a) return i;
    return 0;
}

int power_ctrl_save_input_conf(const BpInputConfig *cfg) {
    if (!cfg) return -1;
    if (access("/mnt/SDCARD/System", F_OK) == 0) {
        (void)mkdir(PT_CONF_SD_DIR, 0755);
    }
    int rc = bp_input_config_save(INPUT_CONF_PATH, cfg);
    bp_input_set_config(cfg);
    return rc;
}

int power_ctrl_request_stock_mainui(void) {
    return bi_write_file_atomic(STOCK_MODE_PATH, "1\n", 2);
}
