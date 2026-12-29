#include "ui_view.h"
#include "brick_ui.h"

#include <stdio.h>
#include <string.h>

#define PAD_BIT(b) (1u << (unsigned)(b))

static int draw_badge(int x, int y, const char *text, int active) {
    int w = bu_text_width(BU_FONT_XS, text) + 28;
    if (w < 64) w = 64;
    bu_draw_pill(x, y, w, 36,
                 bu_theme_color(active ? BU_COL_CARD_SEL : BU_COL_PILL_BG),
                 bu_theme_color(active ? BU_COL_ACCENT : BU_COL_CARD_BORDER),
                 BU_FONT_XS, text,
                 bu_theme_color(active ? BU_COL_ACCENT : BU_COL_TEXT_SUB));
    return x + w + 10;
}

static int s_sig_known, s_sig_db;

int pad_ui_set_signal(int known, int db) {
    if (!known) db = 0;
    int changed = known != s_sig_known || db != s_sig_db;
    s_sig_known = known;
    s_sig_db = db;
    return changed;
}

const char *pad_ui_mode_label(const PadCfg *cfg) {
    if (!cfg) return "HID";
    if (cfg->mode == PAD_MODE_MEDIA)    return bu_tr("媒体遥控", "Media");
    if (cfg->mode == PAD_MODE_KEYBOARD) return bu_tr("无线键盘", "Keyboard");
    if (cfg->layout == PAD_LAYOUT_DINPUT) return "DirectInput";
    return cfg->layout == PAD_LAYOUT_NINTENDO ? bu_tr("日系手柄", "NS Pad")
                                              : bu_tr("Xbox 手柄", "Xbox Pad");
}

static void draw_btn_cap(int x, int y, int w, int h, int r, const char *label, int on) {
    BuColor bg = bu_theme_color(on ? BU_COL_ACCENT : BU_COL_BG_ALT);
    BuColor bd = bu_theme_color(on ? BU_COL_ACCENT : BU_COL_CARD_BORDER);
    BuColor tc = bu_theme_color(on ? BU_COL_BG : BU_COL_TEXT_SUB);
    bu_fill_round_rect(x, y, w, h, r, bg);
    bu_draw_round_outline(x, y, w, h, r, on ? 2 : 1, bd);
    if (label && label[0]) {
        bu_draw_text_vcenter(BU_FONT_XS, label, x, y, h, w, BU_ALIGN_CENTER, tc);
    }
}

static void draw_round_btn(int cx, int cy, int r, const char *label, int on) {
    BuColor bg = bu_theme_color(on ? BU_COL_ACCENT : BU_COL_BG_ALT);
    BuColor bd = bu_theme_color(on ? BU_COL_ACCENT : BU_COL_CARD_BORDER);
    BuColor tc = bu_theme_color(on ? BU_COL_BG : BU_COL_TEXT);
    bu_fill_circle(cx, cy, r, bg);
    bu_draw_ring(cx, cy, r, on ? 2 : 1, bd);
    if (label && label[0]) {
        bu_draw_text_vcenter(BU_FONT_S, label, cx - r, cy - r, r * 2, r * 2, BU_ALIGN_CENTER, tc);
    }
}

