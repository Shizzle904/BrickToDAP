/*
 * App-launch transition, device side: takes requests, owns the display layer and the timing.
 *
 * Apps and the desktop each destroy their window when they hand the screen over, which leaves it
 * black for as long as the next one needs to start. This keeps a card on its own hardware layer
 * across that gap. Fades are a register write; nothing is redrawn while it waits except three
 * small dots, and nothing runs at all between transitions.
 */
#define _DEFAULT_SOURCE

#include "brick_platform.h"
#include "brick_ui.h"
#include "osd_internal.h"
#include "osd_splash.h"

#include <SDL.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/* The stock panel's layer, unused while trimui_osdd is frozen: above the apps, below the pop-ups */
#define SP_CHAN       2u
#define SP_LAYER      0u
#define SP_ZORDER     8u
#define SP_BYTES      ((size_t)SPL_W * SPL_H * 4u)
#define SP_PATH       OSD_DIR "/" SP_NAME
#define SP_ACTIVE     "/tmp/brick_splash.active"  /* exists while the transition covers the screen */

#define SP_GROW_MS    260u
#define SP_COVER_MS   120u
#define SP_FADE_MS    160u
#define SP_SHRINK_MS  240u
#define SP_FRAME_MS   16
#define SP_SETTLE_MS  34u    /* a frame just presented reaches the panel a refresh or two later */
#define SP_DOTS_AFTER 1000u
#define SP_DOTS_MS    420u

typedef enum { SP_IDLE = 0, SP_GROW, SP_COVER, SP_HOLD, SP_FADE, SP_SHRINK } SpState;

static struct {
    SpState  st;
    Splash   s;
    uint8_t *map;
    uint64_t t0, hold_until, dots_at;
    int      alpha, fade_from, dots;
    int      plain;                          /* dim mode or reduced motion: no movement */
    int      ready;                          /* the app was quicker than the opening animation */
    int      ack;                            /* the request file still has to be removed */
    ino_t    ack_ino;
    volatile int borrowed;
    SunxiDispLayerCfg stock;                 /* what trimui_osdd had on this layer */
    uint8_t *glyph_px, *title_px;
    char     sprite_key[96 + 8 + BU_PATH_MAX + 4];
} g_sp;

/* Its removal tells the waiting app that it may let go of the screen. A newer request that
 * replaced the file meanwhile must stay. */
static void sp_ack(void) {
    struct stat st;
    if (g_sp.ack && stat(SP_PATH, &st) == 0 && st.st_ino == g_sp.ack_ino) unlink(SP_PATH);
    g_sp.ack = 0;
}

/* ---------------- Layer ---------------- */

static uint64_t sp_phys(void) { return g_fb_phys + SP_BASE_OFF; }

/* Hand the layer back exactly as it was found */
void splash_crash(void) {
    if (!g_sp.borrowed) return;
    g_sp.borrowed = 0;
    (void)layer_set(&g_sp.stock);
}

static int sp_alpha(int alpha) {
    if (!g_sp.borrowed) {
        (void)layer_get(&g_sp.stock, SP_CHAN, SP_LAYER);
        g_sp.borrowed = 1;
    }
    g_sp.alpha = alpha;
    return layer_show(SP_CHAN, SP_LAYER, SP_ZORDER, sp_phys(), SPL_W, SPL_H, 0, 0, alpha);
}

void splash_end(void) {
    splash_crash();
    sp_ack();
    if (g_sp.st != SP_IDLE) unlink(SP_ACTIVE);
    g_sp.st = SP_IDLE;
}

void splash_init(void) {
    unlink(SP_PATH);
    unlink(SP_ACTIVE);
    SunxiDispLayerCfg c;
    if (layer_get(&c, SP_CHAN, SP_LAYER) == 0 && c.enable && c.fb_addr[0] == sp_phys()) {
        c.enable = 0;
        (void)layer_set(&c);
    }
}

static int sp_map(void) {
    if (g_sp.map) return 0;
    if (ov_init() != 0 || g_fb_len < SP_BASE_OFF + SP_BYTES) return -1;
    int fb = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fb < 0) return -1;
    void *m = mmap(NULL, SP_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fb, (off_t)SP_BASE_OFF);
    close(fb);
    if (m == MAP_FAILED) return -1;
    g_sp.map = m;
    g_sp.s.px = m;
    return 0;
}

/* Copy the frame on the panel under the card, so the desktop can close its window at once while
 * its picture stays up. Returns -1 when the app layer is not a plain full-screen one. */
