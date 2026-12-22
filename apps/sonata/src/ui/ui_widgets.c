#define _GNU_SOURCE
#include <SDL.h>
#include <SDL_ttf.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app_state.h"

/* ============================ toast ============================ */
char   toast_msg[120];
Uint32 toast_t;

void ui_toast(const char *m) {
    snprintf(toast_msg, sizeof toast_msg, "%s", m);
    toast_t = SDL_GetTicks() | 1;
}

void draw_toast(void) {
    if (!toast_msg[0]) return;
    Uint32 now = SDL_GetTicks();
    if (now - toast_t > 2600) { toast_msg[0] = 0; return; }
    SonataStyle st;
    theme_get_style(&st);
    int w = chain_width(F_M, toast_msg) + S(48); if (w > W - S(60)) w = W - S(60);
    int h = S(52), x = (W - w) / 2, y = H - S(124);
    fill_round(x, y, w, h, S(st.panel_radius), st.modal_bg.r, st.modal_bg.g, st.modal_bg.b, 240);
    draw_round_outline(x, y, w, h, S(st.panel_radius), 1, st.focus_ring.r, st.focus_ring.g, st.focus_ring.b, 200);
    draw_text_vcenter(F_M, toast_msg, W / 2, y, h, w - S(30), 1, ACCENT);
}

/* ============================ scrollbar ============================ */
/* V3: 4px translucent rounded scrollbar for long lists and modals */
void draw_scrollbar(int x, int y, int h, float pos, int visible, int total) {
    if (total <= visible || visible <= 0 || h <= S(20)) return;
    SonataStyle st;
    theme_get_style(&st);
    int w = S(4); if (w < 3) w = 3;
    int rad = w / 2; if (rad < 1) rad = 1;
    fill_round(x, y, w, h, rad, st.card_border.r, st.card_border.g, st.card_border.b, 140);
    int thumb_h = h * visible / total;
    if (thumb_h < S(26)) thumb_h = S(26);
    if (thumb_h > h) thumb_h = h;
    float max_pos = (float)(total - visible);
    float frac = (max_pos > 0.f) ? (pos / max_pos) : 0.f;
    if (frac < 0.f) frac = 0.f; else if (frac > 1.f) frac = 1.f;
    int thumb_y = y + (int)((h - thumb_h) * frac + 0.5f);
    fill_round(x, thumb_y, w, thumb_h, rad, st.accent.r, st.accent.g, st.accent.b, 210);
}

