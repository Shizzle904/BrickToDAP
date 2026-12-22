#define _POSIX_C_SOURCE 200809L

#include "osd_render.h"
#include "disp_layer.h"
#include "brick_ui.h"

#include <SDL.h>
#include <SDL_ttf.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

#define OSD_TOAST_PATH "/tmp/trimui_osd/osd_toast_msg"
#define OSD_PNG_TMP    "/tmp/pt_osd_tmp.png"
#define OSD_PNG_0      "/tmp/pt_osd_0.png"
#define OSD_PNG_1      "/tmp/pt_osd_1.png"
#define OSD_MENU_PNG_0 "/tmp/pt_osd_menu_0.png"
#define OSD_MENU_PNG_1 "/tmp/pt_osd_menu_1.png"
#define OSD_NOTE_PNG_0 "/tmp/pt_osd_note_0.png"
#define OSD_NOTE_PNG_1 "/tmp/pt_osd_note_1.png"

#define SCREEN_W 1024
#define SCREEN_H 768

typedef struct {
    uint8_t r, g, b, a;
} Rgba;

typedef struct {
    int      w;
    int      h;
    uint8_t *px;  /* RGBA8888, w * h * 4 */
    size_t   cap; /* Allocated byte capacity */
} Canvas;

static TTF_Font *g_f_xs = NULL; /* 14px HUD */
static TTF_Font *g_f_sm = NULL; /* 16px HUD */
static TTF_Font *g_f_md = NULL; /* 18px HUD */
static TTF_Font *g_mf_xs = NULL; /* 20px Overlay footer / telemetry / badge */
static TTF_Font *g_mf_sm = NULL; /* 24px Overlay rows / notice */
static TTF_Font *g_mf_md = NULL; /* 28px Overlay header title */
static int       g_ttf_owned = 0;
static int       g_png_flip = 0;
static int       g_menu_flip = 0;
static int       g_note_flip = 0;

static Canvas    g_osd_cv  = {0};
static Canvas    g_menu_cv = {0};
static Canvas    g_scrim_cv = {0};   /* full screen: scrim plus the menu panel */
static Canvas    g_note_cv = {0};
static uint8_t  *g_png_raw     = NULL;
static size_t    g_png_raw_cap = 0;
static uint8_t  *g_png_zbuf    = NULL;
static size_t    g_png_zcap    = 0;

/* ---------------- Fast Zlib RGBA PNG Encoder (Z_BEST_SPEED) ---------------- */

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >>  8) & 0xFFu);
    p[3] = (uint8_t)( v        & 0xFFu);
}

static int write_chunk(FILE *fp, const char type[4], const uint8_t *data, uint32_t len) {
    uint8_t hdr[8];
    put_be32(hdr, len);
    memcpy(hdr + 4, type, 4);
    if (fwrite(hdr, 1, 8, fp) != 8) return -1;
    if (len > 0 && fwrite(data, 1, len, fp) != len) return -1;
    uLong crc = crc32(0L, (const Bytef *)type, 4);
    if (len > 0) crc = crc32(crc, (const Bytef *)data, (uInt)len);
    uint8_t cbuf[4];
    put_be32(cbuf, (uint32_t)crc);
    if (fwrite(cbuf, 1, 4, fp) != 4) return -1;
    return 0;
}

