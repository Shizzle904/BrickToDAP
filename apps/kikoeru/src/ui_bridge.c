#define _POSIX_C_SOURCE 200809L

#include "ui_bridge.h"
#include "brick_ipc.h"
#include "bu_text_subst.h"

#include <SDL_ttf.h>
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static SDL_Window   *win = NULL;
static SDL_Renderer *ren = NULL;

static int       g_font_px[F_COUNT] = { 44, 32, 26, 20, 16 };
static TTF_Font *fonts[F_COUNT];

#define FB_FONT_CAP 12
static TTF_Font *fb_fonts[F_COUNT][FB_FONT_CAP];
static int       fb_counts[F_COUNT];
static int       g_ui_inited = 0;

/* Theme resolution: Kikoeru follows the desktop skin + palette (active_theme.conf) unless the
 * user overrides either one for Kikoeru only. "" = follow, "classic" = the original Kikoeru
 * layout, otherwise a skin / global palette id. */
static char     g_skin_ovr[48] = "";
static char     g_pal_ovr[48]  = "";
static BuTheme  g_loc_theme;
static int      g_loc_ok = 0;
static uint32_t g_loc_rev = 0;
static char     g_loc_key[100] = "";
static uint32_t g_last_theme_poll_ms = 0;
static uint32_t g_last_theme_rev = 0;

/* Text cache */
#define TC_CAP 256
typedef struct {
    int          font_idx;
    int          maxw;
    uint32_t     hash;
    char         s[384];
    SDL_Texture *t;
    int          w;
    int          hgt;
    uint32_t     last_use;
} TC;

static TC       tc[TC_CAP];
static uint32_t tc_tick = 1;

/* Pre-wrapped layout cache to avoid O(N^2) TTF shaping per frame in work lists */
#define WC_CAP 64
#define WC_MAX_LINES 16
typedef struct {
    int      font_idx;
    int      maxw;
    int      maxh;
    char     src[384];
    int      nl;
    char     lines[WC_MAX_LINES][384];
    int      total_h;
    uint32_t last_use;
} WC;

static WC       wc[WC_CAP];
static uint32_t wc_tick = 1;

static void wc_clear(void) {
    memset(wc, 0, sizeof(wc));
    wc_tick = 1;
}

/* Rounded-rect corner caches */
#define R_FILL_RAD 28
static SDL_Texture *g_round_fill_tex = NULL;

#define R_OUTLINE_CACHE 16
typedef struct {
    int          r;
    int          t;
    SDL_Texture *tex;
} RoundOutlineSlot;
static RoundOutlineSlot g_round_outlines[R_OUTLINE_CACHE];
static int              g_round_outline_next = 0;

#define GLOW_CACHE_N 8
#define GLOW_QUAD    96
typedef struct {
    int          rin;
    SDL_Texture *tex;
} RoundGlowSlot;
static RoundGlowSlot g_round_glows[GLOW_CACHE_N];
static int           g_round_glow_next = 0;

/* ============================ Palette & Style ============================ */

static SDL_Color to_sdl(BuColor c) {
    return (SDL_Color){ c.r, c.g, c.b, c.a };
}

/* ---- layout skins ---- */
static const char *const SKIN_IDS[UI_SKIN_COUNT] = { "classic", "turntable", "jewel-cd", "cassette", "magazine", "petal" };

static int skin_from_id(const char *id) {
    if (!id || !id[0]) return UI_SKIN_CLASSIC;
    for (int i = 1; i < UI_SKIN_COUNT; i++) if (strcmp(id, SKIN_IDS[i]) == 0) return i;
    return UI_SKIN_CLASSIC;
}

static const char *skin_label(int sk) {
    switch (sk) {
    case UI_SKIN_TURNTABLE: return bu_tr("唱机", "Turntable");
    case UI_SKIN_CD:        return bu_tr("CD 盒", "Jewel CD");
    case UI_SKIN_CASSETTE:  return bu_tr("磁带机", "Cassette");
    case UI_SKIN_MAGAZINE:  return bu_tr("杂志", "Magazine");
    case UI_SKIN_PETAL:     return bu_tr("花信", "Petal");
    default:                return bu_tr("经典", "Classic");
    }
}

/* Resolved theme: the desktop's, or a private copy with Kikoeru's palette override applied.
 * The layout skin override only changes which Kikoeru renderer runs, never the desktop file. */
static const BuTheme *resolved_theme(void) {
    const BuTheme *g = bu_theme_get_active();
    if (!g || !g_pal_ovr[0]) return g;
    if (g_loc_ok && g_loc_rev == g->revision && strcmp(g_loc_key, g_pal_ovr) == 0) return &g_loc_theme;
    g_loc_theme = *g;
    if (bu_palette_apply(g_pal_ovr, &g_loc_theme) != 0) g_loc_theme = *g;
    g_loc_rev = g->revision;
    snprintf(g_loc_key, sizeof(g_loc_key), "%s", g_pal_ovr);
    g_loc_ok = 1;
    return &g_loc_theme;
}

const BuTheme *ui_theme(void) { return resolved_theme(); }

int ui_skin(void) {
    if (g_skin_ovr[0]) return skin_from_id(g_skin_ovr);
    const BuTheme *g = bu_theme_get_active();
    return g ? skin_from_id(g->meta.id) : UI_SKIN_CLASSIC;
}

const char *ui_skin_name(int sk) { return skin_label(sk); }

/* Option list: 0 = follow desktop, 1 = classic, 2.. = skins */
int ui_skin_opt_count(void) { return UI_SKIN_COUNT + 1; }

const char *ui_skin_opt_name(int idx) {
    static char buf[96];
    if (idx <= 0) {
        const BuTheme *g = bu_theme_get_active();
        snprintf(buf, sizeof(buf), "%s (%s)", bu_tr("跟随桌面", "Follow Desktop"),
                 skin_label(g ? skin_from_id(g->meta.id) : UI_SKIN_CLASSIC));
        return buf;
    }
    return skin_label(idx - 1);
}

int ui_skin_opt_get(void) { return g_skin_ovr[0] ? skin_from_id(g_skin_ovr) + 1 : 0; }

void ui_skin_opt_set(int idx) {
    if (idx <= 0 || idx > UI_SKIN_COUNT) g_skin_ovr[0] = '\0';
    else snprintf(g_skin_ovr, sizeof(g_skin_ovr), "%s", SKIN_IDS[idx - 1]);
}

const char *ui_skin_ovr_id(void) { return g_skin_ovr; }

void ui_skin_ovr_set_id(const char *id) {
    g_skin_ovr[0] = '\0';
    if (!id || !id[0]) return;
    int sk = skin_from_id(id);
    if (sk != UI_SKIN_CLASSIC || strcmp(id, "classic") == 0) snprintf(g_skin_ovr, sizeof(g_skin_ovr), "%s", SKIN_IDS[sk]);
}

/* ---- global palettes ---- */
static BuPaletteMeta g_pals[BU_MAX_PALETTES];
static int           g_pal_n = -1;

static void pal_scan(void) {
    if (g_pal_n >= 0) return;
    g_pal_n = bu_palette_list(g_pals, BU_MAX_PALETTES);
    if (g_pal_n < 0) g_pal_n = 0;
}

int ui_palette_count(void) {
    pal_scan();
    return 1 + g_pal_n;
}

const char *ui_palette_name(int idx) {
    static char buf[96];
    pal_scan();
    if (idx <= 0 || idx > g_pal_n) {
        const char *cur = bu_palette_active_id();
        const char *nm = cur;
        for (int i = 0; i < g_pal_n; i++) if (cur && strcmp(g_pals[i].id, cur) == 0) nm = bu_palette_display_name(&g_pals[i]);
        snprintf(buf, sizeof(buf), "%s (%s)", bu_tr("跟随桌面", "Follow Desktop"), nm && nm[0] ? nm : "-");
        return buf;
    }
    return bu_palette_display_name(&g_pals[idx - 1]);
}

int ui_palette_get(void) {
    if (!g_pal_ovr[0]) return 0;
    pal_scan();
    for (int i = 0; i < g_pal_n; i++) if (strcmp(g_pals[i].id, g_pal_ovr) == 0) return i + 1;
    return 0;
}

void ui_palette_set(int idx) {
    pal_scan();
    if (idx <= 0 || idx > g_pal_n) g_pal_ovr[0] = '\0';
    else snprintf(g_pal_ovr, sizeof(g_pal_ovr), "%s", g_pals[idx - 1].id);
    g_loc_ok = 0;
}

const char *ui_pal_ovr_id(void) { return g_pal_ovr; }

void ui_pal_ovr_set_id(const char *id) {
    snprintf(g_pal_ovr, sizeof(g_pal_ovr), "%s", id ? id : "");
    g_loc_ok = 0;
}

int ui_lang_is_zh(void) {
    return bu_lang_get() == BU_LANG_ZH ? 1 : 0;
}

void ui_lang_set(int is_zh) {
    (void)bu_lang_set(is_zh ? BU_LANG_ZH : BU_LANG_EN);
}

void ui_get_style(KikoeruStyle *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    const BuTheme *t = resolved_theme();
    if (!t) {
        BuTheme def;
        bu_theme_init_default(&def);
        g_loc_theme = def;
        t = &g_loc_theme;
    }
    const BuColor *c = t->colors;
    out->bg          = to_sdl(c[BU_COL_BG]);
    out->bg_alt      = to_sdl(c[BU_COL_BG_ALT]);
    out->bar         = to_sdl(c[BU_COL_BAR]);
    out->card        = to_sdl(c[BU_COL_CARD]);
    out->card_sel    = to_sdl(c[BU_COL_CARD_SEL]);
    out->card_border = to_sdl(c[BU_COL_CARD_BORDER]);
    out->focus_ring  = to_sdl(c[BU_COL_FOCUS_RING]);
    out->accent      = to_sdl(c[BU_COL_ACCENT]);
    out->accent2     = to_sdl(c[BU_COL_ACCENT_2]);
    out->text        = to_sdl(c[BU_COL_TEXT]);
    out->text_dim    = to_sdl(c[BU_COL_TEXT_SUB]);
    out->text_muted  = to_sdl(c[BU_COL_TEXT_MUTED]);
    out->pill_bg     = to_sdl(c[BU_COL_PILL_BG]);
    out->modal_bg    = to_sdl(c[BU_COL_MODAL_BG]);
    out->modal_scrim = to_sdl(c[BU_COL_MODAL_SCRIM]);
    out->ok          = to_sdl(c[BU_COL_OK]);
    out->warn        = to_sdl(c[BU_COL_WARN]);
    out->err         = to_sdl(c[BU_COL_DANGER]);
    out->prog_track  = to_sdl(c[BU_COL_PROG_TRACK]);
    out->vu_low      = to_sdl(c[BU_COL_VU_LOW]);
    out->vu_peak     = to_sdl(c[BU_COL_VU_PEAK]);
    out->panel_radius = (t->popup.panel_radius > 0) ? t->popup.panel_radius : 16;
    out->card_radius  = (t->layout.card_radius > 0) ? t->layout.card_radius : 12;
    int lum = (out->bg.r * 299 + out->bg.g * 587 + out->bg.b * 114) / 1000;
    out->is_light = (t->palette_light || lum > 128) ? 1 : 0;
}

/* ============================ Font Loader ============================ */

static int str_ends_ci(const char *s, const char *suf) {
    size_t ls = strlen(s), lq = strlen(suf);
    if (ls < lq) return 0;
    const char *p = s + ls - lq;
    for (size_t i = 0; i < lq; i++) {
        char a = p[i], b = suf[i];
        if (a >= 'A' && a <= 'Z') a += 32;
        if (b >= 'A' && b <= 'Z') b += 32;
        if (a != b) return 0;
    }
    return 1;
}

