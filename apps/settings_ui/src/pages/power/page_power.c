#define _POSIX_C_SOURCE 200809L

#include "page.h"
#include "power_ctrl.h"
#include "brick_ipc.h"

#include <SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    PW_SUB_TELEM = 0,
    PW_SUB_CPU,
    PW_SUB_OTG_LED,
    PW_SUB_KEYS_SYS,
    PW_SUB_COUNT
};

#define PW_CPU_ROWS     7
#define PW_OTG_LED_ROWS 6
#define PW_KEYS_ROWS    4

enum {
    PWPOP_NONE = 0,
    PWPOP_TUNE,
    PWPOP_ECO,
    PWPOP_FREQ,
    PWPOP_CORES,
    PWPOP_UV,
    PWPOP_THERMAL,
    PWPOP_STRESS,
    PWPOP_OTG_LIM,
    PWPOP_RGB_MODE,
    PWPOP_RGB_BRIGHT,
    PWPOP_RGB_COLOR,
    PWPOP_CHGLED,
    PWPOP_FN,
    PWPOP_F1,
    PWPOP_F2
};

#define PW_POP_MAX 20
#define PW_POP_VIS 7

typedef struct {
    int              inited;
    int              sub_tab;
    int              cpu_sel;
    int              cpu_scroll;
    int              otg_sel;
    int              otg_scroll;
    int              keys_sel;

    BpPowerTelemetry tel;
    float            hist_pwr[BP_PMIC_HIST_CAP];
    float            hist_vbat[BP_PMIC_HIST_CAP];
    float            hist_cpu[BP_PMIC_HIST_CAP];
    int              hist_head;
    int              hist_count;
    uint32_t         last_seq;
    uint32_t         next_poll_ms;

    PowerBaseline    base;
    PowerConf        conf;
    BpInputConfig    icfg;

    int              pop_open;
    int              pop_tag;
    char             pop_title[80];
    char             pop_opts[PW_POP_MAX][80];
    int              pop_count;
    int              pop_cur;
    int              pop_sel;
    int              pop_scroll;
    uint32_t         pop_open_ms;

    BuModal          stock_modal;
} PwPageState;

static PwPageState g_pw;

static void ensure_vis(int sel, int *scroll, int vis, int total) {
    if (total <= 0) { *scroll = 0; return; }
    if (sel < *scroll) *scroll = sel;
    if (sel >= *scroll + vis) *scroll = sel - vis + 1;
    if (*scroll < 0) *scroll = 0;
}

static void fmt_dur_hm(int sec, char *out, size_t sz) {
    if (sec <= 0) { snprintf(out, sz, "--"); return; }
    int mins = sec / 60;
    int h = mins / 60;
    int m = mins % 60;
    if (h > 0) snprintf(out, sz, "%dh%02dm", h, m);
    else       snprintf(out, sz, "%dm", m);
}

static void poll_telemetry(void) {
    bp_pmic_sampler_get_snapshot(&g_pw.tel, g_pw.hist_pwr, g_pw.hist_vbat, g_pw.hist_cpu,
                                 &g_pw.hist_head, &g_pw.hist_count);
    (void)power_ctrl_fill_usb_devs(&g_pw.tel);
    char safe_msg[128] = "";
    power_ctrl_stress_check_safety(&g_pw.tel, safe_msg, sizeof(safe_msg));
    if (safe_msg[0]) bu_toast_show(safe_msg, BU_TOAST_ERR, 2200);
}

static void pop_sync_scroll(void) {
    if (g_pw.pop_count <= PW_POP_VIS) { g_pw.pop_scroll = 0; return; }
    if (g_pw.pop_sel < g_pw.pop_scroll) g_pw.pop_scroll = g_pw.pop_sel;
    if (g_pw.pop_sel >= g_pw.pop_scroll + PW_POP_VIS) g_pw.pop_scroll = g_pw.pop_sel - PW_POP_VIS + 1;
    int mx = g_pw.pop_count - PW_POP_VIS;
    if (g_pw.pop_scroll < 0) g_pw.pop_scroll = 0;
    if (g_pw.pop_scroll > mx) g_pw.pop_scroll = mx;
}

static void pop_open(int tag, const char *title, const char *const *opts, int count, int cur) {
    if (!opts || count <= 0) return;
    if (count > PW_POP_MAX) count = PW_POP_MAX;
    g_pw.pop_open = 1;
    g_pw.pop_tag = tag;
    snprintf(g_pw.pop_title, sizeof(g_pw.pop_title), "%s", title ? title : "");
    g_pw.pop_count = count;
    for (int i = 0; i < count; i++) {
        snprintf(g_pw.pop_opts[i], sizeof(g_pw.pop_opts[i]), "%s", opts[i] ? opts[i] : "");
    }
    if (cur < 0 || cur >= count) cur = 0;
    g_pw.pop_cur = cur;
    g_pw.pop_sel = cur;
    g_pw.pop_scroll = 0;
    g_pw.pop_open_ms = bp_now_ms();
    pop_sync_scroll();
}

static void format_tune_label(BpTunePreset p, BpUvTier tier, char *out, size_t n) {
    if (!out || n == 0) return;
    int khz = 0;
    const char *zh_pre = NULL, *en_pre = NULL;
    switch (p) {
    case BP_TUNE_STOCK:
        snprintf(out, n, "%s", bu_tr("原厂默认 (Auto · 0mV)", "Stock Auto (0mV)"));
        return;
    case BP_TUNE_ULTRA_ECO: khz = 600000;  zh_pre = "极致省电 (600M/2C"; en_pre = "Ultra Eco (600M/2C"; break;
    case BP_TUNE_RETRO:     khz = 1200000; zh_pre = "怀旧甜点 (1.2G/2C"; en_pre = "Retro (1.2G/2C";     break;
    case BP_TUNE_BALANCED:  khz = 1608000; zh_pre = "低热均衡 (1.6G/4C"; en_pre = "Balanced (1.6G/4C";  break;
    case BP_TUNE_FULL_PERF: khz = 2000000; zh_pre = "满血释能 (2.0G/4C"; en_pre = "Full Perf (2.0G/4C"; break;
    default:
        snprintf(out, n, "%s", bu_tr("自定义 (Custom)", "Custom"));
        return;
    }
    int steps = bp_cpu_uv_steps_for_tier(khz, tier);
    const char *pre = (bu_lang_get() == BU_LANG_ZH) ? zh_pre : en_pre;
    if (steps <= 0) snprintf(out, n, "%s · 0mV)", pre);
    else if ((steps & 1) == 0) snprintf(out, n, "%s · -%dmV)", pre, (steps * 25) / 2);
    else snprintf(out, n, "%s · -%.1fmV)", pre, (double)steps * 12.5);
}

/* The preset list carries the adaptive mode as one extra entry after the presets */
#define PW_TUNE_ADAPTIVE ((int)BP_TUNE_COUNT)
#define PW_TUNE_CHOICES  (PW_TUNE_ADAPTIVE + 1)

static const char *adaptive_label(void) {
    return bu_tr("自适应 (按应用负载)", "Adaptive (by app load)");
}

static const char *eco_label(BpEcoMode m) {
    switch (m) {
    case BP_ECO_OFF:      return bu_tr("关闭 (保持亮屏模式)", "Off");
    case BP_ECO_LIGHT:    return bu_tr("轻度省电 (816M/4C)", "Light (816M/4C)");
    case BP_ECO_BALANCED: return bu_tr("均衡息屏 (600M/3C)", "Balanced (600M/3C)");
    case BP_ECO_EXTREME:  return bu_tr("极致息屏 (408M/2C)", "Extreme (408M/2C)");
    default:              return "--";
    }
}

static const char *thermal_label(BpThermalMode m) {
    switch (m) {
    case BP_THERMAL_RELAXED:    return bu_tr("放宽 (68/75°C)", "Relaxed (68/75C)");
    case BP_THERMAL_AGGRESSIVE: return bu_tr("激进 (75/82°C)", "Aggressive (75/82C)");
    default:                    return bu_tr("原厂 (58/63°C)", "Stock (58/63C)");
    }
}

static const char *chgled_label(BpChgLedMode m) {
    switch (m) {
    case BP_CHGLED_GREEN:     return bu_tr("常亮绿灯", "Solid Green");
    case BP_CHGLED_RED:       return bu_tr("常亮红灯", "Solid Red");
    case BP_CHGLED_BLINK_1HZ: return bu_tr("慢闪 1Hz", "Blink 1Hz");
    case BP_CHGLED_BLINK_4HZ: return bu_tr("快闪 4Hz", "Blink 4Hz");
    case BP_CHGLED_BREATH:    return bu_tr("呼吸灯", "Breathe");
    default:                  return bu_tr("自动 (原厂默认)", "Auto (Stock)");
    }
}

/* Same option order as the System page (power_ctrl.c) */
static int qk_choice_to_idx(BpQuickKeyAction a) { return power_ctrl_qk_index(a); }
static BpQuickKeyAction qk_idx_to_action(int idx) { return power_ctrl_qk_at(idx); }

