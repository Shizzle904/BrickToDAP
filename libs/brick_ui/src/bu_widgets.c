#define _POSIX_C_SOURCE 200809L

#include "bu_internal.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static char        g_toast_msg[256] = "";
static BuToastTone g_toast_tone = BU_TOAST_INFO;
static uint32_t    g_toast_start_ms = 0;
static uint32_t    g_toast_end_ms = 0;

/* ---------------- Topbar style helpers ---------------- */

static void topbar_date_str(char *out, size_t n) {
    time_t t = time(NULL);
    struct tm tmv;
    localtime_r(&t, &tmv);
    static const char *WD_ZH[7] = { "周日", "周一", "周二", "周三", "周四", "周五", "周六" };
    static const char *WD_EN[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    static const char *MO_EN[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                     "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    int wd = (tmv.tm_wday >= 0 && tmv.tm_wday < 7) ? tmv.tm_wday : 0;
    int mo = (tmv.tm_mon >= 0 && tmv.tm_mon < 12) ? tmv.tm_mon : 0;
    if (bu_lang_get() == BU_LANG_EN) snprintf(out, n, "%s %d %s", WD_EN[wd], tmv.tm_mday, MO_EN[mo]);
    else snprintf(out, n, "%d月%d日 %s", mo + 1, tmv.tm_mday, WD_ZH[wd]);
}

static BuColor col_alpha(BuColor c, uint8_t a) { c.a = a; return c; }

/* powertuner_daemon switched the charger off on purpose: say so, or it reads as a fault. */
static const char *charge_hold_tag(void) {
    return access("/tmp/brick_charge_hold", F_OK) == 0 ? bu_tr("护电 ", "Hold ") : "";
}

/* Battery glyph: outline + fill + nub; returns drawn width */
static int topbar_battery_icon(int x, int y, int w, int h, const BuTopbarModel *m, const BuTheme *th) {
    BuColor fg = th->colors[BU_COL_TEXT_SUB];
    BuColor fill = (m->bat_pct <= 15 && !m->charging) ? th->colors[BU_COL_DANGER]
                 : (m->charging ? th->colors[BU_COL_OK] : th->colors[BU_COL_TEXT]);
    bu_draw_round_outline(x, y, w, h, 3, 2, fg);
    bu_fill_rect(x + w, y + h / 3, 3, h / 3, fg);
    int pct = m->bat_pct < 0 ? 0 : (m->bat_pct > 100 ? 100 : m->bat_pct);
    int fw = (w - 6) * pct / 100;
    if (fw > 0) bu_fill_round_rect(x + 3, y + 3, fw, h - 6, 1, fill);
    return w + 3;
}

/* Wi-Fi glyph as three rising bars */
static int topbar_signal_icon(int x, int y, int h, int up, const BuTheme *th) {
    BuColor on = th->colors[BU_COL_TEXT], off = th->colors[BU_COL_TEXT_MUTED];
    for (int i = 0; i < 3; i++) {
        int bh = h * (i + 1) / 3;
        bu_fill_round_rect(x + i * 7, y + h - bh, 5, bh, 1, up ? on : col_alpha(off, 120));
    }
    return 3 * 7;
}

static void topbar_fill_bg(const BuTheme *th, int h) {
    SDL_Texture *bg_tex = bu_theme_asset_texture(BU_ASSET_TOPBAR_BG);
    if (bg_tex) bu_draw_nine_slice(bg_tex, 0, 0, BU_SCREEN_W, h, NULL, 255);
    else bu_fill_rect(0, 0, BU_SCREEN_W, h, th->colors[BU_COL_BAR]);
}

/* Right-to-left status cluster shared by icons/text styles; returns new right edge */
static int topbar_status_glyphs(int xr, int h, const BuTopbarModel *m, const BuTheme *th, int with_pct) {
    char bat_s[24];
    snprintf(bat_s, sizeof(bat_s), "%s%d%%", charge_hold_tag(), m->bat_pct);
    if (with_pct) {
        int tw = bu_text_width(BU_FONT_XS, bat_s);
        xr -= tw;
        bu_draw_text_vcenter(BU_FONT_XS, bat_s, xr, 0, h, tw + 4, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);
        xr -= 8;
    }
    xr -= 33;
    topbar_battery_icon(xr, (h - 16) / 2, 30, 16, m, th);
    xr -= 16;
    if (m->bt_connected) {
        const char *bl = (m->bt_codec && m->bt_codec[0]) ? m->bt_codec : "BT";
        int bw = bu_text_width(BU_FONT_XS, bl);
        xr -= bw;
        bu_draw_text_vcenter(BU_FONT_XS, bl, xr, 0, h, bw + 4, BU_ALIGN_LEFT, th->colors[BU_COL_ACCENT]);
        xr -= 14;
    } else if (m->route_label && m->route_label[0]) {
        int rw = bu_text_width(BU_FONT_XS, m->route_label);
        xr -= rw;
        bu_draw_text_vcenter(BU_FONT_XS, m->route_label, xr, 0, h, rw + 4, BU_ALIGN_LEFT,
                             th->colors[BU_COL_ACCENT]);
        xr -= 14;
    }
    xr -= 21;
    topbar_signal_icon(xr, (h - 16) / 2, 16, m->wifi_up, th);
    xr -= 12;
    if (m->tailscale_up) {
        int tw = bu_text_width(BU_FONT_XS, "TS");
        xr -= tw;
        bu_draw_text_vcenter(BU_FONT_XS, "TS", xr, 0, h, tw + 4, BU_ALIGN_LEFT, th->colors[BU_COL_OK]);
        xr -= 12;
    }
    if (m->hold_active) {
        const char *hl = bu_tr("锁键", "HOLD");
        int hw = bu_text_width(BU_FONT_XS, hl) + 16;
        xr -= hw;
        bu_draw_pill(xr, (h - 28) / 2, hw, 28, th->colors[BU_COL_WARN], th->colors[BU_COL_WARN],
                     BU_FONT_XS, hl, th->colors[BU_COL_BG]);
        xr -= 10;
    }
    return xr;
}

static void topbar_icons(const BuTopbarModel *m, const BuTheme *th, int h, int pad) {
    topbar_fill_bg(th, h);
    bu_fill_rect(0, h - 1, BU_SCREEN_W, 1, th->colors[BU_COL_CARD_BORDER]);
    if (!m) return;
    int x = pad;
    if (m->clock_str && m->clock_str[0]) {
        int cw = bu_draw_text_vcenter(BU_FONT_L, m->clock_str, x, 0, h, 200, BU_ALIGN_LEFT,
                                      th->colors[BU_COL_TEXT]);
        x += cw + 16;
    }
    char ds[48];
    topbar_date_str(ds, sizeof(ds));
    bu_draw_text_vcenter(BU_FONT_S, ds, x, 0, h, 260, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);
    (void)topbar_status_glyphs(BU_SCREEN_W - pad, h, m, th, 1);
}

static void topbar_text(const BuTopbarModel *m, const BuTheme *th, int h, int pad) {
    bu_fill_rect(0, 0, BU_SCREEN_W, h, th->colors[BU_COL_BG]);
    bu_fill_rect(pad, h - 3, BU_SCREEN_W - 2 * pad, 2, th->colors[BU_COL_TEXT]);
    if (!m) return;
    char ds[64];
    topbar_date_str(ds, sizeof(ds));
    char left[160];
    snprintf(left, sizeof(left), "%s  ·  %s", (m->title && m->title[0]) ? m->title : "BrickToDAP", ds);
    bu_draw_text_vcenter(BU_FONT_S, left, pad, 0, h - 2, 520, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);
    int xr = BU_SCREEN_W - pad;
    if (m->clock_str && m->clock_str[0]) {
        int cw = bu_text_width(BU_FONT_L, m->clock_str);
        xr -= cw;
        bu_draw_text_vcenter(BU_FONT_L, m->clock_str, xr, 0, h - 2, cw + 4, BU_ALIGN_LEFT,
                             th->colors[BU_COL_TEXT]);
        xr -= 22;
    }
    (void)topbar_status_glyphs(xr, h - 2, m, th, 1);
}

static void topbar_island(const BuTopbarModel *m, const BuTheme *th, int h, int pad) {
    if (!m) return;
    int playing = (m->now_state == 1 || m->now_state == 2) && m->now_title && m->now_title[0];
    int cap_h = 44, cap_y = (h - cap_h) / 2;
    int cap_w = playing ? 520 : 240;
    int cap_x = (BU_SCREEN_W - cap_w) / 2;
    bu_fill_round_rect(cap_x, cap_y, cap_w, cap_h, cap_h / 2, th->colors[BU_COL_BAR]);
    bu_draw_round_outline(cap_x, cap_y, cap_w, cap_h, cap_h / 2, 1, th->colors[BU_COL_CARD_BORDER]);
    if (playing) {
        static const int EQ[4] = { 10, 20, 14, 24 };
        for (int i = 0; i < 4; i++) {
            int bh = (m->now_state == 1) ? EQ[i] : 6;
            bu_fill_round_rect(cap_x + 22 + i * 8, cap_y + (cap_h + 24) / 2 - bh, 5, bh, 2,
                               th->colors[BU_COL_ACCENT]);
        }
        bu_draw_text_vcenter(BU_FONT_S, m->now_title, cap_x + 66, cap_y, cap_h, cap_w - 66 - 100,
                             BU_ALIGN_LEFT, th->colors[BU_COL_TEXT]);
        if (m->clock_str) {
            bu_draw_text_vcenter(BU_FONT_MONO, m->clock_str, cap_x + cap_w - 96, cap_y, cap_h, 76,
                                 BU_ALIGN_RIGHT, th->colors[BU_COL_TEXT_SUB]);
        }
    } else if (m->clock_str) {
        bu_draw_text_vcenter(BU_FONT_M, m->clock_str, cap_x, cap_y, cap_h, cap_w, BU_ALIGN_CENTER,
                             th->colors[BU_COL_TEXT]);
    }
    char ds[48];
    topbar_date_str(ds, sizeof(ds));
    bu_draw_text_vcenter(BU_FONT_XS, ds, pad, 0, h, cap_x - pad - 12, BU_ALIGN_LEFT,
                         th->colors[BU_COL_TEXT_SUB]);
    (void)topbar_status_glyphs(BU_SCREEN_W - pad, h, m, th, 1);
}

static void topbar_counter(const BuTopbarModel *m, const BuTheme *th, int h, int pad) {
    topbar_fill_bg(th, h);
    bu_fill_rect(0, h - 2, BU_SCREEN_W, 2, th->colors[BU_COL_CARD_BORDER]);
    if (!m) return;
    int x = pad;
    const char *clk = (m->clock_str && m->clock_str[0]) ? m->clock_str : "--:--";
    int box_h = 38, box_y = (h - box_h) / 2;
    for (const char *p = clk; *p; p++) {
        char d[2] = { *p, '\0' };
        if (*p == ':') {
            bu_fill_circle(x + 5, box_y + 12, 3, th->colors[BU_COL_ACCENT]);
            bu_fill_circle(x + 5, box_y + box_h - 12, 3, th->colors[BU_COL_ACCENT]);
            x += 12;
            continue;
        }
        bu_fill_round_rect(x, box_y, 28, box_h, 4, th->colors[BU_COL_PILL_BG]);
        bu_fill_rect(x + 2, box_y + box_h / 2, 24, 1, col_alpha(th->colors[BU_COL_BG], 160));
        bu_draw_text_vcenter(BU_FONT_MONO, d, x, box_y, box_h, 28, BU_ALIGN_CENTER, th->colors[BU_COL_ACCENT]);
        x += 32;
    }
    char ds[48];
    topbar_date_str(ds, sizeof(ds));
    bu_draw_text_vcenter(BU_FONT_S, ds, x + 14, 0, h, 240, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);

    /* Right: 5-segment battery, then indicator lamps */
    int xr = BU_SCREEN_W - pad;
    int segs = (m->bat_pct + 19) / 20;
    if (segs > 5) segs = 5;
    if (segs < 0) segs = 0;
    xr -= 5 * 10 + 6;
    bu_draw_round_outline(xr - 3, (h - 22) / 2, 5 * 10 + 6, 22, 3, 2, th->colors[BU_COL_TEXT_SUB]);
    for (int i = 0; i < 5; i++) {
        BuColor c = (i < segs) ? ((m->bat_pct <= 15 && !m->charging) ? th->colors[BU_COL_DANGER]
                                  : (m->charging ? th->colors[BU_COL_OK] : th->colors[BU_COL_ACCENT]))
                               : col_alpha(th->colors[BU_COL_TEXT_MUTED], 70);
        bu_fill_rect(xr + 1 + i * 10, (h - 22) / 2 + 5, 7, 12, c);
    }
    xr -= 22;
    struct { const char *lbl; int on; } lamps[3] = {
        { "WIFI", m->wifi_up },
        { (m->bt_connected && m->bt_codec && m->bt_codec[0]) ? m->bt_codec : "BT", m->bt_connected },
        { (m->route_label && m->route_label[0]) ? m->route_label : "OUT", 1 }
    };
    for (int i = 2; i >= 0; i--) {
        int tw = bu_text_width(BU_FONT_XS, lamps[i].lbl);
        xr -= tw;
        bu_draw_text_vcenter(BU_FONT_XS, lamps[i].lbl, xr, 0, h, tw + 4, BU_ALIGN_LEFT,
                             lamps[i].on ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_MUTED]);
        xr -= 14;
        bu_fill_circle(xr + 4, h / 2, 5, lamps[i].on ? th->colors[BU_COL_OK]
                                                    : col_alpha(th->colors[BU_COL_TEXT_MUTED], 90));
        xr -= 18;
    }
    if (m->hold_active) {
        const char *hl = bu_tr("锁键", "HOLD");
        int hw = bu_text_width(BU_FONT_XS, hl) + 16;
        xr -= hw;
        bu_draw_pill(xr, (h - 28) / 2, hw, 28, th->colors[BU_COL_WARN], th->colors[BU_COL_WARN],
                     BU_FONT_XS, hl, th->colors[BU_COL_BG]);
    }
}

void bu_draw_topbar(const BuTopbarModel *m) {
    const BuTheme *th = bu_theme_get_active();
    int h = th->layout.topbar_h > 0 ? th->layout.topbar_h : 64;
    int pad = th->layout.pad_x > 0 ? th->layout.pad_x : 28;

    switch (th->layout.topbar_style) {
    case BU_TOPBAR_ICONS:   topbar_icons(m, th, h, pad);   return;
    case BU_TOPBAR_TEXT:    topbar_text(m, th, h, pad);    return;
    case BU_TOPBAR_ISLAND:  topbar_island(m, th, h, pad);  return;
    case BU_TOPBAR_COUNTER: topbar_counter(m, th, h, pad); return;
    default: break;
    }

    SDL_Texture *bg_tex = bu_theme_asset_texture(BU_ASSET_TOPBAR_BG);
    if (bg_tex) {
        bu_draw_nine_slice(bg_tex, 0, 0, BU_SCREEN_W, h, NULL, 255);
    } else {
        bu_fill_rect(0, 0, BU_SCREEN_W, h, th->colors[BU_COL_BAR]);
    }
    bu_fill_rect(0, h - 1, BU_SCREEN_W, 1, th->colors[BU_COL_CARD_BORDER]);

    if (!m) return;
    int x_left = pad;
    if (m->title && m->title[0]) {
        int tw = bu_draw_text_vcenter(BU_FONT_M, m->title, x_left, 0, h, 360,
                                      BU_ALIGN_LEFT, th->colors[BU_COL_TEXT]);
        x_left += tw + 14;
    }
    if (m->subtitle && m->subtitle[0]) {
        bu_draw_text_vcenter(BU_FONT_S, m->subtitle, x_left, 0, h, 240,
                             BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);
    }

    /* Right-aligned status capsules, dynamically centered via TTF_FontHeight */
    int xr = BU_SCREEN_W - pad;
    int pill_h = bu_font_height(BU_FONT_XS) + 8;
    if (pill_h < 28) pill_h = 28;
    int pill_y = (h - pill_h) / 2;

    if (m->clock_str && m->clock_str[0]) {
        int cw = bu_text_width(BU_FONT_MONO, m->clock_str) + 12;
        xr -= cw;
        bu_draw_text_vcenter(BU_FONT_MONO, m->clock_str, xr, 0, h, cw,
                             BU_ALIGN_RIGHT, th->colors[BU_COL_TEXT]);
        xr -= 10;
    }

    char bat_s[24];
    snprintf(bat_s, sizeof(bat_s), "%s%s%d%%", charge_hold_tag(), m->charging ? "+" : "", m->bat_pct);
    int bw = bu_text_width(BU_FONT_XS, bat_s) + 22;
    xr -= bw;
    BuColor bcol = (m->bat_pct <= 15 && !m->charging) ? th->colors[BU_COL_DANGER]
                 : (m->charging ? th->colors[BU_COL_OK] : th->colors[BU_COL_TEXT]);
    bu_draw_pill(xr, pill_y, bw, pill_h, th->colors[BU_COL_PILL_BG],
                 th->colors[BU_COL_CARD_BORDER], BU_FONT_XS, bat_s, bcol);
    xr -= 8;

    if (m->route_label && m->route_label[0]) {
        int rw = bu_text_width(BU_FONT_XS, m->route_label) + 22;
        xr -= rw;
        bu_draw_pill(xr, pill_y, rw, pill_h, th->colors[BU_COL_PILL_BG],
                     th->colors[BU_COL_ACCENT], BU_FONT_XS, m->route_label,
                     th->colors[BU_COL_ACCENT]);
        xr -= 8;
    }

    if (m->bt_connected) {
        const char *blbl = (m->bt_codec && m->bt_codec[0]) ? m->bt_codec : "BT";
        int btw = bu_text_width(BU_FONT_XS, blbl) + 20;
        xr -= btw;
        bu_draw_pill(xr, pill_y, btw, pill_h, th->colors[BU_COL_PILL_BG],
                     th->colors[BU_COL_ACCENT_2], BU_FONT_XS, blbl,
                     th->colors[BU_COL_ACCENT_2]);
        xr -= 8;
    }

    const char *wlbl = m->wifi_up ? "Wi-Fi" : bu_tr("未连网", "NoWiFi");
    int ww = bu_text_width(BU_FONT_XS, wlbl) + 18;
    xr -= ww;
    bu_draw_pill(xr, pill_y, ww, pill_h, th->colors[BU_COL_PILL_BG],
                 th->colors[BU_COL_CARD_BORDER], BU_FONT_XS, wlbl,
                 m->wifi_up ? th->colors[BU_COL_OK] : th->colors[BU_COL_TEXT_MUTED]);
    xr -= 8;

    if (m->tailscale_up) {
        int tw = bu_text_width(BU_FONT_XS, "TS") + 16;
        xr -= tw;
        bu_draw_pill(xr, pill_y, tw, pill_h, th->colors[BU_COL_PILL_BG],
                     th->colors[BU_COL_OK], BU_FONT_XS, "TS", th->colors[BU_COL_OK]);
        xr -= 8;
    }

    if (m->hold_active) {
        const char *hlbl = bu_tr("锁键", "HOLD");
        int hw = bu_text_width(BU_FONT_XS, hlbl) + 18;
        xr -= hw;
        bu_draw_pill(xr, pill_y, hw, pill_h, th->colors[BU_COL_WARN],
                     th->colors[BU_COL_WARN], BU_FONT_XS, hlbl, th->colors[BU_COL_BG]);
    }
}

void bu_draw_bottombar(const BuHintItem *hints, int count) {
    const BuTheme *th = bu_theme_get_active();
    int h = th->layout.bottombar_h > 0 ? th->layout.bottombar_h : 48;
    int y = BU_SCREEN_H - h;
    int pad = th->layout.pad_x > 0 ? th->layout.pad_x : 28;

    SDL_Texture *bg_tex = bu_theme_asset_texture(BU_ASSET_BOTTOMBAR_BG);
    if (bg_tex) {
        bu_draw_nine_slice(bg_tex, 0, y, BU_SCREEN_W, h, NULL, 255);
    } else {
        bu_fill_rect(0, y, BU_SCREEN_W, h, th->colors[BU_COL_BAR]);
    }
    bu_fill_rect(0, y, BU_SCREEN_W, 1, th->colors[BU_COL_CARD_BORDER]);

    if (!hints || count <= 0) return;
    int x = pad;
    int kh = bu_font_height(BU_FONT_XS) + 4;
    int ky = y + (h - kh) / 2;

    for (int i = 0; i < count; i++) {
        if (!hints[i].key_label || !hints[i].action_label) continue;
        int kw = bu_text_width(BU_FONT_XS, hints[i].key_label) + 18;
        int aw = bu_text_width(BU_FONT_XS, hints[i].action_label);
        if (x + kw + aw + 24 > BU_SCREEN_W - pad) break;
        bu_draw_pill(x, ky, kw, kh, th->colors[BU_COL_PILL_BG],
                     th->colors[BU_COL_CARD_BORDER], BU_FONT_XS,
                     hints[i].key_label, th->colors[BU_COL_ACCENT]);
        x += kw + 8;
        bu_draw_text_vcenter(BU_FONT_XS, hints[i].action_label, x, y, h, aw + 8,
                             BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);
        x += aw + 22;
    }
}

void bu_toast_show(const char *msg, BuToastTone tone, uint32_t duration_ms) {
    if (!msg) return;
    snprintf(g_toast_msg, sizeof(g_toast_msg), "%s", msg);
    g_toast_tone = tone;
    g_toast_start_ms = bp_now_ms();
    g_toast_end_ms = g_toast_start_ms + (duration_ms > 0 ? duration_ms : 1800u);
}

int bu_toast_is_active(uint32_t now_ms) {
    if (!g_toast_msg[0]) return 0;
    if ((int32_t)(now_ms - g_toast_end_ms) >= 0) return 0;
    return 1;
}

void bu_toast_render(uint32_t now_ms) {
    bu_gfx_draw_dim_overlay_once();
    if (!g_toast_msg[0] || (int32_t)(now_ms - g_toast_end_ms) >= 0) {
        g_toast_msg[0] = '\0';
        return;
    }
    const BuTheme *th = bu_theme_get_active();
    BuAnimEval ev;
    uint32_t elapsed = (now_ms >= g_toast_start_ms) ? (now_ms - g_toast_start_ms) : 0u;
    bu_anim_eval(&th->anims[BU_ANIM_TOAST_IN], elapsed,
                 th->reduced_motion, &ev);

    /* Ensure immediate frame-0 legibility even in static event-driven loops */
    float alpha_mul = (ev.alpha_mul < 0.92f) ? 1.0f : ev.alpha_mul;

    int tw = bu_text_width(BU_FONT_S, g_toast_msg) + 48;
    if (tw < 220) tw = 220;
    if (tw > BU_SCREEN_W - 80) tw = BU_SCREEN_W - 80;
    int th_px = bu_font_height(BU_FONT_S) + 20;
    int bx = (BU_SCREEN_W - tw) / 2;
    int by = 78;
    if (th->layout.toast_pos == BU_TOAST_BOTTOM) by = BU_SCREEN_H - th->layout.bottombar_h - th_px - 16;
    else if (th->layout.toast_pos == BU_TOAST_CENTER) by = (BU_SCREEN_H - th_px) / 2;

    int ax = bx, ay = by, aw = tw, ah = th_px;
    bu_anim_apply_rect(&ev, bx, by, tw, th_px, &ax, &ay, &aw, &ah);

    BuColor accent = th->colors[BU_COL_ACCENT];
    if (g_toast_tone == BU_TOAST_OK)        accent = th->colors[BU_COL_OK];
    else if (g_toast_tone == BU_TOAST_WARN) accent = th->colors[BU_COL_WARN];
    else if (g_toast_tone == BU_TOAST_ERR)  accent = th->colors[BU_COL_DANGER];
    accent.a = (uint8_t)((float)accent.a * alpha_mul);

    BuColor bg = th->colors[BU_COL_MODAL_BG];
    bg.a = (uint8_t)((float)bg.a * alpha_mul);
    BuColor fg = th->colors[BU_COL_TEXT];
    fg.a = (uint8_t)((float)fg.a * alpha_mul);

    bu_fill_round_rect(ax, ay, aw, ah, 12, bg);
    bu_draw_round_outline(ax, ay, aw, ah, 12, 2, accent);
    bu_draw_text_vcenter(BU_FONT_S, g_toast_msg, ax + 16, ay, ah, aw - 32, BU_ALIGN_CENTER, fg);
}

/* =========================================================================
 * Modal & Poweroff Confirmation Dialog
 * ========================================================================= */

void bu_modal_open(BuModal *m, BuModalKind kind, const char *title, const char *body,
                   const char *primary_label, const char *secondary_label) {
    if (!m) return;
    memset(m, 0, sizeof(*m));
    m->open = 1;
    m->kind = kind;
    snprintf(m->title, sizeof(m->title), "%s", title ? title : "");
    snprintf(m->body, sizeof(m->body), "%s", body ? body : "");
    snprintf(m->primary_label, sizeof(m->primary_label), "%s",
             primary_label ? primary_label : bu_tr("确认", "Confirm"));
    snprintf(m->secondary_label, sizeof(m->secondary_label), "%s",
             secondary_label ? secondary_label : "");
    m->tertiary_label[0] = '\0';
    m->button_count = (secondary_label && secondary_label[0]) ? 2 : 1;
    m->selected_idx = (m->button_count == 2 && kind == BU_MODAL_POWEROFF) ? 1 : 0; /* Safe default: Cancel on poweroff */
    m->open_ms = bp_now_ms();
}

void bu_modal_open_poweroff(BuModal *m) {
    bu_modal_open(m, BU_MODAL_POWEROFF,
                  bu_tr("电源选项", "Power Options"),
                  bu_tr("可选择深度休眠（关闭后台进程、无线与屏幕并挂起）或安全关机。",
                        "Choose Deep Sleep (suspend radios/daemons) or Power Off."),
                  bu_tr("关机", "Power Off"), bu_tr("取消", "Cancel"));
    if (!m) return;
    snprintf(m->tertiary_label, sizeof(m->tertiary_label), "%s", bu_tr("深度休眠", "Deep Sleep"));
    m->button_count = 3;
    m->selected_idx = 2; /* Safe default: Cancel */
}

BuModalResult bu_modal_handle_input(BuModal *m, const BpInputEvent *ev) {
    if (!m || !m->open || !ev) return BU_MODAL_RES_PENDING;
    int n = (m->button_count == 3) ? 3 : ((m->button_count == 1) ? 1 : 2);
    if (ev->kind == BP_EV_DIR_PRESS && n > 1) {
        if (ev->btn == BP_BTN_LEFT || ev->btn == BP_BTN_UP) {
            m->selected_idx = (m->selected_idx - 1 + n) % n;
        } else if (ev->btn == BP_BTN_RIGHT || ev->btn == BP_BTN_DOWN) {
            m->selected_idx = (m->selected_idx + 1) % n;
        }
    } else if (ev->kind == BP_EV_PRESS) {
        if (ev->btn == BP_BTN_B || ev->btn == BP_BTN_MENU) {
            m->open = 0;
            return BU_MODAL_RES_CANCELLED;
        }
        if (ev->btn == BP_BTN_A) {
            m->open = 0;
            if (n == 1) return BU_MODAL_RES_PRIMARY;
            if (n == 3) {
                if (m->selected_idx == 0) return BU_MODAL_RES_PRIMARY;
                if (m->selected_idx == 1) return BU_MODAL_RES_TERTIARY;
                return BU_MODAL_RES_SECONDARY;
            }
            return (m->selected_idx == 0) ? BU_MODAL_RES_PRIMARY : BU_MODAL_RES_SECONDARY;
        }
    }
    return BU_MODAL_RES_PENDING;
}

void bu_draw_modal_backdrop(float alpha_mul) {
    const BuTheme *th = bu_theme_get_active();
    if (alpha_mul < 0.0f) alpha_mul = 0.0f;
    if (alpha_mul > 1.0f) alpha_mul = 1.0f;
    BuColor scrim = th->colors[BU_COL_MODAL_SCRIM];
    int base = (th->popup.backdrop_dim_alpha > 0) ? th->popup.backdrop_dim_alpha : (int)scrim.a;
    /* With the blur separating panel from page, keep only a light tint of the theme scrim */
    if (bu_draw_frosted_backdrop(alpha_mul)) base = base * 2 / 5;
    scrim.a = (uint8_t)((float)base * alpha_mul);
    if (scrim.a) bu_fill_rect(0, 0, BU_SCREEN_W, BU_SCREEN_H, scrim);
}

void bu_modal_render(const BuModal *m, uint32_t now_ms) {
    if (!m || !m->open) return;
    const BuTheme *th = bu_theme_get_active();
    const BuPopupStyle *ps = &th->popup;

    BuAnimEval ev;
    uint32_t elapsed = (now_ms >= m->open_ms) ? (now_ms - m->open_ms) : 0u;
    bu_anim_eval(&ps->open_anim, elapsed, th->reduced_motion, &ev);

    bu_draw_modal_backdrop(ev.alpha_mul);

    int is3 = (m->button_count == 3);
    int mw = is3 ? 660 : 560, mh = is3 ? 270 : 280;
    int mx = (BU_SCREEN_W - mw) / 2;
    int my = (BU_SCREEN_H - mh) / 2;
    int ax, ay, aw, ah;
    bu_anim_apply_rect(&ev, mx, my, mw, mh, &ax, &ay, &aw, &ah);

    BuColor pbg = th->colors[BU_COL_MODAL_BG];
    pbg.a = (uint8_t)((float)pbg.a * ev.alpha_mul);
    bu_fill_round_rect(ax, ay, aw, ah, ps->panel_radius, pbg);
    bu_draw_round_outline(ax, ay, aw, ah, ps->panel_radius, ps->border_w,
                          (m->kind == BU_MODAL_POWEROFF) ? th->colors[BU_COL_DANGER]
                                                         : th->colors[BU_COL_FOCUS_RING]);

    bu_draw_text(BU_FONT_L, m->title, ax + 28, ay + 24, aw - 56, BU_ALIGN_CENTER,
                 th->colors[BU_COL_TEXT]);
    bu_draw_text_wrap(BU_FONT_S, m->body, ax + 32, ay + 78, aw - 64, 96,
                      BU_ALIGN_CENTER, th->colors[BU_COL_TEXT_SUB]);

    if (is3) {
        int btn_w = 188, btn_h = 52, gap = 14;
        int total_w = 3 * btn_w + 2 * gap;
        int start_x = ax + (aw - total_w) / 2;
        int by = ay + ah - btn_h - 26;
        const char *lbls[3] = { m->primary_label, m->tertiary_label, m->secondary_label };
        for (int i = 0; i < 3; i++) {
            int bx = start_x + i * (btn_w + gap);
            int sel = (m->selected_idx == i);
            BuColor fill = sel ? ((i == 0 && m->kind == BU_MODAL_POWEROFF) ? th->colors[BU_COL_DANGER]
                                                                           : th->colors[BU_COL_ACCENT])
                               : th->colors[BU_COL_CARD];
            BuColor tcol = sel ? th->colors[BU_COL_BG] : th->colors[BU_COL_TEXT];
            bu_fill_round_rect(bx, by, btn_w, btn_h, 10, fill);
            if (!sel) bu_draw_round_outline(bx, by, btn_w, btn_h, 10, 1, th->colors[BU_COL_CARD_BORDER]);
            bu_draw_text_vcenter(BU_FONT_M, lbls[i], bx, by, btn_h, btn_w, BU_ALIGN_CENTER, tcol);
        }
    } else if (m->button_count == 1) {
        int btn_w = 240, btn_h = 52;
        int bx = ax + (aw - btn_w) / 2;
        int by = ay + ah - btn_h - 26;
        bu_fill_round_rect(bx, by, btn_w, btn_h, 10, th->colors[BU_COL_ACCENT]);
        bu_draw_text_vcenter(BU_FONT_M, m->primary_label, bx, by, btn_h, btn_w,
                             BU_ALIGN_CENTER, th->colors[BU_COL_BG]);
    } else {
        int btn_w = 210, btn_h = 52;
        int by = ay + ah - btn_h - 26;
        int b0x = ax + aw / 2 - btn_w - 14;
        int b1x = ax + aw / 2 + 14;

        for (int i = 0; i < 2; i++) {
            int bx = (i == 0) ? b0x : b1x;
            int sel = (m->selected_idx == i);
            BuColor fill = sel ? ((i == 0 && m->kind == BU_MODAL_POWEROFF) ? th->colors[BU_COL_DANGER]
                                                                           : th->colors[BU_COL_ACCENT])
                               : th->colors[BU_COL_CARD];
            BuColor tcol = sel ? th->colors[BU_COL_BG] : th->colors[BU_COL_TEXT];
            bu_fill_round_rect(bx, by, btn_w, btn_h, 10, fill);
            if (!sel) bu_draw_round_outline(bx, by, btn_w, btn_h, 10, 1, th->colors[BU_COL_CARD_BORDER]);
            bu_draw_text_vcenter(BU_FONT_M, (i == 0) ? m->primary_label : m->secondary_label,
                                 bx, by, btn_h, btn_w, BU_ALIGN_CENTER, tcol);
        }
    }
}

/* =========================================================================
 * Categorized 1/2-Column Menu (Honors BuPopupStyle Placement & Animations)
 * ========================================================================= */

void bu_menu_init(BuMenu *menu, const char *title) {
    if (!menu) return;
    memset(menu, 0, sizeof(*menu));
    snprintf(menu->title, sizeof(menu->title), "%s", title ? title : "Menu");
    menu->open_ms = bp_now_ms();
}

int bu_menu_add_item(BuMenu *menu, int id, int column, const char *label, const char *value) {
    if (!menu || menu->count >= BU_MAX_MENU_ITEMS) return -1;
    BuMenuItem *it = &menu->items[menu->count++];
    memset(it, 0, sizeof(*it));
    it->id = id;
    it->column = (column == 1) ? 1 : 0;
    it->label = label ? label : "";
    snprintf(it->value, sizeof(it->value), "%s", value ? value : "");
    return 0;
}

int bu_menu_add_choice(BuMenu *menu, int id, int column, const char *label,
                       const char *const *choices, int choice_count, int current_idx) {
    if (!menu || menu->count >= BU_MAX_MENU_ITEMS || !choices || choice_count <= 0) return -1;
    if (choice_count > BU_MAX_MENU_CHOICES) choice_count = BU_MAX_MENU_CHOICES;
    if (current_idx < 0) current_idx = 0;
    if (current_idx >= choice_count) current_idx = choice_count - 1;

    BuMenuItem *it = &menu->items[menu->count++];
    memset(it, 0, sizeof(*it));
    it->id = id;
    it->column = (column == 1) ? 1 : 0;
    it->label = label ? label : "";
    it->choice_count = choice_count;
    it->choice_idx = current_idx;
    for (int i = 0; i < choice_count; i++) {
        it->choices[i] = choices[i] ? choices[i] : "";
    }
    snprintf(it->value, sizeof(it->value), "%s", it->choices[current_idx]);
    return 0;
}

static BuMenuItem *menu_find_item(BuMenu *menu, int id) {
    if (!menu) return NULL;
    for (int i = 0; i < menu->count; i++) {
        if (menu->items[i].id == id) return &menu->items[i];
    }
    return NULL;
}

int bu_menu_set_item_value(BuMenu *menu, int id, const char *value) {
    BuMenuItem *it = menu_find_item(menu, id);
    if (!it) return -1;
    snprintf(it->value, sizeof(it->value), "%s", value ? value : "");
    return 0;
}

int bu_menu_set_item_choice(BuMenu *menu, int id, int choice_idx) {
    BuMenuItem *it = menu_find_item(menu, id);
    if (!it || it->choice_count <= 0) return -1;
    if (choice_idx < 0) choice_idx = 0;
    if (choice_idx >= it->choice_count) choice_idx = it->choice_count - 1;
    it->choice_idx = choice_idx;
    snprintf(it->value, sizeof(it->value), "%s", it->choices[choice_idx] ? it->choices[choice_idx] : "");
    return 0;
}

int bu_menu_get_item_choice(const BuMenu *menu, int id) {
    if (!menu) return -1;
    for (int i = 0; i < menu->count; i++) {
        if (menu->items[i].id == id) return menu->items[i].choice_idx;
    }
    return -1;
}

/* Menus whose caller assigned items to both columns keep that split. Menus that put every item in
 * one column are flowed top-to-bottom across two columns when the theme's popup is wide (so a
 * bottom sheet / centred dialog never shows one column of rows next to an empty half). */
#define BU_MENU_AUTO_SPLIT_MIN 4

static int menu_has_mixed_cols(const BuMenu *menu) {
    if (!menu) return 0;
    int has_col0 = 0, has_col1 = 0;
    for (int i = 0; i < menu->count; i++) {
        if (menu->items[i].column == 1) has_col1 = 1;
        else has_col0 = 1;
    }
    return has_col0 && has_col1;
}

static int menu_active_cols(const BuMenu *menu) {
    const BuTheme *th = bu_theme_get_active();
    const BuPopupStyle *ps = &th->popup;
    if (ps->placement == BU_POPUP_RIGHT_DRAWER ||
        ps->placement == BU_POPUP_LEFT_DRAWER) {
        return 1;
    }
    if (!menu) return (ps->columns == 1) ? 1 : 2;
    if (menu_has_mixed_cols(menu)) return 2; /* Caller's explicit split always wins */
    if (ps->columns == 1) return 1;
    return (menu->count >= BU_MENU_AUTO_SPLIT_MIN) ? 2 : 1;
}

/* Effective column of item i for the given column count */
static int menu_item_col(const BuMenu *menu, int i, int cols) {
    if (cols != 2 || !menu) return 0;
    if (menu_has_mixed_cols(menu)) return menu->items[i].column;
    return (i >= (menu->count + 1) / 2) ? 1 : 0;
}

static void menu_switch_col(BuMenu *menu, int want_col) {
    if (!menu || menu->count <= 0 || menu->selected < 0 || menu->selected >= menu->count) return;
    int cur_col = menu_item_col(menu, menu->selected, 2);
    if (cur_col == want_col) return;
    int cur_row = 0;
    for (int i = 0; i < menu->selected; i++) {
        if (menu_item_col(menu, i, 2) == cur_col) cur_row++;
    }
    int seen = 0;
    int last_match = -1;
    for (int i = 0; i < menu->count; i++) {
        if (menu_item_col(menu, i, 2) == want_col) {
            last_match = i;
            if (seen == cur_row) {
                menu->selected = i;
                return;
            }
            seen++;
        }
    }
    if (last_match >= 0) menu->selected = last_match;
}

static void menu_cycle_choice(BuMenuItem *it, int delta) {
    if (!it || it->choice_count <= 1) return;
    int n = it->choice_count;
    it->choice_idx = (it->choice_idx + delta % n + n) % n;
    snprintf(it->value, sizeof(it->value), "%s",
             it->choices[it->choice_idx] ? it->choices[it->choice_idx] : "");
}

int bu_menu_handle_input(BuMenu *menu, const BpInputEvent *ev, int *out_activated_id) {
    if (out_activated_id) *out_activated_id = -1;
    if (!menu || !menu->open || !ev) return 0;

    if (menu->sub_open) {
        if (menu->sub_item_idx < 0 || menu->sub_item_idx >= menu->count ||
            menu->items[menu->sub_item_idx].choice_count <= 1) {
            menu->sub_open = 0;
            return 1;
        }
        BuMenuItem *sit = &menu->items[menu->sub_item_idx];
        int n = sit->choice_count;
        if (ev->kind == BP_EV_DIR_PRESS) {
            if (ev->btn == BP_BTN_UP || ev->btn == BP_BTN_LEFT) {
                menu->sub_selected = (menu->sub_selected - 1 + n) % n;
                return 1;
            }
            if (ev->btn == BP_BTN_DOWN || ev->btn == BP_BTN_RIGHT) {
                menu->sub_selected = (menu->sub_selected + 1) % n;
                return 1;
            }
        } else if (ev->kind == BP_EV_PRESS) {
            if (ev->btn == BP_BTN_L2) {
                menu->sub_selected = (menu->sub_selected - 1 + n) % n;
                return 1;
            }
            if (ev->btn == BP_BTN_R2) {
                menu->sub_selected = (menu->sub_selected + 1) % n;
                return 1;
            }
            if (ev->btn == BP_BTN_B || ev->btn == BP_BTN_MENU) {
                menu->sub_open = 0;
                return 1;
            }
            if (ev->btn == BP_BTN_A) {
                if (menu->sub_selected >= 0 && menu->sub_selected < n) {
                    sit->choice_idx = menu->sub_selected;
                    snprintf(sit->value, sizeof(sit->value), "%s",
                             sit->choices[sit->choice_idx] ? sit->choices[sit->choice_idx] : "");
                    if (out_activated_id) *out_activated_id = sit->id;
                }
                menu->sub_open = 0;
                return 1;
            }
        }
        return 0;
    }

    if (ev->kind == BP_EV_DIR_PRESS) {
        if (ev->btn == BP_BTN_UP && menu->count > 0) {
            menu->selected = (menu->selected - 1 + menu->count) % menu->count;
            return 1;
        }
        if (ev->btn == BP_BTN_DOWN && menu->count > 0) {
            menu->selected = (menu->selected + 1) % menu->count;
            return 1;
        }
        if (ev->btn == BP_BTN_LEFT || ev->btn == BP_BTN_RIGHT) {
            int cols = menu_active_cols(menu);
            if (cols == 1 && menu->selected >= 0 && menu->selected < menu->count) {
                BuMenuItem *it = &menu->items[menu->selected];
                if (it->choice_count > 1 && !it->disabled) {
                    menu_cycle_choice(it, (ev->btn == BP_BTN_RIGHT) ? 1 : -1);
                    if (out_activated_id) *out_activated_id = it->id;
                    return 1;
                }
            }
            if (cols == 2) {
                menu_switch_col(menu, (ev->btn == BP_BTN_RIGHT) ? 1 : 0);
                return 1;
            }
        }
    } else if (ev->kind == BP_EV_PRESS) {
        if (ev->btn == BP_BTN_L2 || ev->btn == BP_BTN_R2) {
            if (menu->selected >= 0 && menu->selected < menu->count) {
                BuMenuItem *it = &menu->items[menu->selected];
                if (it->choice_count > 1 && !it->disabled) {
                    menu_cycle_choice(it, (ev->btn == BP_BTN_R2) ? 1 : -1);
                    if (out_activated_id) *out_activated_id = it->id;
                    return 1;
                }
            }
        }
        if (ev->btn == BP_BTN_B || ev->btn == BP_BTN_MENU) {
            menu->open = 0;
            menu->sub_open = 0;
            return 1;
        }
        if (ev->btn == BP_BTN_A && menu->selected >= 0 && menu->selected < menu->count) {
            BuMenuItem *it = &menu->items[menu->selected];
            if (!it->disabled) {
                if (it->choice_count > 1) {
                    menu->sub_open = 1;
                    menu->sub_item_idx = menu->selected;
                    menu->sub_selected = it->choice_idx;
                    menu->sub_open_ms = bp_now_ms();
                    return 1;
                }
                if (out_activated_id) *out_activated_id = it->id;
            }
            return 1;
        }
    }
    return 0;
}

void bu_menu_render(const BuMenu *menu, uint32_t now_ms) {
    if (!menu || !menu->open) return;
    const BuTheme *th = bu_theme_get_active();
    const BuPopupStyle *ps = &th->popup;

    BuAnimEval ev;
    if (menu->sub_open) {
        /* Keep parent drawer and backdrop settled whenever a nested choice popup is open */
        memset(&ev, 0, sizeof(ev));
        ev.scale = 1.0f;
        ev.alpha_mul = 1.0f;
        ev.progress = 1.0f;
        ev.finished = 1;
    } else {
        uint32_t elapsed = (now_ms >= menu->open_ms) ? (now_ms - menu->open_ms) : 0u;
        bu_anim_eval(&ps->open_anim, elapsed, th->reduced_motion, &ev);
    }

    bu_draw_modal_backdrop(ev.alpha_mul);

    int cols = menu_active_cols(menu);
    int mw = (cols == 2) ? 860 : 560;
    int row_h = ps->item_h > 0 ? ps->item_h : 52;
    int col_cnt[2] = { 0, 0 };
    for (int i = 0; i < menu->count; i++) {
        col_cnt[menu_item_col(menu, i, cols)]++;
    }
    int max_rows = col_cnt[0] > col_cnt[1] ? col_cnt[0] : col_cnt[1];
    if (max_rows < 1) max_rows = 1;
    if (max_rows > 9) max_rows = 9;
    int mh = 86 + max_rows * (row_h + 6) + 38;
    if (mh > BU_SCREEN_H - 72) mh = BU_SCREEN_H - 72;

    int mx = (BU_SCREEN_W - mw) / 2;
    int my = (BU_SCREEN_H - mh) / 2;
    if (ps->placement == BU_POPUP_BOTTOM_SHEET) {
        mw = (cols == 2) ? BU_SCREEN_W - 64 : 600;
        mx = (BU_SCREEN_W - mw) / 2;
        my = BU_SCREEN_H - mh - 24;
    } else if (ps->placement == BU_POPUP_RIGHT_DRAWER) {
        mw = 440; mh = BU_SCREEN_H - 48; mx = BU_SCREEN_W - mw - 20; my = 24; cols = 1;
    } else if (ps->placement == BU_POPUP_LEFT_DRAWER) {
        mw = 440; mh = BU_SCREEN_H - 48; mx = 20; my = 24; cols = 1;
    } else if (ps->placement == BU_POPUP_TOP_DROP) {
        my = 76;
    }

    int ax, ay, aw, ah;
    bu_anim_apply_rect(&ev, mx, my, mw, mh, &ax, &ay, &aw, &ah);

    BuColor pbg = th->colors[BU_COL_MODAL_BG];
    pbg.a = (uint8_t)((float)pbg.a * ev.alpha_mul);
    SDL_Texture *ptex = ps->panel_asset[0] ? bu_skin_asset_texture_by_path(ps->panel_asset) : NULL;
    if (ptex) {
        bu_draw_nine_slice(ptex, ax, ay, aw, ah, &ps->panel_slice, (uint8_t)(255.0f * ev.alpha_mul));
    } else {
        bu_fill_round_rect(ax, ay, aw, ah, ps->panel_radius, pbg);
        bu_draw_round_outline(ax, ay, aw, ah, ps->panel_radius, ps->border_w, th->colors[BU_COL_CARD_BORDER]);
    }

    bu_draw_text(BU_FONT_L, menu->title, ax + 24, ay + 18, aw - 48, BU_ALIGN_LEFT,
                 th->colors[BU_COL_TEXT]);

    int cw = (cols == 2) ? (aw - 60) / 2 : (aw - 48);
    /* Rows that fit; the column holding the cursor scrolls so it stays visible. */
    int vis = (ah - 74 - 36 - row_h) / (row_h + 6) + 1;
    if (vis < 1) vis = 1;
    int rows[2] = { 0, 0 }, off[2] = { 0, 0 };
    for (int i = 0; i < menu->count; i++) {
        int c = menu_item_col(menu, i, cols);
        if (i == menu->selected && rows[c] >= vis) off[c] = rows[c] - vis + 1;
        rows[c]++;
    }
    for (int c = 0; c < cols; c++) {
        if (rows[c] <= vis) continue;
        int track = vis * (row_h + 6) - 6;
        int tx = ax + 24 + c * (cw + 12) + cw + 4;
        bu_fill_round_rect(tx, ay + 74 + track * off[c] / rows[c], 4, track * vis / rows[c], 2,
                           th->colors[BU_COL_TEXT_MUTED]);
    }
    int r_idx[2] = { 0, 0 };
    for (int i = 0; i < menu->count; i++) {
        int c = menu_item_col(menu, i, cols);
        int ix = ax + 24 + c * (cw + 12);
        int r = r_idx[c]++ - off[c];
        if (r < 0 || r >= vis) continue;
        int iy = ay + 74 + r * (row_h + 6);

        int sel = (i == menu->selected);
        int is_choice = (menu->items[i].choice_count > 1);
        bu_fill_round_rect(ix, iy, cw, row_h, 10,
                           sel ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
        if (sel) bu_draw_round_outline(ix, iy, cw, row_h, 10, 2, th->colors[BU_COL_FOCUS_RING]);

        int val_w = is_choice ? 174 : 130;
        if (val_w > cw / 2) val_w = cw / 2;
        int lbl_w = cw - val_w - 24;
        if (lbl_w < 80) lbl_w = 80;

        bu_draw_text_vcenter(BU_FONT_S, menu->items[i].label, ix + 14, iy, row_h, lbl_w,
                             BU_ALIGN_LEFT,
                             sel ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]);
        if (is_choice) {
            char disp[80];
            snprintf(disp, sizeof(disp), "< %s >", menu->items[i].value);
            bu_draw_text_vcenter(BU_FONT_XS, disp, ix + cw - val_w - 10, iy, row_h, val_w,
                                 BU_ALIGN_RIGHT,
                                 sel ? th->colors[BU_COL_ACCENT] : th->colors[BU_COL_ACCENT_2]);
        } else if (menu->items[i].value[0]) {
            bu_draw_text_vcenter(BU_FONT_XS, menu->items[i].value, ix + cw - val_w - 10, iy, row_h, val_w,
                                 BU_ALIGN_RIGHT, th->colors[BU_COL_ACCENT]);
        }
    }

    int sel_has_choice = (menu->selected >= 0 && menu->selected < menu->count &&
                          menu->items[menu->selected].choice_count > 1);
    const char *hint = sel_has_choice
        ? ((cols == 1) ? bu_tr("A: 选项菜单   L2/R2 或 左右: 快切   B: 关闭",
                               "A: Options   L2/R2 or Left/Right: Switch   B: Close")
                       : bu_tr("A: 选项菜单   L2/R2: 快切   左右: 切列   B: 关闭",
                               "A: Options   L2/R2: Quick Switch   Left/Right: Col   B: Close"))
        : bu_tr("A: 确认   方向键: 导航   B: 关闭",
                "A: Select   D-Pad: Navigate   B: Close");
    bu_draw_text(BU_FONT_XS, hint, ax + 24, ay + ah - 28, aw - 48, BU_ALIGN_CENTER,
                 th->colors[BU_COL_TEXT_MUTED]);

    if (menu->sub_open && menu->sub_item_idx >= 0 && menu->sub_item_idx < menu->count) {
        const BuMenuItem *sit = &menu->items[menu->sub_item_idx];
        if (sit->choice_count > 1) {
            /* Nested choice popup: draw full scrim, opaque panel, and final centred geometry
             * immediately on frame 1 so borders/text never bleed over an un-faded slide frame. */
            BuColor dim = { 0, 0, 0, 120 };
            bu_fill_rect(0, 0, BU_SCREEN_W, BU_SCREEN_H, dim);

            int n = sit->choice_count;
            int srow_h = 48;
            int sw = 440;
            int sh = 76 + n * (srow_h + 6) + 38;
            if (sh > BU_SCREEN_H - 96) sh = BU_SCREEN_H - 96;
            int sax = (BU_SCREEN_W - sw) / 2;
            int say = (BU_SCREEN_H - sh) / 2;
            int saw = sw;
            int sah = sh;

            BuColor spbg = th->colors[BU_COL_MODAL_BG];
            bu_fill_round_rect(sax, say, saw, sah, ps->panel_radius, spbg);
            bu_draw_round_outline(sax, say, saw, sah, ps->panel_radius, 2, th->colors[BU_COL_FOCUS_RING]);

            bu_draw_text(BU_FONT_M, sit->label, sax + 22, say + 18, saw - 44,
                         BU_ALIGN_LEFT, th->colors[BU_COL_TEXT]);

            int svis = (sah - 64 - 36 - srow_h) / (srow_h + 6) + 1;
            if (svis < 1) svis = 1;
            int sfirst = menu->sub_selected >= svis ? menu->sub_selected - svis + 1 : 0;
            if (n > svis) {
                int track = svis * (srow_h + 6) - 6;
                bu_fill_round_rect(sax + saw - 14, say + 64 + track * sfirst / n, 4, track * svis / n, 2,
                                   th->colors[BU_COL_TEXT_MUTED]);
            }
            for (int c = sfirst; c < n && c < sfirst + svis; c++) {
                int cy = say + 64 + (c - sfirst) * (srow_h + 6);
                int focused = (c == menu->sub_selected);
                int active = (c == sit->choice_idx);
                bu_fill_round_rect(sax + 20, cy, saw - 40, srow_h, 9,
                                   focused ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
                if (focused) {
                    bu_draw_round_outline(sax + 20, cy, saw - 40, srow_h, 9, 2,
                                          th->colors[BU_COL_FOCUS_RING]);
                }
                bu_draw_text_vcenter(BU_FONT_S, sit->choices[c] ? sit->choices[c] : "",
                                     sax + 34, cy, srow_h, saw - 130, BU_ALIGN_LEFT,
                                     focused ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]);
                if (active) {
                    bu_draw_text_vcenter(BU_FONT_XS, bu_tr("[当前]", "[ON]"), sax + saw - 96, cy, srow_h, 64,
                                         BU_ALIGN_RIGHT, th->colors[BU_COL_ACCENT]);
                }
            }
            bu_draw_text(BU_FONT_XS, bu_tr("A: 确认   B: 取消", "A: Confirm   B: Cancel"),
                         sax + 20, say + sah - 28,
                         saw - 40, BU_ALIGN_CENTER, th->colors[BU_COL_TEXT_MUTED]);
        }
    }
}

/* =========================================================================
 * Pure-Gamepad Full Virtual Keyboard
 * ========================================================================= */

static const char *KBD_ROWS[3][4] = {
    { "1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm._/" },
    { "1234567890", "QWERTYUIOP", "ASDFGHJKL_", "ZXCVBNM:+@" },
    { "!@#$%^&*()", "~`-_=+[]{}" , "\\|;:'\",.<>", "/?        " }
};

static void kbd_pop_utf8(BuKeyboard *kbd) {
    if (!kbd || kbd->len <= 0) return;
    int pos = kbd->len - 1;
    while (pos > 0 && (((unsigned char)kbd->buf[pos]) & 0xC0) == 0x80) pos--;
    kbd->len = pos;
    kbd->buf[kbd->len] = '\0';
}

void bu_kbd_init(BuKeyboard *kbd, const char *title, const char *initial,
                 int max_len, int mask_input) {
    if (!kbd) return;
    memset(kbd, 0, sizeof(*kbd));
    kbd->open = 1;
    snprintf(kbd->title, sizeof(kbd->title), "%s", title ? title : "Input");
    kbd->max_len = (max_len > 0 && max_len <= (int)sizeof(kbd->buf) - 1) ? max_len : 128;
    if (initial && initial[0]) {
        snprintf(kbd->buf, (size_t)kbd->max_len + 1u, "%s", initial);
        kbd->len = (int)strlen(kbd->buf);
        /* Avoid leaving broken multi-byte UTF-8 tail if truncated */
        if (kbd->len > 0 && (size_t)kbd->len == (size_t)kbd->max_len) {
            int p = kbd->len;
            while (p > 0 && (((unsigned char)kbd->buf[p - 1]) & 0xC0) == 0x80) p--;
            if (p > 0 && (((unsigned char)kbd->buf[p - 1]) & 0x80) != 0) {
                unsigned char lead = (unsigned char)kbd->buf[p - 1];
                int expect = ((lead & 0xE0) == 0xC0) ? 2 : (((lead & 0xF0) == 0xE0) ? 3 : 4);
                if (kbd->len - (p - 1) < expect) {
                    kbd->len = p - 1;
                    kbd->buf[kbd->len] = '\0';
                }
            }
        }
    }
    kbd->mask_input = (mask_input != 0);
}

BuKbdResult bu_kbd_handle_input(BuKeyboard *kbd, const BpInputEvent *ev) {
    if (!kbd || !kbd->open || !ev) return BU_KBD_RES_CANCELLED;
    if (ev->kind == BP_EV_DIR_PRESS) {
        if (ev->btn == BP_BTN_UP)    kbd->cursor_row = (kbd->cursor_row + 4) % 5;
        if (ev->btn == BP_BTN_DOWN)  kbd->cursor_row = (kbd->cursor_row + 1) % 5;
        int step = ev->btn == BP_BTN_LEFT ? -1 : ev->btn == BP_BTN_RIGHT ? 1 : 0;
        if (step && kbd->cursor_row < 4) {
            kbd->cursor_col = (kbd->cursor_col + 10 + step) % 10;
        } else if (step) {
            /* The action row has four wide keys starting at these columns. */
            static const int first_col[4] = { 0, 3, 6, 8 };
            int key = kbd->cursor_col <= 2 ? 0 : kbd->cursor_col <= 5 ? 1 : kbd->cursor_col <= 7 ? 2 : 3;
            kbd->cursor_col = first_col[(key + 4 + step) % 4];
        }
        return BU_KBD_RES_EDITING;
    }
    if (ev->kind != BP_EV_PRESS) return BU_KBD_RES_EDITING;

    if (ev->btn == BP_BTN_B) {
        if (kbd->len > 0) {
            kbd_pop_utf8(kbd);
        } else {
            kbd->open = 0;
            return BU_KBD_RES_CANCELLED;
        }
    } else if (ev->btn == BP_BTN_Y) {
        kbd->page = (BuKbdPage)((kbd->page + 1) % 3);
    } else if (ev->btn == BP_BTN_X) {
        if (kbd->len < kbd->max_len) {
            kbd->buf[kbd->len++] = ' ';
            kbd->buf[kbd->len] = '\0';
        }
    } else if (ev->btn == BP_BTN_START) {
        kbd->open = 0;
        return BU_KBD_RES_SUBMITTED;
    } else if (ev->btn == BP_BTN_MENU) {
        kbd->open = 0;
        return BU_KBD_RES_CANCELLED;
    } else if (ev->btn == BP_BTN_A) {
        if (kbd->cursor_row < 4) {
            char ch = KBD_ROWS[kbd->page][kbd->cursor_row][kbd->cursor_col];
            if (kbd->len < kbd->max_len) {
                kbd->buf[kbd->len++] = ch;
                kbd->buf[kbd->len] = '\0';
            }
        } else {
            /* Action row 4: 0..2 Shift, 3..5 Space, 6..7 Del, 8..9 OK */
            if (kbd->cursor_col <= 2) {
                kbd->page = (BuKbdPage)((kbd->page + 1) % 3);
            } else if (kbd->cursor_col <= 5) {
                if (kbd->len < kbd->max_len) {
                    kbd->buf[kbd->len++] = ' ';
                    kbd->buf[kbd->len] = '\0';
                }
            } else if (kbd->cursor_col <= 7) {
                kbd_pop_utf8(kbd);
            } else {
                kbd->open = 0;
                return BU_KBD_RES_SUBMITTED;
            }
        }
    }
    return BU_KBD_RES_EDITING;
}

void bu_kbd_render(const BuKeyboard *kbd) {
    if (!kbd || !kbd->open) return;
    const BuTheme *th = bu_theme_get_active();

    bu_draw_modal_backdrop(1.0f);
    int px = 52, py = 72, pw = BU_SCREEN_W - 104, ph = BU_SCREEN_H - 144;
    bu_fill_round_rect(px, py, pw, ph, 16, th->colors[BU_COL_MODAL_BG]);
    bu_draw_round_outline(px, py, pw, ph, 16, 2, th->colors[BU_COL_FOCUS_RING]);

    bu_draw_text(BU_FONT_L, kbd->title, px + 28, py + 22, pw - 56, BU_ALIGN_LEFT,
                 th->colors[BU_COL_TEXT]);

    /* Input preview box */
    int bx = px + 28, by = py + 76, bw = pw - 56, bh = 58;
    bu_fill_round_rect(bx, by, bw, bh, 10, th->colors[BU_COL_BG]);
    bu_draw_round_outline(bx, by, bw, bh, 10, 2, th->colors[BU_COL_ACCENT]);
    char disp[260];
    if (kbd->mask_input) {
        int n = kbd->len < 250 ? kbd->len : 250;
        memset(disp, '*', (size_t)n);
        disp[n] = '\0';
    } else {
        const char *src = kbd->buf;
        while (*src && bu_text_width(BU_FONT_MONO, src) + 24 > bw - 32) {
            src++;
            while (*src && (((unsigned char)*src) & 0xC0) == 0x80) src++;
        }
        if (src != kbd->buf) snprintf(disp, sizeof(disp), "...%s_", src);
        else snprintf(disp, sizeof(disp), "%s_", src);
    }
    bu_draw_text_vcenter(BU_FONT_MONO, disp, bx + 16, by, bh, bw - 32, BU_ALIGN_LEFT,
                         th->colors[BU_COL_TEXT]);

    int key_w = (bw - 9 * 8) / 10;
    int key_h = 68;
    int gy = by + bh + 22;

    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 10; c++) {
            int kx = bx + c * (key_w + 8);
            int ky = gy + r * (key_h + 10);
            int sel = (kbd->cursor_row == r && kbd->cursor_col == c);
            bu_fill_round_rect(kx, ky, key_w, key_h, 8,
                               sel ? th->colors[BU_COL_ACCENT] : th->colors[BU_COL_CARD]);
            if (!sel) bu_draw_round_outline(kx, ky, key_w, key_h, 8, 1, th->colors[BU_COL_CARD_BORDER]);
            char ch_s[2] = { KBD_ROWS[kbd->page][r][c], '\0' };
            bu_draw_text_vcenter(BU_FONT_M, ch_s, kx, ky, key_h, key_w, BU_ALIGN_CENTER,
                                 sel ? th->colors[BU_COL_BG] : th->colors[BU_COL_TEXT]);
        }
    }

    /* Action Row 4 */
    const char *act_lbl[4] = {
        bu_tr("大小/符", "abc/ABC/#"),
        bu_tr("空格", "SPACE"),
        bu_tr("删除", "DEL"),
        bu_tr("确定(START)", "OK (START)")
    };
    static const int   ACT_C0[4]  = { 0, 3, 6, 8 };
    static const int   ACT_C1[4]  = { 2, 5, 7, 9 };
    int ry = gy + 4 * (key_h + 10);
    for (int a = 0; a < 4; a++) {
        int c0 = ACT_C0[a], c1 = ACT_C1[a];
        int ax = bx + c0 * (key_w + 8);
        int aw = (c1 - c0 + 1) * key_w + (c1 - c0) * 8;
        int sel = (kbd->cursor_row == 4 && kbd->cursor_col >= c0 && kbd->cursor_col <= c1);
        BuColor bg = sel ? th->colors[BU_COL_ACCENT]
                         : (a == 3 ? th->colors[BU_COL_OK] : th->colors[BU_COL_CARD_SEL]);
        BuColor fg = (sel || a == 3) ? th->colors[BU_COL_BG] : th->colors[BU_COL_TEXT];
        bu_fill_round_rect(ax, ry, aw, key_h, 8, bg);
        bu_draw_text_vcenter(BU_FONT_S, act_lbl[a], ax, ry, key_h, aw, BU_ALIGN_CENTER, fg);
    }
}
