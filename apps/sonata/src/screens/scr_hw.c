/*
 * Tabbed Hardware and Power Screen (SCR_HW):
 *   Tab 0: Power and CPU (Dim, LED, Keep-Awake, Eco, CPU Freq, CPU UV, USB MTP)
 *   Tab 1: USB and Bluetooth link status
 * Audio processing settings live on the sound panel (scr_sound.c).
 */
#include "../app_state.h"
#include "brick_ipc.h"
#include "os_panels.h"

#include <stdio.h>
#include <string.h>

enum {
    HW_TAB_POWER = 0,
    HW_TAB_USB   = 1,
    HW_TAB_COUNT = 2
};

static int    g_hw_tab = HW_TAB_POWER;
static int    g_hw_prev_scr = SCR_GRID;
static int    g_hw_sel[HW_TAB_COUNT] = { 0, 0 };

/* OptPopup tags for SCR_HW multi-option rows */
enum {
    HWPOP_LED     = 101,
    HWPOP_ECO     = 102,
    HWPOP_CPU     = 103,
    HWPOP_UV      = 104,
    HWPOP_SUI_PAGE = 105
};

static void fmt_rate_khz(int hz, char *out, size_t n) {
    if (hz <= 0) { snprintf(out, n, "--"); return; }
    if ((hz % 1000) == 0) snprintf(out, n, "%d kHz", hz / 1000);
    else snprintf(out, n, "%.1f kHz", (double)hz / 1000.0);
}

static void fmt_mv_x10(int mv_x10, char *out, size_t n) {
    if ((mv_x10 % 10) == 0) snprintf(out, n, "%d", mv_x10 / 10);
    else snprintf(out, n, "%d.%d", mv_x10 / 10, mv_x10 % 10);
}

void hw_screen_open(int initial_tab) {
    if (scr != SCR_HW && scr != SCR_USB_AUDIO && scr != SCR_USB_DAC_DETAIL) {
        g_hw_prev_scr = scr;
    }
    if (initial_tab >= 0 && initial_tab < HW_TAB_COUNT) {
        g_hw_tab = initial_tab;
    }
    opt_popup_close();
    scr = SCR_HW;
    dirty = 1;
}

static void draw_card_box(int x, int y, int w, int h, int rad, int sel,
                          int br, int bg_, int bb, int ar, int ag, int ab) {
    draw_card_frame(x, y, w, h, rad, sel, br, bg_, bb, ar, ag, ab);
}

static void draw_hw_tabs(const SonataStyle *st) {
    const char *labels[HW_TAB_COUNT] = {
        TR("电源与性能", "Power & CPU"),
        TR("USB / 蓝牙", "USB / BT")
    };
    int pad = S(28), gap = S(12), tab_y = S(68), tab_h = S(44);
    int tw = (W - 2 * pad - (HW_TAB_COUNT - 1) * gap) / HW_TAB_COUNT;
    for (int i = 0; i < HW_TAB_COUNT; i++) {
        int tx = pad + i * (tw + gap);
        int active = (i == g_hw_tab);
        SDL_Color bgc = active ? st->card_sel : st->card;
        fill_round(tx, tab_y, tw, tab_h, S(st->card_radius), bgc.r, bgc.g, bgc.b, 255);
        if (active) {
            draw_round_outline(tx, tab_y, tw, tab_h, S(st->card_radius), S(2),
                               st->accent.r, st->accent.g, st->accent.b, 255);
        } else {
            draw_round_outline(tx, tab_y, tw, tab_h, S(st->card_radius), 1,
                               st->card_border.r, st->card_border.g, st->card_border.b, 220);
        }
        draw_text_vcenter(F_S, labels[i], tx + tw / 2, tab_y, tab_h, tw - S(16), 1,
                          active ? WHITE : GRAY);
    }
}