static void add_fb_font_file(const char *path) {
    if (!path || !path[0] || access(path, R_OK) != 0) return;
    if (fb_counts[0] >= FB_FONT_CAP) return;
    int idx = fb_counts[0];
    int ok = 1;
    for (int f = 0; f < F_COUNT; f++) {
        fb_fonts[f][idx] = TTF_OpenFont(path, g_font_px[f]);
        if (!fb_fonts[f][idx]) ok = 0;
    }
    if (ok) {
        for (int f = 0; f < F_COUNT; f++) fb_counts[f]++;
    } else {
        for (int f = 0; f < F_COUNT; f++) {
            if (fb_fonts[f][idx]) {
                TTF_CloseFont(fb_fonts[f][idx]);
                fb_fonts[f][idx] = NULL;
            }
        }
    }
}

static void add_fb_dir(const char *dir, const char *skip_primary) {
    if (!dir || !dir[0]) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        if (strncmp(de->d_name, "fb_", 3) != 0) continue;
        if (!str_ends_ci(de->d_name, ".ttf") && !str_ends_ci(de->d_name, ".otf") &&
            !str_ends_ci(de->d_name, ".ttc")) continue;
        char fp[512];
        snprintf(fp, sizeof(fp), "%s/%s", dir, de->d_name);
        if (skip_primary && skip_primary[0] && strcmp(fp, skip_primary) == 0) continue;
        add_fb_font_file(fp);
    }
    closedir(d);
}

static void close_fonts(void) {
    for (int i = 0; i < F_COUNT; i++) {
        if (fonts[i]) {
            TTF_CloseFont(fonts[i]);
            fonts[i] = NULL;
        }
        for (int j = 0; j < fb_counts[i]; j++) {
            if (fb_fonts[i][j]) {
                TTF_CloseFont(fb_fonts[i][j]);
                fb_fonts[i][j] = NULL;
            }
        }
        fb_counts[i] = 0;
    }
}

static void tc_clear(void) {
    for (int i = 0; i < TC_CAP; i++) {
        if (tc[i].t) {
            SDL_DestroyTexture(tc[i].t);
            tc[i].t = NULL;
        }
        tc[i].s[0] = '\0';
        tc[i].last_use = 0;
    }
}

static int load_fonts(void) {
    close_fonts();
    const BuTheme *t = bu_theme_get_active();

    char primary_path[512] = "";
    char fb_dir[512] = "";

    if (t && t->typo.font_primary[0] && access(t->typo.font_primary, R_OK) == 0) {
        snprintf(primary_path, sizeof(primary_path), "%s", t->typo.font_primary);
    }
    if (!primary_path[0]) {
        (void)bi_resolve_asset_path(BI_ASSET_FONT_PRIMARY,
                                    "/mnt/SDCARD/System/fonts/font.otf",
                                    primary_path, sizeof(primary_path));
    }

    static const char *const PRIMARY_CANDS[] = {
        "/mnt/SDCARD/System/fonts/font.otf",
        "/mnt/SDCARD/System/bricktodap/fonts/NotoSansSC-Regular.ttf",
        "/mnt/SDCARD/System/bricktodap/fonts/NotoSansCJK-Regular.ttc",
        "/mnt/SDCARD/System/fonts/NotoSansCJK-Regular.ttc",
        "/mnt/SDCARD/System/fonts/WenQuanYiMicroHei.ttf",
        "/usr/trimui/res/font/wqy-microhei.ttc",
        "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"
    };

    if (!primary_path[0] || access(primary_path, R_OK) != 0) {
        primary_path[0] = '\0';
        for (size_t i = 0; i < sizeof(PRIMARY_CANDS) / sizeof(PRIMARY_CANDS[0]); i++) {
            if (access(PRIMARY_CANDS[i], R_OK) == 0) {
                snprintf(primary_path, sizeof(primary_path), "%s", PRIMARY_CANDS[i]);
                break;
            }
        }
    }

    if (!primary_path[0]) return -1;

    static const int BASE_PX[F_COUNT] = { 44, 32, 26, 20, 16 };
    int sc = (t && t->typo.font_scale_pct >= 80 && t->typo.font_scale_pct <= 130)
           ? t->typo.font_scale_pct : 100;
    int px_src[F_COUNT] = {
        (t && t->typo.size_px[BU_FONT_XL] > 0) ? t->typo.size_px[BU_FONT_XL] : BASE_PX[F_XL],
        (t && t->typo.size_px[BU_FONT_L]  > 0) ? t->typo.size_px[BU_FONT_L]  : BASE_PX[F_L],
        (t && t->typo.size_px[BU_FONT_M]  > 0) ? t->typo.size_px[BU_FONT_M]  : BASE_PX[F_M],
        (t && t->typo.size_px[BU_FONT_S]  > 0) ? t->typo.size_px[BU_FONT_S]  : BASE_PX[F_S],
        BASE_PX[F_XS]
    };
    if (t && t->typo.size_px[BU_FONT_XS] > 0 && t->typo.size_px[BU_FONT_XS] != 20) {
        px_src[F_XS] = t->typo.size_px[BU_FONT_XS];
    }
    for (int f = 0; f < F_COUNT; f++) {
        int px = (px_src[f] * sc + 50) / 100;
        if (px < 16) px = 16;
        g_font_px[f] = px;
        fonts[f] = TTF_OpenFont(primary_path, g_font_px[f]);
        if (!fonts[f]) {
            close_fonts();
            return -1;
        }
    }

    if (t && t->typo.font_fallback_dir[0]) {
        snprintf(fb_dir, sizeof(fb_dir), "%s", t->typo.font_fallback_dir);
    } else {
        (void)bi_resolve_asset_path(BI_ASSET_FONT_DIR,
                                    "/mnt/SDCARD/System/fonts",
                                    fb_dir, sizeof(fb_dir));
    }

    for (size_t i = 0; i < sizeof(PRIMARY_CANDS) / sizeof(PRIMARY_CANDS[0]); i++) {
        if (strcmp(PRIMARY_CANDS[i], primary_path) != 0) {
            add_fb_font_file(PRIMARY_CANDS[i]);
        }
    }
    add_fb_dir(fb_dir, primary_path);
    return 0;
}

int ui_theme_poll(uint32_t now_ms, int force) {
    if (!force && (now_ms - g_last_theme_poll_ms) < 1000u) return 0;
    g_last_theme_poll_ms = now_ms;

    int chg = bu_theme_reload_if_changed();
    const BuTheme *t = bu_theme_get_active();
    uint32_t rev = t ? t->revision : 0;
    if (chg || force || rev != g_last_theme_rev) {
        g_last_theme_rev = rev;
        (void)bu_lang_reload();
        if (g_ui_inited) {
            tc_clear();
            (void)load_fonts();
        }
        return 1;
    }
    return 0;
}

/* ============================ Init / Shutdown ============================ */

int ui_init(void) {
    if (g_ui_inited) return 0;

    if (SDL_WasInit(SDL_INIT_VIDEO) == 0) {
        if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
            fprintf(stderr, "[UI] SDL_InitSubSystem(VIDEO) failed: %s\n", SDL_GetError());
            return -1;
        }
    }
    if (!TTF_WasInit() && TTF_Init() != 0) {
        fprintf(stderr, "[UI] TTF_Init failed: %s\n", TTF_GetError());
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return -1;
    }

    win = SDL_CreateWindow("Kikoeru", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                           WIN_W, WIN_H, SDL_WINDOW_SHOWN);
    if (!win) {
        fprintf(stderr, "[UI] CreateWindow failed: %s\n", SDL_GetError());
        TTF_Quit();
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return -1;
    }
    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    if (!ren) {
        SDL_DestroyWindow(win);
        win = NULL;
        TTF_Quit();
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return -1;
    }
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    SDL_ShowCursor(SDL_DISABLE);

    (void)bu_theme_reload_if_changed();
    (void)bu_lang_reload();
    const BuTheme *t = bu_theme_get_active();
    uint32_t rev = t ? t->revision : 0;
    if (!fonts[0] || rev != g_last_theme_rev) {
        g_last_theme_rev = rev;
        if (load_fonts() != 0) {
            fprintf(stderr, "[UI] Warning: font loading incomplete\n");
        }
    }

    g_ui_inited = 1;
    bi_splash_arm_ready();
    return 0;
}

