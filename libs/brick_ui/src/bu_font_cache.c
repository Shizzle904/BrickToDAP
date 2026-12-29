#define _POSIX_C_SOURCE 200809L

#include "bu_internal.h"
#include "brick_ipc.h"
#include "bu_text_subst.h"

#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NFB         10
#define TCN         BU_TEXT_CACHE_SLOTS
#define TC_WAYS     8
#define WCN         256
#define WC_WAYS     4
#define WRAP_FLAG   0x100
#define ALIGN_SHIFT 10

typedef struct {
    uint32_t     h;
    uint32_t     col;
    uint32_t     last_use;
    int          font;
    int          maxw;
    int          maxh;
    int          w;
    int          hgt;
    char        *s;
    SDL_Texture *t;
} TC;

typedef struct {
    uint32_t h;
    uint32_t last_use;
    int      font;
    int      w;
    char    *s;
} WC;

static TTF_Font *g_fonts[BU_FONT_COUNT];
static int       g_font_tried[BU_FONT_COUNT];
static char      g_primary_path[BU_PATH_MAX];
static char      g_mono_path[BU_PATH_MAX];
static TTF_Font *g_fbf[NFB][BU_FONT_COUNT];
static char      g_fb_paths[NFB][BU_PATH_MAX];
static int       g_font_px[BU_FONT_COUNT];
static int       g_nfb = 0;

static TC       g_tc[TCN];
static uint32_t g_tc_clock = 0;
static WC       g_wc[WCN];
static uint32_t g_wc_clock = 0;

static void close_all_fonts(void) {
    for (int i = 0; i < BU_FONT_COUNT; i++) {
        if (g_fonts[i]) { TTF_CloseFont(g_fonts[i]); g_fonts[i] = NULL; }
        g_font_tried[i] = 0;
    }
    for (int j = 0; j < g_nfb; j++) {
        for (int i = 0; i < BU_FONT_COUNT; i++) {
            if (g_fbf[j][i]) { TTF_CloseFont(g_fbf[j][i]); g_fbf[j][i] = NULL; }
        }
    }
    g_nfb = 0;
}

static TTF_Font *ensure_font(int f) {
    if (f < 0 || f >= BU_FONT_COUNT) return NULL;
    if (g_fonts[f]) return g_fonts[f];
    if (g_font_tried[f] || g_font_px[f] <= 0) return NULL;
    g_font_tried[f] = 1;

    static const char *FALLBACK_FONTS[] = {
        "/mnt/SDCARD/System/fonts/font.otf",
        "/usr/trimui/res/full.ttf",
        "shared/fonts/font.otf",
        "./fonts/font.otf",
        "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        NULL
    };

    int px = g_font_px[f];
    if (f == BU_FONT_MONO && g_mono_path[0]) {
        g_fonts[f] = TTF_OpenFont(g_mono_path, px);
    }
    if (!g_fonts[f] && g_primary_path[0]) {
        g_fonts[f] = TTF_OpenFont(g_primary_path, px);
    }
    for (int p = 0; FALLBACK_FONTS[p] && !g_fonts[f]; p++) {
        g_fonts[f] = TTF_OpenFont(FALLBACK_FONTS[p], px);
    }
    return g_fonts[f];
}

void bu_text_cache_clear(void) {
    for (int i = 0; i < TCN; i++) {
        if (g_tc[i].t) SDL_DestroyTexture(g_tc[i].t);
        free(g_tc[i].s);
        memset(&g_tc[i], 0, sizeof(g_tc[i]));
    }
    g_tc_clock = 0;
    for (int i = 0; i < WCN; i++) {
        free(g_wc[i].s);
        memset(&g_wc[i], 0, sizeof(g_wc[i]));
    }
    g_wc_clock = 0;
}

void bu_font_internal_shutdown(void) {
    bu_text_cache_clear();
    close_all_fonts();
}

static int scaled_px(int base_px, int scale_pct) {
    int v = (base_px * scale_pct + 50) / 100;
    if (v < BU_MIN_FONT_PX) v = BU_MIN_FONT_PX;
    return v;
}