static void draw_tab_power(const SonataStyle *st) {
    int cr = st->card.r, cg = st->card.g, cb = st->card.b;
    int sr_ = st->card_sel.r, sg_ = st->card_sel.g, sb_ = st->card_sel.b;
    int ar = st->focus_ring.r, ag = st->focus_ring.g, ab = st->focus_ring.b;
    fill_round(S(28), S(122), W - S(56), S(74), S(st->card_radius), st->bg_alt.r, st->bg_alt.g, st->bg_alt.b, 255);
    draw_round_outline(S(28), S(122), W - S(56), S(74), S(st->card_radius), 1,
                       st->card_border.r, st->card_border.g, st->card_border.b, 220);
    char cs[96], st1[180], st2[180];
    cpu_state(cs, sizeof(cs));
    int vcpu = platform_cpu_vcpu_mv_x10();
    int uvmv = platform_cpu_uv_applied_mv_x10();
    if (vcpu > 0) {
        char vs[16], us[16];
        fmt_mv_x10(vcpu, vs, sizeof(vs));
        fmt_mv_x10(uvmv, us, sizeof(us));
        snprintf(st1, sizeof(st1), TR("SoC 实时状态: %s · 核压 %smV (-%smV)",
                                      "SoC Live: %s · Vcpu %smV (-%smV)"), cs, vs, us);
    } else {
        snprintf(st1, sizeof(st1), TR("SoC 实时状态: %s", "SoC Live: %s"), cs);
    }
    char cbadge[48];
    os_combo_badge(g_os_out_mode, g_os_filter, cbadge, sizeof(cbadge));
    int def = os_check_tier_deficit(g_os_out_mode, g_os_filter, NULL, NULL, NULL, NULL);
    snprintf(st2, sizeof(st2), TR("当前超采样: %s · 息屏: %s%s",
                                  "Oversampling: %s · Eco: %s%s"),
             cbadge[0] ? cbadge : TR("关闭 (原生直通)", "Off (Bit-Exact)"),
             platform_eco_mode_label(platform_eco_get_mode()),
             def ? TR("  [⚠ 低于推荐档位]", "  [⚠ Below Rec Tier]") : "");
    draw_text(F_S, st1, S(48), S(132), W - S(96), 0, WHITE);
    draw_text(F_S, st2, S(48), S(162), W - S(96), 0, def ? st->warn : (g_os_out_mode != OS_OUT_OFF ? ACCENT : GRAY));

    const char *names[8] = {
        TR("暗夜护眼模式", "Dim Night Mode"),
        TR("氛围灯光效果", "RGB LED Mode"),
        TR("防休眠电源键接管", "Keep-Awake Power Grab"),
        TR("息屏省电策略", "Screen-Off Eco Mode"),
        TR("亮屏 CPU 性能档位", "Bright-Screen CPU Mode"),
        TR("CPU 独立降压 (tcs4838)", "CPU Undervolt (tcs4838)"),
        TR("USB 传歌模式 (MTP)", "USB File Transfer (MTP)"),
        TR("打开 PowerTuner 高级设置 (SettingsUI)", "Open PowerTuner (SettingsUI)")
    };
    char vals[8][96];
    snprintf(vals[0], sizeof(vals[0]), "%s", platform_is_dim_mode() ? TR("开启", "On") : TR("关闭", "Off"));
    snprintf(vals[1], sizeof(vals[1]), "%s  \xE2\x80\xBA", platform_led_mode_label(platform_led_get_mode()));
    snprintf(vals[2], sizeof(vals[2]), "%s", g_keep_awake_cfg ? TR("开启", "On") : TR("关闭", "Off"));
    snprintf(vals[3], sizeof(vals[3]), "%s  \xE2\x80\xBA", platform_eco_mode_label(platform_eco_get_mode()));
    snprintf(vals[4], sizeof(vals[4]), "%s  \xE2\x80\xBA", platform_cpu_mode_label(platform_cpu_get_mode()));
    if (!platform_cpu_uv_available()) {
        snprintf(vals[5], sizeof(vals[5]), "%s", TR("硬件不支持", "Unavailable"));
    } else {
        snprintf(vals[5], sizeof(vals[5]), "%s  \xE2\x80\xBA", platform_cpu_uv_mode_label(platform_cpu_uv_get_mode()));
    }
    snprintf(vals[6], sizeof(vals[6]), "%s",
             g_usb_toggling ? TR("切换中...", "Switching...") : (usb_on ? TR("已开启 (连接电脑)", "ON (Connected)") : TR("关闭", "Off")));
    snprintf(vals[7], sizeof(vals[7]), "%s",
             bi_settings_ui_available() ? TR("按 A 跳转  \xE2\x80\xBA", "Press A  \xE2\x80\xBA")
                                        : TR("未安装", "Not Installed"));

    int accent[8] = {
        platform_is_dim_mode(), platform_led_get_mode() != LED_MODE_OFF,
        g_keep_awake_cfg, platform_eco_get_mode() != ECO_MODE_OFF,
        platform_cpu_get_mode() != CPU_MODE_DEFAULT,
        platform_cpu_uv_available() && platform_cpu_uv_get_mode() != CPU_UV_OFF,
        usb_on || g_usb_toggling,
        bi_settings_ui_available()
    };
    int fh = fonts[F_M] ? TTF_FontHeight(fonts[F_M]) : S(30);
    for (int i = 0; i < 8; i++) {
        int ry = S(202) + i * S(60);
        int sel = (i == g_hw_sel[HW_TAB_POWER]);
        draw_card_box(S(28), ry, W - S(56), S(52), S(st->card_radius), sel,
                      sel ? sr_ : cr, sel ? sg_ : cg, sel ? sb_ : cb, ar, ag, ab);
        draw_text(F_M, names[i], S(52), ry + (S(52) - fh) / 2, S(440), 0, sel ? WHITE : GRAY);
        draw_text(F_M, vals[i], W - S(52), ry + (S(52) - fh) / 2, S(420), 2,
                  sel ? WHITE : (accent[i] ? ACCENT : DIM));
    }
}

