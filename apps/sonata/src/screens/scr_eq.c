#include "../app_state.h"
#include "brick_ipc.h"

#include <stdio.h>
#include <string.h>

/* ---------- Unified Global EQ Quick Screen (backed by libbrick_ipc) ---------- */
enum {
    UEQ_ROW_TARGET = 0,
    UEQ_ROW_ENABLE,
    UEQ_ROW_PRESET,
    UEQ_ROW_SETTINGS_UI,
    UEQ_ROW_COUNT
};

enum {
    UEQ_POP_TARGET = 301,
    UEQ_POP_PRESET = 302
};

static int g_eq_sel = 0;
static int g_eq_tgt_mode = 0; /* 0 = Auto, 1 = USB, 2 = BT, 3 = Built-in */

static BiEqTarget resolve_eq_target(void) {
    if (g_eq_tgt_mode == 1) return BI_EQ_TGT_USB;
    if (g_eq_tgt_mode == 2) return BI_EQ_TGT_BT;
    if (g_eq_tgt_mode == 3) return BI_EQ_TGT_BUILTIN;
    return bi_common_eq_active_target();
}

static const char *eq_target_name(BiEqTarget tgt) {
    switch (tgt) {
    case BI_EQ_TGT_USB: return "USB DAC";
    case BI_EQ_TGT_BT:  return TR("蓝牙音频", "Bluetooth");
    default:            return TR("内置声卡", "Built-in");
    }
}

static void eq_mode_label(int mode, BiEqTarget active_tgt, char *out, size_t n) {
    switch (mode) {
    case 1:  snprintf(out, n, "%s", "USB DAC"); break;
    case 2:  snprintf(out, n, "%s", TR("蓝牙音频", "Bluetooth")); break;
    case 3:  snprintf(out, n, "%s", TR("内置声卡", "Built-in")); break;
    default: snprintf(out, n, TR("自动 (%s)", "Auto (%s)"), eq_target_name(active_tgt)); break;
    }
}

static void apply_eq_toggle(BiEqTarget tgt, int en) {
    if (bi_common_eq_set_enabled(tgt, en) == 0) {
        sync_builtin_eq_bypass();
        char msg[96];
        snprintf(msg, sizeof(msg), "%s EQ: %s",
                 eq_target_name(tgt), en ? TR("已开启", "ON") : TR("直通 (Bypass)", "Bypass"));
        ui_toast(msg);
    } else {
        ui_toast(TR("更新全局 EQ 状态失败", "Failed to update Global EQ"));
    }
}

static void apply_eq_preset_idx(BiEqTarget tgt, int idx) {
    int is_zh = (g_ui_lang == LANG_ZH);
    BiEqPresetSummary list[BI_EQ_MAX_PRESETS];
    int n = bi_common_eq_list_presets(list, BI_EQ_MAX_PRESETS, is_zh);
    if (n <= 0) return;
    if (idx < 0) idx = n - 1;
    if (idx >= n) idx = 0;
    if (bi_common_eq_set_preset(tgt, list[idx].id) == 0) {
        sync_builtin_eq_bypass();
        char msg[128];
        snprintf(msg, sizeof(msg), "%s EQ: %s",
                 eq_target_name(tgt), is_zh ? list[idx].name_zh : list[idx].name_en);
        ui_toast(msg);
    } else {
        ui_toast(TR("应用 EQ 预设失败", "Failed to apply EQ preset"));
    }
}