static void apply_popup_choice(int tag, int ch) {
    int is_zh = (bu_lang_get() == BU_LANG_ZH);
    char msg[128];

    switch (tag) {
    case PWPOP_TUNE: {
        char tl[64];
        if (ch == PW_TUNE_ADAPTIVE) {
            if (!power_ctrl_powertuner_alive()) {
                bu_toast_show(bu_tr("自适应需要调频守护进程在运行", "Adaptive needs powertuner_daemon"), BU_TOAST_WARN, 1800);
                break;
            }
            power_ctrl_apply_adaptive();
            power_ctrl_conf_load(&g_pw.conf);
            snprintf(msg, sizeof(msg), "%s: %s", bu_tr("SoC 稳压预设", "SoC UV Preset"), adaptive_label());
            bu_toast_show(msg, BU_TOAST_OK, 1400);
            break;
        }
        power_ctrl_apply_tune_preset((BpTunePreset)ch);
        power_ctrl_conf_load(&g_pw.conf);
        format_tune_label((BpTunePreset)ch, power_ctrl_get_cpu_uv_tier(), tl, sizeof(tl));
        snprintf(msg, sizeof(msg), "%s: %s", bu_tr("SoC 稳压预设", "SoC UV Preset"), tl);
        bu_toast_show(msg, BU_TOAST_OK, 1400);
        break;
    }
    case PWPOP_ECO:
        power_ctrl_apply_eco_mode((BpEcoMode)ch);
        power_ctrl_conf_load(&g_pw.conf);
        snprintf(msg, sizeof(msg), "%s: %s", bu_tr("息屏省电", "Eco"), eco_label((BpEcoMode)ch));
        bu_toast_show(msg, BU_TOAST_OK, 1400);
        break;
    case PWPOP_FREQ:
        power_ctrl_set_cpu_freq_step(ch);
        power_ctrl_conf_load(&g_pw.conf);
        {
            char fl[32];
            bp_cpu_freq_step_label(ch, fl, sizeof(fl));
            snprintf(msg, sizeof(msg), "%s: %s", bu_tr("CPU 频率", "CPU Freq"), fl);
            bu_toast_show(msg, BU_TOAST_INFO, 1300);
        }
        break;
    case PWPOP_CORES:
        power_ctrl_set_cpu_cores(ch + 1);
        power_ctrl_conf_load(&g_pw.conf);
        snprintf(msg, sizeof(msg), "%s: %d", bu_tr("在线核心", "Cores"), ch + 1);
        bu_toast_show(msg, BU_TOAST_INFO, 1300);
        break;
    case PWPOP_UV: {
        int rc = power_ctrl_set_cpu_uv_tier((BpUvTier)ch);
        char ul[48];
        power_ctrl_conf_load(&g_pw.conf);
        bp_cpu_uv_tier_label((BpUvTier)ch, bp_cpu_freq_step_khz(power_ctrl_get_cpu_freq_step()),
                             is_zh, ul, sizeof(ul));
        if (rc == 1) {
            snprintf(msg, sizeof(msg), "%s (%s)",
                     ul, bu_tr("选稳压预设或锁频后生效", "Select SoC preset to apply"));
            bu_toast_show(msg, BU_TOAST_INFO, 1600);
        } else {
            snprintf(msg, sizeof(msg), "%s: %s", bu_tr("SoC 降压挡位", "SoC UV Tier"), ul);
            bu_toast_show(msg, BU_TOAST_OK, 1400);
        }
        break;
    }
    case PWPOP_THERMAL:
        power_ctrl_apply_thermal_mode((BpThermalMode)ch);
        power_ctrl_conf_load(&g_pw.conf);
        snprintf(msg, sizeof(msg), "%s: %s", bu_tr("温控墙", "Thermal"), thermal_label((BpThermalMode)ch));
        bu_toast_show(msg, BU_TOAST_OK, 1400);
        break;
    case PWPOP_STRESS:
        power_ctrl_stress_set_threads(ch);
        if (ch == 0) {
            bu_toast_show(bu_tr("已停止 CPU 压测", "CPU Stress Stopped"), BU_TOAST_INFO, 1200);
        } else {
            snprintf(msg, sizeof(msg), bu_tr("CPU 压测运行中 (%d 线程)", "CPU Stress Active (%d Threads)"), ch);
            bu_toast_show(msg, BU_TOAST_WARN, 1500);
        }
        break;
    case PWPOP_OTG_LIM:
        if (power_ctrl_set_otg_limit((BpOtgLimit)ch) == 0) {
            bu_toast_show(ch == BP_OTG_900MA
                              ? bu_tr("OTG 限流: 900 mA [0x95]", "OTG Limit: 900 mA [0x95]")
                              : bu_tr("OTG 限流: 500 mA [0x94]", "OTG Limit: 500 mA [0x94]"),
                          BU_TOAST_OK, 1400);
        } else {
            bu_toast_show(bu_tr("PMIC 寄存器不可写", "PMIC Regmap Unavailable"), BU_TOAST_WARN, 1400);
        }
        break;
    case PWPOP_RGB_MODE:
        power_ctrl_rgb_set_mode(ch);
        snprintf(msg, sizeof(msg), "14-LED: %s", power_ctrl_rgb_mode_label(ch, is_zh));
        bu_toast_show(msg, BU_TOAST_INFO, 1200);
        break;
    case PWPOP_RGB_BRIGHT: {
        static const int bs[5] = { 10, 25, 50, 75, 100 };
        while (power_ctrl_rgb_get_bright() != bs[ch % 5]) {
            power_ctrl_rgb_step_bright(1);
        }
        snprintf(msg, sizeof(msg), "%s: %d%%", bu_tr("LED 亮度", "LED Bright"), bs[ch % 5]);
        bu_toast_show(msg, BU_TOAST_INFO, 1200);
        break;
    }
    case PWPOP_RGB_COLOR:
        while (power_ctrl_rgb_get_color_idx() != ch) {
            power_ctrl_rgb_step_color(1);
        }
        snprintf(msg, sizeof(msg), "%s: %s", bu_tr("LED 配色", "LED Color"),
                 power_ctrl_rgb_color_label(ch, is_zh));
        bu_toast_show(msg, BU_TOAST_INFO, 1200);
        break;
    case PWPOP_CHGLED:
        if (bp_pmic_set_chgled((BpChgLedMode)ch) == 0) {
            snprintf(msg, sizeof(msg), "%s: %s", bu_tr("电源指示灯", "Power LED"), chgled_label((BpChgLedMode)ch));
            bu_toast_show(msg, BU_TOAST_INFO, 1300);
        } else {
            bu_toast_show(bu_tr("PMIC 不可写", "PMIC Unavailable"), BU_TOAST_WARN, 1400);
        }
        break;
    case PWPOP_FN:
        g_pw.icfg.fn_action = power_ctrl_fn_at(ch);
        (void)power_ctrl_save_input_conf(&g_pw.icfg);
        bp_input_set_hold(bp_input_fn_state() && bp_fn_action_holds(g_pw.icfg.fn_action));
        bu_toast_show(bu_tr("已保存 FN 拨动开关设置", "Saved FN Switch Config"), BU_TOAST_OK, 1300);
        break;
    case PWPOP_F1:
        g_pw.icfg.f1_action = qk_idx_to_action(ch);
        (void)power_ctrl_save_input_conf(&g_pw.icfg);
        bu_toast_show(bu_tr("已保存 F1 快捷键", "Saved F1 Quick Key"), BU_TOAST_OK, 1300);
        break;
    case PWPOP_F2:
        g_pw.icfg.f2_action = qk_idx_to_action(ch);
        (void)power_ctrl_save_input_conf(&g_pw.icfg);
        bu_toast_show(bu_tr("已保存 F2 快捷键", "Saved F2 Quick Key"), BU_TOAST_OK, 1300);
        break;
    default:
        break;
    }
}

