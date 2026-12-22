/* bu_dim on top of brick_ui's own renderer and font cache (desktop, Jellyfin) */
#include "bu_dim.h"

static void gfx_fill(void *ctx, int x, int y, int w, int h, int radius, BuColor c) {
    (void)ctx;
    if (radius > 0) bu_fill_round_rect(x, y, w, h, radius, c);
    else bu_fill_rect(x, y, w, h, c);
}

static void gfx_text(void *ctx, int size, const char *s, int x, int y, int maxw, int lines,
                     BuTextAlign align, BuColor c) {
    static const BuFontSlot FONT[3] = { BU_FONT_XS, BU_FONT_S, BU_FONT_M };
    static const int LINE_H[3] = { 34, 40, 48 };
    (void)ctx;
    if (lines > 1) bu_draw_text_wrap(FONT[size], s, x, y, maxw, lines * LINE_H[size], align, c);
    else bu_draw_text(FONT[size], s, x, y, maxw, align, c);
}

void bu_dim_draw_gfx(const BuDimModel *m) {
    static const BuDimCanvas CANVAS = { 0, gfx_fill, gfx_text };
    bu_gfx_skip_dim_overlay();  /* the page is already dark */
    bu_dim_draw(&CANVAS, m);
}