void pad_ui_draw_waiting(const BtHidStatus *st, const PadCfg *cfg, int host_sel) {
    BuColor accent = bu_theme_color(BU_COL_ACCENT);
    BuColor text   = bu_theme_color(BU_COL_TEXT);
    BuColor sub    = bu_theme_color(BU_COL_TEXT_SUB);
    BuColor muted  = bu_theme_color(BU_COL_TEXT_MUTED);
    BuColor card   = bu_theme_color(BU_COL_CARD);
    BuColor border = bu_theme_color(BU_COL_CARD_BORDER);
    BuColor key    = bu_theme_color(BU_COL_PROG_TRACK);

    /* Left: handheld illustration with BT radio waves */
    bu_fill_round_rect(84, 134, 260, 356, 24, card);
    bu_draw_round_outline(84, 134, 260, 356, 24, 2, border);
    bu_fill_round_rect(106, 156, 216, 156, 8, bu_theme_color(BU_COL_CARD_SEL));
    bu_draw_text_vcenter(BU_FONT_L, "BT HID", 106, 156, 156, 216, BU_ALIGN_CENTER, accent);
    bu_fill_rect(136, 372, 82, 26, key);
    bu_fill_rect(164, 344, 26, 82, key);
    bu_fill_circle(276, 354, 13, key);
    bu_fill_circle(304, 384, 13, key);
    bu_fill_circle(248, 384, 13, key);
    bu_fill_circle(276, 414, 13, key);

    /* Radio arcs above handheld */
    if (st->state == BT_HID_PAIRING || st->state == BT_HID_CONNECTING) {
        bu_draw_ring(214, 114, 26, 2, accent);
        bu_draw_ring(214, 114, 44, 2, bu_theme_color(BU_COL_ACCENT_2));
    }

    char name_line[80];
    snprintf(name_line, sizeof(name_line), "%s", cfg->bt_name[0] ? cfg->bt_name : "BrickGamepad");
    bu_draw_text(BU_FONT_M, name_line, 84, 512, 260, BU_ALIGN_CENTER, text);
    bu_draw_text(BU_FONT_XS, pad_ui_mode_label(cfg), 84, 550, 260, BU_ALIGN_CENTER, accent);

    /* Right: status header + pairing steps or saved host list */
    int rx = 394, rw = 582;
    const char *headline =
        st->state == BT_HID_FAILED     ? bu_tr("蓝牙手柄没有启动", "Gamepad mode failed") :
        st->state == BT_HID_STARTING   ? bu_tr("正在切换蓝牙为手柄模式…", "Switching Bluetooth to HID...") :
        st->state == BT_HID_CONNECTING ? bu_tr("正在回连主机…", "Reconnecting to host...") :
        st->state == BT_HID_PAIRING    ? bu_tr("正在广播，等待主机配对", "Discoverable: ready to pair") :
                                         bu_tr("等待主机连接", "Waiting for a host");
    bu_draw_text(BU_FONT_XL, headline, rx, 108, rw, BU_ALIGN_LEFT, text);

    if (st->state == BT_HID_FAILED) {
        char err[200];
        snprintf(err, sizeof(err),
                 bu_lang_get() == BU_LANG_ZH
                     ? "蓝牙 HID 初始化失败（代码 %d）。请确认系统蓝牙可用后按 A 重试。"
                     : "Bluetooth HID setup failed (code %d). Check Bluetooth and press A to retry.",
                 st->error_code);
        bu_draw_text_wrap(BU_FONT_M, err, rx, 190, rw, 220, BU_ALIGN_LEFT, sub);
        return;
    }

    if (st->discoverable && st->discoverable_left_s > 0) {
        char pmsg[96];
        snprintf(pmsg, sizeof(pmsg),
                 bu_lang_get() == BU_LANG_ZH
                     ? "可在电脑 / 手机蓝牙设置搜索「%s」（剩余 %d 秒）"
                     : "Search \"%s\" in Bluetooth settings (%ds left)",
                 name_line, st->discoverable_left_s);
        bu_draw_text(BU_FONT_S, pmsg, rx, 166, rw, BU_ALIGN_LEFT, accent);
    } else {
        bu_draw_text(BU_FONT_S,
                     bu_tr("按 X 开启 180 秒配对广播，或在下方选择已配对主机回连",
                           "Press X to advertise (180s) or pick a paired host below"),
                     rx, 166, rw, BU_ALIGN_LEFT, sub);
    }

    if (st->paired_count > 0) {
        const char *head = bu_tr("已配对主机（A 回连 · Y 遗忘）", "Paired Hosts (A Connect / Y Forget)");
        char pos[160];
        if (st->paired_count > 5) {
            snprintf(pos, sizeof(pos), "%s  %d/%d", head, host_sel + 1, st->paired_count);
            head = pos;
        }
        bu_draw_text(BU_FONT_XS, head, rx, 224, rw, BU_ALIGN_LEFT, muted);
        int first = host_sel > 4 ? host_sel - 4 : 0;          /* the list scrolls, 5 rows fit */
        int last = st->paired_count > first + 5 ? first + 5 : st->paired_count;
        for (int i = first; i < last; i++) {
            int ry = 262 + (i - first) * 76;
            int sel = (i == host_sel);
            bu_fill_round_rect(rx, ry, rw, 66, 12,
                               bu_theme_color(sel ? BU_COL_CARD_SEL : BU_COL_CARD));
            bu_draw_round_outline(rx, ry, rw, 66, 12, sel ? 2 : 1,
                                  bu_theme_color(sel ? BU_COL_FOCUS_RING : BU_COL_CARD_BORDER));
            bu_draw_text_vcenter(BU_FONT_M, st->paired[i].name, rx + 20, ry + 4, 34, rw - 40,
                                 BU_ALIGN_LEFT, sel ? accent : text);
            bu_draw_text_vcenter(BU_FONT_XS, st->paired[i].mac, rx + 20, ry + 36, 26, rw - 40,
                                 BU_ALIGN_LEFT, muted);
        }
        return;
    }

    const char *const steps[3][2] = {
        { bu_tr("按 X 开启蓝牙配对广播", "Press X to open pairing"),
          bu_tr("蓝牙标识为游戏手柄（Class 0x002508）", "Advertises as a standard BT Gamepad") },
        { bu_tr("在电脑 / 手机 / 安卓设备上连接", "Connect from PC / Phone / Android"),
          bu_tr("选择「BrickGamepad」，免驱即插即用", "Pick \"BrickGamepad\", driver-free") },
        { bu_tr("开始游戏或切换遥控模式", "Play or switch control mode"),
          bu_tr("长按 MENU 打开菜单 · 短按电源键息屏省电", "Hold MENU for menu; short Power blanks screen") },
    };
    for (int i = 0; i < 3; i++) {
        int sy = 250 + i * 108;
        char num[2] = { (char)('1' + i), 0 };
        bu_draw_ring(rx + 22, sy + 28, 22, 2, accent);
        bu_draw_text_vcenter(BU_FONT_S, num, rx, sy + 6, 44, 44, BU_ALIGN_CENTER, accent);
        bu_draw_text(BU_FONT_M, steps[i][0], rx + 62, sy, rw - 62, BU_ALIGN_LEFT, text);
        bu_draw_text(BU_FONT_XS, steps[i][1], rx + 62, sy + 38, rw - 62, BU_ALIGN_LEFT, sub);
    }
}