/* ============================ footer & headers ============================ */
/* V3: Footer key-cap pills ("[A]" + soft action text) */
void draw_footer_pills_a(const char *hint, int y_bar, int bar_h, int draw_bg, int alpha) {
    if (alpha <= 0) return;
    if (alpha > 255) alpha = 255;
    SonataStyle st;
    theme_get_style(&st);
    if (draw_bg) {
        fill(0, y_bar, W, bar_h, st.bar.r, st.bar.g, st.bar.b, alpha);
        fill(0, y_bar, W, 1, st.card_border.r, st.card_border.g, st.card_border.b, alpha);
    }
    if (!hint || !hint[0]) return;

    typedef struct { char key[40]; char desc[64]; int kw, dw, has_key; } PillSeg;
    static PillSeg cached_segs[12];
    static int cached_nseg = 0, cached_total_w = 0, cached_w = -1;
    static uint32_t cached_hash = 0;
    const int gap_kd = S(6), gap_seg = S(16);
    uint32_t h_key = fnv1a_str(hint) ^ (uint32_t)(W * 131);
    if (h_key != cached_hash || cached_w != W) {
        cached_hash = h_key;
        cached_w = W;
        cached_nseg = 0;
        cached_total_w = 0;
        const char *p = hint;
        while (*p && cached_nseg < 12) {
            while (*p == ' ') p++;
            if (!*p) break;
            const char *sep = strstr(p, "  ");
            size_t slen = sep ? (size_t)(sep - p) : strlen(p);
            char raw[104];
            if (slen >= sizeof(raw)) slen = sizeof(raw) - 1;
            memcpy(raw, p, slen);
            raw[slen] = '\0';
            while (slen > 0 && raw[slen - 1] == ' ') raw[--slen] = '\0';

            char *sp = strchr(raw, ' ');
            if (sp && raw[0] != '(') {
                char *next = sp;
                while (*next == ' ') next++;
                if (next[0] == '/' && (next[1] == ' ' || next[1] == '\0')) {
                    char *after = next + 1;
                    while (*after == ' ') after++;
                    char *sp2 = strchr(after, ' ');
                    if (sp2) sp = sp2;
                }
                *sp = '\0';
                const char *desc = sp + 1;
                while (*desc == ' ') desc++;
                snprintf(cached_segs[cached_nseg].key, sizeof(cached_segs[0].key), "%s", raw);
                snprintf(cached_segs[cached_nseg].desc, sizeof(cached_segs[0].desc), "%s", desc);
                cached_segs[cached_nseg].has_key = 1;
                int kw = chain_width(F_S, cached_segs[cached_nseg].key) + S(14);
                if (kw < S(26)) kw = S(26);
                int dw = desc[0] ? chain_width(F_S, desc) : 0;
                cached_segs[cached_nseg].kw = kw;
                cached_segs[cached_nseg].dw = dw;
                int sw = kw + (dw > 0 ? gap_kd + dw : 0);
                if (cached_total_w + (cached_nseg ? gap_seg : 0) + sw > W - S(28)) break;
                cached_total_w += (cached_nseg ? gap_seg : 0) + sw;
                cached_nseg++;
            } else {
                cached_segs[cached_nseg].key[0] = '\0';
                snprintf(cached_segs[cached_nseg].desc, sizeof(cached_segs[0].desc), "%s", raw);
                cached_segs[cached_nseg].has_key = 0;
                cached_segs[cached_nseg].kw = 0;
                cached_segs[cached_nseg].dw = chain_width(F_S, raw);
                if (cached_total_w + (cached_nseg ? gap_seg : 0) + cached_segs[cached_nseg].dw > W - S(28)) break;
                cached_total_w += (cached_nseg ? gap_seg : 0) + cached_segs[cached_nseg].dw;
                cached_nseg++;
            }
            if (!sep) break;
            p = sep + 2;
        }
    }
    const PillSeg *segs = cached_segs;
    int nseg = cached_nseg, total_w = cached_total_w;

    int fh = fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(24);
    int ph = fh + S(4);
    if (ph < S(24)) ph = S(24);
    if (ph > bar_h - S(6)) ph = bar_h - S(6);
    int py = y_bar + (bar_h - ph) / 2;
    int x = (W - total_w) / 2;
    if (x < S(14)) x = S(14);

    int pill_bg_a = (draw_bg ? 245 : 215) * alpha / 255;
    int pill_bd_a = (draw_bg ? 235 : 200) * alpha / 255;
    for (int i = 0; i < nseg; i++) {
        if (segs[i].has_key) {
            fill_round(x, py, segs[i].kw, ph, S(6), st.pill_bg.r, st.pill_bg.g, st.pill_bg.b, pill_bg_a);
            draw_round_outline(x, py, segs[i].kw, ph, S(6), 1, st.card_border.r, st.card_border.g, st.card_border.b, pill_bd_a);
            draw_text_vcenter_a(F_S, segs[i].key, x + segs[i].kw / 2, py, ph, segs[i].kw - S(4), 1, ACCENT, alpha);
            x += segs[i].kw;
            if (segs[i].dw > 0) {
                x += gap_kd;
                draw_text_vcenter_a(F_S, segs[i].desc, x, y_bar, bar_h, segs[i].dw + S(4), 0, GRAY, alpha);
                x += segs[i].dw;
            }
        } else {
            draw_text_vcenter_a(F_S, segs[i].desc, x, y_bar, bar_h, segs[i].dw + S(4), 0, DIM, alpha);
            x += segs[i].dw;
        }
        x += gap_seg;
    }
}

void draw_footer(const char *hint) {
    draw_footer_pills_a(hint, H - S(40), S(40), 1, 255);
}

