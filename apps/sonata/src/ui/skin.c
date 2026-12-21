#define _GNU_SOURCE
/* Sonata layout skins: theme resolution (follow the desktop or a per-app override),
 * shared animation clocks and a few drawing primitives the skinned screens need.
 *
 * The desktop owns active_theme.conf (skin + palette). Sonata follows it by default; the
 * user may override the layout skin and/or the palette for Sonata only, which mixes e.g.
 * a "magazine" desktop with a "turntable" player in the "sakura" colours. */
#include <SDL.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "skin.h"

SkinClock g_sk = { .last_song = -1, .last_focus = -1, .focus = 1.0f };
char      g_skin_ovr[48] = "";
char      g_pal_ovr[48]  = "";
int       anim_slow = 0;

/* ============================ theme resolution ============================ */
static BuTheme *s_loc = NULL;
static int      s_loc_ok = 0;
static uint32_t s_loc_rev = 0;
static char     s_key_skin[48], s_key_pal[48];

void sonata_theme_invalidate(void) { s_loc_ok = 0; }

const BuTheme *sonata_theme(void) {
    const BuTheme *g = bu_theme_get_active();
    if (!g_skin_ovr[0] && !g_pal_ovr[0]) return g;
    if (!s_loc) {
        s_loc = (BuTheme *)malloc(sizeof(BuTheme));
        if (!s_loc) return g;
        s_loc_ok = 0;
    }
    if (s_loc_ok && s_loc_rev == g->revision &&
        strcmp(s_key_skin, g_skin_ovr) == 0 && strcmp(s_key_pal, g_pal_ovr) == 0) return s_loc;

    const char *skin = g_skin_ovr[0] ? g_skin_ovr : g->meta.id;
    if (strcmp(skin, g->meta.id) == 0 || bu_theme_load_skin(skin, s_loc) != 0) *s_loc = *g;
    if (g_pal_ovr[0]) {
        if (bu_palette_apply(g_pal_ovr, s_loc) != 0) {
            memcpy(s_loc->colors, g->colors, sizeof(g->colors));
            snprintf(s_loc->palette_id, sizeof(s_loc->palette_id), "%s", g->palette_id);
            s_loc->palette_light = g->palette_light;
        }
    } else {
        /* Palette follows the desktop: take its resolved colours verbatim */
        memcpy(s_loc->colors, g->colors, sizeof(g->colors));
        snprintf(s_loc->palette_id, sizeof(s_loc->palette_id), "%s", g->palette_id);
        s_loc->palette_light = g->palette_light;
    }
    s_loc->revision = g->revision;
    s_loc->reduced_motion = g->reduced_motion;
    s_loc_rev = g->revision;
    snprintf(s_key_skin, sizeof(s_key_skin), "%s", g_skin_ovr);
    snprintf(s_key_pal, sizeof(s_key_pal), "%s", g_pal_ovr);
    s_loc_ok = 1;
    return s_loc;
}

static const char *const SK_IDS[SK_COUNT] = { "hifi-dark", "turntable", "jewel-cd", "cassette", "magazine", "petal" };

int skin_from_id(const char *id) {
    if (!id || !id[0]) return SK_CLASSIC;
    for (int i = 1; i < SK_COUNT; i++) if (strcmp(id, SK_IDS[i]) == 0) return i;
    return SK_CLASSIC;
}

const char *skin_id_of(int sk) { return (sk >= 0 && sk < SK_COUNT) ? SK_IDS[sk] : SK_IDS[0]; }

const char *skin_name_of(int sk) {
    switch (sk) {
    case SK_TURNTABLE: return TR("唱机", "Turntable");
    case SK_CD:        return TR("CD 盒", "Jewel CD");
    case SK_CASSETTE:  return TR("磁带机", "Cassette");
    case SK_MAGAZINE:  return TR("杂志", "Magazine");
    case SK_PETAL:     return TR("花信", "Petal");
    default:           return TR("经典", "Classic");
    }
}