static int sp_snapshot(void) {
    SunxiDispLayerCfg c;
    if (layer_get(&c, 1u, 0u) != 0 || !c.enable || c.mode != 0) return -1;
    int swap = c.fb_format == 1 || c.fb_format == 5;         /* ABGR / XBGR */
    if (!(c.fb_format == 0 || c.fb_format == 4 || swap)) return -1;
    if (c.fb_size[0].w != SPL_W || c.win_x != 0 || c.win_y != 0 || c.win_w != SPL_W || c.win_h != SPL_H) return -1;
    int64_t cy = c.crop_y >> 32;
    if (c.crop_x != 0 || cy < 0 || cy > 4 * SPL_H || c.fb_addr[0] < g_fb_phys) return -1;
    uint64_t off = c.fb_addr[0] - g_fb_phys + (uint64_t)cy * SPL_W * 4u;
    if ((off & 3u) || off + SP_BYTES > OV_BASE_OFF) return -1;

    size_t page = (size_t)sysconf(_SC_PAGESIZE), skew = (size_t)off & (page - 1);
    int fb = open("/dev/fb0", O_RDONLY | O_CLOEXEC);
    if (fb < 0) return -1;
    uint8_t *m = mmap(NULL, SP_BYTES + skew, PROT_READ, MAP_SHARED, fb, (off_t)(off - skew));
    close(fb);
    if (m == MAP_FAILED) return -1;
    uint32_t line[SPL_W];
    for (int y = 0; y < SPL_H; y++) {
        memcpy(line, m + skew + (size_t)y * SPL_W * 4u, sizeof(line));
        for (int x = 0; x < SPL_W; x++) {
            uint32_t p = line[x];
            line[x] = 0xFF000000u | (swap ? ((p & 0xFFu) << 16) | (p & 0xFF00u) | ((p >> 16) & 0xFFu) : p);
        }
        memcpy(g_sp.map + (size_t)y * SPL_W * 4u, line, sizeof(line));
    }
    munmap(m, SP_BYTES + skew);
    return 0;
}

/* ---------------- Look ---------------- */

static TTF_Font *g_sp_font_glyph = NULL;
static TTF_Font *g_sp_font_title = NULL;
static char      g_sp_font_path[BU_PATH_MAX] = "";

static void sp_ensure_fonts(const char *want) {
    const char *key = want ? want : "";
    if (g_sp_font_glyph && g_sp_font_title && strcmp(key, g_sp_font_path) == 0) return;
    if (g_sp_font_glyph) { TTF_CloseFont(g_sp_font_glyph); g_sp_font_glyph = NULL; }
    if (g_sp_font_title) { TTF_CloseFont(g_sp_font_title); g_sp_font_title = NULL; }
    g_sp_font_glyph = osd_open_font(key, 68);
    g_sp_font_title = osd_open_font(key, 40);
    snprintf(g_sp_font_path, sizeof(g_sp_font_path), "%s", key);
}

static uint8_t *text_mask(TTF_Font *f, const char *s, int max_w, SplMask *out) {
    memset(out, 0, sizeof(*out));
    if (!f || !s || !s[0]) return NULL;
    SDL_Color white = { 255, 255, 255, 255 };
    SDL_Surface *raw = TTF_RenderUTF8_Blended(f, s, white);
    SDL_Surface *sf = raw ? SDL_ConvertSurfaceFormat(raw, SDL_PIXELFORMAT_ARGB8888, 0) : NULL;
    if (raw) SDL_FreeSurface(raw);
    if (!sf) return NULL;
    int w = sf->w < max_w ? sf->w : max_w, h = sf->h;
    uint8_t *a = malloc((size_t)w * (size_t)h);
    for (int y = 0; a && y < h; y++) {
        const uint32_t *row = (const uint32_t *)(const void *)((const uint8_t *)sf->pixels + (size_t)y * (size_t)sf->pitch);
        for (int x = 0; x < w; x++) a[y * w + x] = (uint8_t)(row[x] >> 24);
    }
    SDL_FreeSurface(sf);
    if (a) { out->w = w; out->h = h; out->a = a; }
    return a;
}

/* Text is only rasterised when it differs from last time: coming back from an app reuses it */
static void sp_sprites(const SplRequest *r) {
    const char *font = bu_theme_get_active()->typo.font_primary;
    char key[sizeof(g_sp.sprite_key)];
    snprintf(key, sizeof(key), "%s\n%s\n%s", r->glyph, r->title, font);
    if (strcmp(key, g_sp.sprite_key) == 0) return;
    memcpy(g_sp.sprite_key, key, sizeof(key));
    free(g_sp.glyph_px);
    free(g_sp.title_px);
    sp_ensure_fonts(font);
    g_sp.glyph_px = text_mask(g_sp_font_glyph, r->glyph, SPL_ICON, &g_sp.s.glyph);
    g_sp.title_px = text_mask(g_sp_font_title, r->title, SPL_W - 160, &g_sp.s.title);
}