static void step_cpu_row(int row, int dir, int is_a) {
    switch (row) {
    case 0: { /* SoC UV Tune preset */
        int cur = (int)power_ctrl_get_tune_preset();
        if (cur >= BP_TUNE_COUNT) cur = 0;
        if (power_ctrl_get_adaptive()) cur = PW_TUNE_ADAPTIVE;
        if (is_a) {
            char bufs[BP_TUNE_COUNT][64];
            const char *opts[PW_TUNE_CHOICES];
            BpUvTier tier = power_ctrl_get_cpu_uv_tier();
            for (int i = 0; i < BP_TUNE_COUNT; i++) {
                format_tune_label((BpTunePreset)i, tier, bufs[i], sizeof(bufs[i]));
                opts[i] = bufs[i];
            }
            opts[PW_TUNE_ADAPTIVE] = adaptive_label();
            pop_open(PWPOP_TUNE, bu_tr("SoC 稳压预设 (含降压)", "SoC UV Tune Preset"), opts, PW_TUNE_CHOICES, cur);
        } else if (dir != 0) {
            int nxt = (cur + dir + PW_TUNE_CHOICES) % PW_TUNE_CHOICES;
            apply_popup_choice(PWPOP_TUNE, nxt);
        }
        break;
    }
    case 1: { /* Eco mode */
        int cur = (int)power_ctrl_get_eco_mode();
        if (is_a) {
            const char *opts[BP_ECO_COUNT];
            for (int i = 0; i < BP_ECO_COUNT; i++) opts[i] = eco_label((BpEcoMode)i);
            pop_open(PWPOP_ECO, bu_tr("息屏省电策略", "Screen-Off Eco Mode"), opts, BP_ECO_COUNT, cur);
        } else if (dir != 0) {
            apply_popup_choice(PWPOP_ECO, (cur + dir + BP_ECO_COUNT) % BP_ECO_COUNT);
        }
        break;
    }
    case 2: { /* Manual CPU Freq */
        int cnt = bp_cpu_freq_step_count();
        if (cnt > PW_POP_MAX) cnt = PW_POP_MAX;
        int cur = power_ctrl_get_cpu_freq_step();
        if (cur < 0 || cur >= cnt) cur = 0;
        if (is_a) {
            char bufs[PW_POP_MAX][32];
            const char *opts[PW_POP_MAX];
            for (int i = 0; i < cnt; i++) {
                bp_cpu_freq_step_label(i, bufs[i], sizeof(bufs[i]));
                opts[i] = bufs[i];
            }
            pop_open(PWPOP_FREQ, bu_tr("手动锁定 CPU 频率", "Manual CPU Frequency"), opts, cnt, cur);
        } else if (dir != 0 && cnt > 0) {
            apply_popup_choice(PWPOP_FREQ, (cur + dir + cnt) % cnt);
        }
        break;
    }
    case 3: { /* Cores */
        int cur = power_ctrl_get_cpu_cores() - 1;
        if (cur < 0) cur = 0;
        if (cur > 3) cur = 3;
        if (is_a) {
            const char *opts[4] = {
                bu_tr("1 核 (极省电)", "1 Core"),
                bu_tr("2 核 (双核)", "2 Cores"),
                bu_tr("3 核 (三核)", "3 Cores"),
                bu_tr("4 核 (全开)", "4 Cores")
            };
            pop_open(PWPOP_CORES, bu_tr("在线 CPU 核心数", "Online CPU Cores"), opts, 4, cur);
        } else if (dir != 0) {
            apply_popup_choice(PWPOP_CORES, (cur + dir + 4) % 4);
        }
        break;
    }
    case 4: { /* Tested SoC UV Tier (Off / Conservative / Recommended / Aggressive) */
        int is_zh = (bu_lang_get() == BU_LANG_ZH);
        int cur_khz = bp_cpu_freq_step_khz(power_ctrl_get_cpu_freq_step());
        int cur = (int)power_ctrl_get_cpu_uv_tier();
        if (cur < 0 || cur >= BP_UV_TIER_COUNT) cur = BP_UV_RECOMMENDED;
        if (is_a) {
            char bufs[BP_UV_TIER_COUNT][48];
            const char *opts[BP_UV_TIER_COUNT];
            for (int i = 0; i < BP_UV_TIER_COUNT; i++) {
                bp_cpu_uv_tier_label((BpUvTier)i, cur_khz, is_zh, bufs[i], sizeof(bufs[i]));
                opts[i] = bufs[i];
            }
            pop_open(PWPOP_UV, bu_tr("SoC 降压挡位 (实测分频表)", "SoC UV Tier (Tested)"), opts, BP_UV_TIER_COUNT, cur);
        } else if (dir != 0) {
            apply_popup_choice(PWPOP_UV, (cur + dir + BP_UV_TIER_COUNT) % BP_UV_TIER_COUNT);
        }
        break;
    }
    case 5: { /* Thermal */
        int cur = (int)power_ctrl_get_thermal_mode();
        if (is_a) {
            const char *opts[BP_THERMAL_COUNT];
            for (int i = 0; i < BP_THERMAL_COUNT; i++) opts[i] = thermal_label((BpThermalMode)i);
            pop_open(PWPOP_THERMAL, bu_tr("温控墙阈值 (90°C 硬红线不动)", "Thermal Wall (90C Untouched)"),
                     opts, BP_THERMAL_COUNT, cur);
        } else if (dir != 0) {
            apply_popup_choice(PWPOP_THERMAL, (cur + dir + BP_THERMAL_COUNT) % BP_THERMAL_COUNT);
        }
        break;
    }
    case 6: { /* CPU Stress */
        int cur = power_ctrl_stress_get_threads();
        if (is_a) {
            const char *opts[5] = {
                bu_tr("关闭压测 (0 线程)", "Off (0 Threads)"),
                bu_tr("1 线程轻载", "1 Thread"),
                bu_tr("2 线程中载", "2 Threads"),
                bu_tr("3 线程重载", "3 Threads"),
                bu_tr("4 线程满载 (稳压测试)", "4 Threads (Full Load)")
            };
            pop_open(PWPOP_STRESS, bu_tr("CPU 降压稳定性压测", "CPU Stability Stress Test"), opts, 5, cur);
        } else if (dir != 0) {
            apply_popup_choice(PWPOP_STRESS, (cur + dir + 5) % 5);
        }
        break;
    }
    }
}

static void step_otg_led_row(int row, int dir, int is_a) {
    int is_zh = (bu_lang_get() == BU_LANG_ZH);
    switch (row) {
    case 0: { /* usbc0 HOST 5V */
        if (!is_a && dir == 0) break;
        int boost_on = (g_pw.tel.usbc0_axp5v > 0) ||
                       (strcmp(g_pw.tel.usbc0_role, "usb_host") == 0);
        int rc = power_ctrl_set_usbc0_host_5v(!boost_on);
        if (rc == -2) {
            bu_toast_show(bu_tr("已接入充电器 (usb_online=1)，禁止开启 OTG 5V",
                                "Charger plugged in — OTG 5V blocked"),
                          BU_TOAST_ERR, 1900);
        } else if (rc == 0) {
            bu_toast_show(!boost_on ? bu_tr("底部 usbc0 HOST 5V 已开启", "usbc0 HOST 5V Enabled")
                                    : bu_tr("底部 usbc0 HOST 5V 已关闭", "usbc0 HOST 5V Disabled"),
                          BU_TOAST_OK, 1500);
            poll_telemetry();
        } else {
            bu_toast_show(bu_tr("切换 OTG 5V 失败", "OTG 5V Switch Failed"), BU_TOAST_WARN, 1400);
        }
        break;
    }
    case 1: { /* OTG limit */
        int cur = (int)power_ctrl_get_otg_limit(&g_pw.tel);
        if (is_a) {
            const char *opts[2] = { "500 mA (REG 0x1E=0x94)", "900 mA (REG 0x1E=0x95)" };
            pop_open(PWPOP_OTG_LIM, bu_tr("底部 OTG 限流 (禁止 11b)", "OTG Current Limit"), opts, 2, cur);
        } else if (dir != 0) {
            apply_popup_choice(PWPOP_OTG_LIM, 1 - cur);
        }
        break;
    }
    case 2: { /* 14-LED mode */
        int cnt = power_ctrl_rgb_mode_count();
        int cur = power_ctrl_rgb_get_mode();
        if (is_a) {
            const char *opts[10];
            for (int i = 0; i < cnt && i < 10; i++) opts[i] = power_ctrl_rgb_mode_label(i, is_zh);
            pop_open(PWPOP_RGB_MODE, bu_tr("14 颗 RGB 灯效模式", "14-LED RGB Mode"), opts, cnt, cur);
        } else if (dir != 0) {
            apply_popup_choice(PWPOP_RGB_MODE, (cur + dir + cnt) % cnt);
        }
        break;
    }
    case 3: { /* 14-LED brightness */
        static const int bs[5] = { 10, 25, 50, 75, 100 };
        int cur = 2;
        for (int i = 0; i < 5; i++) if (bs[i] == power_ctrl_rgb_get_bright()) { cur = i; break; }
        if (is_a) {
            const char *opts[5] = { "10%", "25%", "50%", "75%", "100%" };
            pop_open(PWPOP_RGB_BRIGHT, bu_tr("14-LED 亮度缩放", "14-LED Brightness"), opts, 5, cur);
        } else if (dir != 0) {
            apply_popup_choice(PWPOP_RGB_BRIGHT, (cur + dir + 5) % 5);
        }
        break;
    }
    case 4: { /* 14-LED color */
        int cnt = power_ctrl_rgb_color_count();
        int cur = power_ctrl_rgb_get_color_idx();
        if (is_a) {
            const char *opts[10];
            for (int i = 0; i < cnt && i < 10; i++) opts[i] = power_ctrl_rgb_color_label(i, is_zh);
            pop_open(PWPOP_RGB_COLOR, bu_tr("14-LED 颜色预设", "14-LED Color Preset"), opts, cnt, cur);
        } else if (dir != 0) {
            apply_popup_choice(PWPOP_RGB_COLOR, (cur + dir + cnt) % cnt);
        }
        break;
    }
    case 5: { /* CHGLED */
        int cur = (int)bp_pmic_get_chgled();
        if (is_a) {
            const char *opts[BP_CHGLED_COUNT];
            for (int i = 0; i < BP_CHGLED_COUNT; i++) opts[i] = chgled_label((BpChgLedMode)i);
            pop_open(PWPOP_CHGLED, bu_tr("电源键双色灯 (退出自动还原)", "Power CHGLED (Auto on Exit)"),
                     opts, BP_CHGLED_COUNT, cur);
        } else if (dir != 0) {
            apply_popup_choice(PWPOP_CHGLED, (cur + dir + BP_CHGLED_COUNT) % BP_CHGLED_COUNT);
        }
        break;
    }
    }
}

static void step_keys_row(int row, int dir, int is_a) {
    int is_zh = (bu_lang_get() == BU_LANG_ZH);
    switch (row) {
    case 0: { /* FN */
        int fc = power_ctrl_fn_count();
        int cur = power_ctrl_fn_index(g_pw.icfg.fn_action);
        if (is_a) {
            const char *opts[PW_POP_MAX];
            for (int i = 0; i < fc && i < PW_POP_MAX; i++) opts[i] = power_ctrl_fn_label(power_ctrl_fn_at(i), is_zh);
            pop_open(PWPOP_FN, bu_tr("FN 物理拨动开关动作", "FN Toggle Switch Action"), opts, fc, cur);
        } else if (dir != 0) {
            apply_popup_choice(PWPOP_FN, (cur + dir + fc) % fc);
        }
        break;
    }
    case 1:
    case 2: { /* F1 / F2 */
        BpQuickKeyAction act = (row == 1) ? g_pw.icfg.f1_action : g_pw.icfg.f2_action;
        int qc = power_ctrl_qk_count();
        int cur = qk_choice_to_idx(act);
        if (is_a) {
            const char *opts[PW_POP_MAX];
            for (int i = 0; i < qc && i < PW_POP_MAX; i++) opts[i] = power_ctrl_qk_label(qk_idx_to_action(i), is_zh);
            pop_open((row == 1) ? PWPOP_F1 : PWPOP_F2,
                     (row == 1) ? bu_tr("F1 快捷键动作", "F1 Quick Key Action")
                                : bu_tr("F2 快捷键动作", "F2 Quick Key Action"),
                     opts, qc, cur);
        } else if (dir != 0) {
            apply_popup_choice((row == 1) ? PWPOP_F1 : PWPOP_F2, (cur + dir + qc) % qc);
        }
        break;
    }
    case 3: /* Switch to Stock MainUI */
        if (is_a) {
            bu_modal_open(&g_pw.stock_modal, BU_MODAL_CONFIRM,
                          bu_tr("临时切回原厂 MainUI？", "Switch to Stock MainUI?"),
                          bu_tr("将保存当前设置并退出 BrickToDAP 进入原厂系统桌面（仅本次会话生效，重启自动恢复 BrickToDAP）。",
                                "Exits BrickToDAP into Stock MainUI for this session only (reboot restores BrickToDAP)."),
                          bu_tr("立即切回", "Switch Now"), bu_tr("取消", "Cancel"));
        }
        break;
    }
}