static void step_eq_row(int row, int dir, int is_a) {
    int is_zh = (g_ui_lang == LANG_ZH);
    BiEqTarget active_tgt = bi_common_eq_active_target();
    BiEqTarget tgt = resolve_eq_target();

    switch (row) {
    case UEQ_ROW_TARGET:
        if (is_a) {
            char o0[48];
            eq_mode_label(0, active_tgt, o0, sizeof(o0));
            const char *opts[4] = {
                o0,
                "USB DAC",
                TR("蓝牙音频 (Bluetooth)", "Bluetooth"),
                TR("内置声卡 (Built-in)", "Built-in")
            };
            opt_popup_open(UEQ_POP_TARGET, TR("选择全局 EQ 目标", "Select Global EQ Target"),
                           opts, 4, g_eq_tgt_mode);
        } else if (dir != 0) {
            g_eq_tgt_mode = (g_eq_tgt_mode + dir + 4) % 4;
        }
        break;

    case UEQ_ROW_ENABLE: {
        int en = 0;
        (void)bi_common_eq_get_summary(tgt, &en, NULL, 0, NULL, 0, is_zh);
        apply_eq_toggle(tgt, !en);
        break;
    }

    case UEQ_ROW_PRESET: {
        BiEqPresetSummary list[BI_EQ_MAX_PRESETS];
        int n = bi_common_eq_list_presets(list, BI_EQ_MAX_PRESETS, is_zh);
        if (n <= 0) break;
        char cur_id[32] = "flat";
        int cur_idx = 0;
        (void)bi_common_eq_get_summary(tgt, NULL, cur_id, sizeof(cur_id), NULL, 0, is_zh);
        for (int i = 0; i < n; i++) {
            if (strcmp(list[i].id, cur_id) == 0) { cur_idx = i; break; }
        }
        if (is_a) {
            const char *opts[BI_EQ_MAX_PRESETS];
            for (int i = 0; i < n; i++) {
                opts[i] = is_zh ? list[i].name_zh : list[i].name_en;
            }
            opt_popup_open(UEQ_POP_PRESET, TR("选择全局 EQ 预设", "Select Global EQ Preset"),
                           opts, n, cur_idx);
        } else if (dir != 0) {
            apply_eq_preset_idx(tgt, (cur_idx + dir + n) % n);
        }
        break;
    }

    case UEQ_ROW_SETTINGS_UI:
        if (is_a) {
            if (bi_settings_ui_available()) {
                sonata_launch_settings_ui("equalizer");
            } else {
                ui_toast(TR("SettingsUI 未安装，仅支持快捷预设", "SettingsUI not installed"));
            }
        }
        break;
    }
}