void ui_shutdown(void) {
    if (!g_ui_inited) return;
    bi_splash_wait();
    g_ui_inited = 0;

    tc_clear();
    wc_clear();
    if (g_round_fill_tex) {
        SDL_DestroyTexture(g_round_fill_tex);
        g_round_fill_tex = NULL;
    }
    for (int i = 0; i < R_OUTLINE_CACHE; i++) {
        if (g_round_outlines[i].tex) {
            SDL_DestroyTexture(g_round_outlines[i].tex);
            g_round_outlines[i].tex = NULL;
        }
        g_round_outlines[i].r = 0;
        g_round_outlines[i].t = 0;
    }
    for (int i = 0; i < GLOW_CACHE_N; i++) {
        if (g_round_glows[i].tex) {
            SDL_DestroyTexture(g_round_glows[i].tex);
            g_round_glows[i].tex = NULL;
        }
        g_round_glows[i].rin = 0;
    }

    if (ren) { SDL_DestroyRenderer(ren); ren = NULL; }
    if (win) { SDL_DestroyWindow(win); win = NULL; }
    if (SDL_WasInit(SDL_INIT_VIDEO)) SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

void ui_final_shutdown(void) {
    ui_shutdown();
    close_fonts();
    if (TTF_WasInit()) TTF_Quit();
}

int ui_is_inited(void) {
    return g_ui_inited;
}

SDL_Renderer *ui_renderer(void) {
    return ren;
}

void ui_clear(SDL_Color bg) {
    if (!ren) return;
    SDL_SetRenderDrawColor(ren, bg.r, bg.g, bg.b, 255);
    SDL_RenderClear(ren);
}

void ui_present(void) {
    if (!ren) return;
    SDL_RenderPresent(ren);
    bi_splash_frame_done();
}

/* ============================ UTF-8 & Text Rendering ============================ */

static int u8next(const char **p) {
    const uint8_t *s = (const uint8_t *)*p;
    if (!*s) return 0;
    uint8_t c = s[0];
    int cp = 0, n = 1;
    if (c < 0x80) { cp = c; n = 1; }
    else if ((c & 0xE0) == 0xC0 && s[1]) { cp = ((c & 0x1F) << 6) | (s[1] & 0x3F); n = 2; }
    else if ((c & 0xF0) == 0xE0 && s[1] && s[2]) {
        cp = ((c & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F); n = 3;
    } else if ((c & 0xF8) == 0xF0 && s[1] && s[2] && s[3]) {
        cp = ((c & 0x07) << 18) | ((s[1] & 0x3F) << 12) | ((s[2] & 0x3F) << 6) | (s[3] & 0x3F); n = 4;
    } else {
        cp = 0xFFFD; n = 1;
    }
    *p += n;
    return cp;
}

static TTF_Font *pick_font(int font_idx, int cp) {
    if (font_idx < 0 || font_idx >= F_COUNT || !fonts[font_idx]) return NULL;
    if (cp <= 0x7F || cp > 0xFFFF) {
        if (cp <= 0xFFFF && TTF_GlyphIsProvided(fonts[font_idx], (Uint16)cp)) return fonts[font_idx];
        for (int j = 0; j < fb_counts[font_idx]; j++) {
            if (cp <= 0xFFFF && TTF_GlyphIsProvided(fb_fonts[font_idx][j], (Uint16)cp)) {
                return fb_fonts[font_idx][j];
            }
        }
        return fonts[font_idx];
    }
    if (TTF_GlyphIsProvided(fonts[font_idx], (Uint16)cp)) return fonts[font_idx];
    for (int j = 0; j < fb_counts[font_idx]; j++) {
        if (TTF_GlyphIsProvided(fb_fonts[font_idx][j], (Uint16)cp)) {
            return fb_fonts[font_idx][j];
        }
    }
    return fonts[font_idx];
}

static int chain_width(int font_idx, const char *s) {
    if (font_idx < 0 || font_idx >= F_COUNT || !fonts[font_idx] || !s || !*s) return 0;
    char sub[1024];
    s = bu_text_subst(s, sub, sizeof(sub));
    int total = 0;
    const char *p = s;
    while (*p) {
        const char *rs = p;
        const char *nx = p;
        int cp = u8next(&nx);
        TTF_Font *rf = pick_font(font_idx, cp);
        p = nx;
        while (*p) {
            const char *nx2 = p;
            int cp2 = u8next(&nx2);
            if (pick_font(font_idx, cp2) != rf) break;
            p = nx2;
        }
        size_t len = (size_t)(p - rs);
        char tmp[512];
        if (len >= sizeof(tmp)) len = sizeof(tmp) - 1;
        memcpy(tmp, rs, len);
        tmp[len] = '\0';
        int rw = 0, rh = 0;
        if (TTF_SizeUTF8(rf, tmp, &rw, &rh) == 0) total += rw;
    }
    return total;
}

static SDL_Surface *render_chain(int font_idx, const char *s, SDL_Color col, int maxw) {
    if (font_idx < 0 || font_idx >= F_COUNT || !fonts[font_idx] || !s || !*s) return NULL;
    char buf[512], sub[1024];
    snprintf(buf, sizeof(buf), "%s", bu_text_subst(s, sub, sizeof(sub)));

    if (maxw > 0 && chain_width(font_idx, buf) > maxw) {
        int ew = chain_width(font_idx, "...");
        if (ew < maxw) {
            size_t len = strlen(buf);
            while (len > 0) {
                do { len--; } while (len > 0 && (((uint8_t)buf[len] & 0xC0) == 0x80));
                buf[len] = '\0';
                char cand[520];
                snprintf(cand, sizeof(cand), "%s...", buf);
                if (chain_width(font_idx, cand) <= maxw) {
                    snprintf(buf, sizeof(buf), "%s", cand);
                    break;
                }
            }
        }
    }

    int tw = 0, max_asc = 0, max_desc = 0;
    typedef struct { SDL_Surface *sf; int asc; } Seg;
    Seg segs[32];
    int nseg = 0;

    const char *p = buf;
    while (*p && nseg < 32) {
        const char *rs = p;
        const char *nx = p;
        int cp = u8next(&nx);
        TTF_Font *rf = pick_font(font_idx, cp);
        p = nx;
        while (*p) {
            const char *nx2 = p;
            int cp2 = u8next(&nx2);
            if (pick_font(font_idx, cp2) != rf) break;
            p = nx2;
        }
        size_t len = (size_t)(p - rs);
        char seg[512];
        if (len >= sizeof(seg)) len = sizeof(seg) - 1;
        memcpy(seg, rs, len);
        seg[len] = '\0';

        SDL_Surface *sf = TTF_RenderUTF8_Blended(rf, seg, col);
        if (!sf) continue;
        int asc = TTF_FontAscent(rf);
        int desc = sf->h - asc;
        if (asc > max_asc) max_asc = asc;
        if (desc > max_desc) max_desc = desc;
        tw += sf->w;
        segs[nseg].sf = sf;
        segs[nseg].asc = asc;
        nseg++;
    }

    if (nseg == 0) return NULL;
    if (nseg == 1) return segs[0].sf;

    int th = max_asc + max_desc;
    if (th < 1) th = 1;
    if (tw < 1) tw = 1;
    SDL_Surface *out = SDL_CreateRGBSurfaceWithFormat(0, tw, th, 32, SDL_PIXELFORMAT_RGBA32);
    if (!out) {
        for (int i = 0; i < nseg; i++) SDL_FreeSurface(segs[i].sf);
        return NULL;
    }
    SDL_SetSurfaceBlendMode(out, SDL_BLENDMODE_BLEND);
    int cx = 0;
    for (int i = 0; i < nseg; i++) {
        SDL_SetSurfaceBlendMode(segs[i].sf, SDL_BLENDMODE_NONE);
        SDL_Rect dst = { cx, max_asc - segs[i].asc, segs[i].sf->w, segs[i].sf->h };
        SDL_BlitSurface(segs[i].sf, NULL, out, &dst);
        cx += segs[i].sf->w;
        SDL_FreeSurface(segs[i].sf);
    }
    return out;
}

static uint32_t str_hash(const char *s, int salt) {
    uint32_t h = 2166136261u ^ (uint32_t)salt;
    for (int i = 0; s[i] && i < 383; i++) h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h;
}

/* Glyphs are rasterised once in white and tinted per draw with colour / alpha mod, so the same
 * string in another colour (selected row, lyric line moving off-centre) is a cache hit. */
static uint32_t tc_created;   /* textures rasterised so far, lets prewarm report real work */

static TC *text_get(int font_idx, const char *s, int maxw, SDL_Color col) {
    if (!ren || !s || !*s || font_idx < 0 || font_idx >= F_COUNT) return NULL;
    uint32_t tick = ++tc_tick;
    uint32_t hash = str_hash(s, font_idx * 7919 + maxw);

    for (int i = 0; i < TC_CAP; i++) {
        if (tc[i].t && tc[i].hash == hash && tc[i].font_idx == font_idx && tc[i].maxw == maxw &&
            strncmp(tc[i].s, s, sizeof(tc[i].s) - 1) == 0) {
            tc[i].last_use = tick;
            SDL_SetTextureColorMod(tc[i].t, col.r, col.g, col.b);
            SDL_SetTextureAlphaMod(tc[i].t, col.a);
            return &tc[i];
        }
    }

    int slot = 0;
    uint32_t oldest = UINT32_MAX;
    for (int i = 0; i < TC_CAP; i++) {
        if (!tc[i].t) { slot = i; break; }
        if (tc[i].last_use < oldest) { oldest = tc[i].last_use; slot = i; }
    }
    if (tc[slot].t) {
        SDL_DestroyTexture(tc[slot].t);
        tc[slot].t = NULL;
    }

    SDL_Surface *sf = render_chain(font_idx, s, (SDL_Color){ 255, 255, 255, 255 }, maxw);
    if (!sf) return NULL;
    SDL_Texture *tx = SDL_CreateTextureFromSurface(ren, sf);
    if (tx) {
        SDL_SetTextureBlendMode(tx, SDL_BLENDMODE_BLEND);
        SDL_SetTextureColorMod(tx, col.r, col.g, col.b);
        SDL_SetTextureAlphaMod(tx, col.a);
    }
    int w = sf->w, h = sf->h;
    SDL_FreeSurface(sf);
    if (!tx) return NULL;

    tc[slot].font_idx = font_idx;
    tc[slot].maxw = maxw;
    tc[slot].hash = hash;
    snprintf(tc[slot].s, sizeof(tc[slot].s), "%s", s);
    tc[slot].t = tx;
    tc[slot].w = w;
    tc[slot].hgt = h;
    tc[slot].last_use = tick;
    tc_created++;
    return &tc[slot];
}

int ui_font_height(int font_idx) {
    if (font_idx < 0 || font_idx >= F_COUNT) return 24;
    return fonts[font_idx] ? TTF_FontHeight(fonts[font_idx]) : g_font_px[font_idx];
}

/* Width cache: badges, tabs and chips are measured every frame */
#define TW_CAP 192
static struct { uint32_t hash; int font_idx, w; char s[96]; uint32_t use; } tw_cache[TW_CAP];
static uint32_t tw_tick = 1;

int ui_text_width(int font_idx, const char *s) {
    if (!s || !*s) return 0;
    if (strlen(s) >= sizeof(tw_cache[0].s)) return chain_width(font_idx, s);
    uint32_t h = str_hash(s, font_idx), tick = ++tw_tick;
    int slot = 0;
    uint32_t oldest = UINT32_MAX;
    for (int i = 0; i < TW_CAP; i++) {
        if (tw_cache[i].use && tw_cache[i].hash == h && tw_cache[i].font_idx == font_idx && strcmp(tw_cache[i].s, s) == 0) {
            tw_cache[i].use = tick;
            return tw_cache[i].w;
        }
        if (tw_cache[i].use < oldest) { oldest = tw_cache[i].use; slot = i; }
    }
    int w = chain_width(font_idx, s);
    tw_cache[slot].hash = h;
    tw_cache[slot].font_idx = font_idx;
    tw_cache[slot].w = w;
    snprintf(tw_cache[slot].s, sizeof(tw_cache[slot].s), "%s", s);
    tw_cache[slot].use = tick;
    return w;
}

int ui_draw_text(int font_idx, const char *s, int x, int y, int maxw, int align, SDL_Color col) {
    if (!ren || !s || !*s) return 0;
    TC *t = text_get(font_idx, s, maxw, col);
    if (!t || !t->t) return 0;
    int dx = x;
    if (align == ALIGN_CENTER) dx = x - t->w / 2;
    else if (align == ALIGN_RIGHT) dx = x - t->w;
    SDL_Rect dst = { dx, y, t->w, t->hgt };
    SDL_RenderCopy(ren, t->t, NULL, &dst);
    return t->hgt;
}

int ui_draw_text_marquee(int font_idx, const char *s, int x, int y, int maxw, SDL_Color col, Uint32 elapsed_ms) {
    if (!ren || !s || !*s || maxw <= 0) return 0;
    TC *t = text_get(font_idx, s, 0, col);
    if (!t || !t->t) return 0;
    if (t->w <= maxw) {
        SDL_Rect dst = { x, y, t->w, t->hgt };
        SDL_RenderCopy(ren, t->t, NULL, &dst);
        return 0;
    }
    int overflow = t->w - maxw;
    int offset = 0;
    const Uint32 hold_ms = 750u;
    Uint32 scroll_ms = (Uint32)(overflow * 24);
    if (scroll_ms < 800u) scroll_ms = 800u;
    Uint32 cycle = hold_ms + scroll_ms + hold_ms;
    Uint32 pos = elapsed_ms % (cycle + 400u);
    if (pos >= hold_ms && pos < hold_ms + scroll_ms) {
        offset = (int)((uint64_t)(pos - hold_ms) * (uint64_t)overflow / (uint64_t)scroll_ms);
    } else if (pos >= hold_ms + scroll_ms && pos < cycle) {
        offset = overflow;
    }
    if (offset < 0) offset = 0;
    if (offset > overflow) offset = overflow;
    SDL_Rect src = { offset, 0, maxw, t->hgt };
    SDL_Rect dst = { x, y, maxw, t->hgt };
    SDL_RenderCopy(ren, t->t, &src, &dst);
    return 1;
}

static int glyph_advance_px(int font_idx, int cp, const char *p, int n) {
    if (font_idx < 0 || font_idx >= F_COUNT || !fonts[font_idx]) return 0;
    if (cp > 0 && (cp = bu_cp_subst(cp)) == 0) return 0;
    TTF_Font *rf = pick_font(font_idx, cp);
    if (!rf) return 0;
    int adv = 0;
    if (cp > 0 && cp <= 0xFFFF && TTF_GlyphMetrics(rf, (Uint16)cp, NULL, NULL, NULL, NULL, &adv) == 0) {
        return adv;
    }
    char tmp[8];
    int cn = (n > 0 && n < (int)sizeof(tmp)) ? n : 1;
    memcpy(tmp, p, (size_t)cn);
    tmp[cn] = '\0';
    int rw = 0, rh = 0;
    if (TTF_SizeUTF8(rf, tmp, &rw, &rh) == 0) return rw;
    return g_font_px[font_idx] / 2;
}

/* Greedy line breaking: CJK breaks at any glyph, Latin prefers the last space. Fills at most
 * max_lines lines; *rest is the source text that did not fit ("" when everything fit). */
static int wrap_break(int font_idx, const char *s, int maxw, int max_lines, char lines[][384], const char **rest) {
    int nl = 0;
    char cur[384] = "";
    int cl = 0, cur_w = 0, lastsp = -1, lastsp_w = 0;
    const char *p = s;
    while (*p && nl < max_lines) {
        const char *nx = p;
        int cp = u8next(&nx);
        int n = (int)(nx - p);
        if (cp == '\r') { p = nx; continue; }
        if (cp == '\n') {
            snprintf(lines[nl++], 384, "%s", cur);
            cl = 0; cur[0] = '\0'; cur_w = 0; lastsp = -1; lastsp_w = 0; p = nx;
            continue;
        }
        int gw = glyph_advance_px(font_idx, cp, p, n);
        if (cl + n >= (int)sizeof(cur) - 1) {
            snprintf(lines[nl++], 384, "%s", cur);
            cl = 0; cur[0] = '\0'; cur_w = 0; lastsp = -1; lastsp_w = 0;
            if (nl >= max_lines) break;
        }
        memcpy(cur + cl, p, (size_t)n);
        cl += n;
        cur[cl] = '\0';
        cur_w += gw;
        if (cp == ' ' || cp == '\t') {
            lastsp = cl - n;
            lastsp_w = cur_w;
        }
        if (cl > n && cur_w > maxw) {
            if (lastsp > 0 && lastsp >= cl / 2) {
                cur[lastsp] = '\0';
                snprintf(lines[nl++], 384, "%s", cur);
                int rem = cl - (lastsp + 1);
                if (rem > 0) memmove(cur, cur + lastsp + 1, (size_t)rem);
                cur[rem] = '\0';
                cl = rem;
                cur_w = cur_w - lastsp_w;
                if (cur_w < 0) cur_w = 0;
            } else {
                cur[cl - n] = '\0';
                snprintf(lines[nl++], 384, "%s", cur);
                memcpy(cur, p, (size_t)n);
                cur[n] = '\0';
                cl = n;
                cur_w = gw;
            }
            lastsp = -1;
            lastsp_w = 0;
        }
        p = nx;
    }
    if (cl > 0 && nl < max_lines) {
        snprintf(lines[nl++], 384, "%s", cur);
        cl = 0;
    }
    const char *r = p - cl;
    if (r < s) r = s;
    while (*r == ' ') r++;
    if (rest) *rest = r;
    return nl;
}

/* Cuts a byte buffer back to the last complete UTF-8 sequence */
static void utf8_trim(char *b) {
    size_t n = strlen(b);
    if (!n) return;
    size_t i = n;
    while (i > 0 && (((uint8_t)b[i - 1]) & 0xC0) == 0x80) i--;
    if (i == 0) { b[0] = '\0'; return; }
    uint8_t lead = (uint8_t)b[i - 1];
    size_t need = lead < 0x80 ? 1 : (lead & 0xE0) == 0xC0 ? 2 : (lead & 0xF0) == 0xE0 ? 3 : 4;
    if (n - (i - 1) < need) b[i - 1] = '\0';
}

/* Wrapped layout, cached. clamp > 0: exactly that many lines at most, the last one ending in
 * "..." when text is left over (it is drawn through ui_draw_text, which ellipsises). */
static const WC *wrap_layout(int font_idx, const char *s, int maxw, int maxh, int clamp, WC *scratch) {
    int key = clamp > 0 ? -clamp : maxh;
    size_t slen = strlen(s);
    int can_cache = (slen < sizeof(wc[0].src));
    uint32_t tick = ++wc_tick;
    if (can_cache) {
        for (int i = 0; i < WC_CAP; i++) {
            if (wc[i].nl > 0 && wc[i].font_idx == font_idx && wc[i].maxw == maxw && wc[i].maxh == key &&
                strcmp(wc[i].src, s) == 0) {
                wc[i].last_use = tick;
                return &wc[i];
            }
        }
    }
    int skip = TTF_FontLineSkip(fonts[font_idx]);
    int fh = TTF_FontHeight(fonts[font_idx]);
    if (skip <= 0) skip = fh > 0 ? fh : 24;
    int max_lines = WC_MAX_LINES;
    if (clamp > 0) {
        max_lines = clamp;
    } else if (maxh > 0) {
        max_lines = maxh / skip;
        if (max_lines < 1 && maxh >= fh) max_lines = 1;
    }
    if (max_lines <= 0) return NULL;
    if (max_lines > WC_MAX_LINES) max_lines = WC_MAX_LINES;

    char lines[WC_MAX_LINES][384];
    const char *rest = "";
    int nl = wrap_break(font_idx, s, maxw, max_lines, lines, &rest);
    if (nl <= 0) return NULL;
    if (clamp > 0 && rest && *rest) {
        char joined[384];
        snprintf(joined, sizeof(joined), "%s%s", lines[nl - 1], rest);
        utf8_trim(joined);
        memcpy(lines[nl - 1], joined, sizeof(joined));
    }
    int total_h = (nl - 1) * skip + (fh > 0 ? fh : skip);
    if (maxh > 0 && total_h > maxh) total_h = maxh;

    WC *dst = scratch;
    if (can_cache) {
        int slot = 0;
        uint32_t oldest = UINT32_MAX;
        for (int i = 0; i < WC_CAP; i++) {
            if (wc[i].nl == 0) { slot = i; break; }
            if (wc[i].last_use < oldest) { oldest = wc[i].last_use; slot = i; }
        }
        dst = &wc[slot];
    }
    dst->font_idx = font_idx;
    dst->maxw = maxw;
    dst->maxh = key;
    snprintf(dst->src, sizeof(dst->src), "%s", s);
    dst->nl = nl;
    for (int i = 0; i < nl; i++) memcpy(dst->lines[i], lines[i], sizeof(lines[0]));
    dst->total_h = total_h;
    dst->last_use = tick;
    return dst;
}

static int wrap_draw(int font_idx, const char *s, int x, int y, int maxw, int maxh, int clamp, int align, SDL_Color col) {
    if (!ren || font_idx < 0 || font_idx >= F_COUNT || !fonts[font_idx] || maxw <= 0 || !s || !*s) return 0;
    static WC scratch;
    const WC *w = wrap_layout(font_idx, s, maxw, maxh, clamp, &scratch);
    if (!w) return 0;
    int skip = TTF_FontLineSkip(fonts[font_idx]);
    int fh = TTF_FontHeight(fonts[font_idx]);
    if (skip <= 0) skip = fh > 0 ? fh : 24;
    int ax = x;
    if (align == ALIGN_CENTER) ax = x + maxw / 2;
    else if (align == ALIGN_RIGHT) ax = x + maxw;
    int drawn_y = y;
    for (int li = 0; li < w->nl; li++) {
        if (w->lines[li][0]) ui_draw_text(font_idx, w->lines[li], ax, drawn_y, maxw, align, col);
        drawn_y += skip;
    }
    return w->total_h;
}

int ui_draw_text_wrap_align(int font_idx, const char *s, int x, int y, int maxw, int maxh, int align, SDL_Color col) {
    return wrap_draw(font_idx, s, x, y, maxw, maxh, 0, align, col);
}

int ui_draw_text_wrap(int font_idx, const char *s, int x, int y, int maxw, int maxh, SDL_Color col) {
    return wrap_draw(font_idx, s, x, y, maxw, maxh, 0, ALIGN_LEFT, col);
}

int ui_draw_text_clamp(int font_idx, const char *s, int x, int y, int maxw, int lines, int align, SDL_Color col) {
    return wrap_draw(font_idx, s, x, y, maxw, 0, lines > 0 ? lines : 1, align, col);
}

/* Rasterise a string (or a clamped wrap of it) into the text cache without drawing, using the
 * same keys the draw calls use. Returns how many textures had to be created (0 = all cached). */
int ui_text_prewarm(int font_idx, const char *s, int maxw, int lines) {
    if (!ren || font_idx < 0 || font_idx >= F_COUNT || !fonts[font_idx] || !s || !*s) return 0;
    uint32_t before = tc_created;
    SDL_Color wcol = { 255, 255, 255, 255 };
    if (lines <= 0) {
        (void)text_get(font_idx, s, maxw, wcol);
    } else if (maxw > 0) {
        static WC scratch;
        const WC *w = wrap_layout(font_idx, s, maxw, 0, lines, &scratch);
        if (w) {
            for (int li = 0; li < w->nl; li++)
                if (w->lines[li][0]) (void)text_get(font_idx, w->lines[li], maxw, wcol);
        }
    }
    return (int)(tc_created - before);
}

int ui_measure_text_wrap(int font_idx, const char *s, int maxw, int maxh, SDL_Color col) {
    (void)col;
    if (font_idx < 0 || font_idx >= F_COUNT || !fonts[font_idx] || maxw <= 0 || !s || !*s) return 0;
    static WC scratch;
    const WC *w = wrap_layout(font_idx, s, maxw, maxh, 0, &scratch);
    return w ? w->total_h : 0;
}
/* ============================ Primitives ============================ */

static SDL_Texture *get_round_fill_tex(void) {
    if (g_round_fill_tex) return g_round_fill_tex;
    if (!ren) return NULL;
    const int sz = R_FILL_RAD * 2;
    uint8_t *px = malloc((size_t)sz * (size_t)sz * 4);
    if (!px) return NULL;
    const float r = (float)R_FILL_RAD;
    for (int y = 0; y < sz; y++) {
        float dy = (float)y + 0.5f - r;
        for (int x = 0; x < sz; x++) {
            float dx = (float)x + 0.5f - r;
            float d = sqrtf(dx * dx + dy * dy) - r;
            float a = (d <= -0.5f) ? 1.0f : (d >= 0.5f) ? 0.0f : (0.5f - d);
            uint8_t *o = px + ((size_t)y * (size_t)sz + (size_t)x) * 4;
            o[0] = 255; o[1] = 255; o[2] = 255;
            o[3] = (uint8_t)(a * 255.0f + 0.5f);
        }
    }
    g_round_fill_tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, sz, sz);
    if (g_round_fill_tex) {
        SDL_UpdateTexture(g_round_fill_tex, NULL, px, sz * 4);
        SDL_SetTextureBlendMode(g_round_fill_tex, SDL_BLENDMODE_BLEND);
    }
    free(px);
    return g_round_fill_tex;
}

static SDL_Texture *get_round_outline_tex(int r, int t) {
    if (!ren) return NULL;
    for (int i = 0; i < R_OUTLINE_CACHE; i++) {
        if (g_round_outlines[i].tex && g_round_outlines[i].r == r && g_round_outlines[i].t == t) {
            return g_round_outlines[i].tex;
        }
    }
    const int sz = r * 2;
    uint8_t *px = malloc((size_t)sz * (size_t)sz * 4);
    if (!px) return NULL;
    float fr = (float)r, inner = fr - (float)t;
    for (int y = 0; y < sz; y++) {
        float dy = (float)y + 0.5f - fr;
        for (int x = 0; x < sz; x++) {
            float dx = (float)x + 0.5f - fr;
            float d = sqrtf(dx * dx + dy * dy);
            float a_out = (d <= fr - 0.5f) ? 1.0f : (d >= fr + 0.5f) ? 0.0f : (fr + 0.5f - d);
            float a_in = (inner <= 0.0f) ? 1.0f
                       : (d >= inner + 0.5f) ? 1.0f
                       : (d <= inner - 0.5f) ? 0.0f
                       : (d - (inner - 0.5f));
            float a = a_out * a_in;
            uint8_t *o = px + ((size_t)y * (size_t)sz + (size_t)x) * 4;
            o[0] = 255; o[1] = 255; o[2] = 255;
            o[3] = (uint8_t)(a * 255.0f + 0.5f);
        }
    }
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, sz, sz);
    if (tex) {
        SDL_UpdateTexture(tex, NULL, px, sz * 4);
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        int slot = g_round_outline_next;
        g_round_outline_next = (g_round_outline_next + 1) % R_OUTLINE_CACHE;
        if (g_round_outlines[slot].tex) SDL_DestroyTexture(g_round_outlines[slot].tex);
        g_round_outlines[slot].r = r;
        g_round_outlines[slot].t = t;
        g_round_outlines[slot].tex = tex;
    }
    free(px);
    return tex;
}