static int save_canvas_png(const Canvas *c, const char *path) {
    if (!c || !c->px || c->w <= 0 || c->h <= 0) return -1;
    size_t row_bytes = 1u + (size_t)c->w * 4u;
    size_t raw_len   = (size_t)c->h * row_bytes;
    if (raw_len > g_png_raw_cap) {
        uint8_t *nb = (uint8_t *)realloc(g_png_raw, raw_len);
        if (!nb) return -1;
        g_png_raw = nb;
        g_png_raw_cap = raw_len;
    }

    for (int y = 0; y < c->h; y++) {
        uint8_t *dst = g_png_raw + (size_t)y * row_bytes;
        const uint8_t *src = c->px + (size_t)y * (size_t)c->w * 4u;
        size_t w4 = (size_t)c->w * 4u;
        dst[0] = 1; /* filter type 1 (Sub, bpp=4) so Z_RLE encodes solid spans as 0s */
        for (size_t x = 0; x < 4u && x < w4; x++) {
            dst[1u + x] = src[x];
        }
        for (size_t x = 4u; x < w4; x++) {
            dst[1u + x] = (uint8_t)(src[x] - src[x - 4u]);
        }
    }

    uLongf zlen = (uLongf)compressBound((uLong)raw_len) + 64u;
    if ((size_t)zlen > g_png_zcap) {
        uint8_t *zb = (uint8_t *)realloc(g_png_zbuf, (size_t)zlen);
        if (!zb) return -1;
        g_png_zbuf = zb;
        g_png_zcap = (size_t)zlen;
    }

    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (deflateInit2(&zs, 1, Z_DEFLATED, 15, 8, Z_RLE) != Z_OK) {
        return -1;
    }
    zs.next_in   = (Bytef *)g_png_raw;
    zs.avail_in  = (uInt)raw_len;
    zs.next_out  = (Bytef *)g_png_zbuf;
    zs.avail_out = (uInt)g_png_zcap;
    int zrc = deflate(&zs, Z_FINISH);
    uLongf zout_len = (uLongf)zs.total_out;
    deflateEnd(&zs);
    if (zrc != Z_STREAM_END) {
        return -1;
    }
    zlen = zout_len;

    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;

    static const uint8_t SIG[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    int rc = 0;
    if (fwrite(SIG, 1, 8, fp) != 8) rc = -1;

    uint8_t ihdr[13];
    put_be32(ihdr + 0, (uint32_t)c->w);
    put_be32(ihdr + 4, (uint32_t)c->h);
    ihdr[8]  = 8; /* bit depth */
    ihdr[9]  = 6; /* RGBA */
    ihdr[10] = 0;
    ihdr[11] = 0;
    ihdr[12] = 0;
    if (rc == 0) rc = write_chunk(fp, "IHDR", ihdr, 13);
    if (rc == 0) rc = write_chunk(fp, "IDAT", g_png_zbuf, (uint32_t)zlen);
    if (rc == 0) rc = write_chunk(fp, "IEND", NULL, 0);

    fclose(fp);
    return rc;
}

/* ---------------- Pure-CPU RGBA Drawing & 128-Slot Text Alpha Cache ---------------- */

static int canvas_ensure(Canvas *c, int w, int h) {
    size_t need = (size_t)w * (size_t)h * 4u;
    if (need > c->cap) {
        uint8_t *nb = (uint8_t *)realloc(c->px, need);
        if (!nb) return -1;
        c->px = nb;
        c->cap = need;
    }
    c->w = w;
    c->h = h;
    memset(c->px, 0, need);
    return 0;
}

static void canvas_free(Canvas *c) {
    free(c->px);
    c->px = NULL;
    c->w = c->h = 0;
    c->cap = 0;
}

static inline Rgba bu_to_rgba(BuColor c, int alpha_override) {
    return (Rgba){ c.r, c.g, c.b, (alpha_override >= 0) ? (uint8_t)alpha_override : c.a };
}

static inline void blend_px(Canvas *c, int x, int y, Rgba s) {
    if (x < 0 || y < 0 || x >= c->w || y >= c->h || s.a == 0) return;
    uint8_t *d = c->px + ((size_t)y * (size_t)c->w + (size_t)x) * 4u;
    if (s.a == 255 || d[3] == 0) {
        d[0] = s.r; d[1] = s.g; d[2] = s.b; d[3] = s.a;
        return;
    }
    uint32_t sa = s.a;
    uint32_t da = d[3];
    uint32_t inv_sa = 255u - sa;
    uint32_t out_a = sa + (da * inv_sa + 127u) / 255u;
    if (out_a == 0) return;
    d[0] = (uint8_t)((s.r * sa + d[0] * da * inv_sa / 255u) / out_a);
    d[1] = (uint8_t)((s.g * sa + d[1] * da * inv_sa / 255u) / out_a);
    d[2] = (uint8_t)((s.b * sa + d[2] * da * inv_sa / 255u) / out_a);
    d[3] = (uint8_t)out_a;
}

static void c_fill_rect(Canvas *c, int x, int y, int w, int h, Rgba col) {
    if (col.a == 0 || !c || !c->px) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = (x + w > c->w) ? c->w : (x + w);
    int y1 = (y + h > c->h) ? c->h : (y + h);
    if (x0 >= x1 || y0 >= y1) return;

    if (col.a == 255) {
        for (int py = y0; py < y1; py++) {
            uint8_t *d = c->px + ((size_t)py * (size_t)c->w + (size_t)x0) * 4u;
            for (int px = x0; px < x1; px++, d += 4) {
                d[0] = col.r; d[1] = col.g; d[2] = col.b; d[3] = 255;
            }
        }
        return;
    }

    const uint32_t sa = col.a;
    const uint32_t inv_sa = 255u - sa;
    const uint32_t sr = (uint32_t)col.r * sa;
    const uint32_t sg = (uint32_t)col.g * sa;
    const uint32_t sb = (uint32_t)col.b * sa;
    for (int py = y0; py < y1; py++) {
        uint8_t *d = c->px + ((size_t)py * (size_t)c->w + (size_t)x0) * 4u;
        for (int px = x0; px < x1; px++, d += 4) {
            uint32_t da = d[3];
            if (da == 0) {
                d[0] = col.r; d[1] = col.g; d[2] = col.b; d[3] = col.a;
            } else if (da >= 220u) {
                d[0] = (uint8_t)((sr + (uint32_t)d[0] * inv_sa + 128u) >> 8);
                d[1] = (uint8_t)((sg + (uint32_t)d[1] * inv_sa + 128u) >> 8);
                d[2] = (uint8_t)((sb + (uint32_t)d[2] * inv_sa + 128u) >> 8);
                uint32_t out_a = sa + ((da * inv_sa + 127u) >> 8);
                d[3] = (uint8_t)(out_a > 255u ? 255u : out_a);
            } else {
                uint32_t out_a = sa + (da * inv_sa + 127u) / 255u;
                if (out_a > 0) {
                    d[0] = (uint8_t)((sr + (uint32_t)d[0] * da * inv_sa / 255u) / out_a);
                    d[1] = (uint8_t)((sg + (uint32_t)d[1] * da * inv_sa / 255u) / out_a);
                    d[2] = (uint8_t)((sb + (uint32_t)d[2] * da * inv_sa / 255u) / out_a);
                    d[3] = (uint8_t)out_a;
                }
            }
        }
    }
}

static void c_draw_rect(Canvas *c, int x, int y, int w, int h, Rgba col) {
    if (col.a == 0 || w <= 0 || h <= 0) return;
    c_fill_rect(c, x, y, w, 1, col);
    c_fill_rect(c, x, y + h - 1, w, 1, col);
    c_fill_rect(c, x, y + 1, 1, h - 2, col);
    c_fill_rect(c, x + w - 1, y + 1, 1, h - 2, col);
}

static void c_draw_rect_thick(Canvas *c, int x, int y, int w, int h, int t, Rgba col) {
    if (col.a == 0 || w <= 0 || h <= 0 || t <= 0) return;
    if (t * 2 >= w || t * 2 >= h) {
        c_fill_rect(c, x, y, w, h, col);
        return;
    }
    c_fill_rect(c, x, y, w, t, col);
    c_fill_rect(c, x, y + h - t, w, t, col);
    c_fill_rect(c, x, y + t, t, h - 2 * t, col);
    c_fill_rect(c, x + w - t, y + t, t, h - 2 * t, col);
}

static void c_clip_rounded_corners(Canvas *c, int r) {
    if (!c || !c->px || r <= 1) return;
    if (r > 16) r = 16;
    for (int dy = 0; dy < r; dy++) {
        for (int dx = 0; dx < r; dx++) {
            int dist2 = (r - 1 - dx) * (r - 1 - dx) + (r - 1 - dy) * (r - 1 - dy);
            if (dist2 > r * r) {
                int xs[2] = { dx, c->w - 1 - dx };
                int ys[2] = { dy, c->h - 1 - dy };
                for (int i = 0; i < 2; i++) {
                    for (int j = 0; j < 2; j++) {
                        int px = xs[i], py = ys[j];
                        if (px >= 0 && px < c->w && py >= 0 && py < c->h) {
                            uint8_t *d = c->px + ((size_t)py * (size_t)c->w + (size_t)px) * 4u;
                            d[0] = d[1] = d[2] = d[3] = 0;
                        }
                    }
                }
            }
        }
    }
}

static void c_draw_panel_col(Canvas *c, Rgba bg, Rgba bd, int radius) {
    if (bg.a == 0) return;
    c_fill_rect(c, 0, 0, c->w, c->h, bg);
    c_draw_rect(c, 0, 0, c->w, c->h, bd);
    c_clip_rounded_corners(c, radius);
}

static void c_draw_panel(Canvas *c, uint8_t bg_alpha) {
    if (bg_alpha == 0) return;
    const BuTheme *th = bu_theme_get_active();
    Rgba bg = bu_to_rgba(th->colors[BU_COL_MODAL_BG], bg_alpha);
    int bda = (int)bg_alpha + 40;
    if (bda > 235) bda = 235;
    Rgba bd = bu_to_rgba(th->colors[BU_COL_FOCUS_RING], bda);
    int rad = th->layout.card_radius;
    if (rad < 2) rad = 2;
    if (rad > 10) rad = 10;
    c_draw_panel_col(c, bg, bd, rad);
}

static void c_draw_line(Canvas *c, int x0, int y0, int x1, int y1, Rgba col) {
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        blend_px(c, x0, y0, col);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

/* ---------------- Anti-aliased round shapes (overlay chrome follows the desktop skin) ---------------- */

static inline Rgba rgba_a(Rgba c, float k) {
    int a = (int)(c.a * k + 0.5f);
    c.a = (uint8_t)(a < 0 ? 0 : (a > 255 ? 255 : a));
    return c;
}

static Rgba rgba_mix(Rgba a, Rgba b, float t) {
    Rgba o;
    o.r = (uint8_t)(a.r + (b.r - a.r) * t);
    o.g = (uint8_t)(a.g + (b.g - a.g) * t);
    o.b = (uint8_t)(a.b + (b.b - a.b) * t);
    o.a = (uint8_t)(a.a + (b.a - a.a) * t);
    return o;
}

static float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

/* Coverage of pixel (dx,dy) inside a radius-r quarter circle whose centre is at (r,r) */
static float corner_cov(int dx, int dy, int r, float inset) {
    float fx = (float)r - ((float)dx + 0.5f);
    float fy = (float)r - ((float)dy + 0.5f);
    return clamp01(((float)r - inset) - sqrtf(fx * fx + fy * fy) + 0.5f);
}

static void c_fill_round_rect(Canvas *c, int x, int y, int w, int h, int r, Rgba col) {
    if (!c || !c->px || w <= 0 || h <= 0 || col.a == 0) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (r <= 0) { c_fill_rect(c, x, y, w, h, col); return; }
    c_fill_rect(c, x, y + r, w, h - 2 * r, col);
    for (int dy = 0; dy < r; dy++) {
        c_fill_rect(c, x + r, y + dy, w - 2 * r, 1, col);
        c_fill_rect(c, x + r, y + h - 1 - dy, w - 2 * r, 1, col);
        for (int dx = 0; dx < r; dx++) {
            float k = corner_cov(dx, dy, r, 0.0f);
            if (k <= 0.0f) continue;
            Rgba p = rgba_a(col, k);
            blend_px(c, x + dx, y + dy, p);
            blend_px(c, x + w - 1 - dx, y + dy, p);
            blend_px(c, x + dx, y + h - 1 - dy, p);
            blend_px(c, x + w - 1 - dx, y + h - 1 - dy, p);
        }
    }
}

static void c_round_outline(Canvas *c, int x, int y, int w, int h, int r, int t, Rgba col) {
    if (!c || !c->px || w <= 0 || h <= 0 || t <= 0 || col.a == 0) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (r < t) { c_draw_rect_thick(c, x, y, w, h, t, col); return; }
    c_fill_rect(c, x + r, y, w - 2 * r, t, col);
    c_fill_rect(c, x + r, y + h - t, w - 2 * r, t, col);
    c_fill_rect(c, x, y + r, t, h - 2 * r, col);
    c_fill_rect(c, x + w - t, y + r, t, h - 2 * r, col);
    for (int dy = 0; dy < r; dy++) {
        for (int dx = 0; dx < r; dx++) {
            float k = corner_cov(dx, dy, r, 0.0f) - corner_cov(dx, dy, r, (float)t);
            if (k <= 0.0f) continue;
            Rgba p = rgba_a(col, k);
            blend_px(c, x + dx, y + dy, p);
            blend_px(c, x + w - 1 - dx, y + dy, p);
            blend_px(c, x + dx, y + h - 1 - dy, p);
            blend_px(c, x + w - 1 - dx, y + h - 1 - dy, p);
        }
    }
}

static void c_fill_circle(Canvas *c, int cx, int cy, int r, Rgba col) {
    if (r <= 0) return;
    for (int dy = -r - 1; dy <= r + 1; dy++) {
        for (int dx = -r - 1; dx <= r + 1; dx++) {
            float k = clamp01((float)r - sqrtf((float)(dx * dx + dy * dy)) + 0.5f);
            if (k > 0.0f) blend_px(c, cx + dx, cy + dy, rgba_a(col, k));
        }
    }
}

static void c_ring(Canvas *c, int cx, int cy, int r, int t, Rgba col) {
    for (int dy = -r - 1; dy <= r + 1; dy++) {
        for (int dx = -r - 1; dx <= r + 1; dx++) {
            float d = sqrtf((float)(dx * dx + dy * dy));
            float k = clamp01((float)r - d + 0.5f) - clamp01((float)(r - t) - d + 0.5f);
            if (k > 0.0f) blend_px(c, cx + dx, cy + dy, rgba_a(col, k));
        }
    }
}

#define TEXT_CACHE_CAP 192

typedef struct {
    TTF_Font *font;
    char      text[96];
    uint8_t  *alpha;
    int       w;
    int       h;
    uint32_t  last_use;
} TextAlphaEntry;

static TextAlphaEntry g_txt_cache[TEXT_CACHE_CAP];
static uint32_t       g_txt_tick = 0;

static void text_cache_clear(void) {
    for (int i = 0; i < TEXT_CACHE_CAP; i++) {
        free(g_txt_cache[i].alpha);
        g_txt_cache[i].alpha = NULL;
        g_txt_cache[i].font = NULL;
        g_txt_cache[i].text[0] = '\0';
        g_txt_cache[i].w = g_txt_cache[i].h = 0;
        g_txt_cache[i].last_use = 0;
    }
    g_txt_tick = 0;
}

static void blit_alpha_tinted(Canvas *c, const uint8_t *amap, int w, int h,
                              int dx, int dy, Rgba tint) {
    if (!amap || w <= 0 || h <= 0 || tint.a == 0 || !c || !c->px) return;
    int x0 = dx < 0 ? -dx : 0;
    int y0 = dy < 0 ? -dy : 0;
    int x1 = (dx + w > c->w) ? (c->w - dx) : w;
    int y1 = (dy + h > c->h) ? (c->h - dy) : h;
    if (x0 >= x1 || y0 >= y1) return;

    for (int y = y0; y < y1; y++) {
        const uint8_t *row = amap + (size_t)y * (size_t)w;
        uint8_t *d = c->px + ((size_t)(dy + y) * (size_t)c->w + (size_t)(dx + x0)) * 4u;
        for (int x = x0; x < x1; x++, d += 4) {
            uint8_t a = row[x];
            if (a == 0) continue;
            uint32_t sa = (tint.a == 255) ? (uint32_t)a : (((uint32_t)a * (uint32_t)tint.a + 127u) / 255u);
            if (sa == 0) continue;
            uint32_t da = d[3];
            if (sa == 255u || da == 0) {
                d[0] = tint.r; d[1] = tint.g; d[2] = tint.b; d[3] = (uint8_t)sa;
            } else if (da >= 220u) {
                uint32_t inv_sa = 255u - sa;
                d[0] = (uint8_t)(((uint32_t)tint.r * sa + (uint32_t)d[0] * inv_sa + 128u) >> 8);
                d[1] = (uint8_t)(((uint32_t)tint.g * sa + (uint32_t)d[1] * inv_sa + 128u) >> 8);
                d[2] = (uint8_t)(((uint32_t)tint.b * sa + (uint32_t)d[2] * inv_sa + 128u) >> 8);
                uint32_t out_a = sa + ((da * inv_sa + 127u) >> 8);
                d[3] = (uint8_t)(out_a > 255u ? 255u : out_a);
            } else {
                uint32_t inv_sa = 255u - sa;
                uint32_t out_a = sa + (da * inv_sa + 127u) / 255u;
                if (out_a > 0) {
                    d[0] = (uint8_t)(((uint32_t)tint.r * sa + (uint32_t)d[0] * da * inv_sa / 255u) / out_a);
                    d[1] = (uint8_t)(((uint32_t)tint.g * sa + (uint32_t)d[1] * da * inv_sa / 255u) / out_a);
                    d[2] = (uint8_t)(((uint32_t)tint.b * sa + (uint32_t)d[2] * da * inv_sa / 255u) / out_a);
                    d[3] = (uint8_t)out_a;
                }
            }
        }
    }
}

static const TextAlphaEntry *text_cache_get(TTF_Font *font, const char *txt) {
    size_t tlen = strlen(txt);
    if (tlen >= sizeof(g_txt_cache[0].text)) return NULL;

    g_txt_tick++;
    int free_idx = -1;
    int lru_idx = 0;
    uint32_t min_tick = UINT32_MAX;

    for (int i = 0; i < TEXT_CACHE_CAP; i++) {
        if (g_txt_cache[i].alpha && g_txt_cache[i].font == font &&
            strcmp(g_txt_cache[i].text, txt) == 0) {
            g_txt_cache[i].last_use = g_txt_tick;
            return &g_txt_cache[i];
        }
        if (!g_txt_cache[i].alpha && free_idx < 0) free_idx = i;
        if (g_txt_cache[i].last_use < min_tick) {
            min_tick = g_txt_cache[i].last_use;
            lru_idx = i;
        }
    }

    SDL_Color white = { 255, 255, 255, 255 };
    SDL_Surface *s = TTF_RenderUTF8_Blended(font, txt, white);
    if (!s) return NULL;
    SDL_Surface *conv = SDL_ConvertSurfaceFormat(s, SDL_PIXELFORMAT_ABGR8888, 0);
    SDL_FreeSurface(s);
    if (!conv) return NULL;

    int w = conv->w, h = conv->h;
    uint8_t *amap = (uint8_t *)malloc((size_t)w * (size_t)h);
    if (!amap) {
        SDL_FreeSurface(conv);
        return NULL;
    }
    const uint8_t *sp = (const uint8_t *)conv->pixels;
    for (int y = 0; y < h; y++) {
        const uint8_t *row = sp + y * conv->pitch;
        uint8_t *dst = amap + (size_t)y * (size_t)w;
        for (int x = 0; x < w; x++) {
            dst[x] = row[x * 4 + 3];
        }
    }
    SDL_FreeSurface(conv);

    int slot = (free_idx >= 0) ? free_idx : lru_idx;
    free(g_txt_cache[slot].alpha);
    g_txt_cache[slot].font = font;
    memcpy(g_txt_cache[slot].text, txt, tlen + 1);
    g_txt_cache[slot].alpha = amap;
    g_txt_cache[slot].w = w;
    g_txt_cache[slot].h = h;
    g_txt_cache[slot].last_use = g_txt_tick;
    return &g_txt_cache[slot];
}

static void blit_surface_tinted(Canvas *c, SDL_Surface *s, int dx, int dy, Rgba tint) {
    if (!s) return;
    SDL_Surface *conv = SDL_ConvertSurfaceFormat(s, SDL_PIXELFORMAT_ABGR8888, 0);
    if (!conv) return;
    uint8_t *sp = (uint8_t *)conv->pixels;
    int pitch = conv->pitch;
    for (int y = 0; y < conv->h; y++) {
        uint8_t *row = sp + y * pitch;
        for (int x = 0; x < conv->w; x++) {
            uint8_t a = row[x * 4 + 3];
            if (a > 0) {
                Rgba p = { tint.r, tint.g, tint.b, (uint8_t)((uint32_t)a * tint.a / 255u) };
                blend_px(c, dx + x, dy + y, p);
            }
        }
    }
    SDL_FreeSurface(conv);
}

static int c_draw_text_ex(Canvas *c, TTF_Font *font, int x, int y,
                          const char *txt, Rgba col, int right_align, int shadow) {
    if (!font || !txt || !txt[0]) return 0;
    const TextAlphaEntry *ce = text_cache_get(font, txt);
    if (ce) {
        int ox = right_align ? (x - ce->w) : x;
        if (shadow) {
            Rgba sh = { 0, 0, 0, 220 };
            blit_alpha_tinted(c, ce->alpha, ce->w, ce->h, ox + 1, y + 1, sh);
        }
        blit_alpha_tinted(c, ce->alpha, ce->w, ce->h, ox,     y,     col);
        return ce->w;
    }
    SDL_Color white = { 255, 255, 255, 255 };
    SDL_Surface *s = TTF_RenderUTF8_Blended(font, txt, white);
    if (!s) return 0;
    int w = s->w;
    int ox = right_align ? (x - w) : x;
    if (shadow) {
        Rgba sh = { 0, 0, 0, 220 };
        blit_surface_tinted(c, s, ox + 1, y + 1, sh);
    }
    blit_surface_tinted(c, s, ox,     y,     col);
    SDL_FreeSurface(s);
    return w;
}

static int c_draw_text(Canvas *c, TTF_Font *font, int x, int y,
                       const char *txt, Rgba col, int right_align) {
    return c_draw_text_ex(c, font, x, y, txt, col, right_align, 1);
}

static int c_draw_text_vcenter(Canvas *c, TTF_Font *font, int x, int cy,
                               const char *txt, Rgba col, int right_align) {
    if (!font || !txt || !txt[0]) return 0;
    int fh = TTF_FontHeight(font);
    if (fh <= 0) fh = 20;
    return c_draw_text_ex(c, font, x, cy - fh / 2, txt, col, right_align, 0);
}

static void c_draw_sparkline(Canvas *c, TTF_Font *font,
                             int x, int y, int w, int h,
                             const float *ring, int head, int count, int cap,
                             float ymin, float ymax,
                             const char *title, const char *val_lbl,
                             Rgba line_col, uint8_t bg_alpha) {
    Rgba box_bg = { 6, 9, 14, (uint8_t)(bg_alpha > 30 ? bg_alpha : 70) };
    Rgba grid   = { 60, 72, 88, 120 };
    c_fill_rect(c, x, y, w, h, box_bg);
    c_draw_rect(c, x, y, w, h, grid);

    /* Mid horizontal dashed guide */
    int my = y + h / 2;
    for (int gx = x + 2; gx < x + w - 2; gx += 4) {
        blend_px(c, gx, my, grid);
    }

    int show_n = (count > 60) ? 60 : count;
    if (show_n >= 2 && ymax > ymin) {
        int gx0 = x + 2;
        int gw  = w - 4;
        int gy0 = y + 18;
        int gh  = h - 20;
        Rgba fill_col = { line_col.r, line_col.g, line_col.b, 55 };

        int prev_x = -1, prev_y = -1;
        for (int i = 0; i < show_n; i++) {
            int idx = (head - show_n + i + cap) % cap;
            float v = ring[idx];
            float r = (v - ymin) / (ymax - ymin);
            if (r < 0.0f) r = 0.0f;
            if (r > 1.0f) r = 1.0f;
            int px = gx0 + (int)((float)i / (float)(show_n - 1) * (float)gw);
            int py = gy0 + gh - (int)(r * (float)gh);

            /* Subtle vertical area fill under point */
            if (prev_x >= 0) {
                int span_x0 = prev_x;
                int span_x1 = px;
                for (int fx = span_x0; fx <= span_x1; fx++) {
                    float t = (span_x1 > span_x0) ? (float)(fx - span_x0) / (float)(span_x1 - span_x0) : 1.0f;
                    int fy = prev_y + (int)(t * (float)(py - prev_y));
                    c_fill_rect(c, fx, fy, 1, (gy0 + gh) - fy, fill_col);
                }
                c_draw_line(c, prev_x, prev_y, px, py, line_col);
            }
            prev_x = px;
            prev_y = py;
        }
    }

    if (font && title)   c_draw_text(c, font, x + 5, y + 1, title, line_col, 0);
    if (font && val_lbl) c_draw_text(c, font, x + w - 5, y + 1, val_lbl, (Rgba){240,246,252,255}, 1);
}

/* ---------------- Font Lifecycle (Pure CPU, No SDL_INIT_VIDEO needed!) ---------------- */

static TTF_Font *open_osd_font(int pt) {
    const BuTheme *th = bu_theme_get_active();
    if (th && th->typo.font_primary[0]) {
        TTF_Font *tf = TTF_OpenFont(th->typo.font_primary, pt);
        if (tf) return tf;
    }
    static const char *PATHS[] = {
        "/mnt/SDCARD/System/bricktodap/fonts/font.otf",
        "/mnt/SDCARD/System/fonts/font.otf",
        "/usr/trimui/res/full.ttf",
        "/mnt/SDCARD/Apps/SonataBrick/fonts/font.otf",
        "/mnt/SDCARD/Apps/Kikoeru/fonts/font.otf",
        "/usr/trimui/res/regular.ttf",
        "/mnt/SDCARD/Apps/FileManager/res/DroidSansFallback.ttf",
        NULL
    };
    for (int i = 0; PATHS[i]; i++) {
        TTF_Font *f = TTF_OpenFont(PATHS[i], pt);
        if (f) return f;
    }
    return NULL;
}

static void ensure_hud_fonts(void) {
    if (g_f_xs && g_f_sm && g_f_md) return;
    if (!TTF_WasInit()) {
        if (TTF_Init() != 0) return;
        g_ttf_owned = 1;
    }
    if (!g_f_xs)  g_f_xs  = open_osd_font(14);
    if (!g_f_sm)  g_f_sm  = open_osd_font(16);
    if (!g_f_md)  g_f_md  = open_osd_font(18);
}

static void ensure_menu_fonts(void) {
    if (g_mf_xs && g_mf_sm && g_mf_md) return;
    if (!TTF_WasInit()) {
        if (TTF_Init() != 0) return;
        g_ttf_owned = 1;
    }
    if (!g_mf_xs) g_mf_xs = open_osd_font(20);
    if (!g_mf_sm) g_mf_sm = open_osd_font(24);
    if (!g_mf_md) g_mf_md = open_osd_font(28);
}

void osd_render_invalidate_fonts(void) {
    text_cache_clear();
    if (g_f_xs)  { TTF_CloseFont(g_f_xs);  g_f_xs  = NULL; }
    if (g_f_sm)  { TTF_CloseFont(g_f_sm);  g_f_sm  = NULL; }
    if (g_f_md)  { TTF_CloseFont(g_f_md);  g_f_md  = NULL; }
    if (g_mf_xs) { TTF_CloseFont(g_mf_xs); g_mf_xs = NULL; }
    if (g_mf_sm) { TTF_CloseFont(g_mf_sm); g_mf_sm = NULL; }
    if (g_mf_md) { TTF_CloseFont(g_mf_md); g_mf_md = NULL; }
}

void osd_render_release_menu_buffers(void) {
    /* Keep fonts, text alpha cache, and TTF_Init warm to avoid ~400ms FAT32 reopen lag. */
    canvas_free(&g_menu_cv);
    canvas_free(&g_scrim_cv);
    canvas_free(&g_note_cv);
    free(g_png_raw);  g_png_raw = NULL;  g_png_raw_cap = 0;
    free(g_png_zbuf); g_png_zbuf = NULL; g_png_zcap = 0;
}

void osd_render_prewarm(void) {
    ensure_menu_fonts();
}

void osd_render_init(void) {
    ensure_hud_fonts();
}

/* ---------------- Direct /dev/disp + /dev/fb0 Hardware Overlay ---------------- */

#define DISP_OV_CHAN                0u
#define DISP_OV_LAYER               0u
#define DISP_OV_ZORDER              15u
#define DISP_OV_SLOT_BYTES          0x400000u /* 4 MB per slot (1024*768*4 = 3 MB) */

static int       g_disp_fd = -1;
static int       g_fb_fd = -1;
static int       g_disp_ov_state = 0; /* 0=uninit, 1=ready, -1=unavailable */
static uint64_t  g_fb_smem_start = 0;
static uint32_t  g_fb_slot_base_off = 0x2000000u; /* 32 MB offset inside 64 MB /dev/fb0 */
static uint8_t  *g_fb_map = NULL;
static size_t    g_fb_map_len = 0;
static uint8_t  *g_fb_slots[2] = { NULL, NULL };
static int       g_fb_flip = 0;

static int       g_ov_menu_active = 0;
static int       g_ov_hud_active = 0;
static uint32_t  g_ov_note_until_ms = 0;

static uint32_t ov_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L));
}