static void draw_tab_usb(const SonataStyle *st) {
    int cr = st->card.r, cg = st->card.g, cb = st->card.b;
    int sr_ = st->card_sel.r, sg_ = st->card_sel.g, sb_ = st->card_sel.b;
    int ar = st->focus_ring.r, ag = st->focus_ring.g, ab = st->focus_ring.b;
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    EngineAudioInfo ainfo;
    engine_get_audio_info(&ainfo);

    fill_round(S(28), S(122), W - S(56), S(130), S(st->card_radius), st->bg_alt.r, st->bg_alt.g, st->bg_alt.b, 255);
    draw_round_outline(S(28), S(122), W - S(56), S(130), S(st->card_radius), 1,
                       st->card_border.r, st->card_border.g, st->card_border.b, 220);
    char u1[180], u2[180], u3[180];
    if (ust.daemon_alive && ust.connected) {
        snprintf(u1, sizeof(u1), TR("已连接 USB DAC: %s (card %d)", "Connected USB DAC: %s (card %d)"),
                 ust.card_name[0] ? ust.card_name : "USB Audio", ust.card_index);
        snprintf(u2, sizeof(u2), TR("音频输出: %d-bit%s · %d Hz · 音量 %.1f dB (%s)",
                                    "Output: %d-bit%s · %d Hz · Vol %.1f dB (%s)"),
                 ainfo.hw_bit_depth, ainfo.direct_hw ? " hw" : "", ainfo.sample_rate,
                 ust.db_cur, ust.sw_vol_fallback ? TR("软件音量", "SW Vol") : TR("硬件混音器", "HW Mixer"));
        snprintf(u3, sizeof(u3), TR("全局 USB EQ: %s · 联动开关: %s",
                                    "Global USB EQ: %s · Link: %s"),
                 ust.eq_enabled ? ust.active_preset_name : TR("已旁路 (Bit-Exact)", "Bypass"),
                 g_usb_cfg.enabled ? TR("开启", "On") : TR("关闭", "Off"));
    } else if (ust.bt_connected) {
        char sr_s[24];
        fmt_rate_khz(ainfo.sample_rate > 0 ? ainfo.sample_rate : (ust.bt_sample_rate > 0 ? ust.bt_sample_rate : 48000), sr_s, sizeof(sr_s));
        snprintf(u1, sizeof(u1), TR("已连接蓝牙音频: %s (%s)", "Connected BT Audio: %s (%s)"),
                 ust.bt_dev_name[0] ? ust.bt_dev_name : "Bluetooth",
                 ust.bt_codec[0] ? ust.bt_codec : "A2DP");
        snprintf(u2, sizeof(u2), TR("蓝牙通路: BlueALSA · %d-bit · %s · 同步支持 PCM 超采样",
                                    "BT Path: BlueALSA · %d-bit · %s · PCM Oversampling Ready"),
                 ainfo.hw_bit_depth > 0 ? ainfo.hw_bit_depth : (ust.bt_bit_depth > 0 ? ust.bt_bit_depth : 16), sr_s);
        snprintf(u3, sizeof(u3), TR("全局蓝牙 EQ: %s (前往 高级设置/悬浮窗 调节)",
                                    "Global BT EQ: %s (Edit in SettingsUI / Overlay)"),
                 ust.bt_eq_enabled
                     ? (ust.bt_active_preset_name[0] ? ust.bt_active_preset_name : TR("已开启", "On"))
                     : TR("已旁路 (Bit-Exact)", "Bypass"));
    } else if (ust.daemon_alive) {
        char sr_s[24];
        fmt_rate_khz(ainfo.sample_rate > 0 ? ainfo.sample_rate : 44100, sr_s, sizeof(sr_s));
        snprintf(u1, sizeof(u1), TR("UsbAudio 守护运行中 · 内置声卡独占就绪 (%s)",
                                    "UsbAudio running · Built-in Direct (%s)"),
                 ust.hp_plugged ? "3.5mm" : TR("扬声器", "Speaker"));
        if (ainfo.out_route == ENGINE_ROUTE_BUILTIN_DIRECT) {
            snprintf(u2, sizeof(u2), TR("当前输出: 内置独占 %d-bit · %s · 独立内置 EQ",
                                        "Active: Built-in Direct %d-bit · %s · Independent EQ"),
                     ainfo.hw_bit_depth > 0 ? ainfo.hw_bit_depth : 24, sr_s);
        } else {
            snprintf(u2, sizeof(u2), TR("当前输出: 系统混音 16-bit · %s (等待 Type-C DAC)",
                                        "Active: System Mix 16-bit · %s (Waiting USB DAC)"), sr_s);
        }
        snprintf(u3, sizeof(u3), TR("全局内置 EQ: %s · 插入 USB DAC 自动切换 USB 独立 EQ",
                                    "Built-in EQ: %s · Auto-switches to USB EQ on DAC plug"),
                 ust.builtin_eq_enabled
                     ? (ust.builtin_active_preset_name[0] ? ust.builtin_active_preset_name : TR("已开启", "On"))
                     : TR("已旁路 (Bit-Exact)", "Bypass"));
    } else {
        snprintf(u1, sizeof(u1), "%s", TR("UsbAudio 后台守护未运行", "UsbAudio daemon is not running"));
        snprintf(u2, sizeof(u2), "%s",
                 usbaudio_link_app_installed()
                     ? TR("按下方入口一键拉起 UsbAudio 守护服务", "Select below to launch UsbAudio daemon")
                     : TR("未检测到 UsbAudioBrick 安装目录", "UsbAudioBrick not installed"));
        u3[0] = '\0';
    }
    draw_text(F_M, u1, S(48), S(136), W - S(96), 0, ((ust.daemon_alive && ust.connected) || ust.bt_connected) ? ACCENT : WHITE);
    draw_text(F_S, u2, S(48), S(176), W - S(96), 0, GRAY);
    if (u3[0]) draw_text(F_S, u3, S(48), S(208), W - S(96), 0, st->accent2);

    const char *items[3] = {
        TR("播放器输出与直通设置  \xE2\x80\xBA", "Player Output & Direct Settings  \xE2\x80\xBA"),
        TR("查看 USB DAC 硬件格式与实时 hw_params  \xE2\x80\xBA", "View USB DAC Formats & Live hw_params  \xE2\x80\xBA"),
        TR("打开 SettingsUI 蓝牙/电源设置  \xE2\x80\xBA", "Open SettingsUI (BT / Power)  \xE2\x80\xBA")
    };
    int fh = fonts[F_M] ? TTF_FontHeight(fonts[F_M]) : S(30);
    for (int i = 0; i < 3; i++) {
        int ry = S(264) + i * S(64);
        int sel = (i == g_hw_sel[HW_TAB_USB]);
        draw_card_box(S(28), ry, W - S(56), S(54), S(st->card_radius), sel,
                      sel ? sr_ : cr, sel ? sg_ : cg, sel ? sb_ : cb, ar, ag, ab);
        draw_text(F_M, items[i], S(52), ry + (S(54) - fh) / 2, W - S(104), 0, sel ? WHITE : GRAY);
    }
}