static const char *pg_title(void) {
    return bu_tr("电源与性能", "Power & LED");
}

static int pg_init(void) {
    memset(&g_pw, 0, sizeof(g_pw));
    power_ctrl_init();
    power_ctrl_conf_load(&g_pw.conf);
    bp_input_get_config(&g_pw.icfg);
    g_pw.inited = 1;
    return 0;
}

static void pg_shutdown(void) {
    if (g_pw.inited) {
        power_ctrl_shutdown();
        g_pw.inited = 0;
    }
}

static void pg_on_enter(void) {
    power_ctrl_on_enter();
    power_ctrl_conf_load(&g_pw.conf);
    bp_input_get_config(&g_pw.icfg);
    poll_telemetry();
    g_pw.last_seq = g_pw.tel.seq;
    g_pw.next_poll_ms = bp_now_ms() + 400u;
}

static void pg_on_leave(void) {
    power_ctrl_on_leave();
    g_pw.pop_open = 0;
    g_pw.stock_modal.open = 0;
}

static int pg_handle_input(const BpInputEvent *ev, int *out_want_quit) {
    if (!ev) return 0;
    if (ev->kind == BP_EV_PRESS || ev->kind == BP_EV_DIR_PRESS) {
        power_ctrl_led_notify_key(bp_now_ms());
    }

    if (g_pw.stock_modal.open) {
        BuModalResult mr = bu_modal_handle_input(&g_pw.stock_modal, ev);
        if (mr == BU_MODAL_RES_PRIMARY) {
            (void)power_ctrl_request_stock_mainui();
            power_ctrl_on_leave();
            if (out_want_quit) *out_want_quit = 1;
        }
        return 1;
    }

    if (g_pw.pop_open) {
        if (ev->kind == BP_EV_DIR_PRESS) {
            if (ev->btn == BP_BTN_UP || ev->btn == BP_BTN_LEFT) {
                g_pw.pop_sel = (g_pw.pop_sel + g_pw.pop_count - 1) % g_pw.pop_count;
                pop_sync_scroll();
                return 1;
            }
            if (ev->btn == BP_BTN_DOWN || ev->btn == BP_BTN_RIGHT) {
                g_pw.pop_sel = (g_pw.pop_sel + 1) % g_pw.pop_count;
                pop_sync_scroll();
                return 1;
            }
        } else if (ev->kind == BP_EV_PRESS) {
            if (ev->btn == BP_BTN_L2) {
                g_pw.pop_sel = (g_pw.pop_sel + g_pw.pop_count - 1) % g_pw.pop_count;
                pop_sync_scroll();
                return 1;
            }
            if (ev->btn == BP_BTN_R2) {
                g_pw.pop_sel = (g_pw.pop_sel + 1) % g_pw.pop_count;
                pop_sync_scroll();
                return 1;
            }
            if (ev->btn == BP_BTN_B) {
                g_pw.pop_open = 0;
                return 1;
            }
            if (ev->btn == BP_BTN_A) {
                int tag = g_pw.pop_tag;
                int ch = g_pw.pop_sel;
                g_pw.pop_open = 0;
                apply_popup_choice(tag, ch);
                return 1;
            }
        }
        return 1;
    }

    if (ev->kind == BP_EV_PRESS && ev->btn == BP_BTN_SELECT) {
        g_pw.sub_tab = (g_pw.sub_tab + 1) % PW_SUB_COUNT;
        poll_telemetry();
        return 1;
    }

    if (ev->kind == BP_EV_DIR_PRESS) {
        if (g_pw.sub_tab == PW_SUB_CPU) {
            if (ev->btn == BP_BTN_UP)    { g_pw.cpu_sel = (g_pw.cpu_sel + PW_CPU_ROWS - 1) % PW_CPU_ROWS; ensure_vis(g_pw.cpu_sel, &g_pw.cpu_scroll, 5, PW_CPU_ROWS); return 1; }
            if (ev->btn == BP_BTN_DOWN)  { g_pw.cpu_sel = (g_pw.cpu_sel + 1) % PW_CPU_ROWS; ensure_vis(g_pw.cpu_sel, &g_pw.cpu_scroll, 5, PW_CPU_ROWS); return 1; }
            if (ev->btn == BP_BTN_LEFT)  { step_cpu_row(g_pw.cpu_sel, -1, 0); return 1; }
            if (ev->btn == BP_BTN_RIGHT) { step_cpu_row(g_pw.cpu_sel, +1, 0); return 1; }
        } else if (g_pw.sub_tab == PW_SUB_OTG_LED) {
            if (ev->btn == BP_BTN_UP)    { g_pw.otg_sel = (g_pw.otg_sel + PW_OTG_LED_ROWS - 1) % PW_OTG_LED_ROWS; ensure_vis(g_pw.otg_sel, &g_pw.otg_scroll, 5, PW_OTG_LED_ROWS); return 1; }
            if (ev->btn == BP_BTN_DOWN)  { g_pw.otg_sel = (g_pw.otg_sel + 1) % PW_OTG_LED_ROWS; ensure_vis(g_pw.otg_sel, &g_pw.otg_scroll, 5, PW_OTG_LED_ROWS); return 1; }
            if (ev->btn == BP_BTN_LEFT)  { step_otg_led_row(g_pw.otg_sel, -1, 0); return 1; }
            if (ev->btn == BP_BTN_RIGHT) { step_otg_led_row(g_pw.otg_sel, +1, 0); return 1; }
        } else if (g_pw.sub_tab == PW_SUB_KEYS_SYS) {
            if (ev->btn == BP_BTN_UP)    { g_pw.keys_sel = (g_pw.keys_sel + PW_KEYS_ROWS - 1) % PW_KEYS_ROWS; return 1; }
            if (ev->btn == BP_BTN_DOWN)  { g_pw.keys_sel = (g_pw.keys_sel + 1) % PW_KEYS_ROWS; return 1; }
            if (ev->btn == BP_BTN_LEFT)  { step_keys_row(g_pw.keys_sel, -1, 0); return 1; }
            if (ev->btn == BP_BTN_RIGHT) { step_keys_row(g_pw.keys_sel, +1, 0); return 1; }
        }
    } else if (ev->kind == BP_EV_PRESS) {
        if (g_pw.sub_tab == PW_SUB_TELEM) {
            if (ev->btn == BP_BTN_X) {
                poll_telemetry();
                g_pw.base.active = 1;
                g_pw.base.base_pwr_mw  = (g_pw.tel.ema_power_mw > 0.0f) ? g_pw.tel.ema_power_mw : g_pw.tel.eq_power_mw;
                g_pw.base.base_curr_ma = (g_pw.tel.ema_current_ma > 0.0f) ? g_pw.tel.ema_current_ma : g_pw.tel.eq_current_ma;
                g_pw.base.base_tte_sec = (g_pw.tel.ema_tte_sec > 0.0f) ? g_pw.tel.ema_tte_sec : (float)g_pw.tel.tte_sec;
                g_pw.base.base_vbat_mv = g_pw.tel.vbat_mv;
                g_pw.base.captured_ms  = bp_now_ms();
                bu_toast_show(bu_tr("已锁定功耗基准线 (X重锁 / Y清除)", "Power Baseline Locked (X Relock / Y Clear)"),
                              BU_TOAST_OK, 1500);
                return 1;
            }
            if (ev->btn == BP_BTN_Y) {
                g_pw.base.active = 0;
                bu_toast_show(bu_tr("已清除功耗基准线", "Power Baseline Cleared"), BU_TOAST_INFO, 1200);
                return 1;
            }
            if (ev->btn == BP_BTN_A) {
                poll_telemetry();
                bu_toast_show(bu_tr("已刷新 E-Gauge 3.0 遥测", "Telemetry Refreshed"), BU_TOAST_INFO, 1000);
                return 1;
            }
        } else if (g_pw.sub_tab == PW_SUB_CPU) {
            if (ev->btn == BP_BTN_A)  { step_cpu_row(g_pw.cpu_sel, 0, 1); return 1; }
            if (ev->btn == BP_BTN_L2) { step_cpu_row(g_pw.cpu_sel, -1, 0); return 1; }
            if (ev->btn == BP_BTN_R2) { step_cpu_row(g_pw.cpu_sel, +1, 0); return 1; }
            if (ev->btn == BP_BTN_X)  {
                int cur = power_ctrl_stress_get_threads();
                apply_popup_choice(PWPOP_STRESS, cur > 0 ? 0 : 4);
                return 1;
            }
        } else if (g_pw.sub_tab == PW_SUB_OTG_LED) {
            if (ev->btn == BP_BTN_A)  { step_otg_led_row(g_pw.otg_sel, 0, 1); return 1; }
            if (ev->btn == BP_BTN_L2) { step_otg_led_row(g_pw.otg_sel, -1, 0); return 1; }
            if (ev->btn == BP_BTN_R2) { step_otg_led_row(g_pw.otg_sel, +1, 0); return 1; }
            if (ev->btn == BP_BTN_X)  { poll_telemetry(); bu_toast_show(bu_tr("已刷新 USB / OTG 状态", "USB / OTG Refreshed"), BU_TOAST_INFO, 1000); return 1; }
        } else if (g_pw.sub_tab == PW_SUB_KEYS_SYS) {
            if (ev->btn == BP_BTN_A)  { step_keys_row(g_pw.keys_sel, 0, 1); return 1; }
            if (ev->btn == BP_BTN_L2) { step_keys_row(g_pw.keys_sel, -1, 0); return 1; }
            if (ev->btn == BP_BTN_R2) { step_keys_row(g_pw.keys_sel, +1, 0); return 1; }
        }
    }
    return 0;
}