static int disp_ov_set_cfg(const SunxiDispLayerCfg *cfg) {
    if (g_disp_fd < 0 || !cfg) return -1;
    unsigned long args[4] = { 0UL, (unsigned long)cfg, 1UL, 0UL };
    return ioctl(g_disp_fd, SUNXI_DISP_LAYER_SET_CONFIG, args);
}

static int disp_ov_hide(void) {
    if (g_disp_ov_state != 1 || g_disp_fd < 0) return -1;
    SunxiDispLayerCfg cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.channel  = DISP_OV_CHAN;
    cfg.layer_id = DISP_OV_LAYER;
    {
        unsigned long gargs[4] = { 0UL, (unsigned long)&cfg, 1UL, 0UL };
        (void)ioctl(g_disp_fd, SUNXI_DISP_LAYER_GET_CONFIG, gargs);
    }
    cfg.enable      = 0;
    cfg.alpha_mode  = 0;
    cfg.alpha_value = 0;
    cfg.zorder      = DISP_OV_ZORDER;
    cfg.channel     = DISP_OV_CHAN;
    cfg.layer_id    = DISP_OV_LAYER;
    return disp_ov_set_cfg(&cfg);
}

static void disp_ov_shutdown(void) {
    if (g_disp_ov_state == 1) {
        (void)disp_ov_hide();
    }
    if (g_fb_map && g_fb_map != MAP_FAILED) {
        munmap(g_fb_map, g_fb_map_len);
    }
    g_fb_map = NULL;
    g_fb_map_len = 0;
    g_fb_slots[0] = g_fb_slots[1] = NULL;
    if (g_fb_fd >= 0) { close(g_fb_fd); g_fb_fd = -1; }
    if (g_disp_fd >= 0) { close(g_disp_fd); g_disp_fd = -1; }
    g_disp_ov_state = 0;
}