void ui_fill(int x, int y, int w, int h, SDL_Color col) {
    if (!ren || w <= 0 || h <= 0) return;
    SDL_SetRenderDrawColor(ren, col.r, col.g, col.b, col.a);
    SDL_Rect d = { x, y, w, h };
    SDL_RenderFillRect(ren, &d);
}

/* Rounded box as ONE geometry call: a 4x4 vertex grid whose corner cells sample the corner
 * quadrants of a round texture and whose edge / centre cells sample its middle (solid for
 * the fill texture, the ring profile for outline textures). Replaces 4 corner copies + a
 * rect fill (5 draw calls, plus texture / colour state switches) per rounded rect. */
static int nine_slice(SDL_Texture *tex, int x, int y, int w, int h, int r, SDL_Color col, int skip_center) {
#if SDL_VERSION_ATLEAST(2, 0, 18)
    if (!tex || r <= 0) return 0;
    float xs[4] = { (float)x, (float)(x + r), (float)(x + w - r), (float)(x + w) };
    float ys[4] = { (float)y, (float)(y + r), (float)(y + h - r), (float)(y + h) };
    static const float uv[4] = { 0.0f, 0.5f, 0.5f, 1.0f };
    SDL_Vertex v[16];
    int idx[54], ni = 0;
    for (int j = 0; j < 4; j++) {
        for (int i = 0; i < 4; i++) {
            SDL_Vertex *p = &v[j * 4 + i];
            p->position.x = xs[i];
            p->position.y = ys[j];
            p->tex_coord.x = uv[i];
            p->tex_coord.y = uv[j];
            p->color = col;
        }
    }
    for (int j = 0; j < 3; j++) {
        for (int i = 0; i < 3; i++) {
            if (skip_center && i == 1 && j == 1) continue;
            if ((i == 1 && xs[2] <= xs[1]) || (j == 1 && ys[2] <= ys[1])) continue;
            int a = j * 4 + i, b = a + 1, c = a + 5, d = a + 4;
            idx[ni++] = a; idx[ni++] = b; idx[ni++] = c;
            idx[ni++] = a; idx[ni++] = c; idx[ni++] = d;
        }
    }
    SDL_SetTextureColorMod(tex, 255, 255, 255);
    SDL_SetTextureAlphaMod(tex, 255);
    SDL_RenderGeometry(ren, tex, v, 16, idx, ni);
    return 1;
#else
    (void)tex; (void)x; (void)y; (void)w; (void)h; (void)r; (void)col; (void)skip_center;
    return 0;
#endif
}

