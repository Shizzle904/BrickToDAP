#define _GNU_SOURCE
#include <SDL.h>
#include <SDL_ttf.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include <glob.h>
#include "app_state.h"
#include "lyric_layout.h"
#include "brick_ui.h"
#include "skin.h"
#include "brick_ipc.h"

/* ============================ graphics state ============================ */
SDL_Color     WHITE  = { 255, 255, 255, 255 };
SDL_Color     GRAY   = { 170, 170, 182, 255 };
SDL_Color     DIM    = { 120, 120, 132, 255 };
SDL_Color     ACCENT = { 100, 210, 150, 255 };
TTF_Font     *fonts[NF];
static TTF_Font *fbf[NFB][NF];     /* fallback fonts (fonts/fb_*): Arabic, Hebrew, Thai, ... */
static int    nfb;
SDL_Window   *win;
SDL_Renderer *ren;
int           W = 1024, H = 768;
float         sc = 1.f;
float         gcol[3] = { 0, 220, 255 };
int           gtarget[3] = { 0, 220, 255 };
Uint32        g_marquee_next_ms = 0;
Theme         themes[64];
int           nthemes = 0, theme_cur = 0;

typedef struct { SDL_Texture *tex; int sz, n; } GlowSlot;
static GlowSlot glow_slots[2];
static int glow_next_slot = 0;

/* ---------- text cache (P2: 512-slot 8-way Hash LRU + 128-slot width cache) ---------- */
#define TCN     512
#define TC_WAYS 8
#define WCN     128
#define WC_WAYS 4
typedef struct { uint32_t h, col, last_use; int font, maxw, w, hgt; char *s; SDL_Texture *t; } TC;
typedef struct { uint32_t h, last_use; int font, w; char *s; } WC;
static TC tc[TCN];
static uint32_t tc_clock;
static WC wc[WCN];
static uint32_t wc_clock;

uint32_t fnv1a_str(const char *s) {
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) h = (h ^ *p) * 16777619u;
    return h;
}

void tc_clear(void) {
    for (int i = 0; i < TCN; i++) {
        if (tc[i].t) SDL_DestroyTexture(tc[i].t);
        free(tc[i].s);
        memset(&tc[i], 0, sizeof tc[i]);
    }
    tc_clock = 0;
    for (int i = 0; i < WCN; i++) {
        free(wc[i].s);
        memset(&wc[i], 0, sizeof wc[i]);
    }
    wc_clock = 0;
}