static int help_item_active(PadMode mode, int idx, uint32_t m) {
    if (mode == PAD_MODE_MEDIA) {
        switch (idx) {
        case 0: return (m & PAD_BIT(BP_BTN_A)) != 0;
        case 1: return (m & (PAD_BIT(BP_BTN_L1) | PAD_BIT(BP_BTN_R1))) != 0;
        case 2: return (m & (PAD_BIT(BP_BTN_L2) | PAD_BIT(BP_BTN_R2))) != 0;
        case 3: return (m & (PAD_BIT(BP_BTN_UP) | PAD_BIT(BP_BTN_DOWN))) != 0;
        case 4: return (m & (PAD_BIT(BP_BTN_LEFT) | PAD_BIT(BP_BTN_RIGHT))) != 0;
        case 5: return (m & PAD_BIT(BP_BTN_X)) != 0;
        case 6: return (m & PAD_BIT(BP_BTN_Y)) != 0;
        case 7: return (m & PAD_BIT(BP_BTN_B)) != 0;
        case 8: return (m & PAD_BIT(BP_BTN_SELECT)) != 0;
        case 9: return (m & PAD_BIT(BP_BTN_START)) != 0;
        default: return 0;
        }
    }
    if (mode == PAD_MODE_KEYBOARD) {
        switch (idx) {
        case 0: return (m & (PAD_BIT(BP_BTN_UP) | PAD_BIT(BP_BTN_DOWN) |
                             PAD_BIT(BP_BTN_LEFT) | PAD_BIT(BP_BTN_RIGHT))) != 0;
        case 1: return (m & PAD_BIT(BP_BTN_A)) != 0;
        case 2: return (m & PAD_BIT(BP_BTN_B)) != 0;
        case 3: return (m & PAD_BIT(BP_BTN_X)) != 0;
        case 4: return (m & PAD_BIT(BP_BTN_Y)) != 0;
        case 5: return (m & (PAD_BIT(BP_BTN_L1) | PAD_BIT(BP_BTN_R1))) != 0;
        case 6: return (m & (PAD_BIT(BP_BTN_L2) | PAD_BIT(BP_BTN_R2))) != 0;
        case 7: return (m & PAD_BIT(BP_BTN_SELECT)) != 0;
        case 8: return (m & PAD_BIT(BP_BTN_START)) != 0;
        case 9: return (m & (PAD_BIT(BP_BTN_F1) | PAD_BIT(BP_BTN_F2))) != 0;
        default: return 0;
        }
    }
    return 0;
}