void ui_fill_round(int x, int y, int w, int h, int r, SDL_Color col) {    if (!ren || w <= 0 || h <= 0) return;
    if (r <= 0) { ui_fill(x, y, w, h, col); return; }
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    SDL_Texture *tex = get_round_fill_tex();
    if (!tex) { ui_fill(x, y, w, h, col); return; }
    if (nine_slice(tex, x, y, w, h, r, col, 0)) return;

    SDL_SetTextureColorMod(tex, col.r, col.g, col.b);
    SDL_SetTextureAlphaMod(tex, col.a);
    SDL_Rect src[4] = {
        { 0, 0, R_FILL_RAD, R_FILL_RAD }, { R_FILL_RAD, 0, R_FILL_RAD, R_FILL_RAD },
        { 0, R_FILL_RAD, R_FILL_RAD, R_FILL_RAD }, { R_FILL_RAD, R_FILL_RAD, R_FILL_RAD, R_FILL_RAD }
    };
    SDL_Rect dst[4] = {
        { x, y, r, r }, { x + w - r, y, r, r },
        { x, y + h - r, r, r }, { x + w - r, y + h - r, r, r }
    };
    for (int i = 0; i < 4; i++) SDL_RenderCopy(ren, tex, &src[i], &dst[i]);

    SDL_Rect rects[3];
    int nr = 0;
    if (w > 2 * r) {
        rects[nr++] = (SDL_Rect){ x + r, y, w - 2 * r, r };
        rects[nr++] = (SDL_Rect){ x + r, y + h - r, w - 2 * r, r };
    }
    if (h > 2 * r) {
        rects[nr++] = (SDL_Rect){ x, y + r, w, h - 2 * r };
    }
    if (nr > 0) {
        SDL_SetRenderDrawColor(ren, col.r, col.g, col.b, col.a);
        SDL_RenderFillRects(ren, rects, nr);
    }
}

void ui_rect_outline(int x, int y, int w, int h, int thickness, SDL_Color col) {
    if (!ren || w <= 0 || h <= 0 || thickness <= 0) return;
    if (thickness * 2 >= w || thickness * 2 >= h) { ui_fill(x, y, w, h, col); return; }
    SDL_SetRenderDrawColor(ren, col.r, col.g, col.b, col.a);
    SDL_Rect rects[4] = {
        { x, y, w, thickness },
        { x, y + h - thickness, w, thickness },
        { x, y + thickness, thickness, h - 2 * thickness },
        { x + w - thickness, y + thickness, thickness, h - 2 * thickness }
    };
    SDL_RenderFillRects(ren, rects, 4);
}

void ui_round_outline(int x, int y, int w, int h, int r, int thickness, SDL_Color col) {
    if (!ren || w <= 0 || h <= 0 || thickness <= 0) return;
    if (r <= 0) { ui_rect_outline(x, y, w, h, thickness, col); return; }
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (thickness * 2 >= w || thickness * 2 >= h) { ui_fill_round(x, y, w, h, r, col); return; }

    SDL_Texture *tex = get_round_outline_tex(r, thickness);
    if (!tex) { ui_rect_outline(x, y, w, h, thickness, col); return; }
    if (nine_slice(tex, x, y, w, h, r, col, 1)) return;

    SDL_SetTextureColorMod(tex, col.r, col.g, col.b);
    SDL_SetTextureAlphaMod(tex, col.a);
    SDL_Rect src[4] = { { 0, 0, r, r }, { r, 0, r, r }, { 0, r, r, r }, { r, r, r, r } };
    SDL_Rect dst[4] = {
        { x, y, r, r }, { x + w - r, y, r, r },
        { x, y + h - r, r, r }, { x + w - r, y + h - r, r, r }
    };
    for (int i = 0; i < 4; i++) SDL_RenderCopy(ren, tex, &src[i], &dst[i]);

    SDL_Rect rects[4];
    int nr = 0;
    if (w > 2 * r) {
        rects[nr++] = (SDL_Rect){ x + r, y, w - 2 * r, thickness };
        rects[nr++] = (SDL_Rect){ x + r, y + h - thickness, w - 2 * r, thickness };
    }
    if (h > 2 * r) {
        rects[nr++] = (SDL_Rect){ x, y + r, thickness, h - 2 * r };
        rects[nr++] = (SDL_Rect){ x + w - thickness, y + r, thickness, h - 2 * r };
    }
    if (nr > 0) {
        SDL_SetRenderDrawColor(ren, col.r, col.g, col.b, col.a);
        SDL_RenderFillRects(ren, rects, nr);
    }
}

/* ============================ Cover Glow / Rim ============================ */

static SDL_Texture *get_round_glow_tex(int rin_px) {
    if (!ren) return NULL;
    if (rin_px < 8) rin_px = 8;
    if (rin_px > GLOW_QUAD - 16) rin_px = GLOW_QUAD - 16;

    for (int i = 0; i < GLOW_CACHE_N; i++) {
        if (g_round_glows[i].tex && g_round_glows[i].rin == rin_px) return g_round_glows[i].tex;
    }

    const int sz = GLOW_QUAD * 2;
    const float half = (float)GLOW_QUAD;
    const float rin = (float)rin_px;
    const float spread = half - rin;
    uint8_t *px = malloc((size_t)sz * (size_t)sz * 4);
    if (!px) return NULL;

    for (int y = 0; y < sz; y++) {
        float dy = (float)y + 0.5f - half;
        for (int x = 0; x < sz; x++) {
            float dx = (float)x + 0.5f - half;
            float d = sqrtf(dx * dx + dy * dy);
            float a = 0.0f;
            if (d >= rin) {
                float t = (d - rin) / spread;
                if (t < 1.0f) {
                    float inv = 1.0f - t;
                    a = inv * inv * (0.45f + 0.55f * inv);
                }
            } else if (d >= rin - 3.0f) {
                a = 0.85f * (1.0f - (rin - d) / 3.0f);
            }
            if (a < 0.0f) a = 0.0f;
            if (a > 1.0f) a = 1.0f;
            uint8_t *o = px + ((size_t)y * (size_t)sz + (size_t)x) * 4;
            o[0] = 255; o[1] = 255; o[2] = 255;
            o[3] = (uint8_t)(a * 255.0f + 0.5f);
        }
    }
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, sz, sz);
    if (tex) {
        SDL_UpdateTexture(tex, NULL, px, sz * 4);
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_ADD);
        int slot = g_round_glow_next;
        g_round_glow_next = (g_round_glow_next + 1) % GLOW_CACHE_N;
        if (g_round_glows[slot].tex) SDL_DestroyTexture(g_round_glows[slot].tex);
        g_round_glows[slot].rin = rin_px;
        g_round_glows[slot].tex = tex;
    }
    free(px);
    return tex;
}

static SDL_Color mix_white_col(SDL_Color c, float amt) {
    float r = (float)c.r + (255.0f - (float)c.r) * amt;
    float g = (float)c.g + (255.0f - (float)c.g) * amt;
    float b = (float)c.b + (255.0f - (float)c.b) * amt;
    return (SDL_Color){
        (uint8_t)(r > 255.0f ? 255 : (r + 0.5f)),
        (uint8_t)(g > 255.0f ? 255 : (g + 0.5f)),
        (uint8_t)(b > 255.0f ? 255 : (b + 0.5f)),
        255
    };
}

static SDL_Color shift_hue_col(SDL_Color c, float deg) {
    double r = c.r / 255.0, g = c.g / 255.0, b = c.b / 255.0;
    double mx = fmax(r, fmax(g, b)), mn = fmin(r, fmin(g, b)), d = mx - mn;
    double h = 0.0, s = (mx > 0.0) ? (d / mx) : 0.0, v = mx;
    if (d > 0.0) {
        if (mx == r) h = fmod((g - b) / d, 6.0);
        else if (mx == g) h = (b - r) / d + 2.0;
        else h = (r - g) / d + 4.0;
        h = h / 6.0;
        if (h < 0.0) h += 1.0;
    }
    h = fmod(h + (double)deg / 360.0 + 1.0, 1.0);
    if (s > 0.08 && s < 0.88) s = 0.88;
    if (v < 0.85) v = 0.92;
    double ch = v * s, hh = h * 6.0, xx = ch * (1.0 - fabs(fmod(hh, 2.0) - 1.0)), m = v - ch;
    double rr = 0.0, gg = 0.0, bb = 0.0;
    if (hh < 1.0)      { rr = ch; gg = xx; bb = 0; }
    else if (hh < 2.0) { rr = xx; gg = ch; bb = 0; }
    else if (hh < 3.0) { rr = 0;  gg = ch; bb = xx; }
    else if (hh < 4.0) { rr = 0;  gg = xx; bb = ch; }
    else if (hh < 5.0) { rr = xx; gg = 0;  bb = ch; }
    else               { rr = ch; gg = 0;  bb = xx; }
    return (SDL_Color){
        (uint8_t)((rr + m) * 255.0 + 0.5),
        (uint8_t)((gg + m) * 255.0 + 0.5),
        (uint8_t)((bb + m) * 255.0 + 0.5),
        255
    };
}