static int disp_ov_init(void) {
    if (g_disp_ov_state != 0) return (g_disp_ov_state == 1) ? 0 : -1;

    int fb_fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    int disp_fd = open("/dev/disp", O_RDWR | O_CLOEXEC);
    if (fb_fd < 0 || disp_fd < 0) {
        if (fb_fd >= 0) close(fb_fd);
        if (disp_fd >= 0) close(disp_fd);
        g_disp_ov_state = -1;
        return -1;
    }

    struct fb_fix_screeninfo finfo;
    memset(&finfo, 0, sizeof(finfo));
    if (ioctl(fb_fd, FBIOGET_FSCREENINFO, &finfo) != 0 || finfo.smem_start == 0) {
        close(fb_fd);
        close(disp_fd);
        g_disp_ov_state = -1;
        return -1;
    }

    uint32_t base_off = 0x2000000u; /* 32 MB offset: disjoint from SDL (0..6MB) & osdd (6..22MB) */
    size_t win_len = (size_t)DISP_OV_SLOT_BYTES * 2u;
    if ((size_t)finfo.smem_len < (size_t)base_off + win_len) {
        base_off = 0x1800000u; /* Fallback 24 MB offset for 32 MB fbdev */
        if ((size_t)finfo.smem_len < (size_t)base_off + win_len) {
            close(fb_fd);
            close(disp_fd);
            g_disp_ov_state = -1;
            return -1;
        }
    }

    void *mp = mmap(NULL, win_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, (off_t)base_off);
    size_t map_len = win_len;
    size_t slot_delta = 0;
    if (mp == MAP_FAILED) {
        map_len = (size_t)base_off + win_len;
        mp = mmap(NULL, map_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, 0);
        slot_delta = (size_t)base_off;
    }
    if (mp == MAP_FAILED) {
        close(fb_fd);
        close(disp_fd);
        g_disp_ov_state = -1;
        return -1;
    }

    g_fb_fd = fb_fd;
    g_disp_fd = disp_fd;
    g_fb_smem_start = (uint64_t)finfo.smem_start;
    g_fb_slot_base_off = base_off;
    g_fb_map = (uint8_t *)mp;
    g_fb_map_len = map_len;
    g_fb_slots[0] = g_fb_map + slot_delta;
    g_fb_slots[1] = g_fb_map + slot_delta + DISP_OV_SLOT_BYTES;
    g_disp_ov_state = 1;
    return 0;
}

static int disp_ov_present(const Canvas *c, int ox, int oy) {
    if (!c || !c->px || c->w <= 0 || c->h <= 0) return -1;
    size_t px_bytes = (size_t)c->w * (size_t)c->h * 4u;
    if (px_bytes > (size_t)DISP_OV_SLOT_BYTES) return -1;
    if (disp_ov_init() != 0) return -1;

    int slot = g_fb_flip & 1;
    g_fb_flip ^= 1;

    /* Convert Canvas RGBA8888 [R,G,B,A] into DE2 ARGB8888 word ((A<<24)|(R<<16)|(G<<8)|B) */
    const uint8_t *src = c->px;
    uint32_t *dst = (uint32_t *)(void *)g_fb_slots[slot];
    size_t npix = (size_t)c->w * (size_t)c->h;
    for (size_t i = 0; i < npix; i++) {
        uint32_t r = src[0];
        uint32_t g = src[1];
        uint32_t b = src[2];
        uint32_t a = src[3];
        dst[i] = (a << 24) | (r << 16) | (g << 8) | b;
        src += 4;
    }
    __sync_synchronize();

    SunxiDispLayerCfg cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.channel  = DISP_OV_CHAN;
    cfg.layer_id = DISP_OV_LAYER;
    {
        unsigned long gargs[4] = { 0UL, (unsigned long)&cfg, 1UL, 0UL };
        (void)ioctl(g_disp_fd, SUNXI_DISP_LAYER_GET_CONFIG, gargs);
    }

    uint64_t phys_addr = g_fb_smem_start + (uint64_t)g_fb_slot_base_off +
                         (uint64_t)(slot ? DISP_OV_SLOT_BYTES : 0u);
    cfg.mode            = 0;
    cfg.zorder          = DISP_OV_ZORDER;
    cfg.alpha_mode      = 2; /* Combined pixel + global alpha */
    cfg.alpha_value     = 255;
    cfg.win_x           = ox;
    cfg.win_y           = oy;
    cfg.win_w           = (uint32_t)c->w;
    cfg.win_h           = (uint32_t)c->h;
    cfg.fb_addr[0]      = phys_addr;
    cfg.fb_addr[1]      = 0;
    cfg.fb_addr[2]      = 0;
    cfg.fb_size[0].w    = (uint32_t)c->w;
    cfg.fb_size[0].h    = (uint32_t)c->h;
    cfg.fb_size[1].w    = (uint32_t)c->w;
    cfg.fb_size[1].h    = (uint32_t)c->h;
    cfg.fb_size[2].w    = (uint32_t)c->w;
    cfg.fb_size[2].h    = (uint32_t)c->h;
    cfg.fb_format       = 0; /* DISP_FORMAT_ARGB_8888 */
    cfg.fb_pre_multiply = 0;
    cfg.crop_x          = 0;
    cfg.crop_y          = 0;
    cfg.crop_w          = ((int64_t)c->w) << 32;
    cfg.crop_h          = ((int64_t)c->h) << 32;
    cfg.enable          = 1;
    cfg.channel         = DISP_OV_CHAN;
    cfg.layer_id        = DISP_OV_LAYER;

    if (disp_ov_set_cfg(&cfg) != 0) {
        fprintf(stderr, "[powertuner_osd] DISP_LAYER_SET_CONFIG failed (errno=%d), falling back to trimui_osdd\n", errno);
        disp_ov_shutdown();
        g_disp_ov_state = -1;
        return -1;
    }
    return 0;
}

void osd_render_shutdown(void) {
    disp_ov_shutdown();
    osd_render_invalidate_fonts();
    if (g_ttf_owned && TTF_WasInit()) {
        TTF_Quit();
        g_ttf_owned = 0;
    }
    canvas_free(&g_osd_cv);
    canvas_free(&g_menu_cv);
    canvas_free(&g_scrim_cv);
    canvas_free(&g_note_cv);
    free(g_png_raw);  g_png_raw = NULL;  g_png_raw_cap = 0;
    free(g_png_zbuf); g_png_zbuf = NULL; g_png_zcap = 0;
    unlink(OSD_PNG_TMP);
    unlink(OSD_PNG_0);
    unlink(OSD_PNG_1);
    unlink(OSD_MENU_PNG_0);
    unlink(OSD_MENU_PNG_1);
    unlink(OSD_NOTE_PNG_0);
    unlink(OSD_NOTE_PNG_1);
}

/* ---------------- Labels & Helpers ---------------- */

const char *osd_preset_name(OsdPreset p) {
    switch (p) {
    case OSD_PRESET_MINI_VERT:   return "1.极简竖排";
    case OSD_PRESET_TOP_STRIP:   return "2.横向小字条";
    case OSD_PRESET_RTSS:        return "3.RTSS 竖排";
    case OSD_PRESET_MANGOHUD:    return "4.MangoHud";
    case OSD_PRESET_DETAILED:    return "5.详细双曲线";
    case OSD_PRESET_MINI_GRAPHS: return "6.微窗双曲线";
    default:                     return "1.极简竖排";
    }
}

const char *osd_corner_name(OsdCorner c) {
    switch (c) {
    case OSD_CORNER_TL: return "左上 / 顶";
    case OSD_CORNER_TR: return "右上 / 顶";
    case OSD_CORNER_BL: return "左下 / 底";
    case OSD_CORNER_BR: return "右下 / 底";
    default:            return "左上 / 顶";
    }
}

const char *osd_alpha_name(OsdAlphaLevel a) {
    switch (a) {
    case OSD_ALPHA_TEXT_ONLY: return "0% 无底框";
    case OSD_ALPHA_ULTRA:     return "30% 极透";
    case OSD_ALPHA_HIGH:      return "45% 高透";
    case OSD_ALPHA_MEDIUM:    return "60% 半透";
    case OSD_ALPHA_SOLID:     return "78% 偏实";
    default:                  return "45% 高透";
    }
}

static uint8_t alpha_to_u8(OsdAlphaLevel a) {
    switch (a) {
    case OSD_ALPHA_TEXT_ONLY: return 0;
    case OSD_ALPHA_ULTRA:     return 76;
    case OSD_ALPHA_HIGH:      return 115;
    case OSD_ALPHA_MEDIUM:    return 153;
    case OSD_ALPHA_SOLID:     return 200;
    default:                  return 115;
    }
}

static void fmt_tte_short(const PowerTelemetry *t, char *out, size_t n) {
    int sec = (t->charging && t->ttf_sec > 0) ? t->ttf_sec : (int)t->ema_tte_sec;
    if (sec <= 60) {
        snprintf(out, n, t->charging ? "充电" : "--");
        return;
    }
    int mins = sec / 60;
    int h = mins / 60;
    int m = mins % 60;
    if (h > 0) snprintf(out, n, "%s%dh%02dm", t->charging ? "+" : "", h, m);
    else       snprintf(out, n, "%s%dm", t->charging ? "+" : "", m);
}

static void wait_osd_toast_consumed(void) {
    /* trimui_osdd removes /tmp/trimui_osd/osd_toast_msg once parsed; wait briefly (<=8ms) */
    struct timespec ts = { 0, 2000000L }; /* 2ms */
    for (int i = 0; i < 4; i++) {
        if (access(OSD_TOAST_PATH, F_OK) != 0) break;
        nanosleep(&ts, NULL);
    }
}

static void write_osd_toast(const char *id, int duration_ms, int size_idx,
                            int x, int y, int w, int h,
                            const char *msg, const char *bg_path,
                            int fontsize, const char *fontcolor) {
    wait_osd_toast_consumed();
    char safe[256];
    size_t j = 0;
    for (size_t i = 0; msg && msg[i] && j + 2 < sizeof(safe); i++) {
        char ch = msg[i];
        if (ch == '"' || ch == '\\' || ch == '\n' || ch == '\r') ch = ' ';
        safe[j++] = ch;
    }
    safe[j] = '\0';

    char payload[768];
    int len = snprintf(payload, sizeof(payload),
        "{\n"
        "  \"type\":\"default\",\n"
        "  \"id\":\"%s\",\n"
        "  \"duration\":%d,\n"
        "  \"size\":%d,\n"
        "  \"x\":%d,\n"
        "  \"y\":%d,\n"
        "  \"w\":%d,\n"
        "  \"h\":%d,\n"
        "  \"message\":\"%s\",\n"
        "  \"font\":\"\",\n"
        "  \"bg\":\"%s\",\n"
        "  \"icon\":\"\",\n"
        "  \"fontsize\":%d,\n"
        "  \"fontcolor\":\"%s\"\n"
        "}\n",
        id, duration_ms, size_idx, x, y, w, h, safe, bg_path ? bg_path : "", fontsize, fontcolor);
    if (len <= 0) return;

    const char *tmp_toast = "/tmp/trimui_osd/.pt_toast_tmp";
    int fd = open(tmp_toast, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd >= 0) {
        ssize_t wr = write(fd, payload, (size_t)len);
        int frc = close(fd);
        if (wr == (ssize_t)len && frc == 0) {
            if (rename(tmp_toast, OSD_TOAST_PATH) != 0) unlink(tmp_toast);
        } else {
            unlink(tmp_toast);
        }
    }
}