static int pg_update(uint32_t now_ms) {
    power_ctrl_led_tick(now_ms, &g_pw.tel);
    if (now_ms >= g_pw.next_poll_ms) {
        g_pw.next_poll_ms = now_ms + 500u;
        uint32_t prev_seq = g_pw.last_seq;
        PowerConf prev_conf = g_pw.conf;
        power_ctrl_conf_load(&g_pw.conf);
        poll_telemetry();
        g_pw.last_seq = g_pw.tel.seq;
        if (g_pw.tel.seq != prev_seq ||
            memcmp(&prev_conf, &g_pw.conf, sizeof(prev_conf)) != 0 ||
            power_ctrl_stress_get_threads() > 0) {
            return 1;
        }
    }
    return 0;
}

static void draw_scrollbar(int x, int y, int h, int offset, int vis, int total) {
    if (total <= vis || h < 24) return;
    const BuTheme *th = bu_theme_get_active();
    bu_fill_round_rect(x, y, 6, h, 3, th->colors[BU_COL_CARD]);
    int th_h = (h * vis) / total;
    if (th_h < 20) th_h = 20;
    int max_off = total - vis;
    int th_y = y + ((h - th_h) * offset) / (max_off > 0 ? max_off : 1);
    bu_fill_round_rect(x, th_y, 6, th_h, 3, th->colors[BU_COL_ACCENT]);
}

static void render_subtabs(const BuTheme *th) {
    const char *names[PW_SUB_COUNT] = {
        bu_tr("功耗与曲线", "Power & Graph"),
        bu_tr("频压与压测", "CPU & Stress"),
        bu_tr("OTG与灯效", "OTG & LEDs"),
        bu_tr("按键与系统", "Keys & Sys")
    };
    int tw = 182;
    int gap = 10;
    for (int i = 0; i < PW_SUB_COUNT; i++) {
        int x = SU_CONTENT_X + i * (tw + gap);
        int act = (i == g_pw.sub_tab);
        bu_fill_round_rect(x, SU_CONTENT_Y, tw, 38, 10,
                           act ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
        bu_draw_round_outline(x, SU_CONTENT_Y, tw, 38, 10, act ? 2 : 1,
                              act ? th->colors[BU_COL_ACCENT] : th->colors[BU_COL_CARD_BORDER]);
        bu_draw_text_vcenter(BU_FONT_XS, names[i], x + 8, SU_CONTENT_Y, 38, tw - 16,
                             BU_ALIGN_CENTER,
                             act ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]);
    }
    bu_draw_text_vcenter(BU_FONT_XS, bu_tr("SELECT 切子页", "SELECT Subtab"),
                         SU_CONTENT_X + SU_CONTENT_W - 190, SU_CONTENT_Y, 38, 190,
                         BU_ALIGN_RIGHT, th->colors[BU_COL_TEXT_MUTED]);
}