static uint8_t clamp_u8(float v) {
    if (v < 0.0f) return 0;
    if (v > 255.0f) return 255;
    return (uint8_t)(v + 0.5f);
}

void ui_draw_cover_glow(int x, int y, int sz, int r, int spread, SDL_Color accent,
                        float vu_l, float vu_r, float intensity) {
    if (!ren || sz <= 0 || intensity <= 0.01f) return;
    if (vu_l < 0.0f) vu_l = 0.0f; else if (vu_l > 1.0f) vu_l = 1.0f;
    if (vu_r < 0.0f) vu_r = 0.0f; else if (vu_r > 1.0f) vu_r = 1.0f;
    if (r < 4) r = 4;
    if (r > sz / 2) r = sz / 2;
    if (spread < 10) spread = 10;
    if (spread > 110) spread = 110;

    int q = spread + r;
    int rin_px = ((int)((float)GLOW_QUAD * (float)r / (float)q + 0.5f) + 1) & ~1;
    SDL_Texture *tex = get_round_glow_tex(rin_px);
    if (!tex) return;

    float avg_vu = 0.5f * (vu_l + vu_r);
    SDL_Color c_hi = mix_white_col(accent, 0.42f);
    SDL_Color c_mid = accent;
    SDL_Color c_alt = shift_hue_col(accent, 34.0f);

    float base_a = 135.0f * intensity;
    uint8_t a_l = clamp_u8(base_a * (0.68f + 0.62f * vu_l));
    uint8_t a_r = clamp_u8(base_a * (0.68f + 0.62f * vu_r));
    uint8_t a_avg = clamp_u8(base_a * (0.68f + 0.62f * avg_vu));

    SDL_Rect src_tl = { 0, 0, GLOW_QUAD, GLOW_QUAD };
    SDL_Rect src_tr = { GLOW_QUAD, 0, GLOW_QUAD, GLOW_QUAD };
    SDL_Rect src_bl = { 0, GLOW_QUAD, GLOW_QUAD, GLOW_QUAD };
    SDL_Rect src_br = { GLOW_QUAD, GLOW_QUAD, GLOW_QUAD, GLOW_QUAD };
    SDL_Rect src_t = { GLOW_QUAD - 1, 0, 2, GLOW_QUAD };
    SDL_Rect src_b = { GLOW_QUAD - 1, GLOW_QUAD, 2, GLOW_QUAD };
    SDL_Rect src_l = { 0, GLOW_QUAD - 1, GLOW_QUAD, 2 };
    SDL_Rect src_r = { GLOW_QUAD, GLOW_QUAD - 1, GLOW_QUAD, 2 };
    int mid_len = sz - 2 * r;

    SDL_SetTextureColorMod(tex, c_hi.r, c_hi.g, c_hi.b);
    SDL_SetTextureAlphaMod(tex, a_l);
    SDL_Rect dst_tl = { x - spread, y - spread, q, q };
    SDL_RenderCopy(ren, tex, &src_tl, &dst_tl);

    if (mid_len > 0) {
        SDL_SetTextureColorMod(tex, c_hi.r, c_hi.g, c_hi.b);
        SDL_SetTextureAlphaMod(tex, a_avg);
        SDL_Rect dst_t = { x + r, y - spread, mid_len, q };
        SDL_RenderCopy(ren, tex, &src_t, &dst_t);

        SDL_SetTextureColorMod(tex, c_mid.r, c_mid.g, c_mid.b);
        SDL_SetTextureAlphaMod(tex, a_l);
        SDL_Rect dst_l = { x - spread, y + r, q, mid_len };
        SDL_RenderCopy(ren, tex, &src_l, &dst_l);
    }

    SDL_SetTextureColorMod(tex, c_mid.r, c_mid.g, c_mid.b);
    SDL_SetTextureAlphaMod(tex, a_r);
    SDL_Rect dst_tr = { x + sz - r, y - spread, q, q };
    SDL_RenderCopy(ren, tex, &src_tr, &dst_tr);

    SDL_SetTextureAlphaMod(tex, a_l);
    SDL_Rect dst_bl = { x - spread, y + sz - r, q, q };
    SDL_RenderCopy(ren, tex, &src_bl, &dst_bl);

    if (mid_len > 0) {
        SDL_SetTextureColorMod(tex, c_alt.r, c_alt.g, c_alt.b);
        SDL_SetTextureAlphaMod(tex, a_r);
        SDL_Rect dst_r = { x + sz - r, y + r, q, mid_len };
        SDL_RenderCopy(ren, tex, &src_r, &dst_r);

        SDL_SetTextureAlphaMod(tex, a_avg);
        SDL_Rect dst_b = { x + r, y + sz - r, mid_len, q };
        SDL_RenderCopy(ren, tex, &src_b, &dst_b);
    }
    SDL_SetTextureColorMod(tex, c_alt.r, c_alt.g, c_alt.b);
    SDL_SetTextureAlphaMod(tex, a_r);
    SDL_Rect dst_br = { x + sz - r, y + sz - r, q, q };
    SDL_RenderCopy(ren, tex, &src_br, &dst_br);
}

void ui_draw_cover_rim(int x, int y, int sz, int r, SDL_Color accent,
                       float vu_l, float vu_r, float intensity) {
    if (!ren || sz <= 0 || intensity <= 0.01f) return;
    if (vu_l < 0.0f) vu_l = 0.0f; else if (vu_l > 1.0f) vu_l = 1.0f;
    if (vu_r < 0.0f) vu_r = 0.0f; else if (vu_r > 1.0f) vu_r = 1.0f;
    if (r < 4) r = 4;
    if (r > sz / 2) r = sz / 2;

    float avg_vu = 0.5f * (vu_l + vu_r);
    int thick = (sz >= 200) ? 3 : 2;
    SDL_Texture *tex = get_round_outline_tex(r, thick);
    if (!tex) return;

    SDL_Color c_hi = mix_white_col(accent, 0.55f);
    SDL_Color c_mid = mix_white_col(accent, 0.18f);
    SDL_Color c_alt = shift_hue_col(accent, 32.0f);

    float base_a = 165.0f * intensity;
    uint8_t a_l = clamp_u8(base_a * (0.65f + 0.55f * vu_l));
    uint8_t a_r = clamp_u8(base_a * (0.65f + 0.55f * vu_r));
    uint8_t a_avg = clamp_u8(base_a * (0.65f + 0.55f * avg_vu));

    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_ADD);
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_ADD);

    SDL_Rect src[4] = { { 0, 0, r, r }, { r, 0, r, r }, { 0, r, r, r }, { r, r, r, r } };
    SDL_Rect dst[4] = {
        { x, y, r, r }, { x + sz - r, y, r, r },
        { x, y + sz - r, r, r }, { x + sz - r, y + sz - r, r, r }
    };

    SDL_SetTextureColorMod(tex, c_hi.r, c_hi.g, c_hi.b);
    SDL_SetTextureAlphaMod(tex, a_l);
    SDL_RenderCopy(ren, tex, &src[0], &dst[0]);
    if (sz > 2 * r) {
        SDL_SetRenderDrawColor(ren, c_hi.r, c_hi.g, c_hi.b, a_avg);
        SDL_Rect top_e = { x + r, y, sz - 2 * r, thick };
        SDL_RenderFillRect(ren, &top_e);
    }

    SDL_SetTextureColorMod(tex, c_mid.r, c_mid.g, c_mid.b);
    SDL_SetTextureAlphaMod(tex, a_r);
    SDL_RenderCopy(ren, tex, &src[1], &dst[1]);
    SDL_SetTextureAlphaMod(tex, a_l);
    SDL_RenderCopy(ren, tex, &src[2], &dst[2]);
    if (sz > 2 * r) {
        SDL_SetRenderDrawColor(ren, c_mid.r, c_mid.g, c_mid.b, a_l);
        SDL_Rect left_e = { x, y + r, thick, sz - 2 * r };
        SDL_RenderFillRect(ren, &left_e);
    }

    SDL_SetTextureColorMod(tex, c_alt.r, c_alt.g, c_alt.b);
    SDL_SetTextureAlphaMod(tex, a_r);
    SDL_RenderCopy(ren, tex, &src[3], &dst[3]);
    if (sz > 2 * r) {
        SDL_SetRenderDrawColor(ren, c_alt.r, c_alt.g, c_alt.b, a_r);
        SDL_Rect right_e = { x + sz - thick, y + r, thick, sz - 2 * r };
        SDL_RenderFillRect(ren, &right_e);
        SDL_SetRenderDrawColor(ren, c_alt.r, c_alt.g, c_alt.b, a_avg);
        SDL_Rect bot_e = { x + r, y + sz - thick, sz - 2 * r, thick };
        SDL_RenderFillRect(ren, &bot_e);
    }

    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
}

void ui_draw_placeholder(int x, int y, int sz, int big) {
    if (!ren || sz <= 0) return;
    KikoeruStyle st;
    ui_get_style(&st);
    ui_fill_round(x, y, sz, sz, big ? 0 : (sz * 12 / 100), st.card);
    TC *t = text_get(F_L, "\xE2\x99\xAA", 0, st.text_muted);
    if (t && t->hgt > 0) {
        int dh = big ? (sz / 3) : t->hgt;
        if (dh < t->hgt) dh = t->hgt;
        int dw = t->w * dh / t->hgt;
        SDL_Rect d = { x + (sz - dw) / 2, y + (sz - dh) / 2, dw, dh };
        SDL_RenderCopy(ren, t->t, NULL, &d);
    }
}

/* ============================ Image Decoding (via libbrick_ui) ============================ */

static SDL_Color neon_color(const uint8_t *rgba, int w, int h) {
    double R = 0.0, G = 0.0, B = 0.0, Wt = 0.0;
    int step = (w >= 16 && h >= 16) ? 4 : 1;
    for (int y = 0; y < h; y += step) {
        for (int x = 0; x < w; x += step) {
            const uint8_t *p = rgba + ((size_t)y * (size_t)w + (size_t)x) * 4;
            int mx = p[0] > p[1] ? p[0] : p[1];
            if (p[2] > mx) mx = p[2];
            int mn = p[0] < p[1] ? p[0] : p[1];
            if (p[2] < mn) mn = p[2];
            double wt = (mx - mn) + 16.0;
            if (mx < 40) wt *= 0.1;
            R += p[0] * wt; G += p[1] * wt; B += p[2] * wt; Wt += wt;
        }
    }
    if (Wt <= 0.0) return (SDL_Color){ 0, 220, 255, 255 };

    double r = R / Wt / 255.0, g = G / Wt / 255.0, b = B / Wt / 255.0;
    double mx = fmax(r, fmax(g, b)), mn = fmin(r, fmin(g, b)), d = mx - mn;
    double hue = 0.0, sat = (mx > 0.0) ? (d / mx) : 0.0;
    if (d > 0.0) {
        if (mx == r) hue = fmod((g - b) / d, 6.0);
        else if (mx == g) hue = (b - r) / d + 2.0;
        else hue = (r - g) / d + 4.0;
        hue /= 6.0;
        if (hue < 0.0) hue += 1.0;
    }
    if (sat > 0.12) sat = fmax(sat, 0.8);
    else sat = 0.0;

    double v = 1.0, c = v * sat, hh = hue * 6.0;
    double xx = c * (1.0 - fabs(fmod(hh, 2.0) - 1.0)), m = v - c;
    double rr = 0.0, gg = 0.0, bb = 0.0;
    if (hh < 1.0)      { rr = c;  gg = xx; bb = 0; }
    else if (hh < 2.0) { rr = xx; gg = c;  bb = 0; }
    else if (hh < 3.0) { rr = 0;  gg = c;  bb = xx; }
    else if (hh < 4.0) { rr = 0;  gg = xx; bb = c; }
    else if (hh < 5.0) { rr = xx; gg = 0;  bb = c; }
    else               { rr = c;  gg = 0;  bb = xx; }
    return (SDL_Color){
        (uint8_t)((rr + m) * 255.0),
        (uint8_t)((gg + m) * 255.0),
        (uint8_t)((bb + m) * 255.0),
        255
    };
}