/* ---------------- 6 PC-Style OSD Renderers ---------------- */

static const Rgba C_WHITE = { 244, 248, 252, 255 };
static const Rgba C_MUTED = { 170, 182, 196, 255 };
static const Rgba C_CYAN  = {  88, 196, 255, 255 };
static const Rgba C_GREEN = {  74, 222, 128, 255 };
static const Rgba C_AMBER = { 251, 191,  36, 255 };
static const Rgba C_ORG   = { 255, 138,  76, 255 };
static const Rgba C_RED   = { 248, 113, 113, 255 };

void osd_render_push(const PowerTelemetry *t,
                     const float *hist_pwr, const float *hist_cpu_mhz,
                     int hist_head, int hist_count,
                     OsdPreset preset, OsdCorner corner, OsdAlphaLevel alpha,
                     int duration_ms) {
    if (!t) return;
    ensure_hud_fonts();
    if (!g_f_xs || !g_f_sm || !g_f_md) return;

    uint8_t bg_a = alpha_to_u8(alpha);
    char tte[24], b1[128], b2[128];
    fmt_tte_short(t, tte, sizeof(tte));
    const char *usb_tag = (t->usb_dev_count > 0)
        ? (t->usb_devs[0].is_audio ? "DAC" : "USB")
        : "无USB";

    int w = 160, h = 76;
    int is_horiz_bar = 0;

    switch (preset) {
    case OSD_PRESET_MINI_VERT:   w = 154; h = 74;  is_horiz_bar = 0; break;
    case OSD_PRESET_TOP_STRIP:   w = 640; h = 30;  is_horiz_bar = 1; break;
    case OSD_PRESET_RTSS:        w = 220; h = 138; is_horiz_bar = 0; break;
    case OSD_PRESET_MANGOHUD:    w = 424; h = 54;  is_horiz_bar = 1; break;
    case OSD_PRESET_DETAILED:    w = 328; h = 232; is_horiz_bar = 0; break;
    case OSD_PRESET_MINI_GRAPHS: w = 230; h = 126; is_horiz_bar = 0; break;
    default:                     w = 154; h = 74;  is_horiz_bar = 0; break;
    }

    if (canvas_ensure(&g_osd_cv, w, h) != 0) return;
    Canvas cv = g_osd_cv;
    c_draw_panel(&cv, bg_a);

    if (preset == OSD_PRESET_MINI_VERT) {
        /* Preset 1: 最精简竖排（功耗 / CPU频率 / 剩余时间） */
        c_draw_text(&cv, g_f_sm, 8,  6, "PWR", C_CYAN, 0);
        snprintf(b1, sizeof(b1), "%.2fW", t->ema_power_mw / 1000.0f);
        c_draw_text(&cv, g_f_sm, w - 8, 6, b1, C_WHITE, 1);

        c_draw_text(&cv, g_f_sm, 8, 27, "CPU", C_AMBER, 0);
        snprintf(b1, sizeof(b1), "%dM", t->cpu_cur_khz / 1000);
        c_draw_text(&cv, g_f_sm, w - 8, 27, b1, C_WHITE, 1);

        c_draw_text(&cv, g_f_sm, 8, 48, "TTE", C_GREEN, 0);
        c_draw_text(&cv, g_f_sm, w - 8, 48, tte, C_WHITE, 1);

    } else if (preset == OSD_PRESET_TOP_STRIP) {
        /* Preset 2: 超细上方横向小字条 (640x30) */
        int tx = 10;
        snprintf(b1, sizeof(b1), "PWR %.2fW(%.0fmA)", t->ema_power_mw / 1000.0f, t->ema_current_ma);
        tx += c_draw_text(&cv, g_f_xs, tx, 6, b1, C_CYAN, 0) + 14;

        snprintf(b1, sizeof(b1), "BAT %d%% %.2fV %s", t->capacity, t->vbat_mv / 1000.0f, tte);
        tx += c_draw_text(&cv, g_f_xs, tx, 6, b1, t->capacity <= 15 ? C_RED : C_GREEN, 0) + 14;

        snprintf(b1, sizeof(b1), "CPU %dMx%d %.0fC",
                 t->cpu_cur_khz / 1000, t->cpu_online_cnt, t->cpu_temp_dc / 10.0f);
        tx += c_draw_text(&cv, g_f_xs, tx, 6, b1, C_AMBER, 0) + 14;

        c_draw_text(&cv, g_f_xs, w - 10, 6, usb_tag,
                    t->usb_dev_count > 0 ? C_WHITE : C_MUTED, 1);

    } else if (preset == OSD_PRESET_RTSS) {
        /* Preset 3: PC RivaTuner / MSI Afterburner 经典竖排 */
        int ry = 7;
        c_draw_text(&cv, g_f_sm, 8, ry, "PWR", C_CYAN, 0);
        snprintf(b1, sizeof(b1), "%.2fW  %.0fmA", t->ema_power_mw / 1000.0f, t->ema_current_ma);
        c_draw_text(&cv, g_f_sm, w - 8, ry, b1, C_WHITE, 1); ry += 21;

        c_draw_text(&cv, g_f_sm, 8, ry, "BAT", C_GREEN, 0);
        snprintf(b1, sizeof(b1), "%d%%  %.2fV", t->capacity, t->vbat_mv / 1000.0f);
        c_draw_text(&cv, g_f_sm, w - 8, ry, b1, C_WHITE, 1); ry += 21;

        c_draw_text(&cv, g_f_sm, 8, ry, "TTE", C_GREEN, 0);
        snprintf(b1, sizeof(b1), "%s  %.1fC", tte, t->bat_temp_dc / 10.0f);
        c_draw_text(&cv, g_f_sm, w - 8, ry, b1, C_WHITE, 1); ry += 21;

        c_draw_text(&cv, g_f_sm, 8, ry, "CPU", C_ORG, 0);
        snprintf(b1, sizeof(b1), "%dMHz  %d核", t->cpu_cur_khz / 1000, t->cpu_online_cnt);
        c_draw_text(&cv, g_f_sm, w - 8, ry, b1, C_WHITE, 1); ry += 21;

        c_draw_text(&cv, g_f_sm, 8, ry, "TMP", C_AMBER, 0);
        snprintf(b1, sizeof(b1), "SoC %.1fC  BL %d", t->cpu_temp_dc / 10.0f, t->backlight);
        c_draw_text(&cv, g_f_sm, w - 8, ry, b1, C_WHITE, 1); ry += 21;

        c_draw_text(&cv, g_f_sm, 8, ry, "USB", C_CYAN, 0);
        if (t->usb_dev_count > 0) {
            snprintf(b1, sizeof(b1), "%s %dmA", usb_tag, t->usb_devs[0].max_power_ma);
        } else {
            snprintf(b1, sizeof(b1), "未接入");
        }
        c_draw_text(&cv, g_f_sm, w - 8, ry, b1, t->usb_dev_count > 0 ? C_WHITE : C_MUTED, 1);

    } else if (preset == OSD_PRESET_MANGOHUD) {
        /* Preset 4: MangoHud / Steam Deck 双行信息条 + 彩色电量条 */
        snprintf(b1, sizeof(b1), "PWR %.2fW %.0fmA", t->ema_power_mw / 1000.0f, t->ema_current_ma);
        c_draw_text(&cv, g_f_sm, 10, 5, b1, C_CYAN, 0);

        snprintf(b1, sizeof(b1), "CPU %dMx%d %.0fC  %s",
                 t->cpu_cur_khz / 1000, t->cpu_online_cnt, t->cpu_temp_dc / 10.0f, usb_tag);
        c_draw_text(&cv, g_f_sm, w - 10, 5, b1, C_AMBER, 1);

        snprintf(b1, sizeof(b1), "BAT %d%% %.2fV %s", t->capacity, t->vbat_mv / 1000.0f, tte);
        c_draw_text(&cv, g_f_xs, 10, 29, b1, C_GREEN, 0);

        /* Mini battery progress bar */
        int bx = 198, by = 33, bw = 136, bh = 11;
        c_fill_rect(&cv, bx, by, bw, bh, (Rgba){40, 48, 60, 180});
        int fw = (bw * t->capacity) / 100;
        if (fw > bw) fw = bw;
        Rgba bc = t->capacity <= 15 ? C_RED : (t->charging ? C_AMBER : C_GREEN);
        if (fw > 0) c_fill_rect(&cv, bx, by, fw, bh, bc);
        c_draw_rect(&cv, bx, by, bw, bh, (Rgba){130, 145, 165, 200});

        snprintf(b1, sizeof(b1), "BL %d", t->backlight);
        c_draw_text(&cv, g_f_xs, w - 10, 29, b1, C_MUTED, 1);

    } else if (preset == OSD_PRESET_DETAILED) {
        /* Preset 5: 详细监控 + 功耗曲线 & CPU频率曲线 */
        int ry = 6;
        snprintf(b1, sizeof(b1), "PWR %.2fW (%.0fmA)", t->ema_power_mw / 1000.0f, t->ema_current_ma);
        c_draw_text(&cv, g_f_md, 8, ry, b1, C_CYAN, 0);
        c_draw_text(&cv, g_f_md, w - 8, ry, tte, C_GREEN, 1);
        ry += 24;

        snprintf(b1, sizeof(b1), "BAT %d%%  VBAT %.2fV  VSYS %.2fV",
                 t->capacity, t->vbat_mv / 1000.0f, t->vsys_mv / 1000.0f);
        c_draw_text(&cv, g_f_xs, 8, ry, b1, C_WHITE, 0);
        ry += 19;

        snprintf(b1, sizeof(b1), "CPU %dMHz (%d核)  SoC %.1fC  电池 %.1fC",
                 t->cpu_cur_khz / 1000, t->cpu_online_cnt,
                 t->cpu_temp_dc / 10.0f, t->bat_temp_dc / 10.0f);
        c_draw_text(&cv, g_f_xs, 8, ry, b1, C_AMBER, 0);
        ry += 19;

        snprintf(b1, sizeof(b1), "背光 %d/255   OTG %dmA   USB: %s",
                 t->backlight, pmic_otg_limit_ma(t->reg_1e), usb_tag);
        c_draw_text(&cv, g_f_xs, 8, ry, b1, C_MUTED, 0);
        ry += 22;

        /* Compute dynamic power max for sparkline */
        float pmax = 2500.0f;
        int sn = (hist_count > 60) ? 60 : hist_count;
        for (int i = 0; i < sn; i++) {
            int idx = (hist_head - sn + i + HIST_CAP) % HIST_CAP;
            if (hist_pwr[idx] > pmax - 300.0f) pmax = hist_pwr[idx] + 400.0f;
        }
        snprintf(b2, sizeof(b2), "%.2fW", t->ema_power_mw / 1000.0f);
        c_draw_sparkline(&cv, g_f_xs, 8, ry, w - 16, 66,
                         hist_pwr, hist_head, hist_count, HIST_CAP,
                         0.0f, pmax, "功耗曲线 (60s)", b2, C_CYAN, bg_a);
        ry += 72;

        snprintf(b2, sizeof(b2), "%dMHz", t->cpu_cur_khz / 1000);
        c_draw_sparkline(&cv, g_f_xs, 8, ry, w - 16, 64,
                         hist_cpu_mhz, hist_head, hist_count, HIST_CAP,
                         300.0f, 2100.0f, "CPU频率 (MHz)", b2, C_ORG, bg_a);

    } else {
        /* Preset 6: 极客微窗双曲线 (230x126) */
        snprintf(b1, sizeof(b1), "%.2fW  %d%%  %s", t->ema_power_mw / 1000.0f, t->capacity, tte);
        c_draw_text(&cv, g_f_xs, 8, 4, b1, C_WHITE, 0);

        float pmax = 2500.0f;
        int sn = (hist_count > 60) ? 60 : hist_count;
        for (int i = 0; i < sn; i++) {
            int idx = (hist_head - sn + i + HIST_CAP) % HIST_CAP;
            if (hist_pwr[idx] > pmax - 300.0f) pmax = hist_pwr[idx] + 400.0f;
        }
        snprintf(b2, sizeof(b2), "%.2fW", t->ema_power_mw / 1000.0f);
        c_draw_sparkline(&cv, g_f_xs, 6, 23, w - 12, 47,
                         hist_pwr, hist_head, hist_count, HIST_CAP,
                         0.0f, pmax, "PWR", b2, C_CYAN, bg_a);

        snprintf(b2, sizeof(b2), "%dMx%d", t->cpu_cur_khz / 1000, t->cpu_online_cnt);
        c_draw_sparkline(&cv, g_f_xs, 6, 74, w - 12, 46,
                         hist_cpu_mhz, hist_head, hist_count, HIST_CAP,
                         300.0f, 2100.0f, "CPU", b2, C_ORG, bg_a);
    }

    g_ov_hud_active = 1;
    if (g_ov_menu_active) return;

    int pad = 10;
    int ox = pad, oy = pad;
    if (is_horiz_bar) {
        ox = (SCREEN_W - w) / 2;
        oy = (corner == OSD_CORNER_BL || corner == OSD_CORNER_BR) ? (SCREEN_H - h - pad) : pad;
    } else {
        ox = (corner == OSD_CORNER_TR || corner == OSD_CORNER_BR) ? (SCREEN_W - w - pad) : pad;
        oy = (corner == OSD_CORNER_BL || corner == OSD_CORNER_BR) ? (SCREEN_H - h - pad) : pad;
    }

    if (disp_ov_present(&cv, ox, oy) == 0) {
        g_ov_note_until_ms = 0;
        return;
    }

    /* Fallback to alternating /tmp PNG file via trimui_osdd */
    const char *dst_png = g_png_flip ? OSD_PNG_1 : OSD_PNG_0;
    g_png_flip ^= 1;
    if (save_canvas_png(&cv, OSD_PNG_TMP) == 0 && rename(OSD_PNG_TMP, dst_png) == 0) {
        write_osd_toast("com.trimui.osd.msg.powertuner", duration_ms, 0,
                        ox, oy, w, h, " ", dst_png, 14, "00000000");
    }
}