void draw_eq(void) {
    SonataStyle st;
    theme_get_style(&st);
    anim = 0;
    glow_target(pick_color(0x00DCFF));
    glow_step();
    fill(0, 0, W, H, st.bg.r, st.bg.g, st.bg.b, 255);

    int is_zh = (g_ui_lang == LANG_ZH);
    BiEqTarget active_tgt = bi_common_eq_active_target();
    BiEqTarget tgt = resolve_eq_target();
    int eq_on = 0;
    char preset_id[32] = "flat", preset_nm[64] = "Flat";
    (void)bi_common_eq_get_summary(tgt, &eq_on, preset_id, sizeof(preset_id),
                                   preset_nm, sizeof(preset_nm), is_zh);
    BiUsbAudioState ust;
    int usb_ok = (bi_usbaudio_state_read(&ust, NULL) == 0 && ust.daemon_running);
    int sui_ok = bi_settings_ui_available();

    /* Top summary card */
    fill_round(S(28), S(76), W - S(56), S(142), S(st.panel_radius), st.bg_alt.r, st.bg_alt.g, st.bg_alt.b, 255);
    draw_round_outline(S(28), S(76), W - S(56), S(142), S(st.panel_radius), S(eq_on ? 2 : 1),
                       eq_on ? st.accent.r : st.card_border.r,
                       eq_on ? st.accent.g : st.card_border.g,
                       eq_on ? st.accent.b : st.card_border.b, 230);

    char l1[160], l2[160], l3[160];
    snprintf(l1, sizeof(l1), TR("全局 10 段均衡器 · 当前目标: %s (%s)",
                                "Global 10-Band EQ · Target: %s (%s)"),
             eq_target_name(tgt), eq_on ? TR("已开启", "ON") : TR("直通 Bypass", "Bypass"));
    snprintf(l2, sizeof(l2), TR("生效预设: %s   |   当前音频路由: %s",
                                "Active Preset: %s   |   Active Route: %s"),
             preset_nm, eq_target_name(active_tgt));
    snprintf(l3, sizeof(l3), "%s",
             usb_ok ? TR("usbaudio_daemon 运行中 · 实时修改不中断播放",
                         "usbaudio_daemon running · Live updates without stopping audio")
                    : TR("usbaudio_daemon 未运行 · 已启用离线直写 SHM 降级兼容",
                         "usbaudio_daemon stopped · Offline SHM direct fallback active"));

    draw_text(F_M, l1, S(48), S(90),  W - S(96), 0, eq_on ? ACCENT : WHITE);
    draw_text(F_S, l2, S(48), S(134), W - S(96), 0, WHITE);
    draw_text(F_S, l3, S(48), S(170), W - S(96), 0, usb_ok ? st.accent2 : GRAY);

    const char *names[UEQ_ROW_COUNT] = {
        TR("均衡器作用对象 (Target)", "EQ Target Device"),
        TR("全局 10 段 EQ 开关", "Global 10-Band EQ Switch"),
        TR("快速选择 EQ 预设", "Quick EQ Preset"),
        TR("打开完整 10 段均衡器 (SettingsUI)", "Open Full 10-Band EQ (SettingsUI)")
    };

    char vals[UEQ_ROW_COUNT][80];
    eq_mode_label(g_eq_tgt_mode, active_tgt, vals[0], sizeof(vals[0]));
    snprintf(vals[1], sizeof(vals[1]), "%s", eq_on ? TR("开启 (ON)", "ON") : TR("直通 (Bypass)", "Bypass"));
    snprintf(vals[2], sizeof(vals[2]), "%s  \xE2\x80\xBA", preset_nm);
    snprintf(vals[3], sizeof(vals[3]), "%s",
             sui_ok ? TR("按 A 跳转 (保持播放)  \xE2\x80\xBA", "Press A (Audio Keeps Playing)  \xE2\x80\xBA")
                    : TR("SettingsUI 未安装", "Not Installed"));

    int cr = st.card.r, cg = st.card.g, cb = st.card.b;
    int sr_ = st.card_sel.r, sg_ = st.card_sel.g, sb_ = st.card_sel.b;
    int ar = st.focus_ring.r, ag = st.focus_ring.g, ab = st.focus_ring.b;
    int fh = fonts[F_M] ? TTF_FontHeight(fonts[F_M]) : S(28);

    for (int i = 0; i < UEQ_ROW_COUNT; i++) {
        int ry = S(240) + i * S(82);
        int sel = (i == g_eq_sel);
        draw_card_frame(S(28), ry, W - S(56), S(68), S(st.card_radius), sel,
                        sel ? sr_ : cr, sel ? sg_ : cg, sel ? sb_ : cb, ar, ag, ab);
        draw_text(F_M, names[i], S(52), ry + (S(68) - fh) / 2, S(440), 0, sel ? WHITE : GRAY);

        SDL_Color vc = sel ? WHITE : DIM;
        if (!sel) {
            if (i == UEQ_ROW_ENABLE) vc = eq_on ? st.ok : GRAY;
            else if (i == UEQ_ROW_PRESET && eq_on) vc = ACCENT;
            else if (i == UEQ_ROW_SETTINGS_UI && sui_ok) vc = st.accent2;
        }
        draw_text(F_M, vals[i], W - S(52), ry + (S(68) - fh) / 2, S(460), 2, vc);
    }

    draw_footer(TR("上下 选   A 弹出/切换   左右/L2R2 快切   Y 复位平直   B 返回",
                   "Up/Dn Pick   A Open/Toggle   L/R/L2R2 Step   Y Flat   B Back"));
    draw_title_header(TR("全局均衡器 (EQ)", "Global Equalizer (EQ)"),
                      eq_on ? TR("统一 ALSA EQ 生效", "Unified ALSA EQ Active") : TR("直通", "Bypass"));

    if (opt_popup_is_open()) opt_popup_draw();
}

void eq_press(int bt) {
    if (opt_popup_is_open()) {
        int tag = opt_popup_tag();
        int chosen = -1;
        if (opt_popup_press(bt, &chosen) == 1 && chosen >= 0) {
            if (tag == UEQ_POP_TARGET) {
                g_eq_tgt_mode = chosen % 4;
            } else if (tag == UEQ_POP_PRESET) {
                apply_eq_preset_idx(resolve_eq_target(), chosen);
            }
        }
        return;
    }

    switch (bt) {
    case BT_UP:   g_eq_sel = (g_eq_sel + UEQ_ROW_COUNT - 1) % UEQ_ROW_COUNT; break;
    case BT_DOWN: g_eq_sel = (g_eq_sel + 1) % UEQ_ROW_COUNT; break;
    case BT_LEFT:
    case BT_L2:   step_eq_row(g_eq_sel, -1, 0); break;
    case BT_RIGHT:
    case BT_R2:   step_eq_row(g_eq_sel, +1, 0); break;
    case BT_A:    step_eq_row(g_eq_sel, 0, 1); break;
    case BT_Y: {
        BiEqTarget tgt = resolve_eq_target();
        if (bi_common_eq_set_preset(tgt, "flat") == 0) {
            sync_builtin_eq_bypass();
            ui_toast(TR("已重置为平直原声 (Flat)", "Reset EQ to Flat"));
        }
        break;
    }
    case BT_START:
        sonata_open_now_playing_or_resume();
        break;
    case BT_B:
        scr = eq_ret_scr;
        break;
    }
}