int sonata_skin(void) { return skin_from_id(sonata_theme()->meta.id); }

void sonata_theme_apply(void) {
    sonata_theme_invalidate();
    (void)sonata_theme();
    gfx_reload_fonts();
    theme_sync_palette();
    art_loader_refresh_now();
    art_loader_clear_thumbs();                 /* thumbs bake corner rounding per skin */
    g_sk.focus = 1.0f;
    dirty = 1;
}

/* ============================ animation clocks ============================ */
static float approach(float v, float target, float dt_ms, float dur_ms) {
    float step = (dur_ms > 0.0f) ? dt_ms / dur_ms : 1.0f;
    if (v < target) { v += step; if (v > target) v = target; }
    else if (v > target) { v -= step; if (v < target) v = target; }
    return v;
}

float sk_ease_io(float t) { if (t <= 0) return 0; if (t >= 1) return 1; return t < 0.5f ? 2 * t * t : 1 - powf(-2 * t + 2, 2) * 0.5f; }
float sk_ease_oc(float t) { if (t <= 0) return 0; if (t >= 1) return 1; float u = 1.0f - t; return 1.0f - u * u * u; }
float sk_ease_back(float t) {
    if (t <= 0) return 0;
    if (t >= 1) return 1;
    const float c1 = 1.70158f, c3 = c1 + 1.0f;
    float u = t - 1.0f;
    return 1.0f + c3 * u * u * u + c1 * u * u;
}

void skin_key_flash(int k) { if (k >= 0 && k < 5) { g_sk.flash[k] = 1.0f; dirty = 1; } }

void skin_clock_update(void) {
    Uint32 now = SDL_GetTicks();
    Uint32 dt_raw = g_sk.last_ms ? (Uint32)(now - g_sk.last_ms) : 0u;
    g_sk.last_ms = now;
    float dt = (float)(dt_raw > 120u ? 120u : dt_raw);    /* never jump after screen-off gaps */

    int active  = sn.valid && !sn.ended;
    int playing = active && !sn.paused;
    int allowed = !platform_is_dim_mode() && !platform_is_screen_off();
    int song = sn.valid ? sn.song : -1;
    if (song != g_sk.last_song) {
        uint32_t h = (song >= 0 && song < g_nsongs) ? fnv1a_str(g_songs[song].album) : 0u;
        /* New album = new tape: re-seat the cassette while the deck is already loaded */
        if (g_sk.last_song >= 0 && song >= 0 && h != g_sk.album_hash && g_sk.insert > 0.99f) g_sk.insert = 0.0f;
        g_sk.album_hash = h;
        g_sk.last_song = song;
    }
    if (active && !g_sk.active) g_sk.insert = 0.0f;
    int sk = sonata_skin();
    if (allowed) {
        int drive = playing;
        if (sk == SK_TURNTABLE) drive = playing && g_sk.arm > 0.85f;
        if (sk == SK_CD)        drive = playing && g_sk.lid > 0.6f;
        if (sk == SK_CASSETTE)  drive = playing && g_sk.head > 0.9f && g_sk.insert > 0.99f;
        g_sk.spin_v  = approach(g_sk.spin_v, drive ? 1.0f : 0.0f, dt, drive ? 900.0f : 1300.0f);
        g_sk.spin_ms += dt * (double)sk_ease_io(g_sk.spin_v);
        if (playing) g_sk.amb_ms += dt;
        g_sk.arm    = approach(g_sk.arm, playing ? 1.0f : 0.0f, dt, 700.0f);
        g_sk.lid    = approach(g_sk.lid, playing ? 1.0f : 0.0f, dt, 560.0f);
        g_sk.tilt   = approach(g_sk.tilt, playing ? 1.0f : 0.0f, dt, 520.0f);
        g_sk.insert = approach(g_sk.insert, active ? 1.0f : 0.0f, dt, active ? 900.0f : 320.0f);
        g_sk.head   = approach(g_sk.head, (playing && g_sk.insert > 0.99f) ? 1.0f : 0.0f, dt, 260.0f);
        g_sk.kplay  = approach(g_sk.kplay, playing ? 1.0f : 0.0f, dt, 120.0f);
        g_sk.kpause = approach(g_sk.kpause, (active && !playing) ? 1.0f : 0.0f, dt, 120.0f);
        for (int k = 0; k < 5; k++) g_sk.flash[k] = approach(g_sk.flash[k], 0.0f, dt, 320.0f);
        g_sk.focus  = approach(g_sk.focus, 1.0f, dt, 300.0f);
    } else {
        /* Dimmed: freeze continuous motion, settle transitions instantly */
        g_sk.spin_v = 0.0f;
        g_sk.arm = g_sk.lid = g_sk.tilt = playing ? 1.0f : 0.0f;
        g_sk.insert = active ? 1.0f : 0.0f;
        g_sk.head = playing ? 1.0f : 0.0f;
        g_sk.kplay = playing ? 1.0f : 0.0f;
        g_sk.kpause = (active && !playing) ? 1.0f : 0.0f;
        for (int k = 0; k < 5; k++) g_sk.flash[k] = 0.0f;
        g_sk.focus = 1.0f;
    }
    g_sk.playing = playing;
    g_sk.active = active;
    g_sk.allowed = allowed;
}

