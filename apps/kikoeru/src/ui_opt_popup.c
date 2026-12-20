#include "ui_opt_popup.h"
#include "ui_bridge.h"
#include "platform_brick.h"

#include <stdio.h>
#include <string.h>

#define OPT_POPUP_VIS 8

static struct {
    int  open;
    int  tag;
    char title[96];
    char labels[OPT_POPUP_MAX][96];
    int  count;
    int  cur;
    int  sel;
    int  top;
} g_pop;

static void pop_sync_scroll(void) {
    if (g_pop.count <= OPT_POPUP_VIS) {
        g_pop.top = 0;
        return;
    }
    if (g_pop.sel < g_pop.top) g_pop.top = g_pop.sel;
    if (g_pop.sel >= g_pop.top + OPT_POPUP_VIS) g_pop.top = g_pop.sel - OPT_POPUP_VIS + 1;
    int max_top = g_pop.count - OPT_POPUP_VIS;
    if (g_pop.top < 0) g_pop.top = 0;
    if (g_pop.top > max_top) g_pop.top = max_top;
}

void opt_popup_open(int tag, const char *title, const char *const *labels, int count, int cur_idx) {
    if (!labels || count <= 0) return;
    if (count > OPT_POPUP_MAX) count = OPT_POPUP_MAX;
    g_pop.open = 1;
    g_pop.tag = tag;
    snprintf(g_pop.title, sizeof(g_pop.title), "%s", title ? title : "");
    g_pop.count = count;
    for (int i = 0; i < count; i++) {
        snprintf(g_pop.labels[i], sizeof(g_pop.labels[i]), "%s", labels[i] ? labels[i] : "");
    }
    if (cur_idx < 0 || cur_idx >= count) cur_idx = 0;
    g_pop.cur = cur_idx;
    g_pop.sel = cur_idx;
    g_pop.top = 0;
    pop_sync_scroll();
}

int  opt_popup_is_open(void) { return g_pop.open; }
int  opt_popup_tag(void)     { return g_pop.tag; }
void opt_popup_close(void)   { g_pop.open = 0; }