int bu_font_reload(const BuTheme *theme) {
    if (!theme) theme = bu_theme_get_active();
    bu_text_cache_clear();
    close_all_fonts();

    g_primary_path[0] = '\0';
    if (theme->typo.font_primary[0] && access(theme->typo.font_primary, R_OK) == 0) {
        snprintf(g_primary_path, sizeof(g_primary_path), "%s", theme->typo.font_primary);
    } else {
        (void)bi_resolve_asset_path(BI_ASSET_FONT_PRIMARY, "shared/fonts/font.otf",
                                    g_primary_path, sizeof(g_primary_path));
    }

    g_mono_path[0] = '\0';
    if (theme->typo.font_mono[0] && access(theme->typo.font_mono, R_OK) == 0) {
        snprintf(g_mono_path, sizeof(g_mono_path), "%s", theme->typo.font_mono);
    }

    int scale_pct = theme->typo.font_scale_pct > 0 ? theme->typo.font_scale_pct : 100;
    for (int i = 0; i < BU_FONT_COUNT; i++) {
        g_font_px[i] = scaled_px(theme->typo.size_px[i], scale_pct);
    }
    /* Eagerly open only the primary medium slot; remaining sizes load lazily on first use. */
    (void)ensure_font(BU_FONT_M);

    char fb_dir[BU_PATH_MAX] = "";
    if (theme->typo.font_fallback_dir[0]) {
        snprintf(fb_dir, sizeof(fb_dir), "%s", theme->typo.font_fallback_dir);
    } else {
        (void)bi_resolve_asset_path(BI_ASSET_FONT_DIR, "shared/fonts", fb_dir, sizeof(fb_dir));
    }

    if (fb_dir[0]) {
        char pat[BU_PATH_MAX + 16];
        snprintf(pat, sizeof(pat), "%s/fb_*", fb_dir);
        glob_t g;
        if (glob(pat, 0, NULL, &g) == 0) {
            for (size_t k = 0; k < g.gl_pathc && g_nfb < NFB; k++) {
                if (access(g.gl_pathv[k], R_OK) == 0) {
                    snprintf(g_fb_paths[g_nfb], sizeof(g_fb_paths[g_nfb]), "%s", g.gl_pathv[k]);
                    g_nfb++;
                }
            }
            globfree(&g);
        }
    }
    return g_fonts[BU_FONT_M] ? 0 : -1;
}

static int u8next(const char **p) {
    const unsigned char *s = (const unsigned char *)*p;
    if (!*s) return 0;
    int cp, n;
    if (s[0] < 0x80)                  { cp = s[0]; n = 1; }
    else if ((s[0] & 0xE0) == 0xC0)   { cp = s[0] & 0x1F; n = 2; }
    else if ((s[0] & 0xF0) == 0xE0)   { cp = s[0] & 0x0F; n = 3; }
    else if ((s[0] & 0xF8) == 0xF0)   { cp = s[0] & 0x07; n = 4; }
    else                              { *p += 1; return 0xFFFD; }
    for (int i = 1; i < n; i++) {
        if ((s[i] & 0xC0) != 0x80) { *p += 1; return 0xFFFD; }
        cp = (cp << 6) | (s[i] & 0x3F);
    }
    *p += n;
    return cp;
}

static TTF_Font *pick_font(int f, int cp) {
    TTF_Font *base_f = ensure_font(f);
    if (cp <= 0xFFFF) {
        if (base_f && TTF_GlyphIsProvided(base_f, (Uint16)cp)) return base_f;
        for (int i = 0; i < g_nfb; i++) {
            if (!g_fbf[i][f] && g_fb_paths[i][0] && g_font_px[f] > 0) {
                g_fbf[i][f] = TTF_OpenFont(g_fb_paths[i], g_font_px[f]);
                if (!g_fbf[i][f]) g_fb_paths[i][0] = '\0'; /* Don't retry broken font */
            }
            if (g_fbf[i][f] && TTF_GlyphIsProvided(g_fbf[i][f], (Uint16)cp)) return g_fbf[i][f];
        }
    }
    return base_f;
}

static uint32_t fnv1a_str(const char *s) {
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) h = (h ^ *p) * 16777619u;
    return h;
}