static void render_telem_sub(const BuTheme *th) {
    const BpPowerTelemetry *t = &g_pw.tel;
    int y0 = SU_CONTENT_Y + 46;

    /* 4-card KPI strip */
    int kpi_gap = 10;
    int kpi_w = (SU_CONTENT_W - 3 * kpi_gap) / 4;
    int kpi_h = 112;
    for (int i = 0; i < 4; i++) {
        int kx = SU_CONTENT_X + i * (kpi_w + kpi_gap);
        bu_fill_round_rect(kx, y0, kpi_w, kpi_h, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
        bu_draw_round_outline(kx, y0, kpi_w, kpi_h, th->layout.card_radius, 1, th->colors[BU_COL_CARD_BORDER]);
    }

    /* Card 0: Power & Current */
    float pwr_mw = (t->ema_power_mw > 0.0f) ? t->ema_power_mw : t->eq_power_mw;
    float cur_ma = (t->ema_current_ma > 0.0f) ? t->ema_current_ma : t->eq_current_ma;
    char k0_t[64], k0_v[64], k0_s[64];
    snprintf(k0_t, sizeof(k0_t), "%s", bu_tr("实时功耗 (E-Gauge)", "Power (E-Gauge)"));
    if (pwr_mw > 0.5f) {
        snprintf(k0_v, sizeof(k0_v), "%.2f W (%.0f mW)", pwr_mw / 1000.0f, pwr_mw);
        if (g_pw.base.active) {
            snprintf(k0_s, sizeof(k0_s), "%.0f mA  (\xCE\x94 %+.0f mW)", cur_ma, pwr_mw - g_pw.base.base_pwr_mw);
        } else {
            snprintf(k0_s, sizeof(k0_s), "%.0f mA  |  %s", cur_ma, t->status);
        }
    } else {
        snprintf(k0_v, sizeof(k0_v), "%s", t->charging ? bu_tr("外部供电充电中", "Charging (AC)") : "-- W");
        snprintf(k0_s, sizeof(k0_s), "Ichg %d mA  |  %s", t->ichg_ma, t->status);
    }
    bu_draw_text(BU_FONT_XS, k0_t, SU_CONTENT_X + 12, y0 + 10, kpi_w - 24, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_MUTED]);
    bu_draw_text(BU_FONT_M,  k0_v, SU_CONTENT_X + 12, y0 + 38, kpi_w - 24, BU_ALIGN_LEFT, th->colors[BU_COL_ACCENT]);
    bu_draw_text(BU_FONT_XS, k0_s, SU_CONTENT_X + 12, y0 + 78, kpi_w - 24, BU_ALIGN_LEFT,
                 g_pw.base.active ? th->colors[BU_COL_WARN] : th->colors[BU_COL_TEXT_SUB]);

    /* Card 1: TTE / TTF & Capacity */
    int kx1 = SU_CONTENT_X + (kpi_w + kpi_gap);
    char tte_s[32], ttf_s[32], k1_v[64], k1_s[64];
    fmt_dur_hm((int)((t->ema_tte_sec > 0.0f) ? t->ema_tte_sec : (float)t->tte_sec), tte_s, sizeof(tte_s));
    fmt_dur_hm(t->ttf_sec, ttf_s, sizeof(ttf_s));
    snprintf(k1_v, sizeof(k1_v), "%d%%  |  %s %s", t->capacity,
             t->charging ? "TTF" : "TTE", t->charging ? ttf_s : tte_s);
    if (g_pw.base.active && !t->charging && t->ema_tte_sec > 0.0f && g_pw.base.base_tte_sec > 0.0f) {
        int dmin = (int)((t->ema_tte_sec - g_pw.base.base_tte_sec) / 60.0f);
        snprintf(k1_s, sizeof(k1_s), "\xCE\x94TTE %+dm  |  \xCE\x94mA %+.0f",
                 dmin, cur_ma - g_pw.base.base_curr_ma);
    } else if (t->slope_valid) {
        char stte[24];
        fmt_dur_hm((int)t->slope_tte_sec, stte, sizeof(stte));
        snprintf(k1_s, sizeof(k1_s), "%s: %s (%.2fW)", bu_tr("斜率", "Slope"), stte, t->slope_power_mw / 1000.0f);
    } else {
        snprintf(k1_s, sizeof(k1_s), "%s %d mAh", bu_tr("满容", "Full"), t->charge_full_mah);
    }
    bu_draw_text(BU_FONT_XS, bu_tr("续航与电量", "Battery & TTE"), kx1 + 12, y0 + 10, kpi_w - 24, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_MUTED]);
    bu_draw_text(BU_FONT_M,  k1_v, kx1 + 12, y0 + 38, kpi_w - 24, BU_ALIGN_LEFT,
                 t->capacity <= 15 ? th->colors[BU_COL_DANGER] : th->colors[BU_COL_OK]);
    bu_draw_text(BU_FONT_XS, k1_s, kx1 + 12, y0 + 78, kpi_w - 24, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);

    /* Card 2: Voltages & Temps */
    int kx2 = SU_CONTENT_X + 2 * (kpi_w + kpi_gap);
    char k2_v[64], k2_s[64];
    snprintf(k2_v, sizeof(k2_v), "%dmV / %dmV", t->vbat_mv, t->vsys_mv);
    snprintf(k2_s, sizeof(k2_s), "VBUS %dmV  |  %.1f/%.1f\xC2\xB0" "C",
             t->vbus_mv, (double)t->bat_temp_dc / 10.0, (double)t->cpu_temp_dc / 10.0);
    bu_draw_text(BU_FONT_XS, bu_tr("电压 VBAT/VSYS & 温度", "VBAT/VSYS & Temp"), kx2 + 12, y0 + 10, kpi_w - 24, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_MUTED]);
    bu_draw_text(BU_FONT_M,  k2_v, kx2 + 12, y0 + 38, kpi_w - 24, BU_ALIGN_LEFT, th->colors[BU_COL_ACCENT_2]);
    bu_draw_text(BU_FONT_XS, k2_s, kx2 + 12, y0 + 78, kpi_w - 24, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);

    /* Card 3: CPU & GPU (Read-only + active SoC UV preset) */
    int kx3 = SU_CONTENT_X + 3 * (kpi_w + kpi_gap);
    char k3_v[64], k3_s[64], uv_s[24];
    int uvs_cur = power_ctrl_get_cpu_uv_steps();
    bp_cpu_uv_label(uvs_cur, uv_s, sizeof(uv_s));
    snprintf(k3_v, sizeof(k3_v), "%dMHz x%d (%dmV)", t->cpu_cur_khz / 1000, t->cpu_online_cnt, t->cpu_uv_mv);
    snprintf(k3_s, sizeof(k3_s), "UV %s | GPU %dM %d%%", uv_s, t->gpu_mhz, t->gpu_util_pct);
    bu_draw_text(BU_FONT_XS, bu_tr("SoC 频压与 GPU", "SoC UV & GPU"), kx3 + 12, y0 + 10, kpi_w - 24, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_MUTED]);
    bu_draw_text(BU_FONT_M,  k3_v, kx3 + 12, y0 + 38, kpi_w - 24, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT]);
    bu_draw_text(BU_FONT_XS, k3_s, kx3 + 12, y0 + 78, kpi_w - 24, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);

    /* Dual Curve Chart */
    int cy = y0 + kpi_h + 12;
    int ch = SU_CONTENT_H - (cy - SU_CONTENT_Y);
    bu_fill_round_rect(SU_CONTENT_X, cy, SU_CONTENT_W, ch, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, cy, SU_CONTENT_W, ch, th->layout.card_radius, 1, th->colors[BU_COL_CARD_BORDER]);

    bu_draw_text(BU_FONT_S, bu_tr("180 点双曲线实时监控 (功耗 mW + 电池电压 mV)",
                                  "180-Sample Dual Curve (Power mW + VBAT mV)"),
                 SU_CONTENT_X + 16, cy + 10, 560, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT]);
    bu_draw_text(BU_FONT_XS,
                 g_pw.base.active ? bu_tr("X 重锁基准 · Y 清除", "X Relock · Y Clear")
                                  : bu_tr("按 X 锁定当前功耗基准", "Press X to Lock Baseline"),
                 SU_CONTENT_X + SU_CONTENT_W - 280, cy + 12, 264, BU_ALIGN_RIGHT,
                 g_pw.base.active ? th->colors[BU_COL_WARN] : th->colors[BU_COL_ACCENT]);

    int gx = SU_CONTENT_X + 68;
    int gy = cy + 46;
    int gw = SU_CONTENT_W - 136;
    int gh = ch - 94;
    if (gw < 100 || gh < 80) return;

    SDL_Renderer *ren = bu_gfx_renderer();
    if (!ren) return;

    int cnt = g_pw.hist_count;
    if (cnt > BP_PMIC_HIST_CAP) cnt = BP_PMIC_HIST_CAP;
    int start = (cnt < BP_PMIC_HIST_CAP) ? 0 : g_pw.hist_head;

    float p_min = 99999.0f, p_max = 0.0f;
    float v_min = 99999.0f, v_max = 0.0f;
    for (int i = 0; i < cnt; i++) {
        int idx = (start + i) % BP_PMIC_HIST_CAP;
        float pw = g_pw.hist_pwr[idx];
        float vb = g_pw.hist_vbat[idx];
        if (pw > 0.0f) {
            if (pw < p_min) p_min = pw;
            if (pw > p_max) p_max = pw;
        }
        if (vb > 2000.0f) {
            if (vb < v_min) v_min = vb;
            if (vb > v_max) v_max = vb;
        }
    }
    if (p_max <= 10.0f) { p_min = 0.0f; p_max = 3000.0f; }
    else {
        float pad = (p_max - p_min) * 0.15f;
        if (pad < 150.0f) pad = 150.0f;
        p_min = (p_min - pad > 0.0f) ? (p_min - pad) : 0.0f;
        p_max = p_max + pad;
    }
    if (v_max <= 2000.0f) { v_min = 3400.0f; v_max = 4250.0f; }
    else {
        float vpad = (v_max - v_min) * 0.2f;
        if (vpad < 40.0f) vpad = 40.0f;
        v_min -= vpad;
        v_max += vpad;
    }

    /* Gridlines + axis labels */
    BuColor gc = th->colors[BU_COL_CARD_BORDER];
    for (int s = 0; s <= 4; s++) {
        int ly = gy + (gh * s) / 4;
        SDL_SetRenderDrawColor(ren, gc.r, gc.g, gc.b, 160);
        SDL_RenderDrawLine(ren, gx, ly, gx + gw, ly);
        float pv = p_max - ((p_max - p_min) * (float)s) / 4.0f;
        float vv = v_max - ((v_max - v_min) * (float)s) / 4.0f;
        char pl[16], vl[16];
        snprintf(pl, sizeof(pl), "%.0f", pv);
        snprintf(vl, sizeof(vl), "%.0f", vv);
        bu_draw_text(BU_FONT_XS, pl, SU_CONTENT_X + 8, ly - 11, 54, BU_ALIGN_RIGHT, th->colors[BU_COL_ACCENT]);
        bu_draw_text(BU_FONT_XS, vl, gx + gw + 6, ly - 11, 56, BU_ALIGN_LEFT, th->colors[BU_COL_OK]);
    }

    /* Optional locked baseline line */
    if (g_pw.base.active && g_pw.base.base_pwr_mw >= p_min && g_pw.base.base_pwr_mw <= p_max) {
        float bf = (p_max - g_pw.base.base_pwr_mw) / (p_max - p_min);
        int by = gy + (int)(bf * gh);
        BuColor wc = th->colors[BU_COL_WARN];
        SDL_SetRenderDrawColor(ren, wc.r, wc.g, wc.b, 200);
        for (int dx = 0; dx < gw; dx += 10) {
            int ex = (dx + 6 < gw) ? (dx + 6) : gw;
            SDL_RenderDrawLine(ren, gx + dx, by, gx + ex, by);
        }
    }

    if (cnt >= 2) {
        BuColor pcol = th->colors[BU_COL_ACCENT];
        BuColor vcol = th->colors[BU_COL_OK];
        int prev_px = 0, prev_py = 0, prev_vx = 0, prev_vy = 0;
        for (int i = 0; i < cnt; i++) {
            int idx = (start + i) % BP_PMIC_HIST_CAP;
            int x = gx + (i * gw) / (cnt - 1);
            float pf = (g_pw.hist_pwr[idx] - p_min) / (p_max - p_min);
            if (pf < 0.0f) pf = 0.0f;
            if (pf > 1.0f) pf = 1.0f;
            float vf = (g_pw.hist_vbat[idx] - v_min) / (v_max - v_min);
            if (vf < 0.0f) vf = 0.0f;
            if (vf > 1.0f) vf = 1.0f;
            int py = gy + gh - (int)(pf * gh);
            int vy = gy + gh - (int)(vf * gh);
            if (i > 0) {
                SDL_SetRenderDrawColor(ren, vcol.r, vcol.g, vcol.b, 230);
                SDL_RenderDrawLine(ren, prev_vx, prev_vy, x, vy);
                SDL_SetRenderDrawColor(ren, pcol.r, pcol.g, pcol.b, 255);
                SDL_RenderDrawLine(ren, prev_px, prev_py, x, py);
                SDL_RenderDrawLine(ren, prev_px, prev_py + 1, x, py + 1);
            }
            prev_px = x; prev_py = py;
            prev_vx = x; prev_vy = vy;
        }
    } else {
        bu_draw_text_vcenter(BU_FONT_S, bu_tr("正在采集功耗样本...", "Sampling power data..."),
                             gx, gy, gh, gw, BU_ALIGN_CENTER, th->colors[BU_COL_TEXT_MUTED]);
    }

    char leg[180];
    snprintf(leg, sizeof(leg),
             "%s: %.0f~%.0f mW   |   %s: %.0f~%.0f mV   |   %s: %d/%d",
             bu_tr("左轴功耗", "L:Power"), p_min, p_max,
             bu_tr("右轴电压", "R:VBAT"), v_min, v_max,
             bu_tr("样本", "Samples"), cnt, BP_PMIC_HIST_CAP);
    bu_draw_text(BU_FONT_XS, leg, gx, gy + gh + 10, gw, BU_ALIGN_CENTER, th->colors[BU_COL_TEXT_SUB]);
}