static void draw_gamepad_visual(const PadCfg *cfg, const PadRawState *raw) {
    uint32_t m = raw->btn_mask;
    int lstick = pad_mapper_is_lstick_active(cfg, raw->fn_on);
    int xbox = (cfg->layout == PAD_LAYOUT_XBOX);

    /* Main handheld body card */
    int bx = 132, by = 186, bw = 760, bh = 468;
    bu_fill_round_rect(bx, by, bw, bh, 28, bu_theme_color(BU_COL_CARD));
    bu_draw_round_outline(bx, by, bw, bh, 28, 2, bu_theme_color(BU_COL_CARD_BORDER));

    /* Shoulder keys along top edge */
    draw_btn_cap(bx + 36,  by + 20, 124, 44, 12, xbox ? "LB (L1)" : "L1", (m & PAD_BIT(BP_BTN_L1)) != 0);
    draw_btn_cap(bx + 172, by + 20, 124, 44, 12, xbox ? "LT (L2)" : "L2", (m & PAD_BIT(BP_BTN_L2)) != 0);
    draw_btn_cap(bx + bw - 296, by + 20, 124, 44, 12, xbox ? "RT (R2)" : "R2", (m & PAD_BIT(BP_BTN_R2)) != 0);
    draw_btn_cap(bx + bw - 160, by + 20, 124, 44, 12, xbox ? "RB (R1)" : "R1", (m & PAD_BIT(BP_BTN_R1)) != 0);

    /* Left: D-Pad / Virtual Left Stick */
    int dcx = bx + 178, dcy = by + 226;
    bu_draw_ring(dcx, dcy, 96, 1, bu_theme_color(BU_COL_CARD_BORDER));
    draw_btn_cap(dcx - 28, dcy - 82, 56, 54, 10, "↑", (m & PAD_BIT(BP_BTN_UP)) != 0);
    draw_btn_cap(dcx - 28, dcy + 28, 56, 54, 10, "↓", (m & PAD_BIT(BP_BTN_DOWN)) != 0);
    draw_btn_cap(dcx - 82, dcy - 28, 54, 56, 10, "←", (m & PAD_BIT(BP_BTN_LEFT)) != 0);
    draw_btn_cap(dcx + 28, dcy - 28, 54, 56, 10, "→", (m & PAD_BIT(BP_BTN_RIGHT)) != 0);
    bu_fill_round_rect(dcx - 26, dcy - 26, 52, 52, 8, bu_theme_color(BU_COL_BG_ALT));
    bu_draw_text_vcenter(BU_FONT_XS, lstick ? "LS" : "DP", dcx - 26, dcy - 26, 52, 52, BU_ALIGN_CENTER,
                         bu_theme_color(lstick ? BU_COL_ACCENT : BU_COL_TEXT_MUTED));

    /* Right: ABXY diamond showing logical output label */
    int acx = bx + bw - 178, acy = by + 226;
    bu_draw_ring(acx, acy, 96, 1, bu_theme_color(BU_COL_CARD_BORDER));
    draw_round_btn(acx,      acy - 58, 30, xbox ? "Y" : "X", (m & PAD_BIT(BP_BTN_X)) != 0);
    draw_round_btn(acx + 58, acy,      30, xbox ? "B" : "A", (m & PAD_BIT(BP_BTN_A)) != 0);
    draw_round_btn(acx,      acy + 58, 30, xbox ? "A" : "B", (m & PAD_BIT(BP_BTN_B)) != 0);
    draw_round_btn(acx - 58, acy,      30, xbox ? "X" : "Y", (m & PAD_BIT(BP_BTN_Y)) != 0);

    /* Center: SELECT / MENU(Home) / START + F1(L3) / F2(R3) + FN switch status */
    int midx = bx + bw / 2;
    draw_btn_cap(midx - 108, by + 160, 96, 42, 12, "SEL",  (m & PAD_BIT(BP_BTN_SELECT)) != 0);
    draw_btn_cap(midx + 12,  by + 160, 96, 42, 12, "STR",  (m & PAD_BIT(BP_BTN_START)) != 0);
    draw_btn_cap(midx - 62,  by + 220, 124, 44, 14, "HOME", (m & PAD_BIT(BP_BTN_MENU)) != 0);

    draw_btn_cap(midx - 108, by + 292, 96, 40, 10, "F1/L3", (m & PAD_BIT(BP_BTN_F1)) != 0);
    draw_btn_cap(midx + 12,  by + 292, 96, 40, 10, "F2/R3", (m & PAD_BIT(BP_BTN_F2)) != 0);

    /* Bottom info line inside body */
    const char *fn_txt = raw->fn_on
        ? (lstick ? bu_tr("FN 开 · 十字键当前为左摇杆", "FN ON: D-Pad acts as Left Stick")
                  : bu_tr("FN 拨杆已开启", "FN switch ON"))
        : bu_tr("长按 MENU (0.8s) 或 MENU+START 打开菜单", "Hold MENU (0.8s) or MENU+START for menu");
    bu_draw_text(BU_FONT_XS, fn_txt, bx + 24, by + bh - 54, bw - 48, BU_ALIGN_CENTER,
                 bu_theme_color(raw->fn_on ? BU_COL_ACCENT : BU_COL_TEXT_SUB));
}