void skin_request_frames(int sk, int on_now) {
    if (!g_sk.allowed || sk == SK_CLASSIC) return;
    float tgt = g_sk.playing ? 1.0f : 0.0f;
    int tr = 0;
    if (on_now) {
        if (sk == SK_TURNTABLE && g_sk.arm != tgt) tr = 1;
        if (sk == SK_CD && g_sk.lid != tgt) tr = 1;
        if (sk == SK_MAGAZINE && g_sk.tilt != tgt) tr = 1;
        if (sk == SK_CASSETTE) {
            if (g_sk.insert != (g_sk.active ? 1.0f : 0.0f)) tr = 1;
            if (g_sk.head != ((g_sk.playing && g_sk.insert > 0.99f) ? 1.0f : 0.0f)) tr = 1;
            if (g_sk.kplay != tgt || (g_sk.kpause > 0.0f && g_sk.kpause < 1.0f)) tr = 1;
            for (int k = 0; k < 5; k++) if (g_sk.flash[k] > 0.0f) tr = 1;
        }
    }
    if (g_sk.focus < 1.0f) tr = 1;
    if (tr) { anim = 1; return; }
    /* Continuous motion (spinning discs, reels, petals) only on the Now page: browse stays static */
    int want = 0;
    if (on_now && sk != SK_MAGAZINE && (g_sk.playing || g_sk.spin_v > 0.0f)) want = 33;
    if (want && (!anim_slow || want < anim_slow)) anim_slow = want;
}

/* ============================ colour helpers ============================ */
SDL_Color sk_mix(SDL_Color a, SDL_Color b, float t) {
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    SDL_Color o = { (Uint8)(a.r + (b.r - a.r) * t), (Uint8)(a.g + (b.g - a.g) * t),
                    (Uint8)(a.b + (b.b - a.b) * t), (Uint8)(a.a + (b.a - a.a) * t) };
    return o;
}

SDL_Color sk_a(SDL_Color c, int a) {
    if (a < 0) a = 0;
    if (a > 255) a = 255;
    c.a = (Uint8)a;
    return c;
}

void sk_fill(int x, int y, int w, int h, SDL_Color c) { fill(x, y, w, h, c.r, c.g, c.b, c.a); }
void sk_fill_round(int x, int y, int w, int h, int r, SDL_Color c) { fill_round(x, y, w, h, r, c.r, c.g, c.b, c.a); }
void sk_outline(int x, int y, int w, int h, int r, int t, SDL_Color c) { draw_round_outline(x, y, w, h, r, t, c.r, c.g, c.b, c.a); }

int sk_text(int f, const char *s, int x, int y, int maxw, int align, SDL_Color c) {
    if (!s || !s[0]) return 0;
    SDL_Color o = c; o.a = 255;
    return draw_text_a(f, s, x, y, maxw, align, o, c.a);
}

