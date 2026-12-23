/* Drawing calls as a text list, so a host test can check what a page says and
 * tools/ui_record_png.py can turn it into a picture. Include from one file of a test program. */
#pragma once
#include "brick_ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char   ui_log[65536];
static size_t ui_len;
static BuTheme ui_theme;

static void ui_add(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#include <stdarg.h>
static void ui_add(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(ui_log + ui_len, sizeof(ui_log) - ui_len, fmt, ap);
    va_end(ap);
    if (n > 0 && ui_len + (size_t)n < sizeof(ui_log)) ui_len += (size_t)n;
}

static void ui_frame(void) { ui_len = 0; ui_log[0] = 0; }
static int  ui_has(const char *text) { return strstr(ui_log, text) != NULL; }

static void ui_dump(const char *name) {
    const char *dir = getenv("UI_DUMP");
    if (!dir) return;
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.draw", dir, name);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fwrite(ui_log, 1, ui_len, f);
    fclose(f);
}

static void ui_theme_init(void) {
    static const struct { int tok; uint8_t r, g, b; } c[] = {
        { BU_COL_BG, 14, 18, 26 },        { BU_COL_BG_ALT, 22, 28, 38 },     { BU_COL_CARD, 30, 38, 52 },
        { BU_COL_CARD_SEL, 46, 60, 84 },  { BU_COL_CARD_BORDER, 58, 70, 92 }, { BU_COL_ACCENT, 240, 178, 92 },
        { BU_COL_ACCENT_2, 110, 190, 220 }, { BU_COL_TEXT, 240, 240, 236 },  { BU_COL_TEXT_SUB, 176, 182, 194 },
        { BU_COL_TEXT_MUTED, 120, 128, 144 }, { BU_COL_FOCUS_RING, 240, 178, 92 }, { BU_COL_MODAL_BG, 26, 32, 46 },
    };
    for (size_t i = 0; i < sizeof(c) / sizeof(c[0]); i++) ui_theme.colors[c[i].tok] = (BuColor){ c[i].r, c[i].g, c[i].b, 255 };
    ui_theme.layout.card_radius = 14;
    ui_theme.popup.panel_radius = 16;
}

#define UI_RGB(c) (c).r, (c).g, (c).b

const BuTheme *bu_theme_get_active(void) { return &ui_theme; }
BuColor bu_theme_color(BuColorToken t) { return ui_theme.colors[t]; }
BuLang bu_lang_get(void) { return BU_LANG_ZH; }
const char *bu_tr(const char *zh, const char *en) { (void)en; return zh; }

void bu_fill_round_rect(int x, int y, int w, int h, int r, BuColor c) { ui_add("R\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\n", x, y, w, h, r, UI_RGB(c)); }
void bu_fill_rect(int x, int y, int w, int h, BuColor c) { bu_fill_round_rect(x, y, w, h, 0, c); }
void bu_fill_circle(int x, int y, int r, BuColor c) { bu_fill_round_rect(x - r, y - r, 2 * r, 2 * r, r, c); }
void bu_draw_round_outline(int x, int y, int w, int h, int r, int t, BuColor c) { ui_add("O\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\n", x, y, w, h, r, t, UI_RGB(c)); }
void bu_draw_ring(int x, int y, int r, int t, BuColor c) { bu_draw_round_outline(x - r, y - r, 2 * r, 2 * r, r, t, c); }
void bu_fill_quad(float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3, BuColor c) {
    ui_add("Q\t%.0f\t%.0f\t%.0f\t%.0f\t%.0f\t%.0f\t%.0f\t%.0f\t%d\t%d\t%d\n", x0, y0, x1, y1, x2, y2, x3, y3, UI_RGB(c));
}
static void ui_text(BuFontSlot s, const char *t, int x, int y, int box_h, int maxw, BuTextAlign a, BuColor c) {
    int px = s == BU_FONT_XL ? 40 : s == BU_FONT_L ? 32 : s == BU_FONT_M ? 26 : s == BU_FONT_S ? 22 : 18;
    if (t && t[0]) ui_add("T\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%s\n", x, y, maxw, box_h, px, a, UI_RGB(c), t);
}
int bu_draw_text(BuFontSlot s, const char *t, int x, int y, int maxw, BuTextAlign a, BuColor c) { ui_text(s, t, x, y, 0, maxw, a, c); return 0; }
int bu_draw_text_vcenter(BuFontSlot s, const char *t, int x, int y, int h, int maxw, BuTextAlign a, BuColor c) { ui_text(s, t, x, y, h, maxw, a, c); return 0; }
int bu_draw_text_wrap(BuFontSlot s, const char *t, int x, int y, int maxw, int maxh, BuTextAlign a, BuColor c) { (void)maxh; ui_text(s, t, x, y, 0, maxw, a, c); return 0; }
void bu_draw_modal_backdrop(float alpha) { (void)alpha; ui_add("B\n"); }
void bu_anim_eval(const BuAnimSpec *s, uint32_t ms, int reduced, BuAnimEval *out) { (void)s; (void)ms; (void)reduced; memset(out, 0, sizeof(*out)); out->alpha_mul = 1.0f; }
void bu_anim_apply_rect(const BuAnimEval *e, int x, int y, int w, int h, int *ox, int *oy, int *ow, int *oh) { (void)e; *ox = x; *oy = y; *ow = w; *oh = h; }