static int chain_width_uncached(int f, const char *s) {
    if (!ensure_font(f) || !s || !*s) return 0;
    char sub[1024];
    s = bu_text_subst(s, sub, sizeof(sub));
    int tot = 0;
    const char *p = s;
    char seg[512];
    int sl = 0;
    TTF_Font *cur = NULL;

    while (*p) {
        const char *nx = p;
        int cp = u8next(&nx);
        int n = (int)(nx - p);
        TTF_Font *ft = pick_font(f, cp);
        if ((cur && ft != cur) || sl + n >= (int)sizeof(seg) - 1) {
            seg[sl] = '\0';
            int w = 0;
            if (cur) TTF_SizeUTF8(cur, seg, &w, NULL);
            tot += w;
            sl = 0;
        }
        cur = ft;
        memcpy(seg + sl, p, (size_t)n);
        sl += n;
        p = nx;
    }
    if (sl > 0 && cur) {
        seg[sl] = '\0';
        int w = 0;
        TTF_SizeUTF8(cur, seg, &w, NULL);
        tot += w;
    }
    return tot;
}

int bu_font_height(BuFontSlot slot) {
    TTF_Font *ft = ensure_font((int)slot);
    if (!ft) return 26;
    return TTF_FontHeight(ft);
}

int bu_text_width(BuFontSlot slot, const char *utf8) {
    int f = (int)slot;
    if (!ensure_font(f) || !utf8 || !*utf8) return 0;
    uint32_t h = fnv1a_str(utf8) ^ (uint32_t)(f * 131);
    int base = (int)((h ^ (h >> 8)) & (WCN - 1)) & ~(WC_WAYS - 1);
    int evict = base;
    uint32_t oldest = 0xFFFFFFFFu;
    for (int k = 0; k < WC_WAYS; k++) {
        int i = base + k;
        if (g_wc[i].s && g_wc[i].h == h && g_wc[i].font == f && strcmp(g_wc[i].s, utf8) == 0) {
            g_wc[i].last_use = ++g_wc_clock;
            return g_wc[i].w;
        }
        if (!g_wc[i].s) { evict = i; oldest = 0; }
        else if (g_wc[i].last_use < oldest) { oldest = g_wc[i].last_use; evict = i; }
    }
    int w = chain_width_uncached(f, utf8);
    free(g_wc[evict].s);
    g_wc[evict].s = strdup(utf8);
    g_wc[evict].h = h;
    g_wc[evict].font = f;
    g_wc[evict].w = w;
    g_wc[evict].last_use = ++g_wc_clock;
    return w;
}

static SDL_Surface *render_chain(int f, const char *s, SDL_Color c) {
    if (!ensure_font(f) || !s || !*s) return NULL;
    typedef struct { TTF_Font *ft; int off; int len; } Run;
    Run runs[64];
    int n = 0;
    const char *p = s;
    while (*p && n < 64) {
        const char *nx = p;
        int cp = u8next(&nx);
        TTF_Font *ft = pick_font(f, cp);
        if (n > 0 && runs[n - 1].ft == ft) {
            runs[n - 1].len += (int)(nx - p);
        } else {
            runs[n].ft = ft;
            runs[n].off = (int)(p - s);
            runs[n].len = (int)(nx - p);
            n++;
        }
        p = nx;
    }
    if (n == 0) return NULL;
    if (n == 1) return TTF_RenderUTF8_Blended(runs[0].ft, s, c);

    SDL_Surface *part[64] = {0};
    int w = 0, h = 0, asc = 0;
    for (int i = 0; i < n; i++) {
        char *sub = malloc((size_t)runs[i].len + 1);
        if (!sub) continue;
        memcpy(sub, s + runs[i].off, (size_t)runs[i].len);
        sub[runs[i].len] = '\0';
        part[i] = TTF_RenderUTF8_Blended(runs[i].ft, sub, c);
        free(sub);
        if (part[i]) {
            w += part[i]->w;
            if (part[i]->h > h) h = part[i]->h;
            int a = TTF_FontAscent(runs[i].ft);
            if (a > asc) asc = a;
        }
    }
    SDL_Surface *out = NULL;
    if (w > 0 && h > 0) {
        out = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
        if (out) {
            SDL_FillRect(out, NULL, 0);
            int x = 0;
            for (int i = 0; i < n; i++) {
                if (!part[i]) continue;
                int dy = asc - TTF_FontAscent(runs[i].ft);
                if (dy < 0) dy = 0;
                SDL_Rect d = { x, dy, 0, 0 };
                SDL_SetSurfaceBlendMode(part[i], SDL_BLENDMODE_NONE);
                SDL_BlitSurface(part[i], NULL, out, &d);
                x += part[i]->w;
            }
        }
    }
    for (int i = 0; i < n; i++) if (part[i]) SDL_FreeSurface(part[i]);
    return out;
}