static void render_cpu_sub(const BuTheme *th) {
    const BpPowerTelemetry *t = &g_pw.tel;
    int hy = SU_CONTENT_Y + 46;
    int hh = 112;
    int stress_n = power_ctrl_stress_get_threads();

    bu_fill_round_rect(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius, 1,
                          stress_n > 0 ? th->colors[BU_COL_WARN] : th->colors[BU_COL_CARD_BORDER]);

    char l1[180], l2[180];
    snprintf(l1, sizeof(l1), "%s: %d MHz x%d (%s)  |  Vcpu %d mV (-%.1f mV)  |  SoC %.1f\xC2\xB0" "C",
             bu_tr("CPU 实时", "CPU Live"),
             t->cpu_cur_khz / 1000, t->cpu_online_cnt, t->cpu_gov,
             t->cpu_uv_mv, (double)power_ctrl_get_cpu_uv_steps() * 12.5,
             (double)t->cpu_temp_dc / 10.0);
    if (stress_n > 0) {
        snprintf(l2, sizeof(l2), bu_tr("压测运行中: %d 线程 (%us) · 温控墙 %d/%d°C · PowerTuner: %s",
                                       "Stress Running: %d threads (%us) · Trip %d/%dC · Daemon: %s"),
                 stress_n, (unsigned)power_ctrl_stress_elapsed_sec(),
                 t->trip0_c, t->trip1_c,
                 g_pw.tel.pmic_writable ? "PMIC OK" : "No PMIC");
    } else {
        snprintf(l2, sizeof(l2), "%s: %d/%d\xC2\xB0" "C (90\xC2\xB0" "C %s)  |  powertuner_daemon: %s",
                 bu_tr("温控墙", "Thermal"), t->trip0_c, t->trip1_c,
                 bu_tr("硬保护不动", "Protected"),
                 power_ctrl_powertuner_alive() ? bu_tr("运行中 (已同步)", "Running (Synced)")
                                               : bu_tr("未运行 (退出复原)", "Stopped (Auto-Restore)"));
    }
    bu_draw_text(BU_FONT_S, l1, SU_CONTENT_X + 16, hy + 16, SU_CONTENT_W - 32, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT]);
    bu_draw_text(BU_FONT_XS, l2, SU_CONTENT_X + 16, hy + 58, SU_CONTENT_W - 32, BU_ALIGN_LEFT,
                 stress_n > 0 ? th->colors[BU_COL_WARN] : th->colors[BU_COL_ACCENT_2]);

    const char *labels[PW_CPU_ROWS] = {
        bu_tr("SoC 稳压预设 (含降压)", "SoC UV Tune Preset"),
        bu_tr("息屏省电策略 (power.conf)", "Screen-Off Eco Mode"),
        bu_tr("手动锁定 CPU 频率", "Manual CPU Frequency"),
        bu_tr("在线 CPU 核心数", "Online CPU Cores"),
        bu_tr("tcs4838 CPU 降压挡位", "tcs4838 SoC UV Tier"),
        bu_tr("SoC 温控墙 (power.conf)", "Thermal Wall"),
        bu_tr("CPU 稳定性压测 (X 启停)", "CPU Stability Stress Test")
    };
    char vals[PW_CPU_ROWS][64];
    if (power_ctrl_get_adaptive()) snprintf(vals[0], 64, "%s", adaptive_label());
    else format_tune_label(power_ctrl_get_tune_preset(), power_ctrl_get_cpu_uv_tier(), vals[0], 64);
    snprintf(vals[1], 64, "%s", eco_label(power_ctrl_get_eco_mode()));
    bp_cpu_freq_step_label(power_ctrl_get_cpu_freq_step(), vals[2], 64);
    snprintf(vals[3], 64, "%d / 4", power_ctrl_get_cpu_cores());
    bp_cpu_uv_tier_label(power_ctrl_get_cpu_uv_tier(), bp_cpu_freq_step_khz(power_ctrl_get_cpu_freq_step()),
                         (bu_lang_get() == BU_LANG_ZH), vals[4], 64);
    snprintf(vals[5], 64, "%s", thermal_label(power_ctrl_get_thermal_mode()));
    if (stress_n > 0) snprintf(vals[6], 64, bu_tr("%d 线程运行中", "%d Threads ON"), stress_n);
    else snprintf(vals[6], 64, "%s", bu_tr("关闭 (0 线程)", "Off (0)"));

    int ly = hy + hh + 12;
    int lh = SU_CONTENT_H - (ly - SU_CONTENT_Y);
    bu_fill_round_rect(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, 1, th->colors[BU_COL_CARD_BORDER]);

    const int vis = 5;
    int row_h = (lh - 24 - (vis - 1) * 8) / vis;
    if (row_h > 64) row_h = 64;
    for (int k = 0; k < vis; k++) {
        int i = g_pw.cpu_scroll + k;
        if (i >= PW_CPU_ROWS) break;
        int ry = ly + 12 + k * (row_h + 8);
        int rx = SU_CONTENT_X + 14;
        int rw = SU_CONTENT_W - 40;
        int is_sel = (i == g_pw.cpu_sel);

        bu_fill_round_rect(rx, ry, rw, row_h, 10,
                           is_sel ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
        if (is_sel) bu_draw_round_outline(rx, ry, rw, row_h, 10, 2, th->colors[BU_COL_FOCUS_RING]);
        bu_draw_text_vcenter(BU_FONT_M, labels[i], rx + 16, ry, row_h, rw - 320, BU_ALIGN_LEFT,
                             is_sel ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]);
        char disp[80];
        snprintf(disp, sizeof(disp), "< %s >", vals[i]);
        bu_draw_text_vcenter(BU_FONT_S, disp, rx + rw - 300, ry, row_h, 284, BU_ALIGN_RIGHT,
                             (i == 6 && stress_n > 0) ? th->colors[BU_COL_WARN] : th->colors[BU_COL_ACCENT]);
    }
    draw_scrollbar(SU_CONTENT_X + SU_CONTENT_W - 18, ly + 12, lh - 24, g_pw.cpu_scroll, vis, PW_CPU_ROWS);
}

static void render_otg_led_sub(const BuTheme *th) {
    const BpPowerTelemetry *t = &g_pw.tel;
    int is_zh = (bu_lang_get() == BU_LANG_ZH);
    int hy = SU_CONTENT_Y + 46;
    int hh = 132;
    int boost_on = (t->usbc0_axp5v > 0) || (strcmp(t->usbc0_role, "usb_host") == 0);
    BpOtgLimit lim = power_ctrl_get_otg_limit(t);

    bu_fill_round_rect(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius, 1,
                          boost_on ? th->colors[BU_COL_OK] : th->colors[BU_COL_CARD_BORDER]);

    char h1[180], h2[180], h3[180];
    snprintf(h1, sizeof(h1), "usbc0: %s  |  AXP 5V: %s  |  OTG Limit: %s (REG 0x1E=0x%02X)  |  Charger: %s",
             t->usbc0_role, t->usbc0_axp5v ? "ON" : "OFF",
             lim == BP_OTG_900MA ? "900mA" : "500mA",
             t->reg_1e, t->usb_online ? "ONLINE" : "NO");
    if (t->usb_dev_count > 0) {
        const BpUsbDevInfo *u = &t->usb_devs[0];
        snprintf(h2, sizeof(h2), "%s #1: [%s] %.28s (%s · %dmA)",
                 u->port_label, u->vid_pid, u->product, u->speed[0] ? u->speed : "USB", u->max_power_ma);
        if (t->usb_dev_count > 1) {
            const BpUsbDevInfo *u2 = &t->usb_devs[1];
            snprintf(h3, sizeof(h3), "%s #2: [%s] %.28s (%s · %dmA)  (+%d)",
                     u2->port_label, u2->vid_pid, u2->product, u2->speed[0] ? u2->speed : "USB",
                     u2->max_power_ma, t->usb_dev_count > 2 ? (t->usb_dev_count - 2) : 0);
        } else {
            snprintf(h3, sizeof(h3), "%s", bu_tr("仅检测到 1 个 USB 设备", "1 USB device detected"));
        }
    } else {
        snprintf(h2, sizeof(h2), "%s", bu_tr("当前未检测到枚举的 USB 设备", "No USB devices enumerated"));
        snprintf(h3, sizeof(h3), "%s", bu_tr("提示: 退出页面后 CHGLED 自动恢复原厂 0x00；已开启的 OTG 5V/900mA 会保留供电",
                                             "Note: CHGLED restores 0x00 on exit; enabled OTG 5V/900mA stays active"));
    }

    bu_draw_text(BU_FONT_XS, h1, SU_CONTENT_X + 16, hy + 14, SU_CONTENT_W - 32, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT]);
    bu_draw_text(BU_FONT_S,  h2, SU_CONTENT_X + 16, hy + 48, SU_CONTENT_W - 32, BU_ALIGN_LEFT,
                 t->usb_dev_count > 0 ? th->colors[BU_COL_ACCENT] : th->colors[BU_COL_TEXT_SUB]);
    bu_draw_text(BU_FONT_XS, h3, SU_CONTENT_X + 16, hy + 90, SU_CONTENT_W - 32, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_MUTED]);

    const char *labels[PW_OTG_LED_ROWS] = {
        bu_tr("底部 usbc0 HOST 5V 升压", "Bottom usbc0 HOST 5V Boost"),
        bu_tr("底部 OTG 供电限流 (AXP2202)", "Bottom OTG Current Limit"),
        bu_tr("14-LED 桌面灯效模式", "14-LED Desktop Mode"),
        bu_tr("14-LED 亮度缩放", "14-LED Brightness"),
        bu_tr("14-LED 颜色预设", "14-LED Color Preset"),
        bu_tr("电源键双色灯 (REG 0x70)", "Power Button CHGLED (0x70)")
    };
    char vals[PW_OTG_LED_ROWS][64];
    snprintf(vals[0], 64, "%s", boost_on ? bu_tr("HOST 5V 开启", "HOST 5V ON") : bu_tr("关闭 (Device)", "OFF (Device)"));
    snprintf(vals[1], 64, "%s", lim == BP_OTG_900MA ? "900 mA [0x95]" : "500 mA [0x94]");
    snprintf(vals[2], 64, "%s", power_ctrl_rgb_mode_label(power_ctrl_rgb_get_mode(), is_zh));
    snprintf(vals[3], 64, "%d%%", power_ctrl_rgb_get_bright());
    snprintf(vals[4], 64, "%s", power_ctrl_rgb_color_label(power_ctrl_rgb_get_color_idx(), is_zh));
    snprintf(vals[5], 64, "%s", chgled_label(bp_pmic_get_chgled()));

    int ly = hy + hh + 12;
    int lh = SU_CONTENT_H - (ly - SU_CONTENT_Y);
    bu_fill_round_rect(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, 1, th->colors[BU_COL_CARD_BORDER]);

    const int vis = 5;
    int row_h = (lh - 24 - (vis - 1) * 8) / vis;
    if (row_h > 62) row_h = 62;
    for (int k = 0; k < vis; k++) {
        int i = g_pw.otg_scroll + k;
        if (i >= PW_OTG_LED_ROWS) break;
        int ry = ly + 12 + k * (row_h + 8);
        int rx = SU_CONTENT_X + 14;
        int rw = SU_CONTENT_W - 40;
        int is_sel = (i == g_pw.otg_sel);

        bu_fill_round_rect(rx, ry, rw, row_h, 10,
                           is_sel ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
        if (is_sel) bu_draw_round_outline(rx, ry, rw, row_h, 10, 2, th->colors[BU_COL_FOCUS_RING]);
        bu_draw_text_vcenter(BU_FONT_M, labels[i], rx + 16, ry, row_h, rw - 300, BU_ALIGN_LEFT,
                             is_sel ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]);
        char disp[80];
        snprintf(disp, sizeof(disp), "< %s >", vals[i]);
        bu_draw_text_vcenter(BU_FONT_S, disp, rx + rw - 280, ry, row_h, 264, BU_ALIGN_RIGHT,
                             th->colors[BU_COL_ACCENT]);
    }
    draw_scrollbar(SU_CONTENT_X + SU_CONTENT_W - 18, ly + 12, lh - 24, g_pw.otg_scroll, vis, PW_OTG_LED_ROWS);
}