void draw_title_header(const char *title, const char *right) {
    SonataStyle st;
    theme_get_style(&st);
    const int bar_h = S(60);
    fill(0, 0, W, bar_h, st.bar.r, st.bar.g, st.bar.b, 255);
    int tw = draw_text_vcenter(F_L, title, S(24), 0, bar_h, W / 2, 0, WHITE);
    int cl = draw_clock_battery();
    int gap = cl - S(24) - (S(24) + tw + S(24));
    if (right && right[0] && gap > S(70)) draw_text_vcenter(F_S, right, cl - S(24), 0, bar_h, gap, 2, GRAY);
    fill(0, S(59), W, 1, st.card_border.r, st.card_border.g, st.card_border.b, 255);
}

/* ============================ badges & cards ============================ */
int draw_pill_badge(int x, int y, int maxw, const char *txt, SDL_Color fg,
                    int bg_r, int bg_g, int bg_b, int bg_a,
                    int bd_r, int bd_g, int bd_b, int bd_a) {
    if (!txt || !txt[0] || maxw <= S(24)) return 0;
    int fh = fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(24);
    int ph = fh + S(8);
    if (ph < S(28)) ph = S(28);
    int tw = chain_width(F_S, txt);
    int pw = tw + S(20);
    if (pw > maxw) pw = maxw;
    int rad = ph / 2;
    fill_round(x, y, pw, ph, rad, bg_r, bg_g, bg_b, bg_a);
    draw_round_outline(x, y, pw, ph, rad, 1, bd_r, bd_g, bd_b, bd_a);
    draw_text_vcenter(F_S, txt, x + pw / 2, y, ph, pw - S(14), 1, fg);
    return pw;
}

void draw_card_frame(int x, int y, int w, int h, int rad, int sel,
                     int br, int bg_, int bb, int ar, int ag, int ab) {
    SonataStyle st;
    theme_get_style(&st);
    fill_round(x, y, w, h, rad, br, bg_, bb, 255);
    if (sel) {
        draw_round_outline(x, y, w, h, rad, S(2), ar, ag, ab, 255);
    } else {
        draw_round_outline(x, y, w, h, rad, 1, st.card_border.r, st.card_border.g, st.card_border.b, 220);
    }
}

/* ============================ on-screen keyboard ============================ */
static const char *KB[3][4] = {
    { "1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm._/" },
    { "1234567890", "QWERTYUIOP", "ASDFGHJKL-", "ZXCVBNM._/" },
    { "!@#$%^&*()", "[]{}<>|\\~`", ":;'\"?=+,.-", "/_:&%#@$()" }
};

void kbd_box(const Kbd *k, int x, int y, int w, int h, int focused, const char *placeholder) {
    SonataStyle sty;
    theme_get_style(&sty);
    fill_round(x, y, w, h, S(sty.card_radius), sty.card.r, sty.card.g, sty.card.b, 255);
    draw_round_outline(x, y, w, h, S(sty.card_radius), focused ? S(2) : 1,
                       focused ? sty.focus_ring.r : sty.card_border.r,
                       focused ? sty.focus_ring.g : sty.card_border.g,
                       focused ? sty.focus_ring.b : sty.card_border.b, 240);
    int fh_l = fonts[F_L] ? TTF_FontHeight(fonts[F_L]) : S(36);
    int tx = x + S(14), ty = y + (h - fh_l) / 2, maxw = w - S(28);
    int len = (int)strlen(k->text), cur = k->cur < 0 ? 0 : k->cur > len ? len : k->cur;
    if (!len) {
        if (!focused) draw_text(F_L, placeholder, tx, ty, maxw, 0, DIM);
        else { draw_text(F_L, placeholder, tx + S(6), ty, maxw - S(6), 0, DIM); fill(tx, y + (h - S(34)) / 2, S(3), S(34), 255, 255, 255, 255); }
        return;
    }
    int st = 0; char pre[220];
    for (;;) {
        int n = cur - st; memcpy(pre, k->text + st, (size_t)n); pre[n] = 0;
        if (st >= cur || chain_width(F_L, pre) <= maxw - S(30)) break;
        st++; while (st < len && ((unsigned char)k->text[st] & 0xC0) == 0x80) st++;
    }
    draw_text(F_L, k->text + st, tx, ty, maxw, 0, WHITE);
    if (focused) fill(tx + chain_width(F_L, pre), y + (h - S(34)) / 2, S(3), S(34), 255, 255, 255, 255);
}