/* ---- per-character font fallback (SDL_ttf has none built in) ---- */
static int u8next(const char **pp) {
    const unsigned char *p = (const unsigned char *)*pp; int cp, n;
    if (p[0] < 0x80) { cp = p[0]; n = 1; }
    else if ((p[0] & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) { cp = ((p[0] & 0x1F) << 6) | (p[1] & 0x3F); n = 2; }
    else if ((p[0] & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) { cp = ((p[0] & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F); n = 3; }
    else if ((p[0] & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) { cp = ((p[0] & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F); n = 4; }
    else { cp = 0xFFFD; n = 1; }
    *pp += n;
    return cp;
}

static TTF_Font *font_for(int f, int cp) {
    if (cp <= 0x20 || cp > 0xFFFF || TTF_GlyphIsProvided(fonts[f], (Uint16)cp)) return fonts[f];
    for (int j = 0; j < nfb; j++) if (fbf[j][f] && TTF_GlyphIsProvided(fbf[j][f], (Uint16)cp)) return fbf[j][f];
    return fonts[f];
}

typedef struct { TTF_Font *ft; char s[640]; int len; } Run;
static Run runs_[24];

static int split_runs(int f, const char *s) {
    int n = 0;
    for (const char *p = s; *p; ) {
        const char *nx = p; int cp = u8next(&nx);
        TTF_Font *ft = font_for(f, cp);
        if (n == 0 || runs_[n - 1].ft != ft) {
            if (n == 24) break;
            runs_[n].ft = ft; runs_[n].len = 0; runs_[n].s[0] = 0; n++;
        }
        Run *r = &runs_[n - 1];
        int l = (int)(nx - p);
        if (r->len + l < (int)sizeof r->s - 1) { memcpy(r->s + r->len, p, (size_t)l); r->len += l; r->s[r->len] = 0; }
        p = nx;
    }
    return n;
}

static int chain_width_raw(int f, const char *s) {
    if (f < 0 || f >= NF || !fonts[f] || !s || !*s) return 0;
    int total = 0, n = split_runs(f, s);
    for (int i = 0; i < n; i++) { int w = 0; TTF_SizeUTF8(runs_[i].ft, runs_[i].s, &w, NULL); total += w; }
    return total;
}

int chain_width(int f, const char *s) {
    if (f < 0 || f >= NF || !fonts[f] || !s || !*s) return 0;
    uint32_t h = fnv1a_str(s) ^ (uint32_t)(f * 2654435761u);
    int base = (int)((h ^ (h >> 7)) & (WCN - 1)) & ~(WC_WAYS - 1);
    int evict = base;
    uint32_t oldest = 0xFFFFFFFFu;
    for (int k = 0; k < WC_WAYS; k++) {
        int i = base + k;
        if (wc[i].s && wc[i].h == h && wc[i].font == f && !strcmp(wc[i].s, s)) {
            wc[i].last_use = ++wc_clock;
            return wc[i].w;
        }
        if (!wc[i].s) { evict = i; oldest = 0; }
        else if (wc[i].last_use < oldest) { oldest = wc[i].last_use; evict = i; }
    }
    int w = chain_width_raw(f, s);
    WC *e = &wc[evict];
    free(e->s);
    e->s = strdup(s);
    if (e->s) { e->h = h; e->font = f; e->w = w; e->last_use = ++wc_clock; }
    return w;
}

static SDL_Surface *render_chain(int f, const char *s, SDL_Color c) {
    int n = split_runs(f, s);
    if (n == 0) return NULL;
    if (n == 1) return TTF_RenderUTF8_Blended(runs_[0].ft, runs_[0].s, c);
    SDL_Surface *part[24];
    int w = 0, h = TTF_FontHeight(fonts[f]), asc = TTF_FontAscent(fonts[f]);
    TTF_Font *fts[24];
    for (int i = 0; i < n; i++) {
        fts[i] = runs_[i].ft;
        part[i] = TTF_RenderUTF8_Blended(runs_[i].ft, runs_[i].s, c);
        if (part[i]) { w += part[i]->w; if (part[i]->h > h) h = part[i]->h; }
    }
    SDL_Surface *out = SDL_CreateRGBSurfaceWithFormat(0, w > 0 ? w : 1, h, 32, SDL_PIXELFORMAT_ARGB8888);
    if (out) {
        SDL_FillRect(out, NULL, 0);
        int x = 0;
        for (int i = 0; i < n; i++) {
            if (!part[i]) continue;
            int dy = asc - TTF_FontAscent(fts[i]); if (dy < 0) dy = 0;
            SDL_Rect d = { x, dy, 0, 0 };
            SDL_SetSurfaceBlendMode(part[i], SDL_BLENDMODE_NONE);
            SDL_BlitSurface(part[i], NULL, out, &d);
            x += part[i]->w;
        }
    }
    for (int i = 0; i < n; i++) if (part[i]) SDL_FreeSurface(part[i]);
    return out;
}

/* Word-wrap (breaks inside long words, e.g. CJK) into one surface; max 8 lines.
   Uses TTF_GlyphMetrics stepping to avoid O(L^2) full-line re-measurement. */
static SDL_Surface *render_wrapped(int f, const char *s, int maxw, SDL_Color c) {
    enum { MAXL = 8 };
    static char line[MAXL][400];
    char cur[400]; int nl = 0, cl = 0, lastsp = -1, est_w = 0;
    int fh = TTF_FontHeight(fonts[f]);
    if (fh <= 0) fh = 24;
    cur[0] = 0;
    const char *p = s;
    while (*p && nl < MAXL) {
        const char *nx = p; int cp = u8next(&nx), n = (int)(nx - p);
        if (cp == '\r') { p = nx; continue; }
        if (cp == '\n') { memcpy(line[nl++], cur, (size_t)cl + 1); cl = 0; cur[0] = 0; lastsp = -1; est_w = 0; p = nx; continue; }
        if (cl + n >= (int)sizeof cur - 1) { memcpy(line[nl++], cur, (size_t)cl + 1); cl = 0; cur[0] = 0; lastsp = -1; est_w = 0; if (nl >= MAXL) break; }
        memcpy(cur + cl, p, (size_t)n); cl += n; cur[cl] = 0;
        if (cp == ' ') lastsp = cl - 1;
        int adv = 0;
        TTF_Font *gft = font_for(f, cp);
        if (cp <= 0xFFFF && gft && TTF_GlyphMetrics(gft, (Uint16)cp, NULL, NULL, NULL, NULL, &adv) == 0 && adv > 0) est_w += adv;
        else est_w += fh;
        if (cl > n && est_w > maxw) {
            int real_w = chain_width_raw(f, cur);
            if (real_w <= maxw) {
                est_w = real_w;
            } else {
                if (lastsp > 0) {
                    memcpy(line[nl], cur, (size_t)lastsp); line[nl][lastsp] = 0; nl++;
                    int rem = cl - (lastsp + 1);
                    memmove(cur, cur + lastsp + 1, (size_t)rem + 1); cl = rem;
                } else {
                    memcpy(line[nl], cur, (size_t)(cl - n)); line[nl][cl - n] = 0; nl++;
                    memcpy(cur, p, (size_t)n); cur[n] = 0; cl = n;
                }
                lastsp = -1;
                est_w = cl > 0 ? chain_width_raw(f, cur) : 0;
            }
        }
        p = nx;
    }
    if (cl > 0 && nl < MAXL) memcpy(line[nl++], cur, (size_t)cl + 1);
    if (nl == 0) return NULL;
    SDL_Surface *ls[MAXL]; int w = 1, skip = TTF_FontLineSkip(fonts[f]);
    for (int i = 0; i < nl; i++) { ls[i] = render_chain(f, line[i], c); if (ls[i] && ls[i]->w > w) w = ls[i]->w; }
    SDL_Surface *out = SDL_CreateRGBSurfaceWithFormat(0, w, skip * nl, 32, SDL_PIXELFORMAT_ARGB8888);
    if (out) {
        SDL_FillRect(out, NULL, 0);
        for (int i = 0; i < nl; i++) if (ls[i]) {
            SDL_SetSurfaceBlendMode(ls[i], SDL_BLENDMODE_NONE);
            SDL_Rect d = { 0, i * skip, 0, 0 };
            SDL_BlitSurface(ls[i], NULL, out, &d);
        }
    }
    for (int i = 0; i < nl; i++) if (ls[i]) SDL_FreeSurface(ls[i]);
    return out;
}

#define WRAP 0x100
static TC *text_get(int fw, const char *s, int maxw, SDL_Color c) {
    int wrap = fw & WRAP, f = fw & 0xff;
    if (!ren || f < 0 || f >= NF || !fonts[f] || !s || !*s) return NULL;
    uint32_t col = ((uint32_t)c.a << 24) | ((uint32_t)c.r << 16) | ((uint32_t)c.g << 8) | c.b;
    uint32_t h = fnv1a_str(s) ^ (uint32_t)(fw * 131 + maxw * 7) ^ col;
    int base = (int)((h ^ (h >> 9)) & (TCN - 1)) & ~(TC_WAYS - 1);
    int evict = base;
    uint32_t oldest = 0xFFFFFFFFu;
    for (int k = 0; k < TC_WAYS; k++) {
        int i = base + k;
        if (tc[i].t && tc[i].h == h && tc[i].font == fw && tc[i].maxw == maxw && tc[i].col == col && !strcmp(tc[i].s, s)) {
            tc[i].last_use = ++tc_clock;
            return &tc[i];
        }
        if (!tc[i].t) { evict = i; oldest = 0; }
        else if (tc[i].last_use < oldest) { oldest = tc[i].last_use; evict = i; }
    }
    SDL_Surface *sf = NULL;
    if (wrap) {
        sf = render_wrapped(f, s, maxw, c);
    } else {
        char buf[640];
        snprintf(buf, sizeof buf, "%s", s);
        if (maxw > 0 && chain_width(f, buf) > maxw) {
            size_t offs[640];
            int ncp = 0;
            size_t blen = strlen(buf);
            for (size_t pos = 0; pos < blen && ncp < 639; ) {
                offs[ncp++] = pos;
                pos++;
                while (pos < blen && (((unsigned char)buf[pos]) & 0xC0) == 0x80) pos++;
            }
            offs[ncp] = blen;
            int lo = 0, hi = ncp - 1, best = -1;
            while (lo <= hi) {
                int mid = lo + (hi - lo) / 2;
                char t[656];
                size_t keep = offs[mid];
                if (keep > 635) keep = 635;
                memcpy(t, buf, keep);
                memcpy(t + keep, "\xE2\x80\xA6", 4);
                if (chain_width_raw(f, t) <= maxw) { best = mid; lo = mid + 1; }
                else hi = mid - 1;
            }
            if (best > 0) {
                size_t keep = offs[best];
                if (keep > 635) keep = 635;
                memcpy(buf + keep, "\xE2\x80\xA6", 4);
            } else {
                snprintf(buf, sizeof buf, "\xE2\x80\xA6");
            }
        }
        sf = render_chain(f, buf, c);
    }
    if (!sf) return NULL;
    TC *e = &tc[evict];
    if (e->t) SDL_DestroyTexture(e->t);
    free(e->s);
    memset(e, 0, sizeof *e);
    e->t = SDL_CreateTextureFromSurface(ren, sf);
    e->w = sf->w; e->hgt = sf->h;
    SDL_FreeSurface(sf);
    if (!e->t) return NULL;
    e->s = strdup(s);
    if (!e->s) { SDL_DestroyTexture(e->t); e->t = NULL; return NULL; }
    e->h = h; e->col = col; e->font = fw; e->maxw = maxw; e->last_use = ++tc_clock;
    return e;
}

/* align: 0 left, 1 center, 2 right (x is the anchor) */
int draw_text(int f, const char *s, int x, int y, int maxw, int align, SDL_Color c) {
    TC *t = text_get(f, s, maxw, c);
    if (!t) return 0;
    SDL_Rect d = { x, y, t->w, t->hgt };
    if (align == 1) d.x = x - t->w / 2; else if (align == 2) d.x = x - t->w;
    SDL_RenderCopy(ren, t->t, NULL, &d);
    return t->w;
}

int draw_text_a(int f, const char *s, int x, int y, int maxw, int align, SDL_Color c, int alpha) {
    if (alpha <= 0) return 0;
    if (alpha >= 255) return draw_text(f, s, x, y, maxw, align, c);
    TC *t = text_get(f, s, maxw, c);
    if (!t) return 0;
    SDL_Rect d = { x, y, t->w, t->hgt };
    if (align == 1) d.x = x - t->w / 2; else if (align == 2) d.x = x - t->w;
    SDL_SetTextureAlphaMod(t->t, (Uint8)alpha);
    SDL_RenderCopy(ren, t->t, NULL, &d);
    SDL_SetTextureAlphaMod(t->t, 255);
    return t->w;
}

int draw_text_vcenter(int f, const char *s, int x, int box_y, int box_h, int maxw, int align, SDL_Color c) {
    int fh = (f >= 0 && f < NF && fonts[f]) ? TTF_FontHeight(fonts[f]) : S(24);
    int y = box_y + (box_h - fh) / 2;
    return draw_text(f, s, x, y, maxw, align, c);
}

int draw_text_vcenter_a(int f, const char *s, int x, int box_y, int box_h, int maxw, int align, SDL_Color c, int alpha) {
    int fh = (f >= 0 && f < NF && fonts[f]) ? TTF_FontHeight(fonts[f]) : S(24);
    int y = box_y + (box_h - fh) / 2;
    return draw_text_a(f, s, x, y, maxw, align, c, alpha);
}

/* V3/P2: Selected-item & long-lyric smooth marquee (0.8s hold, 36px/s scroll, clipped, zero idle 30fps burn) */
#define MARQUEE_SLOTS 8
typedef struct { uint32_t key; Uint32 t0; uint32_t last_frame; } MarqueeSlot;
static MarqueeSlot g_mq_slots[MARQUEE_SLOTS];

static void marquee_schedule(Uint32 target_ms) {
    if (g_marquee_next_ms == 0 || (int32_t)(target_ms - g_marquee_next_ms) < 0) {
        g_marquee_next_ms = target_ms;
    }
}

int draw_text_marquee_box(int f, const char *s, int x, int y, int w, int align, SDL_Color c) {
    if (!ren || !s || !*s || w <= 0) return 0;
    if (platform_is_dim_mode()) {
        int anchor = (align == 1) ? x + w / 2 : (align == 2 ? x + w : x);
        draw_text_a(f, s, anchor, y, w, align, (SDL_Color){ c.r, c.g, c.b, 255 }, c.a);
        return 0;
    }
    SDL_Color o = c; o.a = 255;
    TC *t = text_get(f, s, 0, o);
    if (!t) return 0;
    if (t->w <= w) {
        SDL_Rect d = { x, y, t->w, t->hgt };
        if (align == 1) d.x = x + (w - t->w) / 2;
        else if (align == 2) d.x = x + (w - t->w);
        if (c.a < 255) SDL_SetTextureAlphaMod(t->t, (Uint8)c.a);
        SDL_RenderCopy(ren, t->t, NULL, &d);
        if (c.a < 255) SDL_SetTextureAlphaMod(t->t, 255);
        return 0;
    }
    uint32_t k = fnv1a_str(s) ^ (uint32_t)(f * 131 + w * 17 + x * 7 + y * 3);
    Uint32 now = SDL_GetTicks();
    int slot = -1, oldest = 0;
    for (int i = 0; i < MARQUEE_SLOTS; i++) {
        if (g_mq_slots[i].key == k) { slot = i; break; }
        if (g_mq_slots[i].last_frame < g_mq_slots[oldest].last_frame) oldest = i;
    }
    if (slot < 0) {
        slot = oldest;
        g_mq_slots[slot].key = k;
        g_mq_slots[slot].t0 = now;
    }
    g_mq_slots[slot].last_frame = frame_no;
    Uint32 elapsed = now - g_mq_slots[slot].t0;
    int overflow = t->w - w + S(16);
    Uint32 pause_start = 800u, pause_end = 1000u;
    int spd = S(36); if (spd < 18) spd = 18;
    Uint32 scroll_ms = (Uint32)((overflow * 1000) / spd);
    if (scroll_ms < 400u) scroll_ms = 400u;
    Uint32 cycle = pause_start + scroll_ms + pause_end;
    Uint32 phase = elapsed % cycle;
    int offset = 0;
    if (phase < pause_start) {
        offset = 0;
        marquee_schedule(now + (pause_start - phase));
    } else if (phase < pause_start + scroll_ms) {
        Uint32 p = phase - pause_start;
        offset = (int)((Uint64)overflow * p / scroll_ms);
        marquee_schedule(now + 33u);
    } else {
        offset = overflow;
        marquee_schedule(now + (cycle - phase));
    }
    SDL_bool had_clip = SDL_RenderIsClipEnabled(ren);
    SDL_Rect prev_clip;
    if (had_clip) SDL_RenderGetClipRect(ren, &prev_clip);
    SDL_Rect clip = { x, y, w, t->hgt + 2 };
    if (had_clip) {
        SDL_Rect inter;
        if (SDL_IntersectRect(&prev_clip, &clip, &inter)) SDL_RenderSetClipRect(ren, &inter);
        else { SDL_RenderSetClipRect(ren, &prev_clip); return 1; }
    } else {
        SDL_RenderSetClipRect(ren, &clip);
    }
    SDL_Rect d = { x - offset, y, t->w, t->hgt };
    if (c.a < 255) SDL_SetTextureAlphaMod(t->t, (Uint8)c.a);
    SDL_RenderCopy(ren, t->t, NULL, &d);
    if (c.a < 255) SDL_SetTextureAlphaMod(t->t, 255);
    SDL_RenderSetClipRect(ren, had_clip ? &prev_clip : NULL);
    return 1;
}

int draw_text_marquee(int f, const char *s, int x, int y, int maxw, SDL_Color c) {
    return draw_text_marquee_box(f, s, x, y, maxw, 0, c);
}

int draw_text_wrap(int f, const char *s, int x, int y, int w, int maxh, SDL_Color c) {
    TC *t = text_get(f | WRAP, s, w, c);
    if (!t) return 0;
    int h = t->hgt > maxh ? maxh : t->hgt, sw = t->w > w ? w : t->w;
    SDL_Rect src = { 0, 0, sw, h }, d = { x, y, sw, h };
    SDL_RenderCopy(ren, t->t, &src, &d);
    return h;
}

static int lyric_width(void *ctx, const char *s) { return chain_width(*(const int *)ctx, s); }

int text_line_count(int f, const char *s, int w, int max_lines) {
    return lyric_line_count(s, w, max_lines, lyric_width, &f);
}

int draw_text_lines(int f, const char *s, int x, int y, int w, int max_lines, int align, SDL_Color c) {
    if (!s || !s[0]) return 0;
    int lh = (f >= 0 && f < NF && fonts[f]) ? TTF_FontHeight(fonts[f]) : S(24);
    int anchor = align == 1 ? x + w / 2 : x, used = 0;
    SDL_Color o = c; o.a = 255;
    char line[256];
    for (int ln = 0; ln < max_lines && *s; ln++) {
        const char *text = s, *rest = s + strlen(s);
        if (ln < max_lines - 1) { lyric_split(s, w, lyric_width, &f, line, sizeof(line), &rest); text = line; }
        draw_text_a(f, text, anchor, y + used, w, align, o, c.a);
        used += lh;
        s = rest;
    }
    return used;
}

int draw_text_lines_marquee(int f, const char *s, int x, int y, int w, int max_lines, int align, SDL_Color c) {
    if (!s || !s[0] || max_lines <= 0) return 0;
    int lh = (f >= 0 && f < NF && fonts[f]) ? TTF_FontHeight(fonts[f]) : S(24);
    int anchor = align == 1 ? x + w / 2 : x, used = 0;
    SDL_Color o = c; o.a = 255;
    char line[256];
    for (int ln = 0; ln < max_lines && *s; ln++) {
        const char *rest = s + strlen(s);
        if (ln < max_lines - 1) {
            lyric_split(s, w, lyric_width, &f, line, sizeof(line), &rest);
            draw_text_a(f, line, anchor, y + used, w, align, o, c.a);
        } else {
            draw_text_marquee_box(f, s, x, y + used, w, align, c);
        }
        used += lh;
        s = rest;
    }
    return used;
}

/* ---------- primitives (P1: 9-Slice SDF anti-aliased rounded textures) ---------- */
static SDL_Texture *get_round_fill_tex(void);

void fill(int x, int y, int w, int h, int r, int g, int b, int a) {
    if (!ren || w <= 0 || h <= 0) return;
    SDL_SetRenderDrawColor(ren, r, g, b, a);
    SDL_Rect d = { x, y, w, h };
    SDL_RenderFillRect(ren, &d);
}

void circle_a(int cx, int cy, int r, int cr, int cg, int cb, int ca) {
    if (!ren || r <= 0 || ca <= 0) return;
    if (ca > 255) ca = 255;
    SDL_Texture *tex = get_round_fill_tex();
    if (tex) {
        SDL_SetTextureColorMod(tex, (Uint8)cr, (Uint8)cg, (Uint8)cb);
        SDL_SetTextureAlphaMod(tex, (Uint8)ca);
        SDL_Rect d = { cx - r, cy - r, r * 2, r * 2 };
        SDL_RenderCopy(ren, tex, NULL, &d);
        return;
    }
    SDL_SetRenderDrawColor(ren, cr, cg, cb, ca);
    for (int dy = -r; dy <= r; dy++) {
        int dx = (int)sqrtf((float)(r * r - dy * dy));
        SDL_RenderDrawLine(ren, cx - dx, cy + dy, cx + dx, cy + dy);
    }
}

void circle(int cx, int cy, int r, int cr, int cg, int cb) {
    circle_a(cx, cy, r, cr, cg, cb, 255);
}

void tri_a(int cx, int cy, int h, int dir, int r, int g, int b, int a) {
    if (!ren || h <= 0 || a <= 0) return;
    if (a > 255) a = 255;
    SDL_SetRenderDrawColor(ren, r, g, b, a);
    for (int i = 0; i < h; i++) {
        float f = 1.f - fabsf((i - h / 2.f) / (h / 2.f));
        int len = (int)(f * h * 0.9f);
        int y = cy - h / 2 + i;
        int x0 = cx - (int)(h * 0.35f) * dir;
        SDL_RenderDrawLine(ren, x0, y, x0 + len * dir, y);
    }
}

void tri(int cx, int cy, int h, int dir, int r, int g, int b) {
    tri_a(cx, cy, h, dir, r, g, b, 255);
}

/* ---------- 9-slice SDF rounded texture cache ---------- */
#define R_FILL_RAD 32
#define R_OUTLINE_CACHE_N 24
#define R_GLOW_CACHE_N 12
typedef struct { int r, t; SDL_Texture *tex; } RoundOutlineSlot;
typedef struct { int r, sp; SDL_Texture *tex; } RoundGlowSlot;
static SDL_Texture *g_round_fill_tex = NULL;
static RoundOutlineSlot g_round_outlines[R_OUTLINE_CACHE_N];
static int g_round_outline_next = 0;
static RoundGlowSlot g_round_glows[R_GLOW_CACHE_N];
static int g_round_glow_next = 0;

static void round_cache_clear(void) {
    if (g_round_fill_tex) { SDL_DestroyTexture(g_round_fill_tex); g_round_fill_tex = NULL; }
    for (int i = 0; i < R_OUTLINE_CACHE_N; i++) {
        if (g_round_outlines[i].tex) { SDL_DestroyTexture(g_round_outlines[i].tex); g_round_outlines[i].tex = NULL; }
        g_round_outlines[i].r = 0; g_round_outlines[i].t = 0;
    }
    g_round_outline_next = 0;
    for (int i = 0; i < R_GLOW_CACHE_N; i++) {
        if (g_round_glows[i].tex) { SDL_DestroyTexture(g_round_glows[i].tex); g_round_glows[i].tex = NULL; }
        g_round_glows[i].r = 0; g_round_glows[i].sp = 0;
    }
    g_round_glow_next = 0;
}

static SDL_Texture *get_round_fill_tex(void) {
    if (g_round_fill_tex || !ren) return g_round_fill_tex;
    const int sz = R_FILL_RAD * 2;
    uint8_t *px = malloc((size_t)sz * (size_t)sz * 4);
    if (!px) return NULL;
    float r = (float)R_FILL_RAD;
    for (int y = 0; y < sz; y++) {
        float dy = (float)y + 0.5f - r;
        for (int x = 0; x < sz; x++) {
            float dx = (float)x + 0.5f - r;
            float d = sqrtf(dx * dx + dy * dy) - (r - 0.5f);
            float a = (d <= -0.5f) ? 1.f : (d >= 0.5f) ? 0.f : (0.5f - d);
            uint8_t *o = px + ((size_t)y * (size_t)sz + (size_t)x) * 4;
            o[0] = 255; o[1] = 255; o[2] = 255; o[3] = (uint8_t)(a * 255.f + 0.5f);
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
    if (!ren || r <= 0 || t <= 0) return NULL;
    if (r > 48) r = 48;
    for (int i = 0; i < R_OUTLINE_CACHE_N; i++)
        if (g_round_outlines[i].tex && g_round_outlines[i].r == r && g_round_outlines[i].t == t)
            return g_round_outlines[i].tex;
    int sz = r * 2;
    uint8_t *px = malloc((size_t)sz * (size_t)sz * 4);
    if (!px) return NULL;
    float fr = (float)r, inner = fr - (float)t;
    for (int y = 0; y < sz; y++) {
        float dy = (float)y + 0.5f - fr;
        for (int x = 0; x < sz; x++) {
            float dx = (float)x + 0.5f - fr;
            float d = sqrtf(dx * dx + dy * dy);
            float a_out = (d <= fr - 0.5f) ? 1.f : (d >= fr + 0.5f) ? 0.f : (fr + 0.5f - d);
            float a_in = (inner <= 0.f) ? 1.f : (d >= inner + 0.5f) ? 1.f : (d <= inner - 0.5f) ? 0.f : (d - (inner - 0.5f));
            float a = a_out * a_in;
            uint8_t *o = px + ((size_t)y * (size_t)sz + (size_t)x) * 4;
            o[0] = 255; o[1] = 255; o[2] = 255; o[3] = (uint8_t)(a * 255.f + 0.5f);
        }
    }
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, sz, sz);
    if (tex) {
        SDL_UpdateTexture(tex, NULL, px, sz * 4);
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        RoundOutlineSlot *slot = &g_round_outlines[g_round_outline_next];
        g_round_outline_next = (g_round_outline_next + 1) % R_OUTLINE_CACHE_N;
        if (slot->tex) SDL_DestroyTexture(slot->tex);
        slot->r = r; slot->t = t; slot->tex = tex;
    }
    free(px);
    return tex;
}

static SDL_Texture *get_round_glow_tex(int r, int spread) {
    if (!ren || spread <= 0) return NULL;
    if (r < 2) r = 2;
    if (r > 48) r = 48;
    if (spread > 48) spread = 48;
    for (int i = 0; i < R_GLOW_CACHE_N; i++)
        if (g_round_glows[i].tex && g_round_glows[i].r == r && g_round_glows[i].sp == spread)
            return g_round_glows[i].tex;
    int q = r + spread, sz = q * 2;
    uint8_t *px = malloc((size_t)sz * (size_t)sz * 4);
    if (!px) return NULL;
    float fq = (float)q, fr = (float)r, fsp = (float)spread;
    for (int y = 0; y < sz; y++) {
        float dy = (float)y + 0.5f - fq;
        for (int x = 0; x < sz; x++) {
            float dx = (float)x + 0.5f - fq;
            float d = sqrtf(dx * dx + dy * dy);
            float a = 0.f;
            if (d >= fr) {
                float t = (d - fr) / fsp;
                if (t < 1.f) { float inv = 1.f - t; a = inv * inv * (0.45f + 0.55f * inv); }
            } else if (d >= fr - 2.f) {
                a = 0.65f * (1.f - (fr - d) / 2.f);
            }
            if (a < 0.f) a = 0.f; else if (a > 1.f) a = 1.f;
            uint8_t *o = px + ((size_t)y * (size_t)sz + (size_t)x) * 4;
            o[0] = 255; o[1] = 255; o[2] = 255; o[3] = (uint8_t)(a * 255.f + 0.5f);
        }
    }
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, sz, sz);
    if (tex) {
        SDL_UpdateTexture(tex, NULL, px, sz * 4);
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_ADD);
        RoundGlowSlot *slot = &g_round_glows[g_round_glow_next];
        g_round_glow_next = (g_round_glow_next + 1) % R_GLOW_CACHE_N;
        if (slot->tex) SDL_DestroyTexture(slot->tex);
        slot->r = r; slot->sp = spread; slot->tex = tex;
    }
    free(px);
    return tex;
}

void draw_round_glow(int x, int y, int w, int h, int r, int spread, int cr, int cg, int cb, int ca) {
    if (!ren || w <= 0 || h <= 0 || spread <= 0 || ca <= 0) return;
    if (r < 2) r = 2;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r > 48) r = 48;
    if (spread > 48) spread = 48;
    SDL_Texture *tex = get_round_glow_tex(r, spread);
    if (!tex) return;
    int q = r + spread;
    SDL_SetTextureColorMod(tex, (Uint8)cr, (Uint8)cg, (Uint8)cb);
    SDL_SetTextureAlphaMod(tex, (Uint8)ca);
    SDL_Rect src_tl = { 0, 0, q, q }, dst_tl = { x - spread, y - spread, q, q };
    SDL_Rect src_tr = { q, 0, q, q }, dst_tr = { x + w - r,  y - spread, q, q };
    SDL_Rect src_bl = { 0, q, q, q }, dst_bl = { x - spread, y + h - r,  q, q };
    SDL_Rect src_br = { q, q, q, q }, dst_br = { x + w - r,  y + h - r,  q, q };
    SDL_RenderCopy(ren, tex, &src_tl, &dst_tl);
    SDL_RenderCopy(ren, tex, &src_tr, &dst_tr);
    SDL_RenderCopy(ren, tex, &src_bl, &dst_bl);
    SDL_RenderCopy(ren, tex, &src_br, &dst_br);
    if (w > 2 * r) {
        SDL_Rect st = { q - 1, 0, 2, q }, dt = { x + r, y - spread, w - 2 * r, q };
        SDL_Rect sb = { q - 1, q, 2, q }, db = { x + r, y + h - r,  w - 2 * r, q };
        SDL_RenderCopy(ren, tex, &st, &dt);
        SDL_RenderCopy(ren, tex, &sb, &db);
    }
    if (h > 2 * r) {
        SDL_Rect sl = { 0, q - 1, q, 2 }, dl = { x - spread, y + r, q, h - 2 * r };
        SDL_Rect sr = { q, q - 1, q, 2 }, dr = { x + w - r,  y + r, q, h - 2 * r };
        SDL_RenderCopy(ren, tex, &sl, &dl);
        SDL_RenderCopy(ren, tex, &sr, &dr);
    }
}

static void round_gfx_prewarm(void) {
    get_round_fill_tex();
    get_round_outline_tex(S(10), 2);
    get_round_outline_tex(S(12), 2);
    get_round_outline_tex(S(16), 2);
    get_round_glow_tex(S(12), S(10));
}

void fill_round(int x, int y, int w, int h, int r, int cr, int cg, int cb, int ca) {
    if (!ren || w <= 0 || h <= 0 || ca <= 0) return;
    if (r <= 0) { fill(x, y, w, h, cr, cg, cb, ca); return; }
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    SDL_Texture *tex = get_round_fill_tex();
    if (tex) {
        SDL_SetTextureColorMod(tex, (Uint8)cr, (Uint8)cg, (Uint8)cb);
        SDL_SetTextureAlphaMod(tex, (Uint8)ca);
        SDL_Rect src_tl = { 0, 0, R_FILL_RAD, R_FILL_RAD };
        SDL_Rect src_tr = { R_FILL_RAD, 0, R_FILL_RAD, R_FILL_RAD };
        SDL_Rect src_bl = { 0, R_FILL_RAD, R_FILL_RAD, R_FILL_RAD };
        SDL_Rect src_br = { R_FILL_RAD, R_FILL_RAD, R_FILL_RAD, R_FILL_RAD };
        SDL_Rect dst_tl = { x, y, r, r };
        SDL_Rect dst_tr = { x + w - r, y, r, r };
        SDL_Rect dst_bl = { x, y + h - r, r, r };
        SDL_Rect dst_br = { x + w - r, y + h - r, r, r };
        SDL_RenderCopy(ren, tex, &src_tl, &dst_tl);
        SDL_RenderCopy(ren, tex, &src_tr, &dst_tr);
        SDL_RenderCopy(ren, tex, &src_bl, &dst_bl);
        SDL_RenderCopy(ren, tex, &src_br, &dst_br);
        SDL_Rect rects[3]; int nr = 0;
        if (w > 2 * r) {
            rects[nr++] = (SDL_Rect){ x + r, y, w - 2 * r, r };
            rects[nr++] = (SDL_Rect){ x + r, y + h - r, w - 2 * r, r };
        }
        if (h > 2 * r) rects[nr++] = (SDL_Rect){ x, y + r, w, h - 2 * r };
        if (nr > 0) { SDL_SetRenderDrawColor(ren, cr, cg, cb, ca); SDL_RenderFillRects(ren, rects, nr); }
        return;
    }
    SDL_SetRenderDrawColor(ren, cr, cg, cb, ca);
    for (int i = 0; i < h; i++) {
        float off = i < r ? r - i - 0.5f : (i >= h - r ? i - (h - r) + 0.5f : 0.f);
        int inset = off > 0 ? r - (int)sqrtf((float)(r * r) - off * off) : 0;
        SDL_RenderDrawLine(ren, x + inset, y + i, x + w - 1 - inset, y + i);
    }
}

void draw_round_outline(int x, int y, int w, int h, int r, int thick, int cr, int cg, int cb, int ca) {
    if (!ren || w <= 0 || h <= 0 || thick <= 0 || ca <= 0) return;
    if (r <= 0) {
        SDL_SetRenderDrawColor(ren, cr, cg, cb, ca);
        SDL_Rect rects[4] = {
            { x, y, w, thick }, { x, y + h - thick, w, thick },
            { x, y + thick, thick, h - 2 * thick }, { x + w - thick, y + thick, thick, h - 2 * thick }
        };
        SDL_RenderFillRects(ren, rects, 4);
        return;
    }
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r > 48) r = 48;
    if (thick * 2 >= w || thick * 2 >= h) { fill_round(x, y, w, h, r, cr, cg, cb, ca); return; }
    SDL_Texture *tex = get_round_outline_tex(r, thick);
    if (!tex) return;
    SDL_SetTextureColorMod(tex, (Uint8)cr, (Uint8)cg, (Uint8)cb);
    SDL_SetTextureAlphaMod(tex, (Uint8)ca);
    SDL_Rect src_tl = { 0, 0, r, r }, src_tr = { r, 0, r, r }, src_bl = { 0, r, r, r }, src_br = { r, r, r, r };
    SDL_Rect dst_tl = { x, y, r, r }, dst_tr = { x + w - r, y, r, r }, dst_bl = { x, y + h - r, r, r }, dst_br = { x + w - r, y + h - r, r, r };
    SDL_RenderCopy(ren, tex, &src_tl, &dst_tl);
    SDL_RenderCopy(ren, tex, &src_tr, &dst_tr);
    SDL_RenderCopy(ren, tex, &src_bl, &dst_bl);
    SDL_RenderCopy(ren, tex, &src_br, &dst_br);
    SDL_Rect rects[4]; int nr = 0;
    if (w > 2 * r) {
        rects[nr++] = (SDL_Rect){ x + r, y, w - 2 * r, thick };
        rects[nr++] = (SDL_Rect){ x + r, y + h - thick, w - 2 * r, thick };
    }
    if (h > 2 * r) {
        rects[nr++] = (SDL_Rect){ x, y + r, thick, h - 2 * r };
        rects[nr++] = (SDL_Rect){ x + w - thick, y + r, thick, h - 2 * r };
    }
    if (nr > 0) { SDL_SetRenderDrawColor(ren, cr, cg, cb, ca); SDL_RenderFillRects(ren, rects, nr); }
}

void draw_placeholder(int x, int y, int sz, int big) {
    fill_round(x, y, sz, sz, big ? S(16) : sz * 12 / 100, 44, 44, 54, 255);
    TC *t = text_get(big ? F_NOTE : F_L, "\xE2\x99\xAA", 0, DIM);
    if (t) { SDL_Rect d = { x + (sz - t->w) / 2, y + (sz - t->hgt) / 2, t->w, t->hgt }; SDL_RenderCopy(ren, t->t, NULL, &d); }
}

void fmt_time(double s, char *o) {
    if (s < 0.0) s = 0.0;
    int t = (int)s;
    snprintf(o, 16, "%d:%02d", t / 60, t % 60);
}

/* ---------- neon glow (color follows the highlighted album's art) ---------- */
void glow_target(uint32_t c) {
    gtarget[0] = (c >> 16) & 255;
    gtarget[1] = (c >> 8) & 255;
    gtarget[2] = c & 255;
}

void glow_step(void) {
    for (int i = 0; i < 3; i++) {
        float d = gtarget[i] - gcol[i];
        if (fabsf(d) > 1.5f) { gcol[i] += d * 0.3f; anim = 1; } else gcol[i] = (float)gtarget[i];
    }
}

int grad_on(void) {
    return theme_cur > 0 && themes[theme_cur].has_c2;
}

void grad_rgb(float t, int *r, int *g, int *b) {
    *r = (int)gcol[0]; *g = (int)gcol[1]; *b = (int)gcol[2];
    if (!grad_on()) return;
    if (t < 0.f) t = 0.f; else if (t > 1.f) t = 1.f;
    uint32_t c = themes[theme_cur].color2;
    *r += (int)((((c >> 16) & 255) - *r) * t);
    *g += (int)((((c >> 8) & 255) - *g) * t);
    *b += (int)(((c & 255) - *b) * t);
}

void glow_round(int x, int y, int w, int h, int r) {
    int cr, cg, cb;
    grad_rgb(0.5f, &cr, &cg, &cb);
    if (cr + cg + cb < 60) { cr = ACCENT.r; cg = ACCENT.g; cb = ACCENT.b; }
    draw_round_glow(x, y, w, h, r, S(10), cr, cg, cb, 150);
    draw_round_outline(x - 1, y - 1, w + 2, h + 2, r + 1, 2, cr, cg, cb, 240);
    draw_round_outline(x, y, w, h, r, 1, (cr + 255) / 2, (cg + 255) / 2, (cb + 255) / 2, 220);
}

void glow_rect(int x, int y, int w, int h) {
    glow_round(x, y, w, h, S(12));
}

/* Thick rounded glow for the grid selection: 2-slot cache (Browse Grid + Search) to avoid rebuild thrashing. */
static GlowSlot *ensure_glow(int Ts) {
    for (int i = 0; i < 2; i++) {
        if (glow_slots[i].tex && glow_slots[i].sz == Ts) return &glow_slots[i];
    }
    int slot = glow_next_slot;
    glow_next_slot = (glow_next_slot + 1) & 1;
    if (glow_slots[slot].tex) { SDL_DestroyTexture(glow_slots[slot].tex); glow_slots[slot].tex = NULL; }
    int M = S(48), N = Ts + 2 * M, r = Ts * 12 / 100;
    uint8_t *px = malloc((size_t)N * N * 4);
    if (!px) return NULL;
    float hs = Ts / 2.f, core = S(6), sigma = S(20);
    for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) {
        float fx = fabsf(x + 0.5f - N / 2.f) - (hs - r), fy = fabsf(y + 0.5f - N / 2.f) - (hs - r);
        float ox = fmaxf(fx, 0.f), oy = fmaxf(fy, 0.f);
        float d = sqrtf(ox * ox + oy * oy) + fminf(fmaxf(fx, fy), 0.f) - r;
        float a;
        if (d < -1.f) a = 0.f;
        else if (d < 0.f) a = 1.f + d;
        else if (d <= core) a = 1.f;
        else a = expf(-powf((d - core) / sigma, 1.25f));
        uint8_t *p = px + ((size_t)y * N + x) * 4;
        p[0] = p[1] = p[2] = 255; p[3] = (uint8_t)(a * 255);
    }
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, N, N);
    if (tex) {
        SDL_UpdateTexture(tex, NULL, px, N * 4);
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_ADD);
        glow_slots[slot].tex = tex;
        glow_slots[slot].sz = Ts;
        glow_slots[slot].n = N;
    }
    free(px);
    return glow_slots[slot].tex ? &glow_slots[slot] : NULL;
}