/* Advance of one glyph on its own; summing these is a cheap estimate of a line's width. */
static int glyph_width(int f, int cp, const char *p, int n) {
    char one[8];
    int w = 0;
    memcpy(one, p, (size_t)n);
    one[n] = '\0';
    TTF_Font *ft = pick_font(f, cp);
    if (ft) TTF_SizeUTF8(ft, one, &w, NULL);
    return w;
}

static int wrap_text_lines(int f, const char *s, int maxw, int maxh,
                           char ***out_lines, int *out_skip, int *out_fh) {
    TTF_Font *base_f = ensure_font(f);
    if (out_lines) *out_lines = NULL;
    if (maxw <= 0 || !base_f || !s || !*s) return 0;
    int skip = TTF_FontLineSkip(base_f);
    int fh = TTF_FontHeight(base_f);
    if (skip <= 0) skip = fh > 0 ? fh : 24;
    if (out_skip) *out_skip = skip;
    if (out_fh) *out_fh = fh;

    int max_lines = 32;
    if (maxh > 0) {
        max_lines = maxh / skip;
        if (max_lines < 1 && maxh >= fh) max_lines = 1;
        if (max_lines <= 0) return 0;
        if (max_lines > 64) max_lines = 64;
    }

    enum { LINE_CAP = 512 };
    char **lines = out_lines ? calloc((size_t)max_lines, sizeof(char *)) : NULL;
    if (out_lines && !lines) return 0;

    char cur[LINE_CAP];
    int nl = 0, cl = 0, lastsp = -1;
    int est = 0; /* never far from the width of cur; measured exactly only close to maxw */
    cur[0] = '\0';
    const char *p = s;

    while (*p && nl < max_lines) {
        const char *nx = p;
        int cp = u8next(&nx);
        int n = (int)(nx - p);
        if (cp == '\r') { p = nx; continue; }
        if (cp == '\n') {
            if (lines) {
                lines[nl] = malloc((size_t)cl + 1);
                if (lines[nl]) memcpy(lines[nl], cur, (size_t)cl + 1);
            }
            nl++; cl = 0; cur[0] = '\0'; lastsp = -1; est = 0; p = nx; continue;
        }
        if (cl + n >= LINE_CAP - 1) {
            if (lines) {
                lines[nl] = malloc((size_t)cl + 1);
                if (lines[nl]) memcpy(lines[nl], cur, (size_t)cl + 1);
            }
            nl++; cl = 0; cur[0] = '\0'; lastsp = -1; est = 0;
            if (nl >= max_lines) break;
        }
        memcpy(cur + cl, p, (size_t)n);
        cl += n;
        cur[cl] = '\0';
        if (cp == ' ' || cp == '\t') lastsp = cl - n;

        est += glyph_width(f, cp, p, n);
        if (cl > n && est > maxw - fh && (est = chain_width_uncached(f, cur)) > maxw) {
            if (lastsp > 0 && lastsp >= cl / 2) {
                if (lines) {
                    lines[nl] = malloc((size_t)lastsp + 1);
                    if (lines[nl]) {
                        memcpy(lines[nl], cur, (size_t)lastsp);
                        lines[nl][lastsp] = '\0';
                    }
                }
                nl++;
                int rem = cl - (lastsp + 1);
                if (rem > 0) memmove(cur, cur + lastsp + 1, (size_t)rem);
                cur[rem] = '\0';
                cl = rem;
                est = chain_width_uncached(f, cur);
            } else {
                int keep = cl - n;
                if (lines) {
                    lines[nl] = malloc((size_t)keep + 1);
                    if (lines[nl]) {
                        memcpy(lines[nl], cur, (size_t)keep);
                        lines[nl][keep] = '\0';
                    }
                }
                nl++;
                memcpy(cur, p, (size_t)n);
                cur[n] = '\0';
                cl = n;
                est = glyph_width(f, cp, p, n);
            }
            lastsp = -1;
        }
        p = nx;
    }
    if (cl > 0 && nl < max_lines) {
        if (lines) {
            lines[nl] = malloc((size_t)cl + 1);
            if (lines[nl]) memcpy(lines[nl], cur, (size_t)cl + 1);
        }
        nl++;
    }
    if (out_lines) *out_lines = lines;
    return nl;
}