void kbd_draw(const Kbd *k, int x0, int y0, int kw, int kh, int focused, const char *a3, const char *a4) {
    SonataStyle st;
    theme_get_style(&st);
    int f = kw >= S(70) ? F_L : F_M, rad = kw / 6;
    for (int ry = 0; ry < 4; ry++) for (int cx = 0; cx < 10; cx++) {
        int x = x0 + cx * kw, y = y0 + ry * kh, sel = focused && k->y == ry && k->x == cx;
        SDL_Color kc = sel ? st.card_sel : st.card;
        fill_round(x + 2, y + 2, kw - 4, kh - 4, rad, kc.r, kc.g, kc.b, 255);
        char ch[2] = { KB[k->layer][ry][cx], 0 };
        draw_text_vcenter(f, ch, x + kw / 2, y + 2, kh - 4, 0, 1, sel ? WHITE : GRAY);
        if (sel) draw_round_outline(x + 2, y + 2, kw - 4, kh - 4, rad, S(2), st.focus_ring.r, st.focus_ring.g, st.focus_ring.b, 255);
        else     draw_round_outline(x + 2, y + 2, kw - 4, kh - 4, rad, 1, st.card_border.r, st.card_border.g, st.card_border.b, 180);
    }
    static const char *lname[3] = { "abc", "ABC", "#+=" };
    char l0[32]; snprintf(l0, sizeof l0, TR("键盘: %s", "Layer: %s"), lname[k->layer]);
    const char *lab[5] = { l0, TR("空格", "Space"), TR("退格", "Delete"), a3, a4 };
    int aw = 2 * kw, ay = y0 + 4 * kh + S(6), af = kw >= S(70) ? F_M : F_S;
    for (int i = 0; i < 5; i++) {
        int x = x0 + i * aw, sel = focused && k->y == 4 && k->x == i;
        SDL_Color kc = sel ? st.card_sel : st.card;
        fill_round(x + 2, ay + 2, aw - 4, kh - 4, rad, kc.r, kc.g, kc.b, 255);
        draw_text_vcenter(af, lab[i], x + aw / 2, ay + 2, kh - 4, aw - S(8), 1, sel ? WHITE : GRAY);
        if (sel) draw_round_outline(x + 2, ay + 2, aw - 4, kh - 4, rad, S(2), st.focus_ring.r, st.focus_ring.g, st.focus_ring.b, 255);
        else     draw_round_outline(x + 2, ay + 2, aw - 4, kh - 4, rad, 1, st.card_border.r, st.card_border.g, st.card_border.b, 180);
    }
}

static void kbd_insert(Kbd *k, const char *str) {
    size_t len = strlen(k->text), n = strlen(str);
    if (len + n >= sizeof k->text - 1) return;
    memmove(k->text + k->cur + n, k->text + k->cur, len - (size_t)k->cur + 1);
    memcpy(k->text + k->cur, str, n); k->cur += (int)n;
}

static void kbd_backspace(Kbd *k) {
    int c = k->cur; if (c <= 0) return;
    int p = c - 1; while (p > 0 && ((unsigned char)k->text[p] & 0xC0) == 0x80) p--;
    memmove(k->text + p, k->text + c, strlen(k->text) - (size_t)c + 1); k->cur = p;
}

static void kbd_move(Kbd *k, int d) {
    int len = (int)strlen(k->text);
    if (d < 0) { if (k->cur > 0) { int p = k->cur - 1; while (p > 0 && ((unsigned char)k->text[p] & 0xC0) == 0x80) p--; k->cur = p; } }
    else if (k->cur < len) { int p = k->cur + 1; while (p < len && ((unsigned char)k->text[p] & 0xC0) == 0x80) p++; k->cur = p; }
}