void draw_hw_screen(void) {
    SonataStyle st;
    theme_get_style(&st);
    anim = 0;
    glow_target(pick_color(g_hw_tab == HW_TAB_USB ? 0x00DCFF : 0x64D296));
    glow_step();
    fill(0, 0, W, H, st.bg.r, st.bg.g, st.bg.b, 255);

    draw_hw_tabs(&st);
    if (g_hw_tab == HW_TAB_POWER)      draw_tab_power(&st);
    else                               draw_tab_usb(&st);

    draw_footer(TR("L1/R1 切标签   上下 选择   L2/R2 或 左右/A 调节   B 返回",
                       "L1/R1 Tabs   Up/Down Select   L2/R2 or L/R/A Adjust   B Back"));
    draw_title_header(TR("硬件与电源中心", "Hardware & Power"), "");

    if (opt_popup_is_open()) {
        opt_popup_draw();
    }
}

static void apply_power_led(LedMode next) {
    char msg[120];
    platform_led_set_mode(next);
    settings_save();
    snprintf(msg, sizeof(msg), TR("氛围灯: %s", "LED: %s"), platform_led_mode_label(next));
    ui_toast(msg);
}

static void apply_power_eco(EcoMode next) {
    char msg[120];
    platform_eco_set_mode(next);
    settings_save();
    if (os_check_tier_deficit(g_os_out_mode, g_os_filter, NULL, NULL, NULL, NULL)) {
        ui_toast(TR("⚠ 当前息屏档位低于超采样推荐值，息屏可能爆音",
                    "⚠ Eco tier below oversampling recommendation"));
    } else {
        snprintf(msg, sizeof(msg), TR("息屏省电: %s", "Screen-Off Eco: %s"), platform_eco_mode_label(next));
        ui_toast(msg);
    }
}