static SDL_Surface *render_wrapped(int f, const char *s, int maxw, int maxh, int align, SDL_Color c) {
    char **lines = NULL;
    int skip = 0, fh = 0;
    int nl = wrap_text_lines(f, s, maxw, maxh, &lines, &skip, &fh);
    if (nl <= 0 || !lines) { free(lines); return NULL; }

    SDL_Surface **ls = calloc((size_t)nl, sizeof(SDL_Surface *));
    SDL_Surface *out = NULL;
    if (ls) {
        int w = 1;
        for (int i = 0; i < nl; i++) {
            if (lines[i] && lines[i][0]) {
                ls[i] = render_chain(f, lines[i], c);
                if (ls[i] && ls[i]->w > w) w = ls[i]->w;
            }
        }
        int total_h = (nl - 1) * skip + (fh > 0 ? fh : skip);
        if (maxh > 0 && total_h > maxh) total_h = maxh;
        out = SDL_CreateRGBSurfaceWithFormat(0, w, total_h > 0 ? total_h : 1, 32, SDL_PIXELFORMAT_ARGB8888);
        if (out) {
            SDL_FillRect(out, NULL, 0);
            for (int i = 0; i < nl; i++) {
                if (!ls[i]) continue;
                SDL_SetSurfaceBlendMode(ls[i], SDL_BLENDMODE_NONE);
                int dx = 0;
                if (align == BU_ALIGN_CENTER) dx = (w - ls[i]->w) / 2;
                else if (align == BU_ALIGN_RIGHT) dx = w - ls[i]->w;
                SDL_Rect d = { dx, i * skip, 0, 0 };
                SDL_BlitSurface(ls[i], NULL, out, &d);
            }
        }
        for (int i = 0; i < nl; i++) if (ls[i]) SDL_FreeSurface(ls[i]);
        free(ls);
    }
    for (int i = 0; i < nl; i++) free(lines[i]);
    free(lines);
    return out;
}