uint8_t *ui_decode_image_rgba(const uint8_t *buf, size_t len, int target_size, int round_r,
                               int *out_w, int *out_h, SDL_Color *out_accent) {
    if (out_w) *out_w = 0;
    if (out_h) *out_h = 0;
    if (out_accent) *out_accent = (SDL_Color){ 0, 220, 255, 255 };
    if (!buf || len == 0 || len > (size_t)0x7fffffff) return NULL;

    int src_w = 0, src_h = 0;
    uint8_t *src = bu_decode_image_rgba(buf, len, 0, 0, &src_w, &src_h, NULL);
    if (!src || src_w <= 0 || src_h <= 0) {
        free(src);
        return NULL;
    }

    uint8_t *rgba = NULL;
    int w = src_w, h = src_h;

    if (target_size > 0) {
        int crop = (src_w < src_h) ? src_w : src_h;
        int ox = (src_w - crop) / 2, oy = (src_h - crop) / 2;
        uint8_t *dst = malloc((size_t)target_size * (size_t)target_size * 4);
        if (!dst) { free(src); return NULL; }

        if (crop >= target_size * 2) {
            for (int y = 0; y < target_size; y++) {
                int y0 = oy + y * crop / target_size;
                int y1 = oy + (y + 1) * crop / target_size;
                if (y1 <= y0) y1 = y0 + 1;
                for (int x = 0; x < target_size; x++) {
                    int x0 = ox + x * crop / target_size;
                    int x1 = ox + (x + 1) * crop / target_size;
                    if (x1 <= x0) x1 = x0 + 1;
                    unsigned long s0 = 0, s1 = 0, s2 = 0, s3 = 0, cnt = 0;
                    for (int yy = y0; yy < y1; yy++) {
                        for (int xx = x0; xx < x1; xx++) {
                            const uint8_t *p = src + ((size_t)yy * (size_t)src_w + (size_t)xx) * 4;
                            s0 += p[0]; s1 += p[1]; s2 += p[2]; s3 += p[3]; cnt++;
                        }
                    }
                    uint8_t *o = dst + ((size_t)y * (size_t)target_size + (size_t)x) * 4;
                    o[0] = (uint8_t)(s0 / cnt); o[1] = (uint8_t)(s1 / cnt);
                    o[2] = (uint8_t)(s2 / cnt); o[3] = (uint8_t)(s3 / cnt);
                }
            }
        } else {
            for (int y = 0; y < target_size; y++) {
                float gy = ((y + 0.5f) * crop / (float)target_size) - 0.5f;
                if (gy < 0.f) gy = 0.f;
                if (gy > (float)(crop - 1)) gy = (float)(crop - 1);
                int y0 = (int)gy, y1 = (y0 + 1 < crop) ? (y0 + 1) : y0;
                float fy = gy - (float)y0;
                for (int x = 0; x < target_size; x++) {
                    float gx = ((x + 0.5f) * crop / (float)target_size) - 0.5f;
                    if (gx < 0.f) gx = 0.f;
                    if (gx > (float)(crop - 1)) gx = (float)(crop - 1);
                    int x0 = (int)gx, x1 = (x0 + 1 < crop) ? (x0 + 1) : x0;
                    float fx = gx - (float)x0;
                    const uint8_t *p00 = src + ((size_t)(oy + y0) * (size_t)src_w + (size_t)(ox + x0)) * 4;
                    const uint8_t *p10 = src + ((size_t)(oy + y0) * (size_t)src_w + (size_t)(ox + x1)) * 4;
                    const uint8_t *p01 = src + ((size_t)(oy + y1) * (size_t)src_w + (size_t)(ox + x0)) * 4;
                    const uint8_t *p11 = src + ((size_t)(oy + y1) * (size_t)src_w + (size_t)(ox + x1)) * 4;
                    uint8_t *o = dst + ((size_t)y * (size_t)target_size + (size_t)x) * 4;
                    float w00 = (1.f - fx) * (1.f - fy), w10 = fx * (1.f - fy);
                    float w01 = (1.f - fx) * fy, w11 = fx * fy;
                    for (int c = 0; c < 4; c++) {
                        o[c] = (uint8_t)(p00[c] * w00 + p10[c] * w10 + p01[c] * w01 + p11[c] * w11 + 0.5f);
                    }
                }
            }
        }
        free(src);
        rgba = dst;
        w = target_size;
        h = target_size;
    } else {
        rgba = src;
    }

    if (out_accent) *out_accent = neon_color(rgba, w, h);

    if (round_r > 0) {
        float r = (float)round_r;
        if (r > w * 0.5f) r = w * 0.5f;
        if (r > h * 0.5f) r = h * 0.5f;
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                if (!((x < r || x >= w - r) && (y < r || y >= h - r))) continue;
                float cx = (x < r) ? r : (w - r);
                float cy = (y < r) ? r : (h - r);
                float d = sqrtf((x + 0.5f - cx) * (x + 0.5f - cx) + (y + 0.5f - cy) * (y + 0.5f - cy)) - r;
                float a = (d <= -0.5f) ? 1.f : (d >= 0.5f) ? 0.f : (0.5f - d);
                size_t idx = ((size_t)y * (size_t)w + (size_t)x) * 4 + 3;
                rgba[idx] = (uint8_t)((float)rgba[idx] * a);
            }
        }
    }

    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    return rgba;
}

/* Resample the whole source into dw x dh: box filter when shrinking 2x or more, else bilinear */
static void resample_rgba(const uint8_t *src, int sw, int sh, uint8_t *dst, int dw, int dh) {
    int box = (sw >= dw * 2 && sh >= dh * 2);
    for (int y = 0; y < dh; y++) {
        for (int x = 0; x < dw; x++) {
            uint8_t *o = dst + ((size_t)y * (size_t)dw + (size_t)x) * 4;
            if (box) {
                int y0 = y * sh / dh, y1 = (y + 1) * sh / dh;
                int x0 = x * sw / dw, x1 = (x + 1) * sw / dw;
                if (y1 <= y0) y1 = y0 + 1;
                if (x1 <= x0) x1 = x0 + 1;
                unsigned long s[4] = { 0, 0, 0, 0 }, cnt = 0;
                for (int yy = y0; yy < y1; yy++) {
                    const uint8_t *p = src + ((size_t)yy * (size_t)sw + (size_t)x0) * 4;
                    for (int xx = x0; xx < x1; xx++, p += 4) {
                        s[0] += p[0]; s[1] += p[1]; s[2] += p[2]; s[3] += p[3]; cnt++;
                    }
                }
                for (int c = 0; c < 4; c++) o[c] = (uint8_t)(s[c] / cnt);
            } else {
                float gx = (x + 0.5f) * sw / (float)dw - 0.5f, gy = (y + 0.5f) * sh / (float)dh - 0.5f;
                if (gx < 0.f) gx = 0.f;
                if (gy < 0.f) gy = 0.f;
                if (gx > sw - 1) gx = (float)(sw - 1);
                if (gy > sh - 1) gy = (float)(sh - 1);
                int x0 = (int)gx, y0 = (int)gy;
                int x1 = x0 + 1 < sw ? x0 + 1 : x0, y1 = y0 + 1 < sh ? y0 + 1 : y0;
                float fx = gx - x0, fy = gy - y0;
                const uint8_t *p00 = src + ((size_t)y0 * sw + x0) * 4, *p10 = src + ((size_t)y0 * sw + x1) * 4;
                const uint8_t *p01 = src + ((size_t)y1 * sw + x0) * 4, *p11 = src + ((size_t)y1 * sw + x1) * 4;
                for (int c = 0; c < 4; c++) {
                    float v = p00[c] * (1 - fx) * (1 - fy) + p10[c] * fx * (1 - fy) + p01[c] * (1 - fx) * fy + p11[c] * fx * fy;
                    o[c] = (uint8_t)(v + 0.5f);
                }
            }
        }
    }
}

uint8_t *ui_decode_image_fit(const uint8_t *buf, size_t len, int max_w, int max_h,
                             int *out_w, int *out_h, SDL_Color *out_accent) {
    if (out_w) *out_w = 0;
    if (out_h) *out_h = 0;
    if (out_accent) *out_accent = (SDL_Color){ 0, 220, 255, 255 };
    if (!buf || len == 0 || len > (size_t)0x7fffffff || max_w <= 0 || max_h <= 0) return NULL;
    int sw = 0, sh = 0;
    uint8_t *src = bu_decode_image_rgba(buf, len, 0, 0, &sw, &sh, NULL);
    if (!src || sw <= 0 || sh <= 0) { free(src); return NULL; }
    int dw = max_w, dh = (int)((long)sh * max_w / sw);
    if (dh > max_h) { dh = max_h; dw = (int)((long)sw * max_h / sh); }
    if (dw > sw && dh > sh) { dw = sw; dh = sh; }     /* never upscale small covers */
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    uint8_t *dst = src;
    if (dw != sw || dh != sh) {
        dst = malloc((size_t)dw * (size_t)dh * 4);
        if (!dst) { free(src); return NULL; }
        resample_rgba(src, sw, sh, dst, dw, dh);
        free(src);
    }
    if (out_accent) *out_accent = neon_color(dst, dw, dh);
    if (out_w) *out_w = dw;
    if (out_h) *out_h = dh;
    return dst;
}

void ui_draw_tex_round(SDL_Texture *t, float u0, float v0, float u1, float v1,
                       int x, int y, int w, int h, int r, SDL_Color col) {
    if (!ren || !t || w <= 0 || h <= 0 || col.a == 0) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
#if SDL_VERSION_ATLEAST(2, 0, 18)
    if (r > 0) {
        enum { SEG = 8, NP = 4 * (SEG + 1) };
        SDL_Vertex v[NP + 1];
        int idx[NP * 3];
        static const float cxs[4] = { 1, 0, 0, 1 }, cys[4] = { 1, 1, 0, 0 }; /* br, bl, tl, tr */
        float du = u1 - u0, dv = v1 - v0;
        v[0].position.x = x + w * 0.5f;
        v[0].position.y = y + h * 0.5f;
        v[0].tex_coord.x = u0 + du * 0.5f;
        v[0].tex_coord.y = v0 + dv * 0.5f;
        v[0].color = col;
        int n = 1;
        for (int c = 0; c < 4; c++) {
            float ccx = cxs[c] ? (x + w - r) : (float)(x + r);
            float ccy = cys[c] ? (y + h - r) : (float)(y + r);
            for (int s = 0; s <= SEG; s++) {
                float a = (float)(c * M_PI / 2.0) + (float)(M_PI / 2.0) * s / SEG;
                float px = ccx + cosf(a) * r, py = ccy + sinf(a) * r;
                v[n].position.x = px;
                v[n].position.y = py;
                v[n].tex_coord.x = u0 + du * (px - x) / (float)w;
                v[n].tex_coord.y = v0 + dv * (py - y) / (float)h;
                v[n].color = col;
                n++;
            }
        }
        for (int i = 0; i < NP; i++) {
            idx[i * 3] = 0;
            idx[i * 3 + 1] = 1 + i;
            idx[i * 3 + 2] = 1 + (i + 1) % NP;
        }
        SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
        SDL_RenderGeometry(ren, t, v, n, idx, NP * 3);
        return;
    }
#endif
    int tw = 0, th = 0;
    SDL_QueryTexture(t, NULL, NULL, &tw, &th);
    SDL_Rect s = { (int)(u0 * tw), (int)(v0 * th), (int)((u1 - u0) * tw), (int)((v1 - v0) * th) };
    SDL_Rect d = { x, y, w, h };
    SDL_SetTextureColorMod(t, col.r, col.g, col.b);
    SDL_SetTextureAlphaMod(t, col.a);
    SDL_RenderCopy(ren, t, &s, &d);
    SDL_SetTextureColorMod(t, 255, 255, 255);
    SDL_SetTextureAlphaMod(t, 255);
}