static uint32_t sp_color(BuColor c, BuColor under, int veil) {
    uint32_t a = c.a, k = 255u - (uint32_t)veil;
    uint32_t r = (c.r * a + under.r * (255u - a)) / 255u * k / 255u;
    uint32_t g = (c.g * a + under.g * (255u - a)) / 255u * k / 255u;
    uint32_t b = (c.b * a + under.b * (255u - a)) / 255u * k / 255u;
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

static void sp_style(void) {
    (void)bu_theme_reload_if_changed();
    const BuTheme *th = bu_theme_get_active();
    int veil = bp_dim_overlay_alpha();                       /* 0 outside dim mode */
    BuColor bg = th->colors[BU_COL_BG];
    bg.a = 255;
    g_sp.plain = bp_dim_is_active() || th->reduced_motion;
    g_sp.s.card = sp_color(th->colors[BU_COL_CARD_SEL], bg, veil);
    g_sp.s.accent = sp_color(th->colors[BU_COL_ACCENT], bg, veil);
    g_sp.s.ink = sp_color(bg, bg, veil);
    g_sp.s.text = sp_color(th->colors[BU_COL_TEXT], bg, veil);
    int ir = th->layout.icon_radius > 0 ? th->layout.icon_radius : th->layout.card_radius;
    g_sp.s.icon_radius = (float)(ir * 2);                    /* tiles are about 64 px on the cards */
}

/* ---------------- States ---------------- */

static void sp_hold(uint64_t now) {
    g_sp.st = SP_HOLD;
    g_sp.t0 = now;
    g_sp.dots = 0;
    g_sp.dots_at = g_sp.plain ? UINT64_MAX : now + SP_DOTS_AFTER;
}

static void sp_fade(uint64_t now) {
    g_sp.st = SP_FADE;
    g_sp.t0 = now + SP_SETTLE_MS;
    g_sp.fade_from = g_sp.alpha;
}

static void sp_uncover(const SplRequest *r, uint64_t now) {
    if (g_sp.st == SP_IDLE || g_sp.st == SP_FADE || g_sp.st == SP_SHRINK) return;
    if (r->verb == SPL_REQ_READY) {
        if (g_sp.st == SP_GROW) g_sp.ready = 1;
        else sp_fade(now);
        return;
    }
    if (g_sp.plain || r->w <= 0) {
        sp_fade(now);
        return;
    }
    if (g_sp.st == SP_GROW) spl_full(&g_sp.s);               /* the app ended before it opened */
    else spl_dots(&g_sp.s, -1);
    if (g_sp.alpha != 255) (void)sp_alpha(255);
    SplRequest *f = &g_sp.s.from;                            /* where to go; the face stays */
    f->x = r->x; f->y = r->y; f->w = r->w; f->h = r->h;
    f->radius = r->radius;
    f->icon_x = r->icon_x; f->icon_y = r->icon_y; f->icon_size = r->icon_size;
    g_sp.st = SP_SHRINK;
    g_sp.t0 = now + SP_SETTLE_MS;
}

static void sp_activate(void) {
    freeze_stock_osd();                                      /* it owns the layer otherwise */
    int fd = open(SP_ACTIVE, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    if (fd >= 0) close(fd);
    sp_style();
    g_sp.ready = 0;
}

static void sp_cover(const SplRequest *r, uint64_t now) {
    int up = g_sp.st != SP_IDLE && g_sp.st != SP_SHRINK;
    if (up && strcmp(r->title, g_sp.s.from.title) == 0) {
        /* already up with the same face: keep it, or bring it back */
        if (g_sp.st == SP_GROW) spl_full(&g_sp.s);
        if (g_sp.alpha != 255) (void)sp_alpha(255);
        g_sp.ready = 0;
    } else {
        int solid = up && g_sp.alpha == 255;
        sp_activate();
        sp_sprites(r);
        spl_begin(&g_sp.s, r);
        spl_full(&g_sp.s);
        now = now_ms();
        g_sp.hold_until = now + (uint64_t)r->hold_ms;
        g_sp.st = SP_COVER;
        g_sp.t0 = now;
        if (sp_alpha(solid || g_sp.plain ? 255 : 0) != 0) {
            splash_end();
            return;
        }
        if (g_sp.alpha != 255) return;                       /* splash_tick() fades it in */
    }
    g_sp.hold_until = now + (uint64_t)r->hold_ms;
    sp_ack();
    sp_hold(now);
}

static void sp_open(const SplRequest *r) {
    if (g_sp.st != SP_IDLE) {                                /* a leftover fade: start clean */
        int ack = g_sp.ack;
        g_sp.ack = 0;
        splash_end();
        g_sp.ack = ack;
    }
    sp_activate();
    g_sp.st = SP_GROW;
    int rc;
    if (g_sp.plain) {
        sp_sprites(r);
        spl_begin(&g_sp.s, r);
        spl_full(&g_sp.s);
        rc = sp_alpha(255);
        sp_ack();
    } else {
        /* Without a snapshot the desktop itself shows around the card, so it is only released
         * (sp_ack) once the card covers everything */
        int snap = sp_snapshot() == 0;
        if (!snap) memset(g_sp.map, 0, SP_BYTES);
        spl_begin(&g_sp.s, r);
        rc = sp_alpha(255);
        if (snap) sp_ack();
        sp_sprites(r);
    }
    if (rc != 0) {
        splash_end();
        return;
    }
    uint64_t now = now_ms();
    g_sp.hold_until = now + SP_GROW_MS + (uint64_t)r->hold_ms;
    g_sp.t0 = now;
    if (g_sp.plain) sp_hold(now);
}

void splash_take(void) {
    int fd = open(SP_PATH, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    char buf[512];
    struct stat st;
    ssize_t n = read(fd, buf, sizeof(buf));
    int ok = fstat(fd, &st) == 0;
    close(fd);
    if (n <= 0 || !ok) return;                               /* still being written */
    g_sp.ack = 1;
    g_sp.ack_ino = st.st_ino;
    SplRequest r;
    if (spl_parse(buf, (size_t)n, &r) != 0) {
        sp_ack();
        return;
    }
    if (r.verb == SPL_REQ_READY || r.verb == SPL_REQ_CLOSE) {
        sp_ack();
        sp_uncover(&r, now_ms());
    } else if (sp_map() != 0 || bp_disp_get_brightness() == 0) {
        sp_ack();
    } else if (r.verb == SPL_REQ_COVER) {
        sp_cover(&r, now_ms());
    } else {
        sp_open(&r);
    }
}

int splash_tick(void) {
    uint64_t now = now_ms();
    if (g_sp.st == SP_IDLE) return -1;
    if (g_sp.t0 > now) return (int)(g_sp.t0 - now);          /* settling before it uncovers */
    float t = (float)(now - g_sp.t0);
    switch (g_sp.st) {
    case SP_GROW: {
        float u = 1.f - t / (float)SP_GROW_MS;
        if (u > 0.f) {
            spl_grow(&g_sp.s, 1.f - u * u * u);
            return SP_FRAME_MS;
        }
        spl_grow(&g_sp.s, 1.f);
        sp_ack();
        sp_hold(now);
        if (g_sp.ready) sp_fade(now);
        return 1;
    }
    case SP_COVER: {
        int a = (int)(t * 255.f / (float)SP_COVER_MS);
        (void)sp_alpha(a > 255 ? 255 : a);
        if (a < 255) return SP_FRAME_MS;
        sp_ack();
        sp_hold(now);
        return 1;
    }
    case SP_HOLD: {
        if (now >= g_sp.hold_until) {                        /* never strand the user behind it */
            sp_fade(now);
            return 1;
        }
        if (now >= g_sp.dots_at) {
            spl_dots(&g_sp.s, g_sp.dots);
            g_sp.dots = (g_sp.dots + 1) % 3;
            g_sp.dots_at = now + SP_DOTS_MS;
        }
        uint64_t next = g_sp.dots_at < g_sp.hold_until ? g_sp.dots_at : g_sp.hold_until;
        return (int)(next - now);
    }
    case SP_FADE: {
        int a = (int)((float)g_sp.fade_from * (1.f - t / (float)SP_FADE_MS));
        if (a <= 0 || g_sp.plain) break;
        (void)sp_alpha(a);
        return SP_FRAME_MS;
    }
    case SP_SHRINK: {
        float p = t / (float)SP_SHRINK_MS, u = 1.f - p;
        if (p >= 1.f) break;
        spl_shrink(&g_sp.s, p < 0.5f ? 4.f * p * p * p : 1.f - 4.f * u * u * u);
        if (p > 0.7f) (void)sp_alpha((int)(255.f * u / 0.3f));   /* melt into the real card */
        return SP_FRAME_MS;
    }
    default:
        break;
    }
    splash_end();
    return -1;
}