void osd_render_hide(void) {
    g_ov_hud_active = 0;
    if (!g_ov_menu_active && disp_ov_hide() == 0) {
        g_ov_note_until_ms = 0;
        return;
    }
    write_osd_toast("com.trimui.osd.msg.powertuner", 1, 0,
                    10, 10, 10, 10, " ", "", 14, "00000000");
}

void osd_render_tick(uint32_t now_ms) {
    if (g_ov_note_until_ms != 0 && !g_ov_menu_active) {
        if ((int32_t)(now_ms - g_ov_note_until_ms) >= 0) {
            g_ov_note_until_ms = 0;
            if (!g_ov_hud_active) {
                (void)disp_ov_hide();
            }
        }
    }
}

/* ---------------- Skin-matched overlay chrome ----------------
 * The overlay menu borrows the active desktop skin (layout.home_layout) for its
 * frame, header ornament and row shape, the popup placement for where it sits,
 * and the global palette for every colour. Re-read on each push, so a theme or
 * palette switch shows up the next time MENU+SELECT opens it. */

typedef enum { OSK_DEFAULT = 0, OSK_TURNTABLE, OSK_JEWEL, OSK_CASSETTE, OSK_MAGAZINE, OSK_PETAL } OsdSkin;

typedef struct {
    OsdSkin sk;
    int     rad;      /* Panel radius (popup.panel_radius) */
    int     item_r;   /* Row radius (layout.item_radius) */
    int     inset_l;  /* Extra left inset (CD hinge) */
    Rgba    panel_bg, panel_bd, bar_bg, accent, accent2, focus, card, card_sel, card_bd;
    Rgba    pill, bg, bg_alt, text, sub, mute, ok;
} OsdLook;

static const Rgba OSD_BLACK = { 0, 0, 0, 255 };
static const Rgba OSD_WHITE = { 255, 255, 255, 255 };

static OsdSkin osd_skin_of(const BuTheme *th) {
    switch (th->layout.home_layout) {
    case BU_HOME_TURNTABLE: return OSK_TURNTABLE;
    case BU_HOME_JEWEL_CD:  return OSK_JEWEL;
    case BU_HOME_CASSETTE:  return OSK_CASSETTE;
    case BU_HOME_MAGAZINE:  return OSK_MAGAZINE;
    case BU_HOME_PETAL:     return OSK_PETAL;
    default:                return OSK_DEFAULT;
    }
}

static void look_init(OsdLook *L, const BuTheme *th, int panel_alpha) {
    const BuColor *C = th->colors;
    memset(L, 0, sizeof(*L));
    L->sk = osd_skin_of(th);
    L->rad = th->popup.panel_radius > 0 ? th->popup.panel_radius : th->layout.card_radius;
    if (L->rad < 4) L->rad = 4;
    if (L->rad > 28) L->rad = 28;
    L->item_r = th->layout.item_radius > 0 ? th->layout.item_radius : 8;
    if (L->item_r > 18) L->item_r = 18;
    L->inset_l = (L->sk == OSK_JEWEL) ? 26 : 0;
    if (L->sk == OSK_MAGAZINE) panel_alpha = 255; /* Printed page: fully opaque */
    L->panel_bg = bu_to_rgba(C[BU_COL_MODAL_BG], panel_alpha);
    L->panel_bd = bu_to_rgba(C[BU_COL_CARD_BORDER], 225);
    L->bar_bg   = bu_to_rgba(C[BU_COL_BAR], 242);
    L->accent   = bu_to_rgba(C[BU_COL_ACCENT], 255);
    L->accent2  = bu_to_rgba(C[BU_COL_ACCENT_2], 255);
    L->focus    = bu_to_rgba(C[BU_COL_FOCUS_RING], 250);
    L->card     = bu_to_rgba(C[BU_COL_CARD], 190);
    L->card_sel = bu_to_rgba(C[BU_COL_CARD_SEL], 242);
    L->card_bd  = bu_to_rgba(C[BU_COL_CARD_BORDER], 200);
    L->pill     = bu_to_rgba(C[BU_COL_PILL_BG], 245);
    L->bg       = bu_to_rgba(C[BU_COL_BG], 255);
    L->bg_alt   = bu_to_rgba(C[BU_COL_BG_ALT], 255);
    L->text     = bu_to_rgba(C[BU_COL_TEXT], 255);
    L->sub      = bu_to_rgba(C[BU_COL_TEXT_SUB], 255);
    L->mute     = bu_to_rgba(C[BU_COL_TEXT_MUTED], 255);
    L->ok       = bu_to_rgba(C[BU_COL_OK], 255);
}

static void draw_centered(Canvas *c, TTF_Font *f, int x, int y, int w, int h, const char *s, Rgba col) {
    int tw = 0, th = 0;
    if (!f || TTF_SizeUTF8(f, s, &tw, &th) != 0) return;
    c_draw_text_vcenter(c, f, x + (w - tw) / 2, y + h / 2, s, col, 0);
}