int sk_text_vc(int f, const char *s, int x, int box_y, int box_h, int maxw, int align, SDL_Color c) {
    if (!s || !s[0]) return 0;
    SDL_Color o = c; o.a = 255;
    return draw_text_vcenter_a(f, s, x, box_y, box_h, maxw, align, o, c.a);
}

/* ============================ geometry primitives ============================ */
void sk_quad(float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3, SDL_Color c) {
    if (!ren || c.a == 0) return;
#if SDL_VERSION_ATLEAST(2, 0, 18)
    SDL_Vertex v[4];
    float xs[4] = { x0, x1, x2, x3 }, ys[4] = { y0, y1, y2, y3 };
    for (int i = 0; i < 4; i++) {
        v[i].position.x = xs[i];
        v[i].position.y = ys[i];
        v[i].color = c;
        v[i].tex_coord.x = 0.0f;
        v[i].tex_coord.y = 0.0f;
    }
    const int idx[6] = { 0, 1, 2, 0, 2, 3 };
    SDL_RenderGeometry(ren, NULL, v, 4, idx, 6);
#else
    float mnx = fminf(fminf(x0, x1), fminf(x2, x3)), mxx = fmaxf(fmaxf(x0, x1), fmaxf(x2, x3));
    float mny = fminf(fminf(y0, y1), fminf(y2, y3)), mxy = fmaxf(fmaxf(y0, y1), fmaxf(y2, y3));
    fill((int)mnx, (int)mny, (int)(mxx - mnx), (int)(mxy - mny), c.r, c.g, c.b, c.a);
#endif
}

void sk_line(float x0, float y0, float x1, float y1, float w, SDL_Color c) {
    float dx = x1 - x0, dy = y1 - y0, l = sqrtf(dx * dx + dy * dy);
    if (l < 0.01f) return;
    float nx = -dy / l * w * 0.5f, ny = dx / l * w * 0.5f;
    sk_quad(x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny, c);
}