static void draw_remote_cards(const PadCfg *cfg, const PadRawState *raw) {
    BuColor accent = bu_theme_color(BU_COL_ACCENT);
    BuColor text   = bu_theme_color(BU_COL_TEXT);
    int n = 0;
    const PadHelpItem *h = pad_mapper_help(cfg->mode, cfg->layout, &n);
    for (int i = 0; i < n; i++) {
        int col = i < (n + 1) / 2 ? 0 : 1;
        int row = i % ((n + 1) / 2);
        int x = col == 0 ? 48 : 524;
        int y = 196 + row * 94;
        int active = help_item_active(cfg->mode, i, raw->btn_mask);
        bu_fill_round_rect(x, y, 452, 78, 14,
                           bu_theme_color(active ? BU_COL_CARD_SEL : BU_COL_CARD));
        bu_draw_round_outline(x, y, 452, 78, 14, active ? 2 : 1,
                              bu_theme_color(active ? BU_COL_ACCENT : BU_COL_CARD_BORDER));
        bu_draw_text_vcenter(BU_FONT_M, h[i].btn, x + 22, y, 78, 134, BU_ALIGN_LEFT, accent);
        bu_draw_text_vcenter(BU_FONT_M, bu_tr(h[i].zh, h[i].en), x + 160, y, 78, 272,
                             BU_ALIGN_LEFT, active ? accent : text);
    }
}

void pad_ui_draw_connected(const BtHidStatus *st, const PadCfg *cfg,
                           const PadRawState *raw, int hold_locked) {
    BuColor text = bu_theme_color(BU_COL_TEXT);
    BuColor sub  = bu_theme_color(BU_COL_TEXT_SUB);

    char head[128];
    const char *hname = st->host_name[0] ? st->host_name : (st->host_mac[0] ? st->host_mac : bu_tr("蓝牙主机", "Host"));
    snprintf(head, sizeof(head),
             bu_lang_get() == BU_LANG_ZH ? "已连接 · %s" : "Connected: %s", hname);
    bu_draw_text(BU_FONT_L, head, 48, 86, 580, BU_ALIGN_LEFT, text);

    char tx_txt[64];
    int tl = snprintf(tx_txt, sizeof(tx_txt),
                      bu_lang_get() == BU_LANG_ZH ? "报文 %u" : "TX %u", (unsigned)st->tx_reports);
    /* 0 means "within the preferred range", which covers most distances: say nothing then */
    if (s_sig_known && s_sig_db < 0) {
        snprintf(tx_txt + tl, sizeof(tx_txt) - (size_t)tl,
                 bu_lang_get() == BU_LANG_ZH ? "   信号偏弱 %d dB" : "   Weak signal %d dB", s_sig_db);
    }
    bu_draw_text(BU_FONT_XS, tx_txt, 640, 96, 336, BU_ALIGN_RIGHT, sub);

    /* Status pills */
    int px = 48, py = 136;
    px = draw_badge(px, py, pad_ui_mode_label(cfg), 1);
    if (cfg->mode == PAD_MODE_GAMEPAD) {
        int ls = pad_mapper_is_lstick_active(cfg, raw->fn_on);
        px = draw_badge(px, py, ls ? bu_tr("左摇杆", "L-Stick") : bu_tr("十字键", "D-Pad"), ls);
    } else {
        px = draw_badge(px, py, cfg->mode == PAD_MODE_KEYBOARD ? "6KRO" : "HID Consumer", 0);
    }
    if (hold_locked) {
        (void)draw_badge(px, py, bu_tr("按键已锁定 (FN)", "HOLD LOCKED"), 1);
    }

    if (cfg->mode == PAD_MODE_GAMEPAD) {
        draw_gamepad_visual(cfg, raw);
    } else {
        draw_remote_cards(cfg, raw);
    }
}