void draw_big_glow(int cx, int cy, int Ts, float amt) {
    if (amt <= 0.01f) return;
    GlowSlot *gs = ensure_glow(Ts);
    if (!gs || !gs->tex) return;
    float f = (1.f + 0.12f * amt) / 1.12f;
    int dw = (int)(gs->n * f);
    SDL_Rect d = { cx - dw / 2, cy - dw / 2, dw, dw };
    int strips = grad_on() ? 8 : 1;
    for (int pass = 0; pass < 2; pass++) {
        SDL_SetTextureAlphaMod(gs->tex, (Uint8)((pass ? 100 : 255) * amt));
        for (int i = 0; i < strips; i++) {
            int r, g, b; grad_rgb((i + 0.5f) / strips, &r, &g, &b);
            SDL_SetTextureColorMod(gs->tex, (Uint8)r, (Uint8)g, (Uint8)b);
            SDL_Rect sr = { gs->n * i / strips, 0, gs->n * (i + 1) / strips - gs->n * i / strips, gs->n };
            SDL_Rect dr = { d.x + dw * i / strips, d.y, d.x + dw * (i + 1) / strips - (d.x + dw * i / strips), dw };
            if (strips == 1) SDL_RenderCopy(ren, gs->tex, NULL, &d); else SDL_RenderCopy(ren, gs->tex, &sr, &dr);
        }
    }
}