/* Panel, header ornament and footer rule; returns the header's text centre line */
static int chrome_draw(Canvas *c, const OsdLook *L, int hdr_h, int ftr_h,
                       TTF_Font *f_title, TTF_Font *f_small, const char *title) {
    const int w = c->w, h = c->h, R = L->rad;
    int hcy = hdr_h / 2;
    c_fill_round_rect(c, 0, 0, w, h, R, L->panel_bg);

    switch (L->sk) {
    case OSK_TURNTABLE: {
        /* Bottom sheet: grab handle, a small record as the header mark */
        c_fill_round_rect(c, w / 2 - 32, 7, 64, 5, 3, rgba_a(L->mute, 0.55f));
        hcy = hdr_h / 2 + 4;
        const int cx = 38;
        c_fill_circle(c, cx, hcy, 18, rgba_mix(L->bg, OSD_BLACK, 0.45f));
        c_ring(c, cx, hcy, 15, 1, rgba_a(L->card_bd, 0.9f));
        c_ring(c, cx, hcy, 11, 1, rgba_a(L->card_bd, 0.6f));
        c_fill_circle(c, cx, hcy, 6, L->accent);
        c_fill_circle(c, cx, hcy, 1, L->bg);
        c_draw_text_vcenter(c, f_title, 68, hcy, title, L->text, 0);
        c_fill_rect(c, 22, hdr_h, w - 44, 1, rgba_a(L->card_bd, 0.8f));
        c_round_outline(c, 0, 0, w, h, R, 2, L->panel_bd);
        break;
    }
    case OSK_JEWEL: {
        /* Jewel case: ribbed hinge down the left, silver disc in the header */
        int hr = R - 2 > 0 ? R - 2 : 0;
        c_fill_round_rect(c, 2, 2, 24, h - 4, hr, L->pill);
        c_fill_rect(c, 14, 2, 12, h - 4, L->pill);
        for (int k = 20; k < h - 16; k += 22) c_fill_rect(c, 7, k, 13, 2, rgba_a(L->card_bd, 0.9f));
        c_fill_rect(c, 26, 2, 1, h - 4, rgba_a(OSD_WHITE, 0.22f));
        const int x0 = 27;
        c_fill_round_rect(c, x0, 2, w - x0 - 2, hdr_h - 2, hr, L->bar_bg);
        c_fill_rect(c, x0, 2, hr + 1, hdr_h - 2, L->bar_bg);
        c_fill_rect(c, x0, hdr_h / 2, w - x0 - 2, hdr_h - hdr_h / 2, L->bar_bg);
        c_fill_rect(c, x0 + 8, 3, w - x0 - R - 10, 1, rgba_a(OSD_WHITE, 0.16f));
        const int cx = x0 + 32;
        c_fill_circle(c, cx, hcy, 18, rgba_mix(L->sub, OSD_WHITE, 0.35f));
        c_ring(c, cx, hcy, 18, 1, rgba_a(OSD_WHITE, 0.5f));
        c_ring(c, cx, hcy, 11, 1, rgba_a(L->mute, 0.8f));
        c_fill_circle(c, cx, hcy, 6, L->bar_bg);
        c_draw_text_vcenter(c, f_title, x0 + 62, hcy, title, L->text, 0);
        c_fill_rect(c, x0, hdr_h - 2, w - x0 - 2, 2, rgba_a(L->accent, 0.85f));
        c_round_outline(c, 0, 0, w, h, R, 2, L->focus);
        break;
    }
    case OSK_CASSETTE: {
        /* Tape shell: corner screws, a label band with the side badge and two stripes */
        const int sx[4] = { 12, w - 13, 12, w - 13 }, sy[4] = { 12, 12, h - 13, h - 13 };
        for (int k = 0; k < 4; k++) {
            c_fill_circle(c, sx[k], sy[k], 5, L->bg_alt);
            c_fill_rect(c, sx[k] - 3, sy[k], 7, 1, L->card_bd);
        }
        c_fill_round_rect(c, 28, 8, w - 56, hdr_h - 14, 4, L->bar_bg);
        hcy = 8 + (hdr_h - 14) / 2;
        c_fill_round_rect(c, 40, hcy - 14, 28, 28, 4, L->accent);
        draw_centered(c, f_small, 40, hcy - 14, 28, 28, "A", L->bg);
        c_draw_text_vcenter(c, f_title, 80, hcy, title, L->text, 0);
        c_fill_rect(c, 28, hdr_h - 3, w - 56, 3, rgba_a(L->accent, 0.85f));
        c_fill_rect(c, 28, hdr_h + 2, w - 56, 2, rgba_a(L->accent2, 0.65f));
        c_round_outline(c, 0, 0, w, h, R, 2, L->panel_bd);
        break;
    }
    case OSK_MAGAZINE: {
        /* Printed page: bold heading over a full-weight rule, no boxes */
        c_draw_text_vcenter(c, f_title, 24, hcy - 2, title, L->text, 0);
        c_fill_rect(c, 22, hdr_h - 4, w - 44, 2, L->text);
        c_round_outline(c, 0, 0, w, h, R, 1, L->card_bd);
        break;
    }
    case OSK_PETAL: {
        /* Soft card with a drift of petals between the title and the readout */
        int span = w - 640;
        for (int k = 0; k < 6 && span > 60; k++) {
            int px = 330 + k * span / 5;
            int py = (k % 2) ? hcy + 9 : hcy - 9;
            Rgba pc = rgba_a((k % 2) ? L->accent2 : L->accent, 0.42f);
            c_fill_circle(c, px, py, 6, pc);
            c_fill_circle(c, px + 6, py + 3, 4, pc);
        }
        c_draw_text_vcenter(c, f_title, 28, hcy, title, L->accent, 0);
        c_fill_rect(c, 24, hdr_h - 1, w - 48, 1, rgba_a(L->accent, 0.45f));
        c_round_outline(c, 0, 0, w, h, R, 2, rgba_a(L->focus, 0.75f));
        break;
    }
    default: {
        int hr = R - 2 > 0 ? R - 2 : 0;
        c_fill_round_rect(c, 2, 2, w - 4, hdr_h - 2, hr, L->bar_bg);
        c_fill_rect(c, 2, hdr_h / 2, w - 4, hdr_h - hdr_h / 2, L->bar_bg);
        c_fill_rect(c, 2, hdr_h - 2, w - 4, 2, rgba_a(L->accent, 0.85f));
        c_draw_text_vcenter(c, f_title, 22, hcy, title, L->accent, 0);
        c_round_outline(c, 0, 0, w, h, R, 2, L->focus);
        break;
    }
    }

    int fy = h - ftr_h;
    if (L->sk == OSK_MAGAZINE) c_fill_rect(c, 22, fy, w - 44, 1, L->text);
    else c_fill_rect(c, 16 + L->inset_l, fy, w - 32 - L->inset_l, 1, rgba_a(L->card_bd, 0.75f));
    return hcy;
}

/* Row background in the skin's shape; tdx / tdy shift the row's text */
static void row_draw(Canvas *c, const OsdLook *L, TTF_Font *f_num, int x, int y, int w, int h,
                     int sel, int idx, int *tdx, int *tdy) {
    *tdx = 16;
    *tdy = 0;
    switch (L->sk) {
    case OSK_TURNTABLE:
        c_fill_round_rect(c, x, y, w, h, L->item_r, sel ? L->card_sel : L->card);
        if (sel) c_round_outline(c, x, y, w, h, L->item_r, 2, L->focus);
        c_fill_circle(c, x + 15, y + h / 2, 4, sel ? L->accent : rgba_a(L->mute, 0.45f)); /* Power lamp */
        *tdx = 30;
        break;
    case OSK_JEWEL:
        c_fill_round_rect(c, x, y, w, h, L->item_r, sel ? L->card_sel : L->card);
        c_fill_rect(c, x + L->item_r, y + 1, w - 2 * L->item_r, 1, rgba_a(OSD_WHITE, sel ? 0.24f : 0.10f));
        if (sel) c_round_outline(c, x, y, w, h, L->item_r, 2, L->focus);
        else c_round_outline(c, x, y, w, h, L->item_r, 1, rgba_a(L->card_bd, 0.6f));
        break;
    case OSK_CASSETTE: {
        /* Piano key: the selected one latches down */
        int press = sel ? 3 : 0;
        c_fill_round_rect(c, x, y + 4, w, h - 4, L->item_r, rgba_mix(L->card_bd, OSD_BLACK, 0.3f));
        c_fill_round_rect(c, x, y + press, w, h - 6, L->item_r, sel ? L->card_sel : L->card);
        if (sel) {
            c_round_outline(c, x, y + press, w, h - 6, L->item_r, 2, L->focus);
            c_fill_rect(c, x + 10, y + press + 4, w - 20, 3, L->accent);
        } else {
            c_fill_rect(c, x + 8, y + 2, w - 16, 1, rgba_a(OSD_WHITE, 0.10f));
        }
        *tdy = press - 3;
        break;
    }
    case OSK_MAGAZINE: {
        char no[16];
        snprintf(no, sizeof(no), "%02d", (idx + 1) % 100);
        c_draw_text_vcenter(c, f_num, x + 4, y + h / 2, no, sel ? L->accent : L->mute, 0);
        c_fill_rect(c, x, y + h - 1, w, 1, rgba_a(L->card_bd, 0.9f));
        if (sel) c_fill_rect(c, x + 48, y + h - 6, 150, 4, L->accent);
        *tdx = 48;
        break;
    }
    case OSK_PETAL: {
        int r = h / 2 < 18 ? h / 2 : 18;
        c_fill_round_rect(c, x, y, w, h, r, sel ? L->card_sel : L->card);
        if (sel) {
            c_round_outline(c, x, y, w, h, r, 2, L->focus);
            c_fill_circle(c, x + w - 16, y + 14, 4, L->accent);
        }
        *tdx = 20;
        break;
    }
    default:
        c_fill_round_rect(c, x, y, w, h, L->item_r, sel ? L->card_sel : L->card);
        if (sel) {
            c_round_outline(c, x, y, w, h, L->item_r, 2, L->focus);
            c_fill_round_rect(c, x + 4, y + 8, 4, h - 16, 2, L->accent);
        } else {
            c_round_outline(c, x, y, w, h, L->item_r, 1, rgba_a(L->card_bd, 0.6f));
        }
        break;
    }
}

void osd_render_notice(const char *msg, int duration_ms) {
    ensure_menu_fonts();
    TTF_Font *nf = g_mf_sm ? g_mf_sm : g_f_sm;
    if (!nf) {
        write_osd_toast("com.trimui.osd.msg.powertuner_note", duration_ms, 2,
                        212, 700, 600, 52, msg, "", 24, "FF3FB950");
        return;
    }
    int tw = 0, th = 0;
    TTF_SizeUTF8(nf, msg, &tw, &th);
    int w = tw + 58;
    if (w < 260) w = 260;
    if (w > 960) w = 960;
    int h = th + 20;
    if (h < 48) h = 48;
    if (canvas_ensure(&g_note_cv, w, h) != 0) return;
    OsdLook L;
    look_init(&L, bu_theme_get_active(), 228);
    int r = L.rad < h / 2 ? L.rad : h / 2;
    if (L.sk == OSK_PETAL) r = h / 2;
    c_fill_round_rect(&g_note_cv, 0, 0, w, h, r, L.panel_bg);
    c_round_outline(&g_note_cv, 0, 0, w, h, r, 2, L.sk == OSK_MAGAZINE ? L.text : L.focus);
    c_fill_circle(&g_note_cv, 24, h / 2, 5, L.accent);
    c_draw_text_vcenter(&g_note_cv, nf, 40, h / 2, msg, L.text, 0);

    if (!g_ov_menu_active && disp_ov_present(&g_note_cv, (SCREEN_W - w) / 2, SCREEN_H - h - 18) == 0) {
        int dur = (duration_ms > 0) ? duration_ms : 1800;
        uint32_t exp_ms = ov_now_ms() + (uint32_t)dur;
        g_ov_note_until_ms = (exp_ms == 0) ? 1u : exp_ms;
        return;
    }

    const char *dst_png = g_note_flip ? OSD_NOTE_PNG_1 : OSD_NOTE_PNG_0;
    g_note_flip ^= 1;
    if (save_canvas_png(&g_note_cv, OSD_PNG_TMP) == 0 && rename(OSD_PNG_TMP, dst_png) == 0) {
        write_osd_toast("com.trimui.osd.msg.powertuner_note", duration_ms, 0,
                        (SCREEN_W - w) / 2, SCREEN_H - h - 18, w, h, " ", dst_png, 14, "00000000");
    }
}

/* Where the popup sits follows the skin: bottom sheet, drop from the top bar, or centred */
static int menu_anchor_y(int h) {
    const BuTheme *th = bu_theme_get_active();
    int y = (SCREEN_H - h) / 2;
    if (th->popup.placement == BU_POPUP_BOTTOM_SHEET) y = SCREEN_H - h - 16;
    else if (th->popup.placement == BU_POPUP_TOP_DROP) y = 72;
    if (y + h > SCREEN_H - 8) y = SCREEN_H - 8 - h;
    return y < 8 ? 8 : y;
}

/* The whole screen dimmed by the theme scrim with the panel composited over it, so the popup
 * reads as modal above whatever is running. */
static int present_with_scrim(const Canvas *panel, int ox, int oy) {
    if (canvas_ensure(&g_scrim_cv, SCREEN_W, SCREEN_H) != 0) return -1;
    const BuTheme *th = bu_theme_get_active();
    Rgba scrim = bu_to_rgba(th->colors[BU_COL_MODAL_SCRIM], -1);
    int a = th->popup.backdrop_dim_alpha > 0 ? th->popup.backdrop_dim_alpha : (int)scrim.a;
    scrim.a = (uint8_t)(a < 110 ? 110 : (a > 200 ? 200 : a));

    uint8_t *px = g_scrim_cv.px;
    for (size_t i = 0, n = (size_t)SCREEN_W * SCREEN_H; i < n; i++, px += 4) {
        px[0] = scrim.r; px[1] = scrim.g; px[2] = scrim.b; px[3] = scrim.a;
    }
    for (int y = 0; y < panel->h; y++) {
        const uint8_t *s = panel->px + (size_t)y * panel->w * 4;
        for (int x = 0; x < panel->w; x++, s += 4)
            blend_px(&g_scrim_cv, ox + x, oy + y, (Rgba){ s[0], s[1], s[2], s[3] });
    }
    return disp_ov_present(&g_scrim_cv, 0, 0);
}