int kbd_press(Kbd *k, int bt, int edges) {
    int len = (int)strlen(k->text);
    if (k->cur > len) k->cur = len;
    if (k->cur < 0) k->cur = 0;
    int rowlen = k->y == 4 ? 5 : 10;
    switch (bt) {
    case BT_LEFT:  if (k->x > 0) k->x--; else k->x = rowlen - 1; break;
    case BT_RIGHT: if (k->x < rowlen - 1) k->x++; else if (edges) return KR_RIGHT; else k->x = 0; break;
    case BT_UP:    if (k->y == 0) { k->y = 4; k->x /= 2; } else if (k->y == 4) { k->y = 3; k->x *= 2; } else k->y--; break;
    case BT_DOWN:  if (k->y == 3) { k->y = 4; k->x /= 2; } else if (k->y == 4) { k->y = 0; k->x *= 2; } else k->y++; break;
    case BT_L1:    kbd_move(k, -1); break;
    case BT_R1:    kbd_move(k, 1); break;
    case BT_Y:     k->layer = (k->layer + 1) % 3; break;
    case BT_START: return KR_SUBMIT;
    case BT_L2: case BT_R2: return KR_CANCEL;
    case BT_B:     if (!len) return KR_CANCEL; if (k->cur > 0) { kbd_backspace(k); return KR_CHANGED; } break;
    case BT_X:     kbd_insert(k, " "); return KR_CHANGED;
    case BT_A:
        if (k->y < 4) { char ch[2] = { KB[k->layer][k->y][k->x], 0 }; kbd_insert(k, ch); return KR_CHANGED; }
        else if (k->x == 0) k->layer = (k->layer + 1) % 3;
        else if (k->x == 1) { kbd_insert(k, " "); return KR_CHANGED; }
        else if (k->x == 2) { if (k->cur > 0) { kbd_backspace(k); return KR_CHANGED; } }
        else if (k->x == 3) return KR_SUBMIT;
        else return KR_CANCEL;
        break;
    }
    return KR_NONE;
}

/* ============================ Reusable Option Popup Modal ============================ */
static struct {
    int  open;
    int  tag;
    char title[96];
    char labels[OPT_POPUP_MAX][96];
    int  count;
    int  cur;
    int  sel;
    int  top;
} g_opt_pop;
static int g_opt_pop_muted;   /* set while a page is drawn as the backdrop of another popup */

void opt_popup_mute(int on) { g_opt_pop_muted = on; }

#define OPT_POPUP_VIS 8

static void opt_popup_sync_scroll(void) {
    if (g_opt_pop.count <= OPT_POPUP_VIS) { g_opt_pop.top = 0; return; }
    if (g_opt_pop.sel < g_opt_pop.top) g_opt_pop.top = g_opt_pop.sel;
    if (g_opt_pop.sel >= g_opt_pop.top + OPT_POPUP_VIS) g_opt_pop.top = g_opt_pop.sel - OPT_POPUP_VIS + 1;
    int max_top = g_opt_pop.count - OPT_POPUP_VIS;
    if (g_opt_pop.top < 0) g_opt_pop.top = 0;
    if (g_opt_pop.top > max_top) g_opt_pop.top = max_top;
}

void opt_popup_open(int tag, const char *title, const char *const *labels, int count, int cur_idx) {
    if (!labels || count <= 0) return;
    if (count > OPT_POPUP_MAX) count = OPT_POPUP_MAX;
    g_opt_pop.open = 1;
    g_opt_pop.tag = tag;
    snprintf(g_opt_pop.title, sizeof(g_opt_pop.title), "%s", title ? title : "");
    g_opt_pop.count = count;
    for (int i = 0; i < count; i++) {
        snprintf(g_opt_pop.labels[i], sizeof(g_opt_pop.labels[i]), "%s", labels[i] ? labels[i] : "");
    }
    if (cur_idx < 0 || cur_idx >= count) cur_idx = 0;
    g_opt_pop.cur = cur_idx;
    g_opt_pop.sel = cur_idx;
    g_opt_pop.top = 0;
    opt_popup_sync_scroll();
}

int opt_popup_is_open(void) { return g_opt_pop.open; }
int opt_popup_tag(void)     { return g_opt_pop.tag; }
void opt_popup_close(void)  { g_opt_pop.open = 0; }