/* ---------- themes ---------- */
static SDL_Color clamp_shift_col(SDL_Color c, int dr, int dg, int db, uint8_t a) {
    int r = (int)c.r + dr; if (r < 0) r = 0; if (r > 255) r = 255;
    int g = (int)c.g + dg; if (g < 0) g = 0; if (g > 255) g = 255;
    int b = (int)c.b + db; if (b < 0) b = 0; if (b > 255) b = 255;
    return (SDL_Color){ (uint8_t)r, (uint8_t)g, (uint8_t)b, a };
}

static SDL_Color sdl_from_bu(BuColor c) {
    return (SDL_Color){ c.r, c.g, c.b, c.a };
}

static SDL_Color sdl_from_rgb24(uint32_t c, uint8_t a) {
    return (SDL_Color){ (uint8_t)((c >> 16) & 255u), (uint8_t)((c >> 8) & 255u), (uint8_t)(c & 255u), a };
}

const char *theme_alias(const char *n) {
    static const char *const m[][2] = {
        { "Default", "System" },
        { "Gawr Gura", "Shark" },
        { "Nanashi Mumei", "Owl" },
        { "Shiori Novella", "Archiver" },
        { "Mori Calliope", "Death" }
    };
    for (unsigned i = 0; i < sizeof m / sizeof m[0]; i++) if (!strcasecmp(n, m[i][0])) return m[i][1];
    return n;
}