static void apply_power_cpu(CpuMode next) {
    char msg[120];
    if (next == CPU_MODE_COUNT) { /* the extra entry */
        platform_cpu_enable_adaptive();
        settings_save();
        ui_toast(TR("已开启自适应降频（整机生效）", "Adaptive clock on (system-wide)"));
        return;
    }
    platform_cpu_set_mode(next);
    settings_save();
    if (os_check_tier_deficit(g_os_out_mode, g_os_filter, NULL, NULL, NULL, NULL)) {
        ui_toast(TR("⚠ 当前 CPU 档位低于超采样推荐值，可能掉帧",
                    "⚠ CPU tier below oversampling recommendation"));
    } else {
        snprintf(msg, sizeof(msg), TR("亮屏 CPU: %s", "CPU Mode: %s"), platform_cpu_mode_label(next));
        ui_toast(msg);
    }
}

static void apply_power_uv(CpuUvMode next) {
    char msg[120];
    platform_cpu_uv_set_mode(next);
    settings_save();
    snprintf(msg, sizeof(msg), TR("CPU 降压: %s", "CPU UV: %s"), platform_cpu_uv_mode_label(next));
    ui_toast(msg);
}

static void step_power_item(int idx, int d, int is_a_press) {
    switch (idx) {
    case 0:
        set_dim_mode_with_eq(!platform_is_dim_mode());
        ui_toast(platform_is_dim_mode() ? TR("暗夜护眼模式已开启", "Dim mode enabled")
                                        : TR("暗夜护眼模式已关闭", "Dim mode disabled"));
        break;
    case 1:
        if (is_a_press) {
            const char *opts[LED_MODE_COUNT];
            for (int i = 0; i < LED_MODE_COUNT; i++) opts[i] = platform_led_mode_label((LedMode)i);
            opt_popup_open(HWPOP_LED, TR("氛围灯光效果", "RGB LED Mode"),
                           opts, LED_MODE_COUNT, (int)platform_led_get_mode());
        } else {
            LedMode next = (LedMode)(((int)platform_led_get_mode() + d + LED_MODE_COUNT) % LED_MODE_COUNT);
            apply_power_led(next);
        }
        break;
    case 2:
        g_keep_awake_cfg = !g_keep_awake_cfg;
        platform_keep_awake_set(g_keep_awake_cfg);
        settings_save();
        ui_toast(g_keep_awake_cfg ? TR("防休眠电源键接管已开启", "Keep-Awake enabled")
                                  : TR("防休眠电源键接管已关闭", "Keep-Awake disabled"));
        break;
    case 3:
        if (is_a_press) {
            const char *opts[ECO_MODE_COUNT];
            for (int i = 0; i < ECO_MODE_COUNT; i++) opts[i] = platform_eco_mode_label((EcoMode)i);
            opt_popup_open(HWPOP_ECO, TR("息屏省电策略", "Screen-Off Eco Mode"),
                           opts, ECO_MODE_COUNT, (int)platform_eco_get_mode());
        } else {
            EcoMode next = (EcoMode)(((int)platform_eco_get_mode() + d + ECO_MODE_COUNT) % ECO_MODE_COUNT);
            apply_power_eco(next);
        }
        break;
    case 4: {
        const char *opts[CPU_MODE_COUNT + 1];
        int n = CPU_MODE_COUNT;
        for (int i = 0; i < CPU_MODE_COUNT; i++) opts[i] = platform_cpu_mode_label((CpuMode)i);
        if (platform_cpu_can_enable_adaptive()) opts[n++] = TR("开启自适应降频（整机）", "Turn on adaptive (system)");
        if (is_a_press) {
            opt_popup_open(HWPOP_CPU, TR("亮屏 CPU 性能档位", "Bright-Screen CPU Mode"),
                           opts, n, (int)platform_cpu_get_mode());
        } else {
            apply_power_cpu((CpuMode)(((int)platform_cpu_get_mode() + d + n) % n));
        }
        break;
    }
    case 5:
        if (!platform_cpu_uv_available()) {
            ui_toast(TR("未检测到 tcs4838 降压接口", "tcs4838 undervolt unavailable"));
            break;
        }
        if (is_a_press) {
            const char *opts[CPU_UV_COUNT];
            for (int i = 0; i < CPU_UV_COUNT; i++) opts[i] = platform_cpu_uv_mode_label((CpuUvMode)i);
            opt_popup_open(HWPOP_UV, TR("CPU 独立降压 (tcs4838)", "CPU Undervolt (tcs4838)"),
                           opts, CPU_UV_COUNT, (int)platform_cpu_uv_get_mode());
        } else {
            CpuUvMode next = (CpuUvMode)(((int)platform_cpu_uv_get_mode() + d + CPU_UV_COUNT) % CPU_UV_COUNT);
            apply_power_uv(next);
        }
        break;
    case 6:
        usb_toggle();
        break;
    case 7:
        if (is_a_press) sonata_launch_settings_ui("power");
        break;
    }
}