static TC *text_get(int fw, const char *s, int maxw, int maxh, SDL_Color c) {
    SDL_Renderer *ren = bu_gfx_renderer();
    int wrap  = fw & WRAP_FLAG;
    int align = (fw >> ALIGN_SHIFT) & 3;
    int f     = fw & 0xff;
    if (!ren || !ensure_font(f) || !s || !*s) return NULL;
    char sub[4096];
    s = bu_text_subst(s, sub, sizeof(sub));

    /* Glyphs are cached white and tinted when drawn, so one texture serves every colour.
     * Alpha stays part of the key: SDL_ttf decides what it does with it. */
    c.r = c.g = c.b = 255;
    uint32_t col = ((uint32_t)c.a << 24) | 0x00FFFFFFu;
    uint32_t h = fnv1a_str(s) ^ (uint32_t)(fw * 131 + maxw * 7 + maxh * 31) ^ col;

    int base = (int)((h ^ (h >> 9)) & (TCN - 1)) & ~(TC_WAYS - 1);
    int evict = base;
    uint32_t oldest = 0xFFFFFFFFu;
    for (int k = 0; k < TC_WAYS; k++) {
        int i = base + k;
        if (g_tc[i].t && g_tc[i].h == h && g_tc[i].font == fw &&
            g_tc[i].maxw == maxw && g_tc[i].maxh == maxh &&
            g_tc[i].col == col && strcmp(g_tc[i].s, s) == 0) {
            g_tc[i].last_use = ++g_tc_clock;
            return &g_tc[i];
        }
        if (!g_tc[i].t) { evict = i; oldest = 0; }
        else if (g_tc[i].last_use < oldest) { oldest = g_tc[i].last_use; evict = i; }
    }

    SDL_Surface *sf = NULL;
    if (wrap) {
        sf = render_wrapped(f, s, maxw, maxh, align, c);
    } else {
        char buf[1024];
        int sn = snprintf(buf, sizeof(buf), "%s", s);
        if (sn >= (int)sizeof(buf)) {
            /* Only trim an incomplete trailing multi-byte sequence when snprintf actually clipped s */
            size_t orig = strlen(buf);
            size_t blen = orig;
            while (blen > 0 && (((unsigned char)buf[blen - 1]) & 0xC0) == 0x80) blen--;
            if (blen > 0) {
                unsigned char lead = (unsigned char)buf[blen - 1];
                size_t want = (lead < 0x80) ? 1u :
                              ((lead & 0xE0) == 0xC0) ? 2u :
                              ((lead & 0xF0) == 0xE0) ? 3u :
                              ((lead & 0xF8) == 0xF0) ? 4u : 0u;
                if (want == 0u || orig - (blen - 1) < want) {
                    buf[blen - 1] = '\0';
                }
            }
        }
        size_t blen;
        int w = chain_width_uncached(f, buf);
        if (maxw > 0 && w > maxw) {
            size_t offs[1024];
            int ncp = 0;
            blen = strlen(buf);
            for (size_t pos = 0; pos < blen && ncp < 1023; ) {
                offs[ncp++] = pos++;
                while (pos < blen && (((unsigned char)buf[pos]) & 0xC0) == 0x80) pos++;
            }
            offs[ncp] = blen;
            int lo = 0, hi = ncp - 1, best = -1;
            while (lo <= hi) {
                int mid = lo + (hi - lo) / 2;
                char t[1040];
                size_t keep = offs[mid];
                if (keep > 1020) keep = 1020;
                memcpy(t, buf, keep);
                memcpy(t + keep, "...", 4);
                if (chain_width_uncached(f, t) <= maxw) { best = mid; lo = mid + 1; }
                else { hi = mid - 1; }
            }
            if (best > 0) {
                size_t keep = offs[best];
                if (keep > 1020) keep = 1020;
                memcpy(buf + keep, "...", 4);
            } else {
                snprintf(buf, sizeof(buf), "...");
            }
        }
        sf = render_chain(f, buf, c);
    }
    if (!sf) return NULL;

    TC *e = &g_tc[evict];
    if (e->t) SDL_DestroyTexture(e->t);
    free(e->s);
    memset(e, 0, sizeof(*e));

    e->t = SDL_CreateTextureFromSurface(ren, sf);
    e->w = sf->w;
    e->hgt = sf->h;
    SDL_FreeSurface(sf);
    if (!e->t) return NULL;
    e->s = strdup(s);
    if (!e->s) { SDL_DestroyTexture(e->t); e->t = NULL; return NULL; }
    e->h = h;
    e->font = fw;
    e->maxw = maxw;
    e->maxh = maxh;
    e->col = col;
    e->last_use = ++g_tc_clock;
    return e;
}

static void tint(const TC *e, BuColor col) {
    SDL_SetTextureColorMod(e->t, col.r, col.g, col.b);
}

int bu_draw_text(BuFontSlot slot, const char *utf8, int x, int y, int maxw,
                 BuTextAlign align, BuColor col) {
    SDL_Renderer *ren = bu_gfx_renderer();
    if (!ren || col.a == 0 || !utf8 || !*utf8) return 0;
    TC *e = text_get((int)slot, utf8, maxw, 0, bu_color_to_sdl(col));
    if (!e) return 0;
    int dx = x;
    if (align == BU_ALIGN_CENTER && maxw > 0) dx = x + (maxw - e->w) / 2;
    else if (align == BU_ALIGN_RIGHT && maxw > 0) dx = x + maxw - e->w;
    SDL_Rect d = { dx, y, e->w, e->hgt };
    tint(e, col);
    SDL_RenderCopy(ren, e->t, NULL, &d);
    return e->w;
}