void ui_draw_tex_disc(SDL_Texture *t, float uc, float vc, float ru, float rv,
                      float cx, float cy, float r, float deg, SDL_Color col) {
    if (!ren || !t || r <= 0.5f || col.a == 0) return;
#if SDL_VERSION_ATLEAST(2, 0, 18)
    enum { N = 44 };
    SDL_Vertex v[N + 1];
    int idx[N * 3];
    float rot = deg * (float)M_PI / 180.0f;
    v[0].position.x = cx;
    v[0].position.y = cy;
    v[0].tex_coord.x = uc;
    v[0].tex_coord.y = vc;
    v[0].color = col;
    for (int i = 0; i < N; i++) {
        float a = (float)(2.0 * M_PI) * i / N;
        v[i + 1].position.x = cx + cosf(a) * r;
        v[i + 1].position.y = cy + sinf(a) * r;
        v[i + 1].tex_coord.x = uc + cosf(a - rot) * ru;   /* texture turns with the disc */
        v[i + 1].tex_coord.y = vc + sinf(a - rot) * rv;
        v[i + 1].color = col;
        idx[i * 3] = 0;
        idx[i * 3 + 1] = 1 + i;
        idx[i * 3 + 2] = 1 + (i + 1) % N;
    }
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_RenderGeometry(ren, t, v, N + 1, idx, N * 3);
#else
    int tw = 0, th = 0;
    SDL_QueryTexture(t, NULL, NULL, &tw, &th);
    SDL_Rect s = { (int)((uc - ru) * tw), (int)((vc - rv) * th), (int)(ru * 2 * tw), (int)(rv * 2 * th) };
    SDL_Rect d = { (int)(cx - r), (int)(cy - r), (int)(r * 2), (int)(r * 2) };
    SDL_RenderCopyEx(ren, t, &s, &d, deg, NULL, SDL_FLIP_NONE);
#endif
}

void ui_quad(float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3, SDL_Color c) {
    if (!ren || c.a == 0) return;
#if SDL_VERSION_ATLEAST(2, 0, 18)
    SDL_Vertex v[4];
    float xs[4] = { x0, x1, x2, x3 }, ys[4] = { y0, y1, y2, y3 };
    for (int i = 0; i < 4; i++) {
        v[i].position.x = xs[i];
        v[i].position.y = ys[i];
        v[i].color = c;
        v[i].tex_coord.x = v[i].tex_coord.y = 0.0f;
    }
    const int idx[6] = { 0, 1, 2, 0, 2, 3 };
    SDL_RenderGeometry(ren, NULL, v, 4, idx, 6);
#else
    float mnx = fminf(fminf(x0, x1), fminf(x2, x3)), mxx = fmaxf(fmaxf(x0, x1), fmaxf(x2, x3));
    float mny = fminf(fminf(y0, y1), fminf(y2, y3)), mxy = fmaxf(fmaxf(y0, y1), fmaxf(y2, y3));
    ui_fill((int)mnx, (int)mny, (int)(mxx - mnx), (int)(mxy - mny), c);
#endif
}

/* Thick polyline in one geometry call (rings, arcs, meter scales): one draw call instead of
 * one per segment, which matters on the 600 MHz screen-on CPU floor. */
void ui_polyline(const float *xy, int n, float w, SDL_Color c) {
    if (!ren || !xy || n < 2 || c.a == 0) return;
#if SDL_VERSION_ATLEAST(2, 0, 18)
    enum { MAXP = 256 };
    static SDL_Vertex v[MAXP * 4];
    static int idx[MAXP * 6];
    if (n > MAXP + 1) n = MAXP + 1;
    int nv = 0, ni = 0;
    float hw = w * 0.5f;
    for (int i = 0; i + 1 < n; i++) {
        float x0 = xy[i * 2], y0 = xy[i * 2 + 1], x1 = xy[i * 2 + 2], y1 = xy[i * 2 + 3];
        float dx = x1 - x0, dy = y1 - y0, l = sqrtf(dx * dx + dy * dy);
        if (l < 0.01f) continue;
        /* overlap each segment by half the width so joints have no gaps */
        float ux = dx / l * hw * 0.5f, uy = dy / l * hw * 0.5f;
        float nx = -dy / l * hw, ny = dx / l * hw;
        float px[4] = { x0 - ux + nx, x1 + ux + nx, x1 + ux - nx, x0 - ux - nx };
        float py[4] = { y0 - uy + ny, y1 + uy + ny, y1 + uy - ny, y0 - uy - ny };
        for (int k = 0; k < 4; k++) {
            v[nv + k].position.x = px[k];
            v[nv + k].position.y = py[k];
            v[nv + k].color = c;
            v[nv + k].tex_coord.x = v[nv + k].tex_coord.y = 0.0f;
        }
        idx[ni++] = nv; idx[ni++] = nv + 1; idx[ni++] = nv + 2;
        idx[ni++] = nv; idx[ni++] = nv + 2; idx[ni++] = nv + 3;
        nv += 4;
    }
    if (ni) SDL_RenderGeometry(ren, NULL, v, nv, idx, ni);
#else
    for (int i = 0; i + 1 < n; i++) ui_line(xy[i * 2], xy[i * 2 + 1], xy[i * 2 + 2], xy[i * 2 + 3], w, c);
#endif
}
/* Independent thick segments (x0,y0,x1,y1 per segment) in one draw call */
void ui_segments(const float *seg, int n, float w, SDL_Color c) {
    if (!ren || !seg || n <= 0 || c.a == 0) return;
#if SDL_VERSION_ATLEAST(2, 0, 18)
    enum { MAXS = 128 };
    static SDL_Vertex v[MAXS * 4];
    static int idx[MAXS * 6];
    if (n > MAXS) n = MAXS;
    int nv = 0, ni = 0;
    for (int i = 0; i < n; i++) {
        float x0 = seg[i * 4], y0 = seg[i * 4 + 1], x1 = seg[i * 4 + 2], y1 = seg[i * 4 + 3];
        float dx = x1 - x0, dy = y1 - y0, l = sqrtf(dx * dx + dy * dy);
        if (l < 0.01f) continue;
        float nx = -dy / l * w * 0.5f, ny = dx / l * w * 0.5f;
        float px[4] = { x0 + nx, x1 + nx, x1 - nx, x0 - nx }, py[4] = { y0 + ny, y1 + ny, y1 - ny, y0 - ny };
        for (int k = 0; k < 4; k++) {
            v[nv + k].position.x = px[k];
            v[nv + k].position.y = py[k];
            v[nv + k].color = c;
            v[nv + k].tex_coord.x = v[nv + k].tex_coord.y = 0.0f;
        }
        idx[ni++] = nv; idx[ni++] = nv + 1; idx[ni++] = nv + 2;
        idx[ni++] = nv; idx[ni++] = nv + 2; idx[ni++] = nv + 3;
        nv += 4;
    }
    if (ni) SDL_RenderGeometry(ren, NULL, v, nv, idx, ni);
#else
    for (int i = 0; i < n; i++) ui_line(seg[i * 4], seg[i * 4 + 1], seg[i * 4 + 2], seg[i * 4 + 3], w, c);
#endif
}
void ui_line(float x0, float y0, float x1, float y1, float w, SDL_Color c) {
    float dx = x1 - x0, dy = y1 - y0, l = sqrtf(dx * dx + dy * dy);
    if (l < 0.01f) return;
    float nx = -dy / l * w * 0.5f, ny = dx / l * w * 0.5f;
    ui_quad(x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny, c);
}

uint8_t *ui_make_blur_rgba(const uint8_t *rgba, int w, int h, int out_sz) {
    if (!rgba || w <= 0 || h <= 0 || out_sz < 8 || out_sz > 128) return NULL;
    size_t nbytes = (size_t)out_sz * (size_t)out_sz * 4;
    uint8_t *buf = malloc(nbytes);
    uint8_t *tmp = malloc(nbytes);
    if (!buf || !tmp) { free(buf); free(tmp); return NULL; }

    for (int y = 0; y < out_sz; y++) {
        int y0 = y * h / out_sz, y1 = (y + 1) * h / out_sz;
        if (y1 <= y0) y1 = y0 + 1;
        for (int x = 0; x < out_sz; x++) {
            int x0 = x * w / out_sz, x1 = (x + 1) * w / out_sz;
            if (x1 <= x0) x1 = x0 + 1;
            unsigned long s0 = 0, s1 = 0, s2 = 0, cnt = 0;
            for (int yy = y0; yy < y1; yy++) {
                for (int xx = x0; xx < x1; xx++) {
                    const uint8_t *p = rgba + ((size_t)yy * (size_t)w + (size_t)xx) * 4;
                    s0 += p[0]; s1 += p[1]; s2 += p[2]; cnt++;
                }
            }
            uint8_t *o = buf + ((size_t)y * (size_t)out_sz + (size_t)x) * 4;
            o[0] = (uint8_t)(s0 / cnt); o[1] = (uint8_t)(s1 / cnt);
            o[2] = (uint8_t)(s2 / cnt); o[3] = 255;
        }
    }

    const int rad = 3;
    for (int pass = 0; pass < 3; pass++) {
        for (int y = 0; y < out_sz; y++) {
            for (int x = 0; x < out_sz; x++) {
                unsigned long s0 = 0, s1 = 0, s2 = 0, cnt = 0;
                for (int dx = -rad; dx <= rad; dx++) {
                    int sx = x + dx;
                    if (sx < 0) sx = 0;
                    if (sx >= out_sz) sx = out_sz - 1;
                    const uint8_t *p = buf + ((size_t)y * (size_t)out_sz + (size_t)sx) * 4;
                    s0 += p[0]; s1 += p[1]; s2 += p[2]; cnt++;
                }
                uint8_t *o = tmp + ((size_t)y * (size_t)out_sz + (size_t)x) * 4;
                o[0] = (uint8_t)(s0 / cnt); o[1] = (uint8_t)(s1 / cnt);
                o[2] = (uint8_t)(s2 / cnt); o[3] = 255;
            }
        }
        for (int y = 0; y < out_sz; y++) {
            for (int x = 0; x < out_sz; x++) {
                unsigned long s0 = 0, s1 = 0, s2 = 0, cnt = 0;
                for (int dy = -rad; dy <= rad; dy++) {
                    int sy = y + dy;
                    if (sy < 0) sy = 0;
                    if (sy >= out_sz) sy = out_sz - 1;
                    const uint8_t *p = tmp + ((size_t)sy * (size_t)out_sz + (size_t)x) * 4;
                    s0 += p[0]; s1 += p[1]; s2 += p[2]; cnt++;
                }
                uint8_t *o = buf + ((size_t)y * (size_t)out_sz + (size_t)x) * 4;
                o[0] = (uint8_t)(s0 / cnt); o[1] = (uint8_t)(s1 / cnt);
                o[2] = (uint8_t)(s2 / cnt); o[3] = 255;
            }
        }
    }
    free(tmp);
    return buf;
}

SDL_Texture *ui_tex_from_rgba(const uint8_t *rgba, int w, int h) {
    if (!ren || !rgba || w <= 0 || h <= 0) return NULL;
    SDL_Texture *t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
    if (t) {
        SDL_UpdateTexture(t, NULL, rgba, w * 4);
        SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    }
    return t;
}