void opt_popup_draw(void) {
    if (!g_pop.open || g_pop.count <= 0) return;
    KikoeruStyle st;
    ui_get_style(&st);

    ui_fill(0, 0, WIN_W, WIN_H, (SDL_Color){ st.modal_scrim.r, st.modal_scrim.g, st.modal_scrim.b, 185 });

    int vis = g_pop.count < OPT_POPUP_VIS ? g_pop.count : OPT_POPUP_VIS;
    int row_h = 52;
    int row_gap = 8;
    int hdr_h = 64;
    int ftr_h = 44;
    int list_h = vis * (row_h + row_gap) - row_gap;
    int mw = 640;
    int mh = hdr_h + list_h + ftr_h + 18;
    if (mh > WIN_H - 48) mh = WIN_H - 48;
    int mx = (WIN_W - mw) / 2;
    int my = (WIN_H - mh) / 2;

    ui_fill_round(mx, my, mw, mh, st.panel_radius, st.modal_bg);
    ui_round_outline(mx, my, mw, mh, st.panel_radius, 2, st.focus_ring);

    int fh_m = ui_font_height(F_M);
    int fh_s = ui_font_height(F_S);
    int fh_xs = ui_font_height(F_XS);

    ui_draw_text(F_M, g_pop.title, mx + 26, my + (hdr_h - fh_m) / 2, mw - 120, ALIGN_LEFT, st.text);
    char cnt_s[24];
    snprintf(cnt_s, sizeof(cnt_s), "%d / %d", g_pop.sel + 1, g_pop.count);
    ui_draw_text(F_XS, cnt_s, mx + mw - 26, my + (hdr_h - fh_xs) / 2, 90, ALIGN_RIGHT, st.text_dim);
    ui_fill(mx + 22, my + hdr_h - 4, mw - 44, 1, st.card_border);

    int y0 = my + hdr_h + 8;
    int row_x = mx + 24;
    int row_w = mw - 48 - (g_pop.count > OPT_POPUP_VIS ? 16 : 0);

    for (int vi = 0; vi < vis; vi++) {
        int idx = g_pop.top + vi;
        if (idx >= g_pop.count) break;
        int ry = y0 + vi * (row_h + row_gap);
        int sel = (idx == g_pop.sel);
        int is_cur = (idx == g_pop.cur);

        if (sel) {
            ui_fill_round(row_x - 2, ry - 2, row_w + 4, row_h + 4, st.card_radius + 2,
                          (SDL_Color){ st.accent.r, st.accent.g, st.accent.b, 32 });
        }
        ui_fill_round(row_x, ry, row_w, row_h, st.card_radius, sel ? st.card_sel : st.card);
        if (sel) {
            ui_round_outline(row_x, ry, row_w, row_h, st.card_radius, 2, st.focus_ring);
            ui_fill_round(row_x + 3, ry + 10, 4, row_h - 20, 2, st.accent);
        } else if (is_cur) {
            ui_round_outline(row_x, ry, row_w, row_h, st.card_radius, 1,
                             (SDL_Color){ st.accent.r, st.accent.g, st.accent.b, 140 });
        }

        int ty = ry + (row_h - fh_s) / 2;
        ui_draw_text(F_S, g_pop.labels[idx], row_x + 20, ty, row_w - 118, ALIGN_LEFT,
                     sel ? st.text : (is_cur ? st.accent : st.text_dim));
        if (is_cur) {
            ui_draw_text(F_XS, TR("\xE2\x9C\x93 当前", "\xE2\x9C\x93 Active"), row_x + row_w - 18,
                         ry + (row_h - fh_xs) / 2, 92, ALIGN_RIGHT, st.accent);
        }
    }

    if (g_pop.count > OPT_POPUP_VIS) {
        int sx = mx + mw - 22;
        int sb_h = list_h;
        ui_fill_round(sx, y0, 8, sb_h, 4, st.card);
        int th = sb_h * OPT_POPUP_VIS / g_pop.count;
        if (th < 28) th = 28;
        int max_top = g_pop.count - OPT_POPUP_VIS;
        int ty = y0 + (max_top > 0 ? ((sb_h - th) * g_pop.top / max_top) : 0);
        ui_fill_round(sx, ty, 8, th, 4, st.accent);
    }

    ui_draw_text(F_XS, TR("上下 选择   A 确认   B 取消", "Up/Down Select   A Confirm   B Cancel"),
                 WIN_W / 2, my + mh - ftr_h + (ftr_h - fh_xs) / 2, mw - 40, ALIGN_CENTER, st.text_muted);
}

int opt_popup_input(int bt, int *out_idx) {
    if (!g_pop.open) return 0;
    if (bt == BT_UP) {
        g_pop.sel = (g_pop.sel + g_pop.count - 1) % g_pop.count;
        pop_sync_scroll();
        return 0;
    }
    if (bt == BT_DOWN) {
        g_pop.sel = (g_pop.sel + 1) % g_pop.count;
        pop_sync_scroll();
        return 0;
    }
    if (bt == BT_L1) {
        g_pop.sel -= OPT_POPUP_VIS;
        if (g_pop.sel < 0) g_pop.sel = 0;
        pop_sync_scroll();
        return 0;
    }
    if (bt == BT_R1) {
        g_pop.sel += OPT_POPUP_VIS;
        if (g_pop.sel >= g_pop.count) g_pop.sel = g_pop.count - 1;
        pop_sync_scroll();
        return 0;
    }
    if (bt == BT_A) {
        int picked = g_pop.sel;
        g_pop.open = 0;
        if (out_idx) *out_idx = picked;
        return 1;
    }
    if (bt == BT_B || bt == BT_MENU) {
        g_pop.open = 0;
        return -1;
    }
    return 0;
}