void opt_popup_draw(void) {
    if (!g_opt_pop.open || g_opt_pop.count <= 0 || g_opt_pop_muted) return;
    SonataStyle st;
    theme_get_style(&st);
    fill(0, 0, W, H, st.modal_scrim.r, st.modal_scrim.g, st.modal_scrim.b, st.scrim_alpha);

    int vis = g_opt_pop.count < OPT_POPUP_VIS ? g_opt_pop.count : OPT_POPUP_VIS;
    int row_h = S(52);
    int bw = S(640);
    int bh = S(116) + vis * row_h;
    int bx = (W - bw) / 2;
    int by = (H - bh) / 2;

    fill_round(bx, by, bw, bh, S(st.panel_radius), st.modal_bg.r, st.modal_bg.g, st.modal_bg.b, 250);
    draw_round_outline(bx, by, bw, bh, S(st.panel_radius), S(2), st.focus_ring.r, st.focus_ring.g, st.focus_ring.b, 240);
    draw_text_vcenter(F_M, g_opt_pop.title, bx + S(24), by + S(10), S(48), bw - S(48), 0, WHITE);

    int list_y = by + S(66);
    int card_w = bw - S(52);
    int cx = bx + S(24);
    int fh_s = fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(24);
    const char *on_tag = TR("[当前]", "[ON]");
    int on_w = chain_width(F_S, on_tag) + S(20);

    for (int k = 0; k < vis; k++) {
        int i = g_opt_pop.top + k;
        if (i >= g_opt_pop.count) break;
        int y = list_y + k * row_h;
        int sel = (i == g_opt_pop.sel);
        int is_cur = (i == g_opt_pop.cur);
        SDL_Color bgc = sel ? st.card_sel : st.card;
        draw_card_frame(cx, y + S(2), card_w, row_h - S(6), S(9), sel,
                        bgc.r, bgc.g, bgc.b, st.focus_ring.r, st.focus_ring.g, st.focus_ring.b);
        draw_text(F_S, g_opt_pop.labels[i], cx + S(18), y + S(2) + (row_h - S(6) - fh_s) / 2,
                  card_w - S(36) - (is_cur ? on_w : 0), 0, sel ? WHITE : GRAY);
        if (is_cur) {
            draw_text(F_S, on_tag, cx + card_w - S(16), y + S(2) + (row_h - S(6) - fh_s) / 2,
                      on_w, 2, ACCENT);
        }
    }

    draw_scrollbar(bx + bw - S(14), list_y + S(2), vis * row_h - S(8), (float)g_opt_pop.top, vis, g_opt_pop.count);
    draw_text_vcenter(F_S, TR("A 确认   B 取消", "A Confirm   B Cancel"),
                      W / 2, by + bh - S(42), S(34), bw - S(40), 1, DIM);
}

int opt_popup_press(int bt, int *out_idx) {
    if (!g_opt_pop.open) return 0;
    switch (bt) {
    case BT_UP: case BT_L2:
        g_opt_pop.sel = (g_opt_pop.sel + g_opt_pop.count - 1) % g_opt_pop.count;
        opt_popup_sync_scroll();
        return 0;
    case BT_DOWN: case BT_R2:
        g_opt_pop.sel = (g_opt_pop.sel + 1) % g_opt_pop.count;
        opt_popup_sync_scroll();
        return 0;
    case BT_L1: case BT_LEFT:
        g_opt_pop.sel = (g_opt_pop.sel >= OPT_POPUP_VIS) ? (g_opt_pop.sel - OPT_POPUP_VIS) : 0;
        opt_popup_sync_scroll();
        return 0;
    case BT_R1: case BT_RIGHT:
        g_opt_pop.sel = (g_opt_pop.sel + OPT_POPUP_VIS < g_opt_pop.count) ? (g_opt_pop.sel + OPT_POPUP_VIS) : (g_opt_pop.count - 1);
        opt_popup_sync_scroll();
        return 0;
    case BT_A:
        if (out_idx) *out_idx = g_opt_pop.sel;
        g_opt_pop.open = 0;
        return 1;
    case BT_B: case BT_MENU:
        g_opt_pop.open = 0;
        return -1;
    }
    return 0;
}