void hw_screen_press(int bt) {
    /* Top-most modal: Generic multi-option popup */
    if (opt_popup_is_open()) {
        int tag = opt_popup_tag();
        int chosen = -1;
        if (opt_popup_press(bt, &chosen) == 1 && chosen >= 0) {
            if (tag == HWPOP_LED)       apply_power_led((LedMode)chosen);
            else if (tag == HWPOP_ECO)  apply_power_eco((EcoMode)chosen);
            else if (tag == HWPOP_CPU)  apply_power_cpu((CpuMode)chosen);
            else if (tag == HWPOP_UV)   apply_power_uv((CpuUvMode)chosen);
            else if (tag == HWPOP_SUI_PAGE) {
                static const char *const pages[2] = { "bluetooth", "power" };
                if (chosen < 2) sonata_launch_settings_ui(pages[chosen]);
            }
        }
        return;
    }

    static const int TAB_COUNTS[HW_TAB_COUNT] = { 8, 3 };
    int cnt = TAB_COUNTS[g_hw_tab];

    switch (bt) {
    case BT_L1:
        g_hw_tab = (g_hw_tab + HW_TAB_COUNT - 1) % HW_TAB_COUNT;
        break;
    case BT_R1:
        g_hw_tab = (g_hw_tab + 1) % HW_TAB_COUNT;
        break;
    case BT_UP:
        g_hw_sel[g_hw_tab] = (g_hw_sel[g_hw_tab] + cnt - 1) % cnt;
        break;
    case BT_DOWN:
        g_hw_sel[g_hw_tab] = (g_hw_sel[g_hw_tab] + 1) % cnt;
        break;
    case BT_LEFT:
    case BT_L2:
        if (g_hw_tab == HW_TAB_POWER) step_power_item(g_hw_sel[HW_TAB_POWER], -1, 0);
        break;
    case BT_RIGHT:
    case BT_R2:
        if (g_hw_tab == HW_TAB_POWER) step_power_item(g_hw_sel[HW_TAB_POWER], 1, 0);
        break;
    case BT_A:
        if (g_hw_tab == HW_TAB_POWER) {
            step_power_item(g_hw_sel[HW_TAB_POWER], 1, 1);
        } else {
            int s = g_hw_sel[HW_TAB_USB];
            if (s == 0) {
                if (usbaudio_link_daemon_alive()) {
                    g_usb_prev_scr = SCR_HW;
                    g_usb_sel = 0;
                    scr = SCR_USB_AUDIO;
                } else if (usbaudio_link_app_installed() && !g_usb_launching) {
                    g_usb_launching = 1;
                    g_usb_launch_enter_scr = 1;
                    usbaudio_link_launch_daemon_async();
                    ui_toast(TR("正在后台启动 UsbAudio 服务...", "Starting UsbAudio daemon..."));
                } else {
                    ui_toast(TR("未安装 UsbAudioBrick", "UsbAudioBrick not installed"));
                }
            } else if (s == 1) {
                g_usb_prev_scr = SCR_HW;
                open_usb_dac_detail();
            } else {
                const char *opts[2] = {
                    TR("蓝牙音频设置 (Bluetooth)", "Bluetooth Audio"),
                    TR("电源与性能 (PowerTuner)", "Power & Performance")
                };
                opt_popup_open(HWPOP_SUI_PAGE, TR("选择 SettingsUI 模块", "Open SettingsUI Page"),
                               opts, 2, 0);
            }
        }
        break;
    case BT_START:
        sonata_open_now_playing_or_resume();
        break;
    case BT_B:
        scr = (g_hw_prev_scr == SCR_HW || g_hw_prev_scr == SCR_USB_AUDIO || g_hw_prev_scr == SCR_USB_DAC_DETAIL)
                  ? SCR_GRID : g_hw_prev_scr;
        break;
    }
}