static SDL_Texture *tex_rgba(const uint8_t *px, int w, int h) {
    if (!ren) return NULL;
    SDL_Texture *t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
    if (!t) return NULL;
    SDL_UpdateTexture(t, NULL, px, w * 4);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    return t;
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

/* kind: 0 vinyl, 1 cd silver, 2 iridescent sheen, 3 solid disc, 4 inverse disc (mask) */
static SDL_Texture *make_disc_tex(int kind, int sz) {
    uint8_t *px = (uint8_t *)calloc((size_t)sz * (size_t)sz, 4);
    if (!px) return NULL;
    float R = sz * 0.5f;
    for (int y = 0; y < sz; y++) {
        for (int x = 0; x < sz; x++) {
            float dx = x + 0.5f - R, dy = y + 0.5f - R;
            float r = sqrtf(dx * dx + dy * dy);
            float edge = clampf(R - 0.5f - r + 0.5f, 0.0f, 1.0f);
            uint8_t *o = px + ((size_t)y * (size_t)sz + (size_t)x) * 4;
            if (kind == 4) {                                /* opaque outside, clear inside */
                o[0] = o[1] = o[2] = 255;
                o[3] = (uint8_t)(255.0f * (1.0f - edge));
                continue;
            }
            if (edge <= 0.0f) continue;
            float rr = r / R, l = 0, a = 1.0f;
            if (kind == 0) {
                if (rr < 0.40f) a = 0.0f;
                else if (rr < 0.43f) l = 26;
                else if (rr > 0.975f) l = 46;
                else {
                    l = 17 + 6.0f * (0.5f + 0.5f * sinf(r * 2.3f));
                    static const float bands[3] = { 0.56f, 0.70f, 0.84f };
                    for (int k = 0; k < 3; k++) if (fabsf(rr - bands[k]) < 0.006f) l = 9;
                }
                o[0] = (uint8_t)(l + 2); o[1] = (uint8_t)(l + 1); o[2] = (uint8_t)l;
                o[3] = (uint8_t)(255.0f * a * edge);
            } else if (kind == 1) {
                if (rr < 0.27f) a = 0.0f;
                else if (rr < 0.31f) l = 214;
                else if (rr > 0.98f) l = 150;
                else l = 188 + 16.0f * sinf(rr * 9.0f) + 6.0f * sinf(rr * 61.0f);
                o[0] = (uint8_t)clampf(l, 0, 255); o[1] = (uint8_t)clampf(l + 2, 0, 255);
                o[2] = (uint8_t)clampf(l + 6, 0, 255);
                o[3] = (uint8_t)(255.0f * a * edge);
            } else if (kind == 2) {
                if (rr < 0.31f || rr > 0.98f) continue;
                float th = atan2f(dy, dx);
                float band = cosf(2.0f * th - 0.7f);
                band = band > 0 ? band * band * band : 0;
                float hue = th / (float)(2.0 * M_PI) * 2.0f + rr * 0.8f;
                hue -= floorf(hue);
                float hh = hue * 6.0f, f = hh - floorf(hh), s = 0.55f, cr, cg, cb;
                float p = 1 - s, q = 1 - f * s, t = 1 - (1 - f) * s;
                switch ((int)hh % 6) {
                case 0: cr = 1; cg = t; cb = p; break;
                case 1: cr = q; cg = 1; cb = p; break;
                case 2: cr = p; cg = 1; cb = t; break;
                case 3: cr = p; cg = q; cb = 1; break;
                case 4: cr = t; cg = p; cb = 1; break;
                default: cr = 1; cg = p; cb = q; break;
                }
                o[0] = (uint8_t)(cr * 255); o[1] = (uint8_t)(cg * 255); o[2] = (uint8_t)(cb * 255);
                o[3] = (uint8_t)(95.0f * band * edge);
            } else {
                o[0] = o[1] = o[2] = 255;
                o[3] = (uint8_t)(255.0f * edge);
            }
        }
    }
    SDL_Texture *t = tex_rgba(px, sz, sz);
    free(px);
    return t;
}

static SDL_Texture *g_vinyl, *g_cd, *g_sheen, *g_disc, *g_mask, *g_white;

SDL_Texture *sk_vinyl_tex(void) { if (!g_vinyl) g_vinyl = make_disc_tex(0, 450); return g_vinyl; }
SDL_Texture *sk_cd_tex(void)    { if (!g_cd) g_cd = make_disc_tex(1, 320); return g_cd; }
SDL_Texture *sk_sheen_tex(void) { if (!g_sheen) g_sheen = make_disc_tex(2, 320); return g_sheen; }

void sk_disc(int cx, int cy, int r, SDL_Color c) {
    if (r <= 0 || c.a == 0) return;
    if (r <= 40) { circle_a(cx, cy, r, c.r, c.g, c.b, c.a); return; }
    if (!g_disc) g_disc = make_disc_tex(3, 512);
    if (!g_disc) { circle_a(cx, cy, r, c.r, c.g, c.b, c.a); return; }
    SDL_SetTextureColorMod(g_disc, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(g_disc, c.a);
    SDL_Rect d = { cx - r, cy - r, r * 2, r * 2 };
    SDL_RenderCopy(ren, g_disc, NULL, &d);
}

void sk_round_mask(int cx, int cy, int r, SDL_Color outside) {
    if (r <= 0) return;
    if (!g_mask) g_mask = make_disc_tex(4, 256);
    if (!g_mask) return;
    SDL_SetTextureColorMod(g_mask, outside.r, outside.g, outside.b);
    SDL_SetTextureAlphaMod(g_mask, outside.a);
    SDL_Rect d = { cx - r, cy - r, r * 2, r * 2 };
    SDL_RenderCopy(ren, g_mask, NULL, &d);
}

/* Ring textures are cached per (radius, thickness): the shared outline helper caps at 48px */
#define RING_CACHE 10
static struct { int r, t; SDL_Texture *tex; } g_rings[RING_CACHE];
static int g_ring_next = 0;

void sk_ring(int cx, int cy, int r, int t, SDL_Color c) {
    if (r <= 0 || t <= 0 || c.a == 0 || !ren) return;
    if (r <= 48) { draw_round_outline(cx - r, cy - r, r * 2, r * 2, r, t, c.r, c.g, c.b, c.a); return; }
    SDL_Texture *tex = NULL;
    for (int i = 0; i < RING_CACHE; i++) if (g_rings[i].tex && g_rings[i].r == r && g_rings[i].t == t) tex = g_rings[i].tex;
    if (!tex) {
        int sz = r * 2;
        uint8_t *px = (uint8_t *)malloc((size_t)sz * (size_t)sz * 4);
        if (!px) return;
        float fr = (float)r, inner = fr - (float)t;
        for (int y = 0; y < sz; y++) {
            float dy = y + 0.5f - fr;
            for (int x = 0; x < sz; x++) {
                float dx = x + 0.5f - fr, d = sqrtf(dx * dx + dy * dy);
                float ao = clampf(fr - d, 0.0f, 1.0f), ai = clampf(d - inner, 0.0f, 1.0f);
                uint8_t *o = px + ((size_t)y * (size_t)sz + (size_t)x) * 4;
                o[0] = o[1] = o[2] = 255;
                o[3] = (uint8_t)(255.0f * ao * ai);
            }
        }
        tex = tex_rgba(px, sz, sz);
        free(px);
        if (!tex) return;
        if (g_rings[g_ring_next].tex) SDL_DestroyTexture(g_rings[g_ring_next].tex);
        g_rings[g_ring_next].r = r;
        g_rings[g_ring_next].t = t;
        g_rings[g_ring_next].tex = tex;
        g_ring_next = (g_ring_next + 1) % RING_CACHE;
    }
    SDL_SetTextureColorMod(tex, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(tex, c.a);
    SDL_Rect d = { cx - r, cy - r, r * 2, r * 2 };
    SDL_RenderCopy(ren, tex, NULL, &d);
}

void sk_tex(SDL_Texture *t, int x, int y, int w, int h, float deg, int alpha) {
    if (!t || !ren || w <= 0 || h <= 0 || alpha <= 0) return;
    if (alpha > 255) alpha = 255;
    SDL_SetTextureAlphaMod(t, (Uint8)alpha);
    SDL_Rect d = { x, y, w, h };
    if (deg == 0.0f) SDL_RenderCopy(ren, t, NULL, &d);
    else SDL_RenderCopyEx(ren, t, NULL, &d, (double)deg, NULL, SDL_FLIP_NONE);
    SDL_SetTextureAlphaMod(t, 255);
}

void sk_rot_rect(int x, int y, int w, int h, float deg, SDL_Color c) {
    if (c.a == 0) return;
    if (deg == 0.0f) { sk_fill(x, y, w, h, c); return; }
    if (!g_white) {
        uint8_t px[4 * 4 * 4];
        memset(px, 255, sizeof(px));
        g_white = tex_rgba(px, 4, 4);
    }
    if (!g_white) return;
    SDL_SetTextureColorMod(g_white, c.r, c.g, c.b);
    sk_tex(g_white, x, y, w, h, deg, c.a);
    SDL_SetTextureColorMod(g_white, 255, 255, 255);
}

void skin_gfx_shutdown(void) {
    SDL_Texture **all[] = { &g_vinyl, &g_cd, &g_sheen, &g_disc, &g_mask, &g_white };
    for (unsigned i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        if (*all[i]) { SDL_DestroyTexture(*all[i]); *all[i] = NULL; }
    }
    for (int i = 0; i < RING_CACHE; i++) {
        if (g_rings[i].tex) SDL_DestroyTexture(g_rings[i].tex);
        g_rings[i].tex = NULL;
        g_rings[i].r = g_rings[i].t = 0;
    }
}