static void submit_menu_canvas(int w, int h, int duration_ms) {
    g_ov_menu_active = 1;
    g_ov_note_until_ms = 0;
    int ox = (SCREEN_W - w) / 2;
    int oy = menu_anchor_y(h);
    /* Debug: `touch /tmp/pt_osd.dump` keeps a PNG of the last menu frame for review */
    if (access("/tmp/pt_osd.dump", F_OK) == 0) {
        char meta[64];
        int n = snprintf(meta, sizeof(meta), "%d %d %d %d\n", ox, oy, w, h);
        (void)save_canvas_png(&g_menu_cv, "/tmp/pt_osd_dump.png");
        FILE *mf = fopen("/tmp/pt_osd_dump.txt", "w");
        if (mf) { fwrite(meta, 1, (size_t)n, mf); fclose(mf); }
    }
    if (present_with_scrim(&g_menu_cv, ox, oy) == 0) {
        return;
    }
    /* No display layer: the stock OSD takes a PNG, panel only (a full-screen one is too slow). */
    const char *dst_png = g_menu_flip ? OSD_MENU_PNG_1 : OSD_MENU_PNG_0;
    g_menu_flip ^= 1;
    if (save_canvas_png(&g_menu_cv, OSD_PNG_TMP) == 0 && rename(OSD_PNG_TMP, dst_png) == 0) {
        write_osd_toast("com.trimui.osd.msg.powertuner_menu", duration_ms, 0,
                        ox, oy, w, h, " ", dst_png, 14, "00000000");
    }
}

static Rgba tone_to_color(const BuTheme *th, int tone) {
    switch (tone) {
    case 1:  return bu_to_rgba(th->colors[BU_COL_OK], 255);
    case 2:  return bu_to_rgba(th->colors[BU_COL_ACCENT_2], 255);
    case 3:  return bu_to_rgba(th->colors[BU_COL_WARN], 255);
    case 4:  return bu_to_rgba(th->colors[BU_COL_DANGER], 255);
    case 5:  return bu_to_rgba(th->colors[BU_COL_TEXT_MUTED], 255);
    default: return bu_to_rgba(th->colors[BU_COL_TEXT], 255);
    }
}

void osd_render_menu_push(const PowerTelemetry *t,
                          const OsdMenuRow *rows, int row_count, int sel_idx,
                          const char *footer_hint, int duration_ms) {
    if (!rows || row_count <= 0) return;
    ensure_menu_fonts();
    TTF_Font *f_xs = g_mf_xs ? g_mf_xs : g_f_xs;
    TTF_Font *f_sm = g_mf_sm ? g_mf_sm : g_f_sm;
    TTF_Font *f_md = g_mf_md ? g_mf_md : g_f_md;
    if (!f_xs || !f_sm || !f_md) return;

    if (sel_idx < 0) sel_idx = 0;
    if (sel_idx >= row_count) sel_idx = row_count - 1;

    const BuTheme *th = bu_theme_get_active();
    OsdLook L;
    look_init(&L, th, 248);

    int w = 960;
    int left_n = (row_count + 1) / 2;
    if (left_n < 1) left_n = 1;
    int row_h = 68;
    int row_step = 72;
    int hdr_h = 62;
    int ftr_h = 46;
    int pad_x = 18;
    int pad_top = (L.sk == OSK_CASSETTE) ? 16 : 12;
    int col_gap = 14;
    int x0 = pad_x + L.inset_l;
    int col_w = (w - x0 - pad_x - col_gap) / 2;
    int h = hdr_h + pad_top + left_n * row_step + 4 + ftr_h;
    if (h > SCREEN_H - 32) {
        h = SCREEN_H - 32;
        int avail = h - hdr_h - pad_top - ftr_h - 4;
        row_step = avail / left_n;
        if (row_step < 48) row_step = 48;
        row_h = row_step - 4;
    }

    if (canvas_ensure(&g_menu_cv, w, h) != 0) return;

    int hcy = chrome_draw(&g_menu_cv, &L, hdr_h, ftr_h, f_md, f_xs,
                          bu_tr("PowerTuner 快捷控制", "PowerTuner Overlay"));
    if (t) {
        char stat[96];
        snprintf(stat, sizeof(stat), "%.2fW | %d%% | %dMHz",
                 t->ema_power_mw / 1000.0f, t->capacity, t->cpu_cur_khz / 1000);
        int rx = w - 24 - ((L.sk == OSK_CASSETTE) ? 22 : 0);
        c_draw_text_vcenter(&g_menu_cv, f_xs, rx, hcy, stat, L.sk == OSK_MAGAZINE ? L.accent : L.ok, 1);
    }

    /* Two-column grid (column-major: left 0..left_n-1, right left_n..row_count-1) */
    for (int i = 0; i < row_count; i++) {
        int col = (i < left_n) ? 0 : 1;
        int row = (col == 0) ? i : (i - left_n);
        int cx = x0 + col * (col_w + col_gap);
        int cy_top = hdr_h + pad_top + row * row_step;
        if (cy_top + row_h > h - ftr_h) continue;

        int is_sel = (i == sel_idx);
        int tdx = 16, tdy = 0;
        row_draw(&g_menu_cv, &L, f_xs, cx, cy_top, col_w, row_h, is_sel, i, &tdx, &tdy);

        int lbl_y = cy_top + (row_h * 28) / 100 + tdy;
        int val_y = cy_top + (row_h * 70) / 100 + tdy;
        c_draw_text_vcenter(&g_menu_cv, f_xs, cx + tdx, lbl_y, rows[i].label,
                            is_sel ? L.text : L.sub, 0);

        char vbuf[88];
        if (rows[i].is_choice) {
            snprintf(vbuf, sizeof(vbuf), "< %s >", rows[i].value);
        } else {
            snprintf(vbuf, sizeof(vbuf), "%s", rows[i].value);
        }
        c_draw_text_vcenter(&g_menu_cv, f_sm, cx + tdx, val_y, vbuf,
                            tone_to_color(th, rows[i].tone), 0);
    }

    int fy = h - ftr_h;
    c_draw_text_vcenter(&g_menu_cv, f_xs, x0 + 4, fy + ftr_h / 2,
                        footer_hint ? footer_hint : bu_tr("方向键选  L1/R1快切  A子菜单  B关闭", "D-Pad Nav  L1/R1 Quick  A Submenu  B Close"),
                        L.mute, 0);
    if (L.sk == OSK_MAGAZINE) {
        char no[40];
        snprintf(no, sizeof(no), "NO. %02d / %02d", (sel_idx + 1) % 100, row_count % 100);
        c_draw_text_vcenter(&g_menu_cv, f_xs, w - 24, fy + ftr_h / 2, no, L.accent, 1);
    }

    submit_menu_canvas(w, h, duration_ms);
}

void osd_render_subpopup_push(const char *title,
                              const char *const *options, int opt_count,
                              int sel_idx, int active_idx,
                              const char *footer_hint, int duration_ms) {
    if (!options || opt_count <= 0) return;
    ensure_menu_fonts();
    TTF_Font *f_xs = g_mf_xs ? g_mf_xs : g_f_xs;
    TTF_Font *f_sm = g_mf_sm ? g_mf_sm : g_f_sm;
    TTF_Font *f_md = g_mf_md ? g_mf_md : g_f_md;
    if (!f_xs || !f_sm || !f_md) return;

    if (sel_idx < 0) sel_idx = 0;
    if (sel_idx >= opt_count) sel_idx = opt_count - 1;

    OsdLook L;
    look_init(&L, bu_theme_get_active(), 250);
    int max_vis = (opt_count > 8) ? 8 : opt_count;
    int w = 640;
    int row_h = 52;
    int row_step = 56;
    int hdr_h = 62;
    int ftr_h = 46;
    int pad_top = (L.sk == OSK_CASSETTE) ? 14 : 10;
    int h = hdr_h + pad_top + max_vis * row_step + 4 + ftr_h;
    if (h > SCREEN_H - 60) h = SCREEN_H - 60;

    if (canvas_ensure(&g_menu_cv, w, h) != 0) return;

    int hcy = chrome_draw(&g_menu_cv, &L, hdr_h, ftr_h, f_md, f_xs, title ? title : bu_tr("选择", "Select"));

    if (opt_count > max_vis) {
        char pg[32];
        snprintf(pg, sizeof(pg), "%d/%d", sel_idx + 1, opt_count);
        c_draw_text_vcenter(&g_menu_cv, f_xs, w - 24 - ((L.sk == OSK_CASSETTE) ? 22 : 0), hcy, pg, L.mute, 1);
    }

    int start = 0;
    if (opt_count > max_vis && sel_idx >= max_vis / 2) {
        start = sel_idx - max_vis / 2;
        if (start + max_vis > opt_count) start = opt_count - max_vis;
    }

    int has_scroll = (opt_count > max_vis);
    int rx = 20 + L.inset_l;
    int rw = (w - 20 - rx) - (has_scroll ? 12 : 0);
    int y = hdr_h + pad_top;
    for (int k = 0; k < max_vis && y + row_h <= h - ftr_h; k++) {
        int i = start + k;
        int is_sel = (i == sel_idx);
        int is_act = (i == active_idx);
        int tdx = 16, tdy = 0;
        row_draw(&g_menu_cv, &L, f_xs, rx, y, rw, row_h, is_sel, i, &tdx, &tdy);

        int cy = y + row_h / 2 + tdy;
        c_draw_text_vcenter(&g_menu_cv, f_sm, rx + tdx + 2, cy, options[i] ? options[i] : "",
                            is_sel ? L.text : L.sub, 0);
        if (is_act) {
            const char *badge = bu_tr("当前", "Active");
            int btw = 0, bth = 0;
            TTF_SizeUTF8(f_xs, badge, &btw, &bth);
            int bw = btw + 20;
            int bh = 28;
            int bx = rx + rw - 18 - bw - ((L.sk == OSK_PETAL) ? 10 : 0);
            int by = cy - bh / 2;
            c_fill_round_rect(&g_menu_cv, bx, by, bw, bh, bh / 2, rgba_a(L.ok, 0.18f));
            c_round_outline(&g_menu_cv, bx, by, bw, bh, bh / 2, 1, rgba_a(L.ok, 0.8f));
            draw_centered(&g_menu_cv, f_xs, bx, by, bw, bh, badge, L.ok);
        }
        y += row_step;
    }

    if (has_scroll) {
        int sb_x = w - 24;
        int sb_y = hdr_h + pad_top;
        int sb_h = max_vis * row_step - (row_step - row_h);
        if (sb_h > 20) {
            c_fill_round_rect(&g_menu_cv, sb_x, sb_y, 5, sb_h, 2, rgba_a(L.card_bd, 0.55f));
            int th_h = (sb_h * max_vis) / opt_count;
            if (th_h < 22) th_h = 22;
            int max_off = opt_count - max_vis;
            int th_y = sb_y + ((sb_h - th_h) * start) / (max_off > 0 ? max_off : 1);
            c_fill_round_rect(&g_menu_cv, sb_x, th_y, 5, th_h, 2, L.accent);
        }
    }

    int fy = h - ftr_h;
    c_draw_text_vcenter(&g_menu_cv, f_xs, rx + 2, fy + ftr_h / 2,
                        footer_hint ? footer_hint : bu_tr("上下选择  A 确认  B 返回", "Up/Dn Select  A Confirm  B Back"),
                        L.mute, 0);

    submit_menu_canvas(w, h, duration_ms);
}

void osd_render_menu_hide(void) {
    g_ov_menu_active = 0;
    if (disp_ov_hide() == 0) {
        return;
    }
    write_osd_toast("com.trimui.osd.msg.powertuner_menu", 1, 0,
                    10, 10, 10, 10, " ", "", 14, "00000000");
}