int bu_draw_text_vcenter(BuFontSlot slot, const char *utf8, int x, int box_y, int box_h,
                         int maxw, BuTextAlign align, BuColor col) {
    int fh = bu_font_height(slot);
    int y = box_y + (box_h - fh) / 2;
    return bu_draw_text(slot, utf8, x, y, maxw, align, col);
}

int bu_draw_text_marquee(BuFontSlot slot, const char *utf8, int x, int y, int maxw,
                         BuColor col, uint32_t elapsed_ms) {
    SDL_Renderer *ren = bu_gfx_renderer();
    if (!ren || col.a == 0 || !utf8 || !*utf8) return 0;
    int tw = bu_text_width(slot, utf8);
    if (maxw <= 0 || tw <= maxw) return bu_draw_text(slot, utf8, x, y, maxw, BU_ALIGN_LEFT, col);

    TC *e = text_get((int)slot, utf8, 0, 0, bu_color_to_sdl(col));
    if (!e) return 0;
    int overflow = e->w - maxw;
    uint32_t pause_ms = 1200u;
    uint32_t scroll_ms = (uint32_t)((overflow * 1000) / 45);
    if (scroll_ms < 400u) scroll_ms = 400u;
    uint32_t cycle = pause_ms + scroll_ms + pause_ms + scroll_ms;
    uint32_t ph = elapsed_ms % cycle;
    int offset = 0;
    if (ph < pause_ms) offset = 0;
    else if (ph < pause_ms + scroll_ms) offset = (int)(((ph - pause_ms) * (uint32_t)overflow) / scroll_ms);
    else if (ph < pause_ms * 2u + scroll_ms) offset = overflow;
    else offset = overflow - (int)(((ph - pause_ms * 2u - scroll_ms) * (uint32_t)overflow) / scroll_ms);

    SDL_bool had_clip = SDL_RenderIsClipEnabled(ren);
    SDL_Rect old_clip = {0, 0, 0, 0};
    if (had_clip) SDL_RenderGetClipRect(ren, &old_clip);
    SDL_Rect clip = { x, y, maxw, e->hgt };
    SDL_RenderSetClipRect(ren, &clip);
    SDL_Rect d = { x - offset, y, e->w, e->hgt };
    tint(e, col);
    SDL_RenderCopy(ren, e->t, NULL, &d);
    SDL_RenderSetClipRect(ren, had_clip ? &old_clip : NULL);
    return maxw;
}

int bu_draw_text_wrap(BuFontSlot slot, const char *utf8, int x, int y, int maxw, int maxh,
                      BuTextAlign align, BuColor col) {
    SDL_Renderer *ren = bu_gfx_renderer();
    if (!ren || col.a == 0 || !utf8 || !*utf8) return 0;
    int fw = ((int)slot) | WRAP_FLAG | (((int)align & 3) << ALIGN_SHIFT);
    TC *e = text_get(fw, utf8, maxw, maxh, bu_color_to_sdl(col));
    if (!e) return 0;
    int dx = x;
    if (align == BU_ALIGN_CENTER && maxw > 0) dx = x + (maxw - e->w) / 2;
    else if (align == BU_ALIGN_RIGHT && maxw > 0) dx = x + maxw - e->w;
    SDL_Rect d = { dx, y, e->w, e->hgt };
    tint(e, col);
    SDL_RenderCopy(ren, e->t, NULL, &d);
    return e->hgt;
}

int bu_measure_text_wrap(BuFontSlot slot, const char *utf8, int maxw, int maxh) {
    int f = (int)slot;
    if (!ensure_font(f) || !utf8 || !*utf8) return 0;
    char sub[4096];
    utf8 = bu_text_subst(utf8, sub, sizeof(sub));
    int skip = 0, fh = 0;
    int nl = wrap_text_lines(f, utf8, maxw, maxh, NULL, &skip, &fh);
    if (nl <= 0) return 0;
    int total_h = (nl - 1) * skip + (fh > 0 ? fh : skip);
    if (maxh > 0 && total_h > maxh) total_h = maxh;
    return total_h > 0 ? total_h : 0;
}