void themes_init(void) {
    static const struct { const char *n; uint32_t c, c2; } d[] = {
        { "System", 0, 0 }, { "Monet Purple", 0xD0BCFF, 0 }, { "Monet Blue", 0xA8C8FF, 0 }, { "Monet Teal", 0x7FD6CC, 0 },
        { "Monet Green", 0x9FD89C, 0 }, { "Monet Orange", 0xFFB77A, 0 }, { "Monet Rose", 0xFFB0C8, 0 }, { "Detective", 0xD9A441, 0 },
        { "Jerboa", 0xE8956A, 0 }, { "Shark", 0x4FA3FF, 0 }, { "Fish", 0x5EC2B0, 0 }, { "Priestess", 0x9C63D6, 0 }, { "Phoenix", 0xFF6A1F, 0 },
        { "Death", 0xA8203F, 0 }, { "Hope", 0xD86BD0, 0 }, { "Warden", 0x2F5FE0, 0 }, { "Rat", 0xFF4B55, 0 }, { "Nature", 0x6BD66F, 0 },
        { "Tapir", 0xC4CAD6, 0 }, { "Owl", 0xD9B38C, 0 }, { "Orca", 0x22C1D6, 0 }, { "Space", 0xFFE06B, 0 }, { "Archiver", 0x9B7BFF, 0 },
        { "Demon", 0xC2185B, 0 }, { "Rock", 0xE1A0C8, 0 }, { "Hellhounds", 0xF78FB3, 0x8FD3FF }, { "Queen", 0xE02845, 0 },
        { "Snow Leopard", 0xA9C7E8, 0 }, { "Automaton", 0x7FC4B0, 0 }, { "Gremlin", 0xA6E34B, 0 },
    };
    int have_ini = 0;
    { FILE *tf = fopen("themes.ini", "r"); char tl[96];
      if (tf) { while (fgets(tl, sizeof tl, tf)) if (tl[0] != '#' && strchr(tl, '=')) { have_ini = 1; break; } fclose(tf); } }
    for (unsigned i = 0; i < sizeof d / sizeof d[0]; i++) { if (i > 0 && have_ini) break; snprintf(themes[nthemes].name, sizeof themes[0].name, "%s", d[i].n); themes[nthemes].color = d[i].c; themes[nthemes].color2 = d[i].c2; themes[nthemes].has_c2 = d[i].c2 != 0; nthemes++; }
    FILE *f = fopen("themes.ini", "r");
    if (!f) return;
    char line[96];
    while (fgets(line, sizeof line, f)) {
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        char *eq = strchr(s, '='); if (!eq || s[0] == '#') continue;
        *eq = 0;
        char *e = eq;
        while (e > s && (e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        if (!s[0]) continue;
        uint32_t c[4] = { 0, 0, 0, 0 }; int ok[4] = { 0, 0, 0, 0 }, n = 0;
        for (char *p = eq + 1; n < 4; ) {
            char *end; c[n] = (uint32_t)strtoul(p, &end, 16) & 0xFFFFFF; ok[n] = end != p; n++;
            while (*end == ' ' || *end == '\t') end++;
            if (*end != ',') break;
            p = end + 1;
        }
        if (!ok[0]) continue;
        int found = -1; const char *tname = theme_alias(s);
        for (int i = 0; i < nthemes; i++) if (!strcasecmp(themes[i].name, tname)) found = i;
        if (found < 0 && nthemes < 64) { found = nthemes++; snprintf(themes[found].name, sizeof themes[0].name, "%s", tname); }
        if (found > 0) { themes[found].color = c[0]; themes[found].has_bg = ok[1]; themes[found].bg = c[1]; themes[found].has_bar = ok[2]; themes[found].bar = c[2]; themes[found].has_c2 = ok[3]; themes[found].color2 = c[3]; }
    }
    fclose(f);
}

void theme_get_style(SonataStyle *out) {
    if (!out) return;
    const BuTheme *bt = sonata_theme();
    if (bt) {
        out->bg          = sdl_from_bu(bt->colors[BU_COL_BG]);
        out->bg_alt      = sdl_from_bu(bt->colors[BU_COL_BG_ALT]);
        out->bar         = sdl_from_bu(bt->colors[BU_COL_BAR]);
        out->modal_bg    = sdl_from_bu(bt->colors[BU_COL_MODAL_BG]);
        out->modal_scrim = sdl_from_bu(bt->colors[BU_COL_MODAL_SCRIM]);
        out->card        = sdl_from_bu(bt->colors[BU_COL_CARD]);
        out->card_sel    = sdl_from_bu(bt->colors[BU_COL_CARD_SEL]);
        out->card_border = sdl_from_bu(bt->colors[BU_COL_CARD_BORDER]);
        out->focus_ring  = sdl_from_bu(bt->colors[BU_COL_FOCUS_RING]);
        out->accent      = sdl_from_bu(bt->colors[BU_COL_ACCENT]);
        out->accent2     = sdl_from_bu(bt->colors[BU_COL_ACCENT_2]);
        out->text        = sdl_from_bu(bt->colors[BU_COL_TEXT]);
        out->text_sub    = sdl_from_bu(bt->colors[BU_COL_TEXT_SUB]);
        out->text_muted  = sdl_from_bu(bt->colors[BU_COL_TEXT_MUTED]);
        out->pill_bg     = sdl_from_bu(bt->colors[BU_COL_PILL_BG]);
        out->ok          = sdl_from_bu(bt->colors[BU_COL_OK]);
        out->warn        = sdl_from_bu(bt->colors[BU_COL_WARN]);
        out->danger      = sdl_from_bu(bt->colors[BU_COL_DANGER]);
        out->prog_track  = sdl_from_bu(bt->colors[BU_COL_PROG_TRACK]);
        out->prog_fill   = sdl_from_bu(bt->colors[BU_COL_PROG_FILL]);
        out->vu_low      = sdl_from_bu(bt->colors[BU_COL_VU_LOW]);
        out->vu_peak     = sdl_from_bu(bt->colors[BU_COL_VU_PEAK]);
        out->light       = bt->palette_light ? 1 : 0;
        out->placement   = (int)bt->popup.placement;
        out->card_radius  = (bt->layout.card_radius > 0) ? bt->layout.card_radius : 10;
        out->panel_radius = (bt->popup.panel_radius > 0) ? bt->popup.panel_radius : 14;
        out->scrim_alpha  = (bt->popup.backdrop_dim_alpha > 0) ? bt->popup.backdrop_dim_alpha : 175;
    } else {
        out->bg          = (SDL_Color){ 13, 16, 23, 255 };
        out->bg_alt      = (SDL_Color){ 19, 23, 33, 255 };
        out->bar         = (SDL_Color){ 17, 21, 30, 255 };
        out->modal_bg    = (SDL_Color){ 21, 25, 36, 250 };
        out->modal_scrim = (SDL_Color){ 0, 0, 0, 175 };
        out->card        = (SDL_Color){ 25, 30, 42, 255 };
        out->card_sel    = (SDL_Color){ 42, 52, 74, 255 };
        out->card_border = (SDL_Color){ 54, 62, 82, 255 };
        out->focus_ring  = (SDL_Color){ 90, 200, 250, 255 };
        out->accent      = (SDL_Color){ 100, 210, 150, 255 };
        out->accent2     = (SDL_Color){ 100, 175, 255, 255 };
        out->text        = (SDL_Color){ 245, 247, 252, 255 };
        out->text_sub    = (SDL_Color){ 170, 178, 192, 255 };
        out->text_muted  = (SDL_Color){ 116, 124, 140, 255 };
        out->pill_bg     = (SDL_Color){ 32, 38, 52, 255 };
        out->ok          = (SDL_Color){ 100, 210, 150, 255 };
        out->warn        = (SDL_Color){ 245, 190, 90, 255 };
        out->danger      = (SDL_Color){ 255, 105, 105, 255 };
        out->prog_track  = (SDL_Color){ 48, 54, 70, 255 };
        out->prog_fill   = (SDL_Color){ 100, 210, 150, 255 };
        out->vu_low      = (SDL_Color){ 100, 210, 150, 255 };
        out->vu_peak     = (SDL_Color){ 255, 105, 105, 255 };
        out->light       = 0;
        out->placement   = 0;
        out->card_radius  = 10;
        out->panel_radius = 14;
        out->scrim_alpha  = 175;
    }

    if (theme_cur > 0 && theme_cur < nthemes) {
        int bgr, bgg, bgb, br, bg_, bb;
        theme_rgb(0, out->bg.r, out->bg.g, out->bg.b, &bgr, &bgg, &bgb);
        theme_rgb(1, out->bar.r, out->bar.g, out->bar.b, &br, &bg_, &bb);
        out->bg       = (SDL_Color){ (uint8_t)bgr, (uint8_t)bgg, (uint8_t)bgb, 255 };
        out->bar      = (SDL_Color){ (uint8_t)br,  (uint8_t)bg_, (uint8_t)bb,  255 };
        out->bg_alt   = clamp_shift_col(out->bar, 4, 5, 7, 255);
        out->modal_bg = clamp_shift_col(out->bar, 2, 3, 5, 250);
        out->card     = clamp_shift_col(out->modal_bg, 12, 14, 18, 255);
        out->card_sel = clamp_shift_col(out->card, 22, 24, 30, 255);
        out->card_border = clamp_shift_col(out->card, 24, 28, 36, 255);
        out->pill_bg  = clamp_shift_col(out->bar, 18, 22, 28, 255);
        out->accent   = sdl_from_rgb24(themes[theme_cur].color, 255);
        out->focus_ring = out->accent;
        out->prog_fill  = out->accent;
        out->accent2  = themes[theme_cur].has_c2
                            ? sdl_from_rgb24(themes[theme_cur].color2, 255)
                            : out->accent;
    }
}

void theme_sync_palette(void) {
    SonataStyle st;
    theme_get_style(&st);
    WHITE  = st.text;
    GRAY   = st.text_sub;
    DIM    = st.text_muted;
    ACCENT = st.accent;
}

const char *theme_display_name(int idx, char *buf, size_t n) {
    if (!buf || n == 0) return "";
    if (idx <= 0) {
        const BuTheme *bt = sonata_theme();
        if (bt && bt->meta.name[0]) {
            snprintf(buf, n, TR("跟随系统 (%s)", "System (%s)"), bt->meta.name);
        } else {
            snprintf(buf, n, "%s", TR("跟随系统", "Follow System"));
        }
        return buf;
    }
    if (idx < nthemes) {
        snprintf(buf, n, "%s", themes[idx].name);
    } else {
        buf[0] = '\0';
    }
    return buf;
}

uint32_t pick_color(uint32_t art) {
    if (theme_cur > 0 && theme_cur < nthemes) return themes[theme_cur].color;
    if (art == 0 || art == 0x00DCFFu || art == 0x64D296u) {
        const BuTheme *bt = sonata_theme();
        if (bt) {
            BuColor a = bt->colors[BU_COL_ACCENT];
            return ((uint32_t)a.r << 16) | ((uint32_t)a.g << 8) | (uint32_t)a.b;
        }
    }
    return art;
}

void theme_rgb(int kind, int dr, int dg, int db, int *r, int *g, int *b) {
    if (theme_cur <= 0) {
        const BuTheme *bt = sonata_theme();
        if (bt) {
            BuColor c = (kind == 0) ? bt->colors[BU_COL_BG] : bt->colors[BU_COL_BAR];
            *r = c.r; *g = c.g; *b = c.b;
            return;
        }
        *r = dr; *g = dg; *b = db;
        return;
    }
    const Theme *t = &themes[theme_cur];
    if (kind == 0 ? t->has_bg : t->has_bar) {
        uint32_t c = kind == 0 ? t->bg : t->bar;
        *r = (c >> 16) & 255; *g = (c >> 8) & 255; *b = c & 255; return;
    }
    float k = kind == 0 ? 0.09f : 0.20f;
    *r = (int)(((t->color >> 16) & 255) * k);
    *g = (int)(((t->color >> 8) & 255) * k);
    *b = (int)((t->color & 255) * k);
}

/* ---------- gfx lifecycle ---------- */
static const char *FONT_PATHS[] = {
    "fonts/font.otf",
    "fonts/font.ttf",
    "/mnt/SDCARD/Apps/SonataBrick/fonts/font.otf",
    "/mnt/SDCARD/Apps/FileManager/res/DroidSansFallback.ttf",
    NULL
};

static void gfx_load_font_tables(void) {
    int px[NF] = { S(20), S(25), S(32), S(42), S(130) };
    const BuTheme *bt = sonata_theme();
    int sc_pct = (bt && bt->typo.font_scale_pct >= 80 && bt->typo.font_scale_pct <= 130)
               ? bt->typo.font_scale_pct : 100;
    if (bt) {
        int s0 = bt->typo.size_px[BU_FONT_XS]; if (s0 >= 20) px[0] = S(s0 * sc_pct / 100);
        int s1 = bt->typo.size_px[BU_FONT_S];  if (s1 >= 20) px[1] = S(s1 * sc_pct / 100);
        int s2 = bt->typo.size_px[BU_FONT_M];  if (s2 >= 20) px[2] = S(s2 * sc_pct / 100);
        int s3 = bt->typo.size_px[BU_FONT_L];  if (s3 >= 20) px[3] = S(s3 * sc_pct / 100);
        px[4] = S(130 * sc_pct / 100);
    }
    char sys_font[BI_MAX_PATH] = "";
    (void)bi_resolve_asset_path(BI_ASSET_FONT_PRIMARY, NULL, sys_font, sizeof(sys_font));
    for (int i = 0; i < NF; i++) {
        if (!fonts[i] && bt && bt->typo.font_primary[0]) fonts[i] = TTF_OpenFont(bt->typo.font_primary, px[i]);
        if (!fonts[i] && sys_font[0]) fonts[i] = TTF_OpenFont(sys_font, px[i]);
        for (int p = 0; FONT_PATHS[p] && !fonts[i]; p++) fonts[i] = TTF_OpenFont(FONT_PATHS[p], px[i]);
    }
    nfb = 0;
    glob_t fg;
    char fb_dir[BI_MAX_PATH] = "", fb_pat[BI_MAX_PATH + 16] = "fonts/fb_*";
    if (bt && bt->typo.font_fallback_dir[0]) {
        snprintf(fb_pat, sizeof(fb_pat), "%s/fb_*", bt->typo.font_fallback_dir);
    } else if (bi_resolve_asset_path(BI_ASSET_FONT_DIR, "fonts", fb_dir, sizeof(fb_dir)) == 0) {
        snprintf(fb_pat, sizeof(fb_pat), "%s/fb_*", fb_dir);
    }
    if (glob(fb_pat, 0, NULL, &fg) == 0 || (strcmp(fb_pat, "fonts/fb_*") != 0 && glob("fonts/fb_*", 0, NULL, &fg) == 0)) {
        for (size_t k = 0; k < fg.gl_pathc && nfb < NFB; k++) {
            int any = 0;
            for (int i = 0; i < NF; i++) { if (i == F_NOTE) continue; fbf[nfb][i] = TTF_OpenFont(fg.gl_pathv[k], px[i]); if (fbf[nfb][i]) any = 1; }
            if (any) nfb++;
        }
        globfree(&fg);
    }
}

int gfx_init(void) {
    /* VIDEO only — deliberately NO SDL_INIT_JOYSTICK. The Stock OS custom libSDL2 enables the
     * SDL_UDEV hotplug thread; quitting/re-initialising the joystick subsystem on every
     * enter_bg/leave_bg cycle deadlocks the whole system while a USB DAC HID joystick is present
     * (guide §4.2). Gamepad input is read straight from /dev/input/js0 in hotkey_main()
     * (input_ctl.c) and pushed into the SDL queue as joystick events instead. */
    if (SDL_InitSubSystem(SDL_INIT_VIDEO) < 0) return -1;
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    int w = 1024, h = 768; SDL_DisplayMode dm;
    if (SDL_GetCurrentDisplayMode(0, &dm) == 0) { w = dm.w; h = dm.h; }
    win = SDL_CreateWindow("SonataBrick", 0, 0, w, h, SDL_WINDOW_SHOWN | SDL_WINDOW_FULLSCREEN);
    if (!win) return -1;
    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    if (!ren) return -1;
    SDL_RendererInfo ri;
    if (SDL_GetRendererInfo(ren, &ri) == 0) fprintf(stderr, "renderer: %s\n", ri.name);
    SDL_GetRendererOutputSize(ren, &W, &H);
    sc = H / 768.f;
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    SDL_ShowCursor(SDL_DISABLE);
    gfx_load_font_tables();
    /* js0 (TRIMUI Player1) is opened by the persistent hotkey thread, not by SDL — see
     * input_ctl.c. No SDL_JoystickOpen() loop: the joystick subsystem stays uninitialised. */
    round_gfx_prewarm();
    vis_lut_init();
    grid_layout();
    bi_splash_arm_ready();
    return 0;
}

void gfx_reload_fonts(void) {
    if (!ren) return;
    tc_clear();
    for (int i = 0; i < NF; i++) { if (fonts[i]) { TTF_CloseFont(fonts[i]); fonts[i] = NULL; } }
    for (int j = 0; j < NFB; j++) for (int i = 0; i < NF; i++) {
        if (fbf[j][i]) { TTF_CloseFont(fbf[j][i]); fbf[j][i] = NULL; }
    }
    nfb = 0;
    gfx_load_font_tables();
    grid_layout();
}

void gfx_shutdown(void) {
    if (win) bi_splash_wait();
    tc_clear();
    round_cache_clear();
    art_loader_gfx_shutdown();
    for (int i = 0; i < 2; i++) {
        if (glow_slots[i].tex) { SDL_DestroyTexture(glow_slots[i].tex); glow_slots[i].tex = NULL; }
        glow_slots[i].sz = 0; glow_slots[i].n = 0;
    }
    sys_status_gfx_shutdown();
    skin_gfx_shutdown();
    skin_now_gfx_shutdown();
    for (int i = 0; i < NF; i++) if (fonts[i]) { TTF_CloseFont(fonts[i]); fonts[i] = NULL; }
    for (int j = 0; j < NFB; j++) for (int i = 0; i < NF; i++) if (fbf[j][i]) { TTF_CloseFont(fbf[j][i]); fbf[j][i] = NULL; }
    nfb = 0;
    if (ren) { SDL_DestroyRenderer(ren); ren = NULL; }
    if (win) { SDL_DestroyWindow(win); win = NULL; }
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
}