static void render_keys_sys_sub(const BuTheme *th) {
    int is_zh = (bu_lang_get() == BU_LANG_ZH);
    int hy = SU_CONTENT_Y + 46;
    int hh = 96;
    bu_fill_round_rect(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius, 1, th->colors[BU_COL_CARD_BORDER]);

    bu_draw_text(BU_FONT_S, bu_tr("按键配置持久化: /mnt/SDCARD/System/bricktodap/input.conf",
                                  "Input Config: /mnt/SDCARD/System/bricktodap/input.conf"),
                 SU_CONTENT_X + 16, hy + 16, SU_CONTENT_W - 32, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT]);
    bu_draw_text(BU_FONT_XS, bu_tr("支持返回 BrickToDAP 桌面立即热重载；也可临时退出 BrickToDAP 切回原厂 MainUI（开机自动恢复）。",
                                   "Auto-reloads on return to BrickToDAP; Stock MainUI switch applies to this session only."),
                 SU_CONTENT_X + 16, hy + 54, SU_CONTENT_W - 32, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);

    const char *labels[PW_KEYS_ROWS] = {
        bu_tr("FN 物理拨动开关行为", "FN Physical Switch Action"),
        bu_tr("F1 快捷键动作", "F1 Quick Key Action"),
        bu_tr("F2 快捷键动作", "F2 Quick Key Action"),
        bu_tr("临时切回原厂 MainUI (本次会话)", "Switch to Stock MainUI (Session)")
    };
    char vals[PW_KEYS_ROWS][64];
    snprintf(vals[0], 64, "%s", power_ctrl_fn_label(g_pw.icfg.fn_action, is_zh));
    snprintf(vals[1], 64, "%s", power_ctrl_qk_label(g_pw.icfg.f1_action, is_zh));
    snprintf(vals[2], 64, "%s", power_ctrl_qk_label(g_pw.icfg.f2_action, is_zh));
    snprintf(vals[3], 64, "%s", bu_tr("按 A 确认切回", "Press A to Switch"));

    int ly = hy + hh + 14;
    int lh = SU_CONTENT_H - (ly - SU_CONTENT_Y);
    bu_fill_round_rect(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, 1, th->colors[BU_COL_CARD_BORDER]);

    int row_h = 66;
    for (int i = 0; i < PW_KEYS_ROWS; i++) {
        int ry = ly + 16 + i * (row_h + 12);
        int rx = SU_CONTENT_X + 16;
        int rw = SU_CONTENT_W - 32;
        int is_sel = (i == g_pw.keys_sel);
        int is_danger = (i == 3);

        bu_fill_round_rect(rx, ry, rw, row_h, 10,
                           is_sel ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
        if (is_sel) {
            bu_draw_round_outline(rx, ry, rw, row_h, 10, 2,
                                  is_danger ? th->colors[BU_COL_WARN] : th->colors[BU_COL_FOCUS_RING]);
        }
        bu_draw_text_vcenter(BU_FONT_M, labels[i], rx + 16, ry, row_h, rw - 320, BU_ALIGN_LEFT,
                             is_danger ? th->colors[BU_COL_WARN]
                                       : (is_sel ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]));
        if (i < 3) {
            char disp[80];
            snprintf(disp, sizeof(disp), "< %s >", vals[i]);
            bu_draw_text_vcenter(BU_FONT_S, disp, rx + rw - 300, ry, row_h, 284, BU_ALIGN_RIGHT,
                                 th->colors[BU_COL_ACCENT]);
        } else {
            bu_draw_text_vcenter(BU_FONT_S, vals[i], rx + rw - 300, ry, row_h, 284, BU_ALIGN_RIGHT,
                                 th->colors[BU_COL_WARN]);
        }
    }
}

static void render_popup(const BuTheme *th, uint32_t now_ms) {
    const BuPopupStyle *ps = &th->popup;
    BuAnimEval sev;
    bu_anim_eval(&ps->open_anim, now_ms - g_pw.pop_open_ms, th->reduced_motion, &sev);

    bu_draw_modal_backdrop(sev.alpha_mul);

    int vis = g_pw.pop_count < PW_POP_VIS ? g_pw.pop_count : PW_POP_VIS;
    int srow_h = 50;
    int mw = 600;
    int mh = 78 + vis * (srow_h + 6) + 40;
    int mx = (BU_SCREEN_W - mw) / 2;
    int my = (BU_SCREEN_H - mh) / 2;
    int ax, ay, aw, ah;
    bu_anim_apply_rect(&sev, mx, my, mw, mh, &ax, &ay, &aw, &ah);

    BuColor pbg = th->colors[BU_COL_MODAL_BG];
    pbg.a = (uint8_t)((float)pbg.a * sev.alpha_mul);
    bu_fill_round_rect(ax, ay, aw, ah, ps->panel_radius, pbg);
    bu_draw_round_outline(ax, ay, aw, ah, ps->panel_radius, 2, th->colors[BU_COL_FOCUS_RING]);
    bu_draw_text(BU_FONT_M, g_pw.pop_title, ax + 22, ay + 18, aw - 44, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT]);

    for (int k = 0; k < vis; k++) {
        int i = g_pw.pop_scroll + k;
        if (i >= g_pw.pop_count) break;
        int cy = ay + 66 + k * (srow_h + 6);
        int foc = (i == g_pw.pop_sel);
        int act = (i == g_pw.pop_cur);
        bu_fill_round_rect(ax + 20, cy, aw - 40, srow_h, 9,
                           foc ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
        if (foc) bu_draw_round_outline(ax + 20, cy, aw - 40, srow_h, 9, 2, th->colors[BU_COL_FOCUS_RING]);
        bu_draw_text_vcenter(BU_FONT_S, g_pw.pop_opts[i], ax + 34, cy, srow_h, aw - 130, BU_ALIGN_LEFT,
                             foc ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]);
        if (act) {
            bu_draw_text_vcenter(BU_FONT_XS, bu_tr("[当前]", "[ON]"), ax + aw - 96, cy, srow_h, 62,
                                 BU_ALIGN_RIGHT, th->colors[BU_COL_ACCENT]);
        }
    }
    bu_draw_text(BU_FONT_XS, bu_tr("A: 确认   B: 取消", "A: Confirm   B: Cancel"),
                 ax + 20, ay + ah - 28, aw - 40, BU_ALIGN_CENTER, th->colors[BU_COL_TEXT_MUTED]);
}

static void pg_render(uint32_t now_ms) {
    const BuTheme *th = bu_theme_get_active();
    render_subtabs(th);
    if (g_pw.sub_tab == PW_SUB_TELEM)         render_telem_sub(th);
    else if (g_pw.sub_tab == PW_SUB_CPU)      render_cpu_sub(th);
    else if (g_pw.sub_tab == PW_SUB_OTG_LED)  render_otg_led_sub(th);
    else                                      render_keys_sys_sub(th);

    if (g_pw.pop_open)         render_popup(th, now_ms);
    if (g_pw.stock_modal.open) bu_modal_render(&g_pw.stock_modal, now_ms);
}

static int pg_get_hints(BuHintItem *out, int max_n) {
    if (!out || max_n < 4) return 0;
    out[0].key_label = "L1/R1";
    out[0].action_label = bu_tr("切换模块", "Page");
    out[1].key_label = "SELECT";
    out[1].action_label = bu_tr("子视图", "Subtab");
    if (g_pw.sub_tab == PW_SUB_TELEM) {
        out[2].key_label = "X / Y";
        out[2].action_label = bu_tr("基准锁/清", "Baseline");
    } else if (g_pw.sub_tab == PW_SUB_CPU) {
        out[2].key_label = "L2/R2 · X";
        out[2].action_label = bu_tr("快切/压测", "Step/Stress");
    } else {
        out[2].key_label = "L2/R2 · A";
        out[2].action_label = bu_tr("快切/选择", "Step/Pick");
    }
    out[3].key_label = "B";
    out[3].action_label = bu_tr("返回桌面", "Desktop");
    return 4;
}

static const SuPage k_power_page = {
    .id = SU_PAGE_POWER,
    .title = pg_title,
    .init = pg_init,
    .shutdown = pg_shutdown,
    .on_enter = pg_on_enter,
    .on_leave = pg_on_leave,
    .handle_input = pg_handle_input,
    .update = pg_update,
    .render = pg_render,
    .get_hints = pg_get_hints
};

const SuPage *su_page_power(void) {
    return &k_power_page;
}
