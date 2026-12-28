#define _GNU_SOURCE

#include "home_view.h"
#include "brick_ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* =========================================================================
 * Layout ids & item geometry (1024x768, topbar 64, bottombar 48)
 * ========================================================================= */

enum { L_TURNTABLE = 0, L_JEWEL_CD, L_CASSETTE, L_MAGAZINE, L_PETAL };

static int active_layout(const BuTheme *th) {
    switch (th->layout.home_layout) {
    case BU_HOME_JEWEL_CD: return L_JEWEL_CD;
    case BU_HOME_CASSETTE: return L_CASSETTE;
    case BU_HOME_MAGAZINE: return L_MAGAZINE;
    case BU_HOME_PETAL:    return L_PETAL;
    default:               return L_TURNTABLE;
    }
}

static SDL_Rect item_rect(int lay, int i) {
    SDL_Rect r = { 0, 0, 0, 0 };
    switch (lay) {
    case L_JEWEL_CD:
        r.x = 28 + i * 164; r.y = 470; r.w = 148; r.h = 150;
        break;
    case L_CASSETTE:
        r.x = 28 + i * 164; r.y = 476; r.w = 148; r.h = 136;
        break;
    case L_MAGAZINE:
        r.x = 36; r.y = 92 + i * 102; r.w = 520; r.h = 94;
        break;
    case L_PETAL:
        if (i < 4) {
            r.x = (i % 2) ? 352 : 28; r.y = (i / 2) ? 404 : 84; r.w = 306; r.h = 302;
        } else {
            r.x = 676; r.y = (i == 4) ? 508 : 614; r.w = 320; r.h = 92;
        }
        break;
    default: /* turntable */
        r.x = 572; r.y = 84 + i * 104; r.w = 424; r.h = 92;
        break;
    }
    return r;
}

/* =========================================================================
 * Small helpers
 * ========================================================================= */

static const BuTheme *g_th;

static BuColor C(BuColorToken t) { return g_th->colors[t]; }

static BuColor with_a(BuColor c, int a) {
    if (a < 0) a = 0;
    if (a > 255) a = 255;
    c.a = (uint8_t)a;
    return c;
}

static BuColor mix(BuColor a, BuColor b, float t) {
    BuColor o;
    o.r = (uint8_t)(a.r + (b.r - a.r) * t);
    o.g = (uint8_t)(a.g + (b.g - a.g) * t);
    o.b = (uint8_t)(a.b + (b.b - a.b) * t);
    o.a = (uint8_t)(a.a + (b.a - a.a) * t);
    return o;
}

static const BuColor K_BLACK = { 0, 0, 0, 255 };
static const BuColor K_WHITE = { 255, 255, 255, 255 };

static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

static int item_radius(void) {
    return g_th->layout.item_radius > 0 ? g_th->layout.item_radius : g_th->layout.card_radius;
}

static int icon_radius(void) {
    return g_th->layout.icon_radius > 0 ? g_th->layout.icon_radius : g_th->layout.card_radius;
}

static void fmt_time(uint64_t ms, char *out, size_t n) {
    unsigned s = (unsigned)(ms / 1000ULL);
    snprintf(out, n, "%u:%02u", s / 60u, s % 60u);
}

/* Cards of the frame being drawn (set by home_view_render) */
static const HvModel *g_m;

static const HvCard *card_at(int i) {
    static const HvCard fallback = { HV_K_ALL_APPS, 1, "", "", "" };
    if (!g_m || i < 0 || i >= HV_ITEM_COUNT) return &fallback;
    return &g_m->cards[i];
}

static int kind_is_app(HvKind k) {
    return k == HV_K_SONATA || k == HV_K_KIKOERU || k == HV_K_JELLYFIN || k == HV_K_APP;
}

const char *home_view_card_title(const HvCard *c) {
    switch (c->kind) {
    case HV_K_SONATA:   return "Sonata";
    case HV_K_KIKOERU:  return "Kikoeru";
    case HV_K_JELLYFIN: return "Jellyfin";
    case HV_K_SETTINGS: return bu_tr("系统设置", "Settings");
    case HV_K_MTP:      return bu_tr("USB 传歌", "USB Music");
    case HV_K_APP:      return c->title[0] ? c->title : c->app_id;
    default:            return bu_tr("全部应用", "All Apps");
    }
}

static const char *item_title(int i) { return home_view_card_title(card_at(i)); }

/* Built-ins keep their themed letter; other apps show the first character of their label */
void home_view_card_glyph(const HvCard *c, char o[8]) {
    static const char *G_ZH[] = { "S", "K", "J", "设", "U", "全" };
    static const char *G_EN[] = { "S", "K", "J", "S", "U", "A" };
    if (c->kind != HV_K_APP) {
        snprintf(o, 8, "%s", (bu_lang_get() == BU_LANG_EN) ? G_EN[c->kind] : G_ZH[c->kind]);
        return;
    }
    const unsigned char *s = (const unsigned char *)home_view_card_title(c);
    int n = 1;
    if (s[0] >= 0xF0) n = 4; else if (s[0] >= 0xE0) n = 3; else if (s[0] >= 0xC0) n = 2;
    int k = 0;
    for (; k < n && s[k]; k++) o[k] = (char)s[k];
    o[k] = '\0';
    if (k == 1 && o[0] >= 'a' && o[0] <= 'z') o[0] = (char)(o[0] - 32);
}

static const char *item_glyph(int i) {
    static char g[HV_ITEM_COUNT][8];
    home_view_card_glyph(card_at(i), g[i]);
    return g[i];
}

static const char *item_sub(int i, const HvModel *m) {
    const HvCard *c = card_at(i);
    if (kind_is_app(c->kind) && !c->installed) return bu_tr("未安装于 /Apps", "Not installed");
    switch (c->kind) {
    case HV_K_SONATA:   return bu_tr("本地无损 / DSD 播放", "Local Hi-Res & DSD");
    case HV_K_KIKOERU:  return bu_tr("局域网 / 离线音声", "LAN & Offline Audio");
    case HV_K_JELLYFIN: return bu_tr("串流与离线影库", "Streaming & Offline");
    case HV_K_SETTINGS: return bu_tr("网络 · 均衡器 · 蓝牙 · 电源", "Net · EQ · BT · Power");
    case HV_K_MTP:      return (m && m->mtp_active) ? bu_tr("已开启 · 再按关闭", "Active · press to stop")
                                                    : bu_tr("挂载 Music 目录传歌", "Mount Music over USB");
    case HV_K_APP:      return c->sub[0] ? c->sub : bu_tr("扩展应用", "Extension app");
    default:            return bu_tr("工具与扩展 · 桌面卡片编辑", "Tools · edit home cards");
    }
}

/* MTP card lights its subtitle green while the share is mounted */
static int item_live(int i, const HvModel *m) {
    return card_at(i)->kind == HV_K_MTP && m && m->mtp_active;
}

static int item_icon_slot(int i) {
    switch (card_at(i)->kind) {
    case HV_K_SONATA:   return BU_ASSET_ICON_SONATA;
    case HV_K_KIKOERU:  return BU_ASSET_ICON_KIKOERU;
    case HV_K_JELLYFIN: return BU_ASSET_ICON_JELLYFIN;
    case HV_K_SETTINGS: return BU_ASSET_ICON_SETTINGS;
    case HV_K_MTP:      return BU_ASSET_ICON_MTP;
    case HV_K_ALL_APPS: return BU_ASSET_ICON_USB;
    default:            return -1;
    }
}

static void draw_icon_t(int x, int y, int size, int i, float sel_t) {
    int slot = item_icon_slot(i);
    SDL_Texture *ico = (slot >= 0) ? bu_theme_asset_texture((BuAssetSlot)slot) : NULL;
    if (ico) {
        bu_draw_nine_slice(ico, x, y, size, size, NULL, 255);
        return;
    }
    sel_t = clampf(sel_t, 0.0f, 1.0f);
    int rad = icon_radius();
    if (rad * 2 > size) rad = size / 2;
    bu_fill_round_rect(x, y, size, size, rad, mix(C(BU_COL_PILL_BG), C(BU_COL_ACCENT), sel_t));
    if (sel_t < 0.99f) {
        bu_draw_round_outline(x, y, size, size, rad, 1,
                              with_a(C(BU_COL_CARD_BORDER), (uint8_t)(255.0f * (1.0f - sel_t))));
    }
    bu_draw_text_vcenter(size >= 80 ? BU_FONT_XL : BU_FONT_L, item_glyph(i), x, y, size, size,
                         BU_ALIGN_CENTER, mix(C(BU_COL_ACCENT), C(BU_COL_BG), sel_t));
}

static void draw_icon(int x, int y, int size, int i, int sel) {
    draw_icon_t(x, y, size, i, sel ? 1.0f : 0.0f);
}

/* =========================================================================
 * Procedural textures & cover textures
 * ========================================================================= */

static SDL_Texture *g_vinyl_tex;   /* 420px groove disc */
static SDL_Texture *g_cd_tex;      /* 300px silver disc */
static SDL_Texture *g_cd_sheen;    /* 300px static iridescent sheen */
static SDL_Texture *g_white_tex;   /* 4x4 white for rotated solid rects */

/* CPU pixel caches persist across home_view_shutdown() so resume skips trig recomputation */
static uint8_t     *g_vinyl_px;
static uint8_t     *g_cd_px;
static uint8_t     *g_cd_sheen_px;

static void hsv2rgb(float h, float s, float v, float *r, float *g, float *b) {
    h = h - floorf(h);
    float i = floorf(h * 6.0f), f = h * 6.0f - i;
    float p = v * (1 - s), q = v * (1 - f * s), t = v * (1 - (1 - f) * s);
    switch ((int)i % 6) {
    case 0: *r = v; *g = t; *b = p; break;
    case 1: *r = q; *g = v; *b = p; break;
    case 2: *r = p; *g = v; *b = t; break;
    case 3: *r = p; *g = q; *b = v; break;
    case 4: *r = t; *g = p; *b = v; break;
    default: *r = v; *g = p; *b = q; break;
    }
}

static uint8_t *make_disc_px(int kind, int sz) {
    uint8_t *px = (uint8_t *)calloc((size_t)sz * (size_t)sz, 4);
    if (!px) return NULL;
    float R = sz * 0.5f;
    for (int y = 0; y < sz; y++) {
        for (int x = 0; x < sz; x++) {
            float dx = x + 0.5f - R, dy = y + 0.5f - R;
            float r = sqrtf(dx * dx + dy * dy);
            float edge = clampf(R - 0.5f - r + 0.5f, 0.0f, 1.0f);
            if (edge <= 0.0f) continue;
            uint8_t *o = px + ((size_t)y * (size_t)sz + (size_t)x) * 4;
            float l = 0, a = 1.0f, cr, cg, cb;
            if (kind == 0) { /* vinyl */
                float rr = r / R;
                if (rr < 0.40f) { a = 0.0f; }
                else if (rr < 0.43f) l = 26;
                else if (rr > 0.975f) l = 46;
                else {
                    l = 17 + 6.0f * (0.5f + 0.5f * sinf(r * 2.3f));
                    float bands[3] = { 0.56f, 0.70f, 0.84f };
                    for (int k = 0; k < 3; k++) if (fabsf(rr - bands[k]) < 0.006f) l = 9;
                }
                cr = l + 2; cg = l + 1; cb = l;
                o[0] = (uint8_t)cr; o[1] = (uint8_t)cg; o[2] = (uint8_t)cb;
                o[3] = (uint8_t)(255.0f * a * edge);
            } else if (kind == 1) { /* cd silver */
                float rr = r / R;
                if (rr < 0.27f) { a = 0.0f; l = 0; }
                else if (rr < 0.31f) l = 214;
                else if (rr > 0.98f) l = 150;
                else l = 188 + 16.0f * sinf(rr * 9.0f) + 6.0f * sinf(rr * 61.0f);
                o[0] = (uint8_t)clampf(l, 0, 255); o[1] = (uint8_t)clampf(l + 2, 0, 255);
                o[2] = (uint8_t)clampf(l + 6, 0, 255);
                o[3] = (uint8_t)(255.0f * a * edge);
            } else { /* iridescent sheen */
                float rr = r / R;
                if (rr < 0.31f || rr > 0.98f) continue;
                float th = atan2f(dy, dx);
                float band = cosf(2.0f * th - 0.7f);
                band = band > 0 ? band * band * band : 0;
                float hue = th / (float)(2.0 * M_PI) * 2.0f + rr * 0.8f;
                hsv2rgb(hue, 0.55f, 1.0f, &cr, &cg, &cb);
                o[0] = (uint8_t)(cr * 255); o[1] = (uint8_t)(cg * 255); o[2] = (uint8_t)(cb * 255);
                o[3] = (uint8_t)(95.0f * band * edge);
            }
        }
    }
    return px;
}

static SDL_Texture *upload_disc_tex(uint8_t **cache_px, int kind, int sz) {
    if (!*cache_px) *cache_px = make_disc_px(kind, sz);
    if (!*cache_px) return NULL;
    SDL_Texture *t = bu_tex_from_rgba(*cache_px, sz, sz);
    if (t) SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    return t;
}

static void ensure_static_tex(int lay) {
    if (lay == L_TURNTABLE) {
        if (!g_vinyl_tex) g_vinyl_tex = upload_disc_tex(&g_vinyl_px, 0, 420);
    } else if (lay == L_JEWEL_CD) {
        if (!g_cd_tex)   g_cd_tex   = upload_disc_tex(&g_cd_px, 1, 300);
        if (!g_cd_sheen) g_cd_sheen = upload_disc_tex(&g_cd_sheen_px, 2, 300);
    }
    if (!g_white_tex) {
        uint8_t w[4 * 4 * 4];
        memset(w, 255, sizeof(w));
        g_white_tex = bu_tex_from_rgba(w, 4, 4);
        if (g_white_tex) SDL_SetTextureBlendMode(g_white_tex, SDL_BLENDMODE_BLEND);
    }
}

/* Rotated solid rect around its own centre */
static void solid_rot(int x, int y, int w, int h, float deg, BuColor c) {
    if (!g_white_tex) return;
    SDL_SetTextureColorMod(g_white_tex, c.r, c.g, c.b);
    bu_draw_tex_ex(g_white_tex, x, y, w, h, deg, c.a);
    SDL_SetTextureColorMod(g_white_tex, 255, 255, 255);
}

typedef struct {
    SDL_Texture *sq;
    SDL_Texture *rnd;
} CoverTex;

static CoverTex   g_cov, g_cov_prev;
static uint32_t   g_cov_rev = 0;
static int        g_cov_player = -1;
static uint32_t   g_cov_fade_ms = 0;
static uint32_t   g_cov_retry_ms = 0;

static SDL_Texture *g_hv_frost_src;

static void cover_free(CoverTex *c) {
    if (c->sq && c->sq == g_hv_frost_src) g_hv_frost_src = NULL;
    if (c->sq) SDL_DestroyTexture(c->sq);
    if (c->rnd) SDL_DestroyTexture(c->rnd);
    c->sq = c->rnd = NULL;
}

static int cover_build(const uint8_t *rgba, int w, int h, CoverTex *out) {
    out->sq = bu_tex_from_rgba(rgba, w, h);
    uint8_t *rp = (uint8_t *)malloc((size_t)w * (size_t)h * 4);
    if (rp) {
        memcpy(rp, rgba, (size_t)w * (size_t)h * 4);
        float R = (w < h ? w : h) * 0.5f;
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                float dx = x + 0.5f - w * 0.5f, dy = y + 0.5f - h * 0.5f;
                float cov = clampf(R - sqrtf(dx * dx + dy * dy), 0.0f, 1.0f);
                uint8_t *o = rp + ((size_t)y * (size_t)w + (size_t)x) * 4;
                o[3] = (uint8_t)(o[3] * cov);
            }
        }
        out->rnd = bu_tex_from_rgba(rp, w, h);
        free(rp);
    }
    if (out->sq) SDL_SetTextureBlendMode(out->sq, SDL_BLENDMODE_BLEND);
    if (out->rnd) SDL_SetTextureBlendMode(out->rnd, SDL_BLENDMODE_BLEND);
    return out->sq ? 0 : -1;
}

static uint32_t cover_fade_dur(void) {
    const BuAnimSpec *a = bu_theme_anim(BU_ANIM_COVER_CHANGE);
    uint32_t d = (a && a->duration_ms) ? a->duration_ms : 450u;
    if (d < 450u) d = 450u;
    return d;
}

/* Returns 1 if the visible cover changed */
static int cover_sync(uint32_t now, const HvModel *m) {
    uint32_t want = (m->has_player && m->play) ? m->play->cover_rev : 0u;
    int player = (m->has_player && m->play) ? (int)m->play->player : -1;
    if (want == g_cov_rev && player == g_cov_player) return 0;
    if (want != 0 && g_cov_retry_ms && (uint32_t)(now - g_cov_retry_ms) < 400u) return 0;

    CoverTex next = { NULL, NULL };
    if (want != 0) {
        uint8_t *rgba = NULL;
        int w = 0, h = 0;
        int rc = bi_cover_read((BiPlayerId)player, want, &rgba, &w, &h);
        if (rc == 1) { g_cov_retry_ms = now; return 0; } /* Writer not done yet */
        if (rc == 0) (void)cover_build(rgba, w, h, &next);
        free(rgba);
        if (rc < 0) g_cov_retry_ms = now;
    }
    cover_free(&g_cov_prev);
    g_cov_prev = g_cov;
    g_cov = next;
    g_cov_rev = want;
    g_cov_player = player;
    g_cov_fade_ms = now;
    g_cov_retry_ms = 0;
    return 1;
}

static float cover_fade_t(uint32_t now) {
    if (!g_cov_prev.sq && !g_cov_prev.rnd) return 1.0f;
    float t = (float)(uint32_t)(now - g_cov_fade_ms) / (float)cover_fade_dur();
    return clampf(t, 0.0f, 1.0f);
}

/* Draw current (+ fading previous) cover; round=1 uses circular variant */
static int draw_cover(uint32_t now, int x, int y, int w, int h, float deg, int round, int alpha) {
    float t = cover_fade_t(now);
    SDL_Texture *cur = round ? g_cov.rnd : g_cov.sq;
    SDL_Texture *prev = round ? g_cov_prev.rnd : g_cov_prev.sq;
    if (prev && t < 1.0f) bu_draw_tex_ex(prev, x, y, w, h, deg, (uint8_t)(alpha * (1.0f - t)));
    if (cur) bu_draw_tex_ex(cur, x, y, w, h, deg, (uint8_t)(alpha * (prev ? t : 1.0f)));
    return cur != NULL;
}

/* =========================================================================
 * Animation clocks
 * ========================================================================= */

static uint32_t g_last_ms = 0;
static double   g_spin_ms = 0.0;     /* Advances only while playing && allowed */
static double   g_ambient_ms = 0.0;  /* Advances while allowed (petals) */
static float    g_arm_t = 0.0f;      /* Tonearm on record */
static float    g_lid_t = 0.0f;      /* CD lid open */
static float    g_tilt_t = 0.0f;     /* Magazine print lifted */
static float    g_insert_t = 0.0f;   /* Cassette seated */
static float    g_spin_v = 0.0f;     /* 0..1 platter / reel speed (spin-up & coast-down inertia) */
static float    g_head_t = 0.0f;     /* Cassette head + pinch roller engaged */
static float    g_key_play_t = 0.0f; /* Cassette transport keys: PLAY / PAUSE latched down */
static float    g_key_pause_t = 0.0f;
static int      g_focus_prev = -1, g_focus_cur = -1;
static uint32_t g_focus_ms = 0;
static int      g_prev_active = 0;   /* Player playing/paused on last update */
static int      g_playing = 0;
static int      g_anim_allowed = 1;
static int      g_layout_cache = -1;

static float approach(float v, float target, float dt_ms, float dur_ms) {
    float step = (dur_ms > 0.0f) ? dt_ms / dur_ms : 1.0f;
    if (v < target) { v += step; if (v > target) v = target; }
    else if (v > target) { v -= step; if (v < target) v = target; }
    return v;
}

static float ease_out_cubic(float t) { float u = 1.0f - t; return 1.0f - u * u * u; }
static float ease_in_out(float t) { return t < 0.5f ? 2 * t * t : 1 - powf(-2 * t + 2, 2) * 0.5f; }

static int focus_anim_active(uint32_t now) {
    const BuAnimSpec *a = bu_theme_anim(BU_ANIM_FOCUS_MOVE);
    uint32_t d = (a && a->duration_ms) ? a->duration_ms : 0u;
    return g_focus_prev >= 0 && (uint32_t)(now - g_focus_ms) < d;
}

static float focus_progress(uint32_t now) {
    const BuAnimSpec *a = bu_theme_anim(BU_ANIM_FOCUS_MOVE);
    if (!a || a->duration_ms == 0 || g_focus_prev < 0 || g_th->reduced_motion) return 1.0f;
    float t = clampf((float)(uint32_t)(now - g_focus_ms) / (float)a->duration_ms, 0.0f, 1.0f);
    return bu_anim_ease(a->ease, t);
}

void home_view_update(uint32_t now, const HvModel *m, int sel, int anim_allowed) {
    g_th = bu_theme_get_active();
    int lay = active_layout(g_th);
    ensure_static_tex(lay);
    uint32_t dt_raw = g_last_ms ? (uint32_t)(now - g_last_ms) : 0u;
    g_last_ms = now;
    float dt = (float)(dt_raw > 120u ? 120u : dt_raw); /* Never jump after screen-off gaps */

    if (lay != g_layout_cache) {
        g_layout_cache = lay;
        g_focus_prev = -1;
    }
    if (sel != g_focus_cur) {
        g_focus_prev = (g_focus_cur >= 0) ? g_focus_cur : -1;
        g_focus_cur = sel;
        g_focus_ms = now;
    }

    int active = m->has_player && m->play &&
                 (m->play->status == BI_PLAY_PLAYING || m->play->status == BI_PLAY_PAUSED ||
                  m->play->status == BI_PLAY_BUFFERING);
    g_playing = active && m->play->status == BI_PLAY_PLAYING;
    g_anim_allowed = anim_allowed;

    uint32_t old_rev = g_cov_rev;
    int cov_changed = cover_sync(now, m);
    /* New tape for a new album: re-insert while the deck is already loaded */
    if (cov_changed && old_rev != 0 && g_cov_rev != 0 && g_insert_t > 0.99f) g_insert_t = 0.0f;
    if (active && !g_prev_active) g_insert_t = 0.0f;
    g_prev_active = active;

    int paused = active && m->play->status == BI_PLAY_PAUSED;
    if (anim_allowed) {
        /* Motor inertia: the platter / reels spin up once the arm (head) is down and coast to a stop */
        int lay_now = active_layout(g_th);
        int drive = g_playing;
        if (lay_now == L_TURNTABLE) drive = g_playing && g_arm_t > 0.85f;
        if (lay_now == L_JEWEL_CD)  drive = g_playing && g_lid_t > 0.6f;
        if (lay_now == L_CASSETTE)  drive = g_playing && g_head_t > 0.9f && g_insert_t > 0.99f;
        g_spin_v = approach(g_spin_v, drive ? 1.0f : 0.0f, dt, drive ? 900.0f : 1300.0f);
        g_spin_ms += dt * (double)ease_in_out(g_spin_v);
        g_ambient_ms += dt;
        g_arm_t    = approach(g_arm_t, g_playing ? 1.0f : 0.0f, dt, 700.0f);
        g_lid_t    = approach(g_lid_t, g_playing ? 1.0f : 0.0f, dt, 560.0f);
        g_tilt_t   = approach(g_tilt_t, g_playing ? 1.0f : 0.0f, dt, 420.0f);
        g_insert_t = approach(g_insert_t, active ? 1.0f : 0.0f, dt, active ? 900.0f : 320.0f);
        /* Heads engage only after the shell is seated */
        g_head_t   = approach(g_head_t, (g_playing && g_insert_t > 0.99f) ? 1.0f : 0.0f, dt, 260.0f);
        g_key_play_t  = approach(g_key_play_t, g_playing ? 1.0f : 0.0f, dt, 120.0f);
        g_key_pause_t = approach(g_key_pause_t, paused ? 1.0f : 0.0f, dt, 120.0f);
    } else {
        /* Dimmed: freeze continuous motion, settle transitions instantly */
        g_arm_t = g_playing ? 1.0f : 0.0f;
        g_lid_t = g_playing ? 1.0f : 0.0f;
        g_tilt_t = g_playing ? 1.0f : 0.0f;
        g_insert_t = active ? 1.0f : 0.0f;
        g_head_t = g_playing ? 1.0f : 0.0f;
        g_key_play_t = g_playing ? 1.0f : 0.0f;
        g_key_pause_t = paused ? 1.0f : 0.0f;
    }
}

int home_view_frame_ms(uint32_t now) {
    if (!g_th || !g_anim_allowed) return 0;
    int lay = active_layout(g_th);
    int transition = focus_anim_active(now) || cover_fade_t(now) < 1.0f;
    float arm_target = g_playing ? 1.0f : 0.0f;
    if (lay == L_TURNTABLE && g_arm_t != arm_target) transition = 1;
    if (lay == L_JEWEL_CD && g_lid_t != arm_target) transition = 1;
    if (lay == L_MAGAZINE && g_tilt_t != arm_target) transition = 1;
    if (lay == L_CASSETTE) {
        if (g_insert_t != (g_prev_active ? 1.0f : 0.0f)) transition = 1;
        if (g_head_t != ((g_playing && g_insert_t > 0.99f) ? 1.0f : 0.0f)) transition = 1;
        if (g_key_play_t != arm_target) transition = 1;
        if (g_key_pause_t > 0.0f && g_key_pause_t < 1.0f) transition = 1;
    }
    if (transition) return 16;
    /* Spinning (or coasting to a stop after pause) */
    if ((g_playing || g_spin_v > 0.0f) && lay != L_MAGAZINE) return 33;
    if (lay == L_PETAL) return 50; /* Falling petals: gentle 20 fps ambient */
    return 0;
}

/* =========================================================================
 * Shared now-playing text helpers
 * ========================================================================= */

static const char *status_label(const HvModel *m) {
    if (!m->has_player || !m->play) return bu_tr("未在播放", "Not playing");
    switch (m->play->status) {
    case BI_PLAY_PLAYING:   return bu_tr("正在播放", "Now playing");
    case BI_PLAY_PAUSED:    return bu_tr("已暂停", "Paused");
    case BI_PLAY_BUFFERING: return bu_tr("缓冲中", "Buffering");
    default:                return bu_tr("已停止", "Stopped");
    }
}

static const char *np_title(const HvModel *m) {
    if (!m->has_player || !m->play) return bu_tr("没有正在播放的曲目", "Nothing playing");
    return m->play->title[0] ? m->play->title : bu_tr("未知曲目", "Unknown track");
}

static const char *np_artist(const HvModel *m) {
    if (!m->has_player || !m->play)
        return bu_tr("在 Sonata 或 Kikoeru 中开始播放", "Start playback in Sonata or Kikoeru");
    return m->play->artist[0] ? m->play->artist : (m->play->album[0] ? m->play->album : "");
}

static float np_ratio(const HvModel *m) {
    if (!m->has_player || !m->play || m->play->duration_ms == 0) return 0.0f;
    return clampf((float)m->play->position_ms / (float)m->play->duration_ms, 0.0f, 1.0f);
}

static void np_times(const HvModel *m, char *pos, char *dur, size_t n) {
    if (!m->has_player || !m->play) {
        snprintf(pos, n, "0:00");
        snprintf(dur, n, "0:00");
        return;
    }
    fmt_time(m->play->position_ms, pos, n);
    fmt_time(m->play->duration_ms, dur, n);
}

static SDL_Rect focus_rect(int lay, uint32_t now) {
    SDL_Rect cur = item_rect(lay, g_focus_cur < 0 ? 0 : g_focus_cur);
    if (g_focus_prev < 0) return cur;
    SDL_Rect pr = item_rect(lay, g_focus_prev);
    float p = focus_progress(now);
    SDL_Rect o;
    o.x = (int)(pr.x + (cur.x - pr.x) * p);
    o.y = (int)(pr.y + (cur.y - pr.y) * p);
    o.w = (int)(pr.w + (cur.w - pr.w) * p);
    o.h = (int)(pr.h + (cur.h - pr.h) * p);
    return o;
}

static float focus_weight(int i, int sel, int focus_visible, uint32_t now) {
    if (!focus_visible) return 0.0f;
    if (g_focus_prev < 0 || !focus_anim_active(now)) return (i == sel) ? 1.0f : 0.0f;
    float p = focus_progress(now);
    if (i == g_focus_cur)  return p;
    if (i == g_focus_prev) return 1.0f - p;
    return 0.0f;
}

static SDL_Rect scaled(SDL_Rect r, float s) {
    if (s == 1.0f) return r;
    int nw = (int)(r.w * s), nh = (int)(r.h * s);
    SDL_Rect o = { r.x - (nw - r.w) / 2, r.y - (nh - r.h) / 2, nw, nh };
    return o;
}

static float sel_scale(uint32_t now) {
    const BuAnimSpec *a = bu_theme_anim(BU_ANIM_FOCUS_MOVE);
    if (!a || a->effect != BU_ANIM_SCALE || a->scale_to <= 1.0f) return 1.0f;
    return 1.0f + (a->scale_to - 1.0f) * focus_progress(now);
}

/* =========================================================================
 * Layout: Turntable
 * ========================================================================= */

static void render_turntable(uint32_t now, const HvModel *m, int sel) {
    const int lay = L_TURNTABLE;
    int rad = g_th->layout.card_radius;
    bu_fill_round_rect(28, 80, 520, 628, rad, C(BU_COL_BG_ALT));
    bu_draw_round_outline(28, 80, 520, 628, rad, 1, C(BU_COL_CARD_BORDER));

    const int cx = 272, cy = 360;
    float angle = (float)fmod(g_spin_ms * 360.0 / 5400.0, 360.0); /* ~11 rpm: calm, readable label */
    bu_fill_circle(cx, cy, 224, mix(C(BU_COL_BG_ALT), K_BLACK, 0.35f));
    bu_draw_ring(cx, cy, 224, 2, with_a(C(BU_COL_CARD_BORDER), 200));
    if (g_vinyl_tex) bu_draw_tex_ex(g_vinyl_tex, cx - 210, cy - 210, 420, 420, 0.0f, 255);

    if (!draw_cover(now, cx - 82, cy - 82, 164, 164, angle, 1, 255)) {
        bu_fill_circle(cx, cy, 82, C(BU_COL_ACCENT));
        bu_draw_ring(cx, cy, 70, 2, with_a(C(BU_COL_BG), 110));
        float a = angle * (float)M_PI / 180.0f;
        bu_fill_circle(cx + (int)(54 * cosf(a)), cy + (int)(54 * sinf(a)), 8, with_a(C(BU_COL_BG), 170));
    }
    bu_fill_circle(cx, cy, 7, C(BU_COL_TEXT_MUTED));
    /* Static light sheen across the grooves */
    bu_fill_quad(cx - 30, cy - 205, cx + 8, cy - 207, cx + 4, cy - 86, cx - 14, cy - 86, with_a(K_WHITE, 16));
    bu_fill_quad(cx + 30, cy + 205, cx - 8, cy + 207, cx - 4, cy + 86, cx + 14, cy + 86, with_a(K_WHITE, 12));

    /* Tonearm: pivot top-right of the platter, swings onto the record when playing */
    const float px = 506, py = 128, len = 300;  /* Counterweight must stay inside the plinth (top y=80) */
    float a_deg = 2.0f + 21.0f * ease_in_out(g_arm_t);
    float a = a_deg * (float)M_PI / 180.0f;
    float ux = -sinf(a), uy = cosf(a);      /* Arm direction */
    float nx = -uy, ny = ux;                /* Normal */
    float ex = px + ux * len, ey = py + uy * len;
    bu_fill_circle((int)(px - ux * 32), (int)(py - uy * 32), 14, C(BU_COL_CARD_SEL));
    bu_fill_quad(px + nx * 4, py + ny * 4, ex + nx * 3, ey + ny * 3, ex - nx * 3, ey - ny * 3,
                 px - nx * 4, py - ny * 4, C(BU_COL_TEXT_SUB));
    float hx = ux * cosf(0.5f) - uy * sinf(0.5f), hy = ux * sinf(0.5f) + uy * cosf(0.5f);
    float hnx = -hy, hny = hx;
    bu_fill_quad(ex + hnx * 9, ey + hny * 9, ex + hx * 30 + hnx * 9, ey + hy * 30 + hny * 9,
                 ex + hx * 30 - hnx * 9, ey + hy * 30 - hny * 9, ex - hnx * 9, ey - hny * 9,
                 C(BU_COL_TEXT));
    bu_fill_circle((int)px, (int)py, 26, C(BU_COL_CARD));
    bu_draw_ring((int)px, (int)py, 26, 2, C(BU_COL_CARD_BORDER));
    bu_fill_circle((int)px, (int)py, 9, C(BU_COL_ACCENT));

    /* Now playing text below the platter */
    bu_draw_text(BU_FONT_XS, status_label(m), 52, 600, 200, BU_ALIGN_LEFT, C(BU_COL_ACCENT));
    if (m->has_player && m->play && m->play->format[0]) {
        bu_draw_text(BU_FONT_MONO, m->play->format, 300, 600, 224, BU_ALIGN_RIGHT, C(BU_COL_TEXT_SUB));
    }
    bu_draw_text(BU_FONT_M, np_title(m), 52, 626, 472, BU_ALIGN_LEFT, C(BU_COL_TEXT));
    bu_draw_text(BU_FONT_XS, np_artist(m), 52, 660, 330, BU_ALIGN_LEFT, C(BU_COL_TEXT_SUB));
    char pos[16], dur[16], tt[40];
    np_times(m, pos, dur, sizeof(pos));
    snprintf(tt, sizeof(tt), "%s / %s", pos, dur);
    bu_draw_text(BU_FONT_MONO, tt, 384, 660, 140, BU_ALIGN_RIGHT, C(BU_COL_TEXT_MUTED));
    bu_draw_progress_bar(52, 690, 472, 5, np_ratio(m), C(BU_COL_PROG_TRACK), C(BU_COL_PROG_FILL));

    /* Menu rows with a sliding focus plate:
     * 1) static unselected card backs + divider, 2) sliding focus plate on top (never clipped
     *    by the outgoing card), 3) icons/text with icon tint locked to focus_progress(). */
    int ir = item_radius();
    for (int i = 0; i < HV_ITEM_COUNT; i++) {
        SDL_Rect r = item_rect(lay, i);
        bu_fill_round_rect(r.x, r.y, r.w, r.h, ir, C(BU_COL_CARD));
        bu_draw_round_outline(r.x, r.y, r.w, r.h, ir, g_th->layout.border_w, C(BU_COL_CARD_BORDER));
        if (i == 3) bu_fill_rect(r.x + 8, r.y - 7, r.w - 16, 1, with_a(C(BU_COL_CARD_BORDER), 160));
    }
    if (m->focus_visible) {
        SDL_Rect f = focus_rect(lay, now);
        bu_fill_round_rect(f.x, f.y, f.w, f.h, ir, C(BU_COL_CARD_SEL));
        bu_draw_round_outline(f.x, f.y, f.w, f.h, ir, g_th->layout.focus_ring_w, C(BU_COL_FOCUS_RING));
    }
    for (int i = 0; i < HV_ITEM_COUNT; i++) {
        SDL_Rect r = item_rect(lay, i);
        float wt = focus_weight(i, sel, m->focus_visible, now);
        draw_icon_t(r.x + 16, r.y + 14, 64, i, wt);
        bu_draw_text(BU_FONT_M, item_title(i), r.x + 98, r.y + 14, r.w - 120, BU_ALIGN_LEFT, C(BU_COL_TEXT));
        bu_draw_text(BU_FONT_XS, item_sub(i, m), r.x + 98, r.y + 52, r.w - 120, BU_ALIGN_LEFT,
                     item_live(i, m) ? C(BU_COL_OK) : C(BU_COL_TEXT_SUB));
    }
}

/* =========================================================================
 * Layout: Jewel case CD
 * ========================================================================= */

static void draw_persp_tex(SDL_Texture *tex, float x0, float y0t, float y0b,
                           float x1, float y1t, float y1b, uint8_t alpha) {
    SDL_Renderer *ren = bu_gfx_renderer();
    if (!tex || !ren || fabsf(x1 - x0) < 1.5f) return;
#if SDL_VERSION_ATLEAST(2, 0, 18)
    enum { STRIPS = 8 };
    SDL_SetTextureAlphaMod(tex, alpha);
    SDL_Color wh = { 255, 255, 255, 255 };
    for (int i = 0; i < STRIPS; i++) {
        float u0 = (float)i / STRIPS, u1 = (float)(i + 1) / STRIPS;
        float lx = x0 + (x1 - x0) * u0, rx = x0 + (x1 - x0) * u1;
        float lt = y0t + (y1t - y0t) * u0, lb = y0b + (y1b - y0b) * u0;
        float rt = y0t + (y1t - y0t) * u1, rb = y0b + (y1b - y0b) * u1;
        SDL_Vertex v[4] = {
            { { lx, lt }, wh, { u0, 0.0f } },
            { { rx, rt }, wh, { u1, 0.0f } },
            { { rx, rb }, wh, { u1, 1.0f } },
            { { lx, lb }, wh, { u0, 1.0f } }
        };
        const int idx[6] = { 0, 1, 2, 0, 2, 3 };
        SDL_RenderGeometry(ren, tex, v, 4, idx, 6);
    }
    SDL_SetTextureAlphaMod(tex, 255);
#else
    (void)y0t; (void)y0b; (void)y1t; (void)y1b; (void)alpha;
#endif
}

static void render_jewel_cd(uint32_t now, const HvModel *m, int sel) {
    const int lay = L_JEWEL_CD;
    float lt = ease_out_cubic(g_lid_t);
    const int bx = 72 + (int)(24.0f * lt), by = 92, bw = 400, bh = 352, hinge = 18;
    const int cx = bx + hinge + (bw - hinge) / 2, cy = by + bh / 2;
    BuColor tray = g_th->palette_light ? mix(C(BU_COL_BG_ALT), K_BLACK, 0.08f)
                                       : mix(C(BU_COL_BG_ALT), C(BU_COL_CARD), 0.35f);
    bu_fill_round_rect(bx + 6, by + 10, bw, bh, 10, with_a(K_BLACK, 98)); /* Shadow */
    bu_fill_round_rect(bx, by, bw, bh, 10, tray);
    /* Molded tray ribs */
    for (int k = -4; k <= 4; k++) {
        bu_fill_rect(bx + hinge + 10, cy + k * 30, bw - hinge - 20, 2,
                     g_th->palette_light ? with_a(K_BLACK, 18) : with_a(K_WHITE, 12));
    }

    float angle = (float)fmod(g_spin_ms * 360.0 / 3600.0, 360.0); /* ~17 rpm */
    /* Tray hub teeth */
    bu_fill_circle(cx, cy, 46, mix(tray, C(BU_COL_TEXT), 0.12f));
    for (int k = 0; k < 12; k++) {
        float ta = k * 30.0f * (float)M_PI / 180.0f;
        solid_rot(cx + (int)(38 * cosf(ta)) - 4, cy + (int)(38 * sinf(ta)) - 2,
                  8, 4, k * 30.0f, mix(tray, K_BLACK, 0.30f));
    }
    if (g_cd_tex) bu_draw_tex_ex(g_cd_tex, cx - 150, cy - 150, 300, 300, 0.0f, 255);
    (void)draw_cover(now, cx - 146, cy - 146, 292, 292, angle, 1, 225);
    if (g_cd_sheen) bu_draw_tex_ex(g_cd_sheen, cx - 150, cy - 150, 300, 300, 0.0f, 255);
    bu_fill_circle(cx, cy, 40, with_a(mix(C(BU_COL_BG_ALT), K_WHITE, 0.18f), 235));
    bu_draw_ring(cx, cy, 40, 2, with_a(K_WHITE, 90));
    float a = angle * (float)M_PI / 180.0f;
    bu_fill_circle(cx + (int)(28 * cosf(a)), cy + (int)(28 * sinf(a)), 4, with_a(C(BU_COL_TEXT_MUTED), 200));
    bu_draw_ring(cx, cy, 22, 2, with_a(C(BU_COL_TEXT_MUTED), 160));
    bu_fill_circle(cx, cy, 11, C(BU_COL_BG));

    /* Perspective flipping booklet lid hinged on the left (0 -> ~97 deg) */
    {
        float flip = lt * (float)(M_PI * 0.54);
        float cosA = cosf(flip), sinA = sinf(flip);
        float full_w = (float)(bw - hinge);
        float lx = (float)(bx + hinge);
        float rx = lx + cosA * full_w;
        float persp = sinA * 22.0f;
        float y0t = (float)by, y0b = (float)(by + bh);
        float y1t = (float)by - persp, y1b = (float)(by + bh) + persp;

        if (cosA >= 0.0f) {
            if (rx - lx > 2.0f) {
                float ft = cover_fade_t(now);
                SDL_Texture *cur = g_cov.sq, *prev = g_cov_prev.sq;
                if (cur || prev) {
                    if (prev && ft < 1.0f) draw_persp_tex(prev, lx, y0t, y0b, rx, y1t, y1b, (uint8_t)(255 * (1.0f - ft)));
                    if (cur) draw_persp_tex(cur, lx, y0t, y0b, rx, y1t, y1b, (uint8_t)(255 * (prev ? ft : 1.0f)));
                } else {
                    bu_fill_quad(lx, y0t, rx, y1t, rx, y1b, lx, y0b, C(BU_COL_CARD));
                    if (rx - lx > 200.0f) {
                        bu_draw_text_vcenter(BU_FONT_L, "BrickToDAP", (int)lx, by + 120, 60,
                                             (int)(rx - lx), BU_ALIGN_CENTER, C(BU_COL_ACCENT));
                        bu_draw_text_vcenter(BU_FONT_XS, bu_tr("插入一张唱片开始聆听", "Play something to open the case"),
                                             (int)lx, by + 180, 40, (int)(rx - lx), BU_ALIGN_CENTER, C(BU_COL_TEXT_SUB));
                    }
                }
                bu_fill_quad(lx, y0t, rx, y1t, rx, y1b, lx, y0b, with_a(K_BLACK, (int)(sinA * 72.0f)));
                float sx0 = lx + (rx - lx) * 0.55f, sx1 = lx + (rx - lx) * 0.74f;
                float sx2 = lx + (rx - lx) * 0.34f, sx3 = lx + (rx - lx) * 0.15f;
                float sy0 = y0t + (y1t - y0t) * 0.55f, sy1 = y0t + (y1t - y0t) * 0.74f;
                float sy2 = y0b + (y1b - y0b) * 0.34f, sy3 = y0b + (y1b - y0b) * 0.15f;
                bu_fill_quad(sx0, sy0, sx1, sy1, sx2, sy2, sx3, sy3, with_a(K_WHITE, 28));
                bu_fill_quad(rx - 1.5f, y1t, rx + 1.5f, y1t, rx + 1.5f, y1b, rx - 1.5f, y1b, with_a(K_WHITE, 120));
            }
        } else {
            bu_fill_quad(rx, y1t, lx, y0t, lx, y0b, rx, y1b, mix(C(BU_COL_CARD), K_BLACK, 0.12f));
            float inset = 0.22f;
            float ax = rx + (lx - rx) * inset;
            float at = y1t + (y0t - y1t) * inset, ab = y1b + (y0b - y1b) * inset;
            bu_fill_quad(ax, at + 22, lx - 4, y0t + 22, lx - 4, y0b - 22, ax, ab - 22, with_a(C(BU_COL_ACCENT), 52));
            bu_fill_quad(rx - 1.5f, y1t, rx + 1.5f, y1t, rx + 1.5f, y1b, rx - 1.5f, y1b, with_a(K_WHITE, 115));
        }
    }

    /* Molded left hinge + subtle acrylic rim */
    BuColor hcol = g_th->palette_light ? mix(C(BU_COL_BG_ALT), K_BLACK, 0.18f) : C(BU_COL_PILL_BG);
    BuColor hrib = g_th->palette_light ? with_a(K_BLACK, 35) : with_a(C(BU_COL_CARD_BORDER), 200);
    bu_fill_round_rect(bx, by, hinge, bh, 6, hcol);
    for (int k = by + 14; k < by + bh - 10; k += 20) {
        bu_fill_rect(bx + 4, k, hinge - 8, 2, hrib);
    }
    bu_draw_round_outline(bx, by, bw, bh, 10, 1, with_a(K_WHITE, g_th->palette_light ? 90 : 48));

    /* Info column */
    const int ix = 520, iw = 476;
    bu_draw_text(BU_FONT_S, status_label(m), ix, 100, iw, BU_ALIGN_LEFT, C(BU_COL_ACCENT));
    bu_draw_text_wrap(BU_FONT_L, np_title(m), ix, 138, iw, 92, BU_ALIGN_LEFT, C(BU_COL_TEXT));
    bu_draw_text(BU_FONT_M, np_artist(m), ix, 238, iw, BU_ALIGN_LEFT, C(BU_COL_TEXT_SUB));
    if (m->has_player && m->play && m->play->album[0]) {
        bu_draw_text(BU_FONT_S, m->play->album, ix, 278, iw, BU_ALIGN_LEFT, C(BU_COL_TEXT_MUTED));
    }
    int chip_x = ix;
    if (m->has_player && m->play) {
        const char *chips[2] = { m->play->format, m->play->output };
        for (int k = 0; k < 2; k++) {
            if (!chips[k][0]) continue;
            int cw = bu_text_width(BU_FONT_XS, chips[k]) + 24;
            bu_draw_pill(chip_x, 322, cw, 32, C(BU_COL_PILL_BG), k ? C(BU_COL_CARD_BORDER) : C(BU_COL_ACCENT),
                         BU_FONT_XS, chips[k], k ? C(BU_COL_TEXT_SUB) : C(BU_COL_ACCENT));
            chip_x += cw + 10;
        }
    }
    bu_draw_progress_bar(ix, 388, iw, 6, np_ratio(m), C(BU_COL_PROG_TRACK), C(BU_COL_PROG_FILL));
    char pos[16], dur[16];
    np_times(m, pos, dur, sizeof(pos));
    bu_draw_text(BU_FONT_MONO, pos, ix, 404, 200, BU_ALIGN_LEFT, C(BU_COL_TEXT_MUTED));
    bu_draw_text(BU_FONT_MONO, dur, ix + iw - 200, 404, 200, BU_ALIGN_RIGHT, C(BU_COL_TEXT_MUTED));

    /* Tile row with sliding focus plate (same 3-pass + synced icon tint as turntable) */
    int ir = item_radius();
    for (int i = 0; i < HV_ITEM_COUNT; i++) {
        SDL_Rect r = item_rect(lay, i);
        bu_fill_round_rect(r.x, r.y, r.w, r.h, ir, C(BU_COL_CARD));
        bu_draw_round_outline(r.x, r.y, r.w, r.h, ir, g_th->layout.border_w, C(BU_COL_CARD_BORDER));
    }
    if (m->focus_visible) {
        SDL_Rect f = focus_rect(lay, now);
        bu_fill_round_rect(f.x, f.y, f.w, f.h, ir, C(BU_COL_CARD_SEL));
        bu_draw_round_outline(f.x, f.y, f.w, f.h, ir, g_th->layout.focus_ring_w, C(BU_COL_FOCUS_RING));
    }
    for (int i = 0; i < HV_ITEM_COUNT; i++) {
        SDL_Rect r = item_rect(lay, i);
        float wt = focus_weight(i, sel, m->focus_visible, now);
        draw_icon_t(r.x + (r.w - 64) / 2, r.y + 16, 64, i, wt);
        bu_draw_text(BU_FONT_S, item_title(i), r.x + 6, r.y + 90, r.w - 12, BU_ALIGN_CENTER, C(BU_COL_TEXT));
        HvKind k = card_at(i)->kind;
        const char *st = kind_is_app(k) ? (card_at(i)->installed ? bu_tr("就绪", "Ready") : bu_tr("未安装", "Missing"))
                       : (k == HV_K_MTP ? (m->mtp_active ? "ON" : "OFF") : "");
        if (st[0]) {
            bu_draw_text(BU_FONT_XS, st, r.x + 6, r.y + 120, r.w - 12, BU_ALIGN_CENTER,
                         item_live(i, m) ? C(BU_COL_OK) : C(BU_COL_TEXT_MUTED));
        }
    }
    if (sel >= 0 && sel < HV_ITEM_COUNT) {
        bu_draw_text(BU_FONT_XS, item_sub(sel, m), 28, 650, 968, BU_ALIGN_CENTER, C(BU_COL_TEXT_SUB));
    }
}

/* =========================================================================
 * Layout: Cassette deck (Scheme 1 · Transparent Crystal Shell)
 * ========================================================================= */

static int theme_is_light(void) {
    BuColor bg = C(BU_COL_BG);
    return (0.299f * bg.r + 0.587f * bg.g + 0.114f * bg.b) > 140.0f;
}

static BuColor ink_on_color(BuColor bg) {
    float lum = 0.299f * bg.r + 0.587f * bg.g + 0.114f * bg.b;
    return lum > 155.0f ? (BuColor){ 17, 17, 17, 255 } : K_WHITE;
}

static void hv_draw_line(float x0, float y0, float x1, float y1, float w, BuColor col) {
    float dx = x1 - x0, dy = y1 - y0;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 0.01f) return;
    float nx = -dy / len * (w * 0.5f), ny = dx / len * (w * 0.5f);
    bu_fill_quad(x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny, col);
}

static void draw_screw_hv(int cx, int cy, int r) {
    int light = theme_is_light();
    BuColor hole = light ? (BuColor){ 140, 130, 115, 255 } : (BuColor){ 21, 20, 18, 255 };
    BuColor rim  = light ? with_a(K_BLACK, 64) : with_a(K_WHITE, 56);
    BuColor slot = light ? with_a(K_BLACK, 115) : with_a(K_WHITE, 90);
    bu_fill_circle(cx, cy, r, hole);
    bu_draw_ring(cx, cy, r, 1, rim);
    int arm = (int)(r * 0.55f);
    if (arm < 2) arm = 2;
    bu_fill_rect(cx - arm, cy, arm * 2 + 1, 1, slot);
    bu_fill_rect(cx, cy - arm, 1, arm * 2 + 1, slot);
}

static SDL_Texture *g_hv_corner_mask = NULL;
static int          g_hv_corner_r = 0;

static SDL_Texture *hv_corner_mask(int r) {
    if (r < 2) return NULL;
    if (g_hv_corner_mask && g_hv_corner_r == r) return g_hv_corner_mask;
    if (g_hv_corner_mask) { SDL_DestroyTexture(g_hv_corner_mask); g_hv_corner_mask = NULL; }
    uint8_t *px = (uint8_t *)calloc((size_t)r * (size_t)r, 4);
    if (!px) return NULL;
    for (int yy = 0; yy < r; yy++) {
        for (int xx = 0; xx < r; xx++) {
            float dx = (float)r - (xx + 0.5f);
            float dy = (float)r - (yy + 0.5f);
            float cov = clampf(sqrtf(dx * dx + dy * dy) - ((float)r - 0.5f), 0.0f, 1.0f);
            uint8_t *o = px + ((size_t)yy * (size_t)r + (size_t)xx) * 4;
            o[0] = o[1] = o[2] = 255;
            o[3] = (uint8_t)(cov * 255.0f + 0.5f);
        }
    }
    g_hv_corner_mask = bu_tex_from_rgba(px, r, r);
    free(px);
    if (g_hv_corner_mask) SDL_SetTextureBlendMode(g_hv_corner_mask, SDL_BLENDMODE_BLEND);
    g_hv_corner_r = r;
    return g_hv_corner_mask;
}

static void hv_clip_cover_corners(int fx, int fy, int fw, int fh, int r, BuColor shell_col) {
    SDL_Renderer *ren = bu_gfx_renderer();
    SDL_Texture *m = hv_corner_mask(r);
    if (!m || !ren) return;
    SDL_SetTextureColorMod(m, shell_col.r, shell_col.g, shell_col.b);
    SDL_SetTextureAlphaMod(m, 255);
    SDL_Rect dst[4] = {
        { fx,          fy,          r, r },
        { fx + fw - r, fy,          r, r },
        { fx,          fy + fh - r, r, r },
        { fx + fw - r, fy + fh - r, r, r }
    };
    SDL_RendererFlip flp[4] = {
        SDL_FLIP_NONE,
        SDL_FLIP_HORIZONTAL,
        SDL_FLIP_VERTICAL,
        (SDL_RendererFlip)(SDL_FLIP_HORIZONTAL | SDL_FLIP_VERTICAL)
    };
    for (int i = 0; i < 4; i++) SDL_RenderCopyEx(ren, m, NULL, &dst[i], 0.0, NULL, flp[i]);
}

#define HV_FROST_W 96
#define HV_FROST_H 60
static SDL_Texture *g_hv_frost_blur = NULL;
static SDL_Texture *g_hv_frost_strip = NULL;
static int          g_hv_frost_sw = 0, g_hv_frost_sh = 0;

static void hv_box_blur(uint8_t *img, uint8_t *tmp, int w, int h, int r) {
    const int win = 2 * r + 1;
    for (int y = 0; y < h; y++) {
        const uint8_t *row = img + (size_t)y * w * 4;
        uint8_t *out = tmp + (size_t)y * w * 4;
        for (int c = 0; c < 3; c++) {
            int sum = 0;
            for (int k = -r; k <= r; k++) sum += row[(k < 0 ? 0 : (k >= w ? w - 1 : k)) * 4 + c];
            for (int x = 0; x < w; x++) {
                out[x * 4 + c] = (uint8_t)(sum / win);
                int xa = x + r + 1 >= w ? w - 1 : x + r + 1;
                int xr = x - r < 0 ? 0 : x - r;
                sum += row[xa * 4 + c] - row[xr * 4 + c];
            }
        }
    }
    for (int x = 0; x < w; x++) {
        for (int c = 0; c < 3; c++) {
            int sum = 0;
            for (int k = -r; k <= r; k++) sum += tmp[((size_t)(k < 0 ? 0 : (k >= h ? h - 1 : k)) * w + x) * 4 + c];
            for (int y = 0; y < h; y++) {
                img[((size_t)y * w + x) * 4 + c] = (uint8_t)(sum / win);
                int ya = y + r + 1 >= h ? h - 1 : y + r + 1;
                int yr = y - r < 0 ? 0 : y - r;
                sum += tmp[((size_t)ya * w + x) * 4 + c] - tmp[((size_t)yr * w + x) * 4 + c];
            }
        }
    }
}

static SDL_Texture *hv_frost_strip_tex(SDL_Texture *cv, const SDL_Rect *src_crop,
                                       const SDL_Rect *face, const SDL_Rect *strip, int sr) {
    SDL_Renderer *ren = bu_gfx_renderer();
    if (!cv || !ren) return NULL;
    if (cv != g_hv_frost_src || !g_hv_frost_blur) {
        g_hv_frost_src = cv;
        g_hv_frost_sw = g_hv_frost_sh = 0;
        uint8_t *px = (uint8_t *)calloc((size_t)HV_FROST_W * HV_FROST_H * 4, 1);
        SDL_Texture *cap = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET, HV_FROST_W, HV_FROST_H);
        if (px && cap) {
            SDL_SetRenderTarget(ren, cap);
            SDL_RenderCopy(ren, cv, src_crop, NULL);
            SDL_RenderReadPixels(ren, NULL, SDL_PIXELFORMAT_ABGR8888, px, HV_FROST_W * 4);
            SDL_SetRenderTarget(ren, NULL);
            uint8_t *tmp = (uint8_t *)malloc((size_t)HV_FROST_W * HV_FROST_H * 4);
            if (tmp) {
                hv_box_blur(px, tmp, HV_FROST_W, HV_FROST_H, 2);
                hv_box_blur(px, tmp, HV_FROST_W, HV_FROST_H, 2);
                free(tmp);
            }
            if (g_hv_frost_blur) SDL_DestroyTexture(g_hv_frost_blur);
            g_hv_frost_blur = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, HV_FROST_W, HV_FROST_H);
            if (g_hv_frost_blur) {
                SDL_SetTextureBlendMode(g_hv_frost_blur, SDL_BLENDMODE_BLEND);
                SDL_UpdateTexture(g_hv_frost_blur, NULL, px, HV_FROST_W * 4);
            }
        }
        if (cap) SDL_DestroyTexture(cap);
        free(px);
    }
    if (!g_hv_frost_blur) return NULL;
    int sw = strip->w, sh = strip->h;
    if (g_hv_frost_strip && g_hv_frost_sw == sw && g_hv_frost_sh == sh) return g_hv_frost_strip;
    g_hv_frost_sw = sw;
    g_hv_frost_sh = sh;
    int bx = (strip->x - face->x) * HV_FROST_W / face->w;
    int by = (strip->y - face->y) * HV_FROST_H / face->h;
    int bw = sw * HV_FROST_W / face->w;
    int bh = sh * HV_FROST_H / face->h;
    if (bw < 1) bw = 1;
    if (bh < 1) bh = 1;
    if (bx + bw > HV_FROST_W) bw = HV_FROST_W - bx;
    if (by + bh > HV_FROST_H) bh = HV_FROST_H - by;
    SDL_Rect bsrc = { bx, by, bw, bh };
    uint8_t *px = (uint8_t *)calloc((size_t)sw * sh * 4, 1);
    SDL_Texture *cap = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET, sw, sh);
    if (px && cap) {
        SDL_SetRenderTarget(ren, cap);
        SDL_RenderCopy(ren, g_hv_frost_blur, &bsrc, NULL);
        SDL_RenderReadPixels(ren, NULL, SDL_PIXELFORMAT_ABGR8888, px, sw * 4);
        SDL_SetRenderTarget(ren, NULL);
        const float r = (float)sr;
        for (int yy = 0; yy < sh; yy++) {
            for (int xx = 0; xx < sw; xx++) {
                float fx = xx + 0.5f, fy = yy + 0.5f;
                float dx = fmaxf(fmaxf(r - fx, fx - (sw - 1.0f - r)), 0.0f);
                float dy = fmaxf(fmaxf(r - fy, fy - (sh - 1.0f - r)), 0.0f);
                px[((size_t)yy * sw + xx) * 4 + 3] =
                    (dx == 0.0f || dy == 0.0f || dx * dx + dy * dy <= r * r) ? 255 : 0;
            }
        }
        if (g_hv_frost_strip) SDL_DestroyTexture(g_hv_frost_strip);
        g_hv_frost_strip = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, sw, sh);
        if (g_hv_frost_strip) {
            SDL_SetTextureBlendMode(g_hv_frost_strip, SDL_BLENDMODE_BLEND);
            SDL_UpdateTexture(g_hv_frost_strip, NULL, px, sw * 4);
        }
    }
    if (cap) SDL_DestroyTexture(cap);
    free(px);
    return g_hv_frost_strip;
}

static void draw_reel(int cx, int cy, int pack_d, float deg) {
    const int hub_r = 19;
    const int pack_r = pack_d / 2;
    if (pack_r > hub_r) {
        bu_fill_circle(cx, cy, pack_r, (BuColor){ 48, 34, 24, 255 });
        bu_draw_ring(cx, cy, pack_r, 2, (BuColor){ 32, 22, 15, 255 });
        for (int r = hub_r + 5; r < pack_r - 2; r += 5) {
            bu_draw_ring(cx, cy, r, 1, (BuColor){ 96, 70, 48, 120 });
        }
    }
    bu_fill_circle(cx, cy, hub_r, (BuColor){ 234, 230, 223, 255 });
    bu_draw_ring(cx, cy, hub_r, 1, (BuColor){ 170, 163, 152, 255 });
    for (int k = 0; k < 6; k++) {
        float a = (deg + k * 60.0f) * (float)M_PI / 180.0f;
        int tx = cx + (int)(12 * cosf(a)), ty = cy + (int)(12 * sinf(a));
        solid_rot(tx - 4, ty - 2, 8, 4, deg + k * 60.0f, (BuColor){ 125, 119, 109, 255 });
    }
    bu_fill_circle(cx, cy, 6, (BuColor){ 24, 22, 20, 255 });
}

/* Integrated deck mechanism inside the bottom trapezoid recess of the crystal shell */
static void draw_deck_heads(int cx, int bottom_y, float head_t) {
    SDL_Renderer *ren = bu_gfx_renderer();
    int light = theme_is_light();
    float e = ease_out_cubic(head_t);
    int off = (int)((1.0f - e) * 24.0f + 0.5f);
    const int trap_w = 302, th = 44;
    const int tx0 = cx - trap_w / 2;
    const int oy = bottom_y - th;
    const int tape_y = bottom_y - 20;
    const int sag = (int)((1.0f - e) * 4.0f + 0.5f);
    BuColor recess = light ? (BuColor){ 38, 34, 29, 255 } : (BuColor){ 9, 8, 7, 255 };
    BuColor rim    = light ? with_a(K_BLACK, 58) : with_a(K_WHITE, 42);

    /* 1. Trapezoid recess well */
    bu_fill_quad((float)(tx0 + 20), (float)oy,
                 (float)(tx0 + trap_w - 20), (float)oy,
                 (float)(tx0 + trap_w), (float)bottom_y,
                 (float)tx0, (float)bottom_y, recess);

    /* 2. Registration holes on lower skirt flanks */
    for (int side = -1; side <= 1; side += 2) {
        int hx = cx + side * (trap_w * 36 / 100);
        int hy = bottom_y - 11;
        bu_fill_circle(hx, hy, 6, (BuColor){ 31, 29, 27, 255 });
        bu_draw_ring(hx, hy, 6, 1, with_a(K_WHITE, 38));
    }

    /* 3. Clip tape & animated heads strictly inside the opening */
    SDL_Rect prev_clip;
    int had_clip = 0;
    if (ren) {
        had_clip = SDL_RenderIsClipEnabled(ren);
        if (had_clip) SDL_RenderGetClipRect(ren, &prev_clip);
        SDL_Rect clip = { tx0 - 2, oy - 2, trap_w + 4, th + 2 };
        if (had_clip) SDL_IntersectRect(&prev_clip, &clip, &clip);
        SDL_RenderSetClipRect(ren, &clip);
    }

    const int t0x = tx0 + 16, t1x = tx0 + trap_w - 16;
    if (sag > 0) {
        hv_draw_line((float)t0x, (float)(tape_y + 2), (float)cx, (float)(tape_y + 2 + sag), 4.0f, (BuColor){ 125, 85, 56, 255 });
        hv_draw_line((float)cx, (float)(tape_y + 2 + sag), (float)t1x, (float)(tape_y + 2), 4.0f, (BuColor){ 125, 85, 56, 255 });
    } else {
        bu_fill_rect(t0x, tape_y, t1x - t0x, 4, (BuColor){ 125, 85, 56, 255 });
    }
    bu_fill_rect(t0x + 6, tape_y, t1x - t0x - 12, 1, with_a((BuColor){ 255, 215, 170, 255 }, 72));

    /* Brass guide posts */
    const int guide_dx = trap_w * 30 / 100;
    const int guide_off = (int)(off * 0.4f);
    for (int side = -1; side <= 1; side += 2) {
        int gx = cx + side * guide_dx - 4;
        int gy = tape_y - 9 + guide_off;
        bu_fill_round_rect(gx, gy, 7, 20, 3, (BuColor){ 184, 147, 90, 255 });
        bu_fill_rect(gx + 2, gy + 2, 2, 16, with_a(K_WHITE, 88));
    }

    /* Erase head */
    int ex = cx - 49;
    bu_fill_round_rect(ex - 10, tape_y + 2 + off, 20, 20, 4, (BuColor){ 115, 120, 128, 255 });
    bu_fill_rect(ex - 2, tape_y + 4 + off, 4, 12, (BuColor){ 74, 78, 85, 255 });

    /* Main play head */
    int pw = 35, ph = 24;
    bu_fill_round_rect(cx - pw / 2, tape_y + off, pw, ph, 5, (BuColor){ 118, 124, 132, 255 });
    bu_fill_round_rect(cx - pw / 2 + 5, tape_y + off + 1, pw - 10, ph - 2, 3, (BuColor){ 214, 218, 224, 255 });
    bu_fill_rect(cx - 2, tape_y + 2 + off, 4, 9, (BuColor){ 42, 45, 50, 255 });
    if (e > 0.90f) bu_fill_rect(cx - pw / 2 + 4, tape_y - 1, pw - 8, 3, C(BU_COL_ACCENT));

    /* Rubber pinch roller + chrome capstan */
    int rx = cx + 51, ry = tape_y + 11 + off;
    bu_fill_circle(rx, ry, 12, (BuColor){ 30, 30, 32, 255 });
    bu_draw_ring(rx, ry, 12, 2, (BuColor){ 74, 74, 79, 255 });
    bu_fill_circle(rx, ry, 4, (BuColor){ 213, 218, 224, 255 });
    bu_fill_circle(rx, tape_y - 3, 3, (BuColor){ 220, 224, 229, 255 });

    if (ren) SDL_RenderSetClipRect(ren, had_clip ? &prev_clip : NULL);

    /* 4. Molded trapezoid rim */
    hv_draw_line((float)tx0, (float)bottom_y, (float)(tx0 + 20), (float)oy, 1.2f, rim);
    hv_draw_line((float)(tx0 + 20), (float)oy, (float)(tx0 + trap_w - 20), (float)oy, 1.2f, rim);
    hv_draw_line((float)(tx0 + trap_w - 20), (float)oy, (float)(tx0 + trap_w), (float)bottom_y, 1.2f, rim);
}

static void draw_cassette_shell(uint32_t now, const HvModel *m, int x, int y) {
    const int w = 540, h = 330, R = 22;
    const int light = theme_is_light();
    const BuColor shell_bg = light ? mix(C(BU_COL_BG_ALT), K_WHITE, 0.55f) : (BuColor){ 24, 22, 20, 255 };
    const BuColor well     = light ? (BuColor){ 199, 191, 175, 255 } : (BuColor){ 10, 8, 7, 255 };

    /* Drop shadow + molded transparent crystal shell */
    bu_fill_round_rect(x + 3, y + 6, w, h, R, with_a(K_BLACK, light ? 46 : 96));
    bu_fill_round_rect(x, y, w, h, R, shell_bg);
    bu_draw_round_outline(x + 2, y + 2, w - 4, h - 4, R - 2, 2,
                          light ? with_a(K_BLACK, 36) : with_a(K_WHITE, 40));

    /* Molded grip ribs on outer left/right crystal borders */
    BuColor rib = light ? with_a(K_BLACK, 24) : with_a(K_WHITE, 26);
    for (int k = 0; k < 5; k++) {
        int ry = y + 118 + k * 17;
        bu_fill_rect(x + 7, ry, 10, 2, rib);
        bu_fill_rect(x + w - 17, ry, 10, 2, rib);
    }

    /* Inner full-bleed cover label sheet (inset so corner screws stay OUTSIDE cover art) */
    SDL_Rect face = { x + 24, y + 16, w - 48, h - 66 };
    const int lr = 13;
    SDL_Renderer *ren = bu_gfx_renderer();
    SDL_Texture *cv = g_cov.sq ? g_cov.sq : g_cov_prev.sq;
    SDL_Rect src = { 0, 0, 0, 0 };
    if (cv && ren) {
        int tw = 0, th = 0;
        SDL_QueryTexture(cv, NULL, NULL, &tw, &th);
        float ar = (float)face.w / (float)face.h;
        src.w = tw; src.h = th;
        if ((float)tw / (float)th > ar) { src.w = (int)(th * ar); src.x = (tw - src.w) / 2; }
        else { src.h = (int)(tw / ar); src.y = (th - src.h) / 2; }
        float ft = cover_fade_t(now);
        if (g_cov_prev.sq && g_cov.sq && ft < 1.0f) {
            SDL_SetTextureAlphaMod(g_cov_prev.sq, 255);
            SDL_RenderCopy(ren, g_cov_prev.sq, &src, &face);
            SDL_SetTextureAlphaMod(g_cov.sq, (uint8_t)(255.0f * ft));
            SDL_RenderCopy(ren, g_cov.sq, &src, &face);
            SDL_SetTextureAlphaMod(g_cov.sq, 255);
        } else {
            SDL_SetTextureAlphaMod(cv, 255);
            SDL_RenderCopy(ren, cv, &src, &face);
        }
        hv_clip_cover_corners(face.x, face.y, face.w, face.h, lr, shell_bg);
    } else {
        bu_fill_round_rect(face.x, face.y, face.w, face.h, lr, C(BU_COL_BG_ALT));
        for (int k = 0; k < 4; k++) {
            bu_fill_rect(face.x + 14, face.y + 60 + k * 48, face.w - 28, 18,
                         with_a(k % 2 ? C(BU_COL_ACCENT_2) : C(BU_COL_ACCENT), 115));
        }
    }

    /* Fixed frosted double-segment title strip (no half-pill artifact, exact blur crop) */
    const int sr = 9;
    SDL_Rect strip = { face.x + 12, face.y + 9, face.w - 24, 36 };
    SDL_Texture *fb = hv_frost_strip_tex(cv, cv ? &src : NULL, &face, &strip, sr);
    if (fb && ren) SDL_RenderCopy(ren, fb, NULL, &strip);
    bu_fill_round_rect(strip.x, strip.y, strip.w, strip.h, sr,
                       light ? with_a(K_WHITE, 182) : with_a(K_BLACK, 142));
    bu_fill_rect(strip.x + sr, strip.y + 1, strip.w - 2 * sr, 1,
                 with_a(K_WHITE, light ? 96 : 50));
    bu_draw_round_outline(strip.x, strip.y, strip.w, strip.h, sr, 1,
                          light ? with_a(K_BLACK, 46) : with_a(K_WHITE, 56));
    bu_fill_round_rect(strip.x + 5, strip.y + 5, 26, 26, 6, C(BU_COL_ACCENT));
    bu_draw_text_vcenter(BU_FONT_S, "A", strip.x + 5, strip.y + 5, 26, 26, BU_ALIGN_CENTER,
                         ink_on_color(C(BU_COL_ACCENT)));
    const char *fmt = (m->has_player && m->play && m->play->format[0]) ? m->play->format : "";
    int fw = fmt[0] ? bu_text_width(BU_FONT_XS, fmt) : 0;
    if (fw > strip.w / 2) fw = strip.w / 2;
    BuColor ink = light ? (BuColor){ 31, 27, 22, 255 } : C(BU_COL_TEXT);
    BuColor sub = light ? with_a((BuColor){ 31, 27, 22, 255 }, 178) : with_a(C(BU_COL_TEXT), 190);
    if (fmt[0]) {
        bu_draw_text_vcenter(BU_FONT_XS, fmt, strip.x + strip.w - fw - 12, strip.y, strip.h, fw + 4,
                             BU_ALIGN_RIGHT, sub);
    }
    int title_max = strip.w - 54 - (fw > 0 ? fw + 14 : 0);
    if (title_max < 80) title_max = 80;
    bu_draw_text_vcenter(BU_FONT_S, np_title(m), strip.x + 40, strip.y, strip.h, title_max,
                         BU_ALIGN_LEFT, ink);

    /* Recessed tape window with visible tape bridge, progress-driven reels & scale ticks */
    const int ww = 312, wh = 108, wr = 36;
    const int wx = x + (w - ww) / 2, wy = y + 104;
    bu_fill_round_rect(wx - 7, wy - 7, ww + 14, wh + 14, wr + 7, well);
    bu_draw_round_outline(wx - 7, wy - 7, ww + 14, wh + 14, wr + 7, 1,
                          light ? with_a(K_BLACK, 52) : with_a(K_WHITE, 36));
    bu_fill_round_rect(wx, wy, ww, wh, wr, (BuColor){ 15, 14, 13, 255 });
    bu_fill_rect(wx + 24, wy + wh - 9, ww - 48, 3, (BuColor){ 107, 76, 53, 255 });

    float p = np_ratio(m);
    float deg = (float)fmod(g_spin_ms * 360.0 / 2200.0, 360.0);
    draw_reel(wx + 66, wy + wh / 2, (int)(88 - 40 * p), deg);
    draw_reel(wx + ww - 66, wy + wh / 2, (int)(48 + 40 * p), deg);

    BuColor tick_col = with_a(K_WHITE, 68);
    const int mid_x = wx + ww / 2, mid_y = wy + wh / 2;
    for (int k = -4; k <= 4; k++) {
        int tx = mid_x + k * 10;
        int th = (k % 2) ? 11 : 22;
        bu_fill_rect(tx, mid_y - th / 2, 1, th, tick_col);
    }
    bu_fill_rect(mid_x - 40, mid_y, 81, 1, with_a(K_WHITE, 28));
    bu_fill_quad((float)(wx + 186), (float)wy, (float)(wx + 232), (float)wy,
                 (float)(wx + 158), (float)(wy + wh), (float)(wx + 112), (float)(wy + wh),
                 with_a(K_WHITE, 14));

    /* 4 Phillips screws in the outer crystal frame (clear of the cover art) */
    draw_screw_hv(x + 13, y + 13, 5);
    draw_screw_hv(x + w - 13, y + 13, 5);
    draw_screw_hv(x + 13, y + h - 13, 5);
    draw_screw_hv(x + w - 13, y + h - 13, 5);

    /* Integrated bottom trapezoid opening + animated head mechanism */
    draw_deck_heads(x + w / 2, y + h - 2, g_head_t);
    bu_draw_round_outline(x, y, w, h, R, 2, C(BU_COL_CARD_BORDER));
}

/* Piano-style transport key that latches down */
static void draw_transport_key(int x, int y, int w, int h, const char *lbl, float down, BuColor led) {
    int d = (int)(down * 5.0f + 0.5f);
    bu_fill_round_rect(x, y + 6, w, h, 6, mix(C(BU_COL_CARD_BORDER), K_BLACK, 0.35f));
    BuColor face = mix(C(BU_COL_CARD), C(BU_COL_CARD_SEL), down);
    bu_fill_round_rect(x, y + d, w, h, 6, face);
    bu_draw_round_outline(x, y + d, w, h, 6, 1, C(BU_COL_CARD_BORDER));
    if (down < 0.5f) bu_fill_rect(x + 6, y + d + 2, w - 12, 1, with_a(K_WHITE, 26)); /* Lit top edge */
    bu_fill_circle(x + 16, y + d + h / 2, 5, down > 0.5f ? led : with_a(C(BU_COL_TEXT_MUTED), 70));
    bu_draw_text_vcenter(BU_FONT_XS, lbl, x + 28, y + d, h, w - 34, BU_ALIGN_LEFT,
                         down > 0.5f ? C(BU_COL_TEXT) : C(BU_COL_TEXT_MUTED));
}

static void render_cassette(uint32_t now, const HvModel *m, int sel) {
    const int lay = L_CASSETTE;
    bu_fill_round_rect(28, 74, 968, 384, 10, C(BU_COL_BG_ALT));
    bu_draw_round_outline(28, 74, 968, 384, 10, 1, C(BU_COL_CARD_BORDER));

    /* Cassette well; the shell drops in from above when playback starts */
    SDL_Rect well = { 46, 88, 556, 356 };
    bu_fill_round_rect(well.x, well.y, well.w, well.h, 10, mix(C(BU_COL_BG), K_BLACK, 0.25f));
    bu_draw_round_outline(well.x, well.y, well.w, well.h, 10, 2, C(BU_COL_CARD_BORDER));
    SDL_Renderer *ren = bu_gfx_renderer();
    float it = g_insert_t;
    if (it > 0.001f) {
        float e = bu_anim_ease(BU_EASE_OUT_BACK, it);
        int sy = well.y + 13 - (int)((1.0f - e) * 380.0f);
        if (ren) SDL_RenderSetClipRect(ren, &well);
        draw_cassette_shell(now, m, well.x + 8, sy);
        if (ren) SDL_RenderSetClipRect(ren, NULL);
    } else {
        bu_draw_text_vcenter(BU_FONT_L, bu_tr("未装入磁带", "NO TAPE"), well.x, well.y + 130, 60, well.w,
                             BU_ALIGN_CENTER, C(BU_COL_TEXT_MUTED));
        bu_draw_text_vcenter(BU_FONT_XS, bu_tr("开始播放即自动装入", "Starts loading when playback begins"),
                             well.x, well.y + 190, 40, well.w, BU_ALIGN_CENTER, C(BU_COL_TEXT_MUTED));
    }
    /* Door glass */
    bu_fill_round_rect(well.x, well.y, well.w, well.h, 10, with_a(K_WHITE, 10));
    bu_fill_quad(well.x + 330, well.y + 2, well.x + 390, well.y + 2, well.x + 260, well.y + well.h - 2,
                 well.x + 200, well.y + well.h - 2, with_a(K_WHITE, 12));

    /* Right side: counter, level meters, lamps */
    const int rx = 628, rw = 346;
    bu_draw_text(BU_FONT_XS, "COUNTER", rx, 94, rw, BU_ALIGN_LEFT, C(BU_COL_TEXT_MUTED));
    unsigned cnt = (m->has_player && m->play) ? (unsigned)((m->play->position_ms / 1000ULL) % 1000ULL) : 0u;
    char digits[4];
    snprintf(digits, sizeof(digits), "%03u", cnt);
    for (int k = 0; k < 3; k++) {
        char d[2] = { digits[k], '\0' };
        int dx = rx + k * 62;
        bu_fill_round_rect(dx, 122, 54, 72, 6, C(BU_COL_BG));
        bu_draw_round_outline(dx, 122, 54, 72, 6, 1, C(BU_COL_CARD_BORDER));
        bu_fill_rect(dx + 3, 158, 48, 1, with_a(C(BU_COL_CARD_BORDER), 200));
        bu_draw_text_vcenter(BU_FONT_XL, d, dx, 122, 72, 54, BU_ALIGN_CENTER, C(BU_COL_ACCENT));
    }
    char pos[16], dur[16], tt[40];
    np_times(m, pos, dur, sizeof(pos));
    snprintf(tt, sizeof(tt), "%s / %s", pos, dur);
    bu_draw_text_vcenter(BU_FONT_MONO, tt, rx + 196, 122, 72, rw - 196, BU_ALIGN_RIGHT, C(BU_COL_TEXT_SUB));

    bu_draw_text(BU_FONT_XS, "LEVEL", rx, 214, rw, BU_ALIGN_LEFT, C(BU_COL_TEXT_MUTED));
    for (int ch = 0; ch < 2; ch++) {
        float lvl = 0.0f;
        if (g_playing) {
            double t = g_spin_ms / 1000.0;
            lvl = (float)(0.55 + 0.22 * sin(t * 7.3 + ch * 1.7) + 0.15 * sin(t * 17.1 + ch * 0.6));
        } else if (m->has_player) {
            lvl = 0.05f;
        }
        int on = (int)(clampf(lvl, 0.0f, 1.0f) * 20.0f + 0.5f);
        int ly = 244 + ch * 34;
        bu_draw_text_vcenter(BU_FONT_XS, ch ? "R" : "L", rx, ly, 24, 20, BU_ALIGN_LEFT, C(BU_COL_TEXT_SUB));
        for (int s = 0; s < 20; s++) {
            BuColor c = (s >= 16) ? C(BU_COL_VU_PEAK) : C(BU_COL_VU_LOW);
            bu_fill_rect(rx + 24 + s * 16, ly + 2, 12, 20, s < on ? c : with_a(C(BU_COL_TEXT_MUTED), 50));
        }
    }
    /* Transport keys: PLAY / PAUSE latch down with the deck state, STOP when idle */
    float stop_down = clampf(1.0f - g_key_play_t - g_key_pause_t, 0.0f, 1.0f);
    draw_transport_key(rx, 328, 108, 40, "PLAY", g_key_play_t, C(BU_COL_OK));
    draw_transport_key(rx + 118, 328, 108, 40, "PAUSE", g_key_pause_t, C(BU_COL_WARN));
    draw_transport_key(rx + 236, 328, 108, 40, "STOP", stop_down, C(BU_COL_DANGER));
    bu_draw_text(BU_FONT_S, np_artist(m), rx, 396, rw, BU_ALIGN_LEFT, C(BU_COL_TEXT_SUB));

    /* Piano keys */
    const BuAnimSpec *fa = bu_theme_anim(BU_ANIM_FOCUS_MOVE);
    float press = (fa && fa->effect == BU_ANIM_SLIDE_DOWN) ? (fa->distance_px > 0 ? fa->distance_px : 4.0f) : 4.0f;
    float fp = focus_progress(now);
    int ir = item_radius();
    for (int i = 0; i < HV_ITEM_COUNT; i++) {
        SDL_Rect r = item_rect(lay, i);
        int s = (i == sel && m->focus_visible);
        int down = s ? (int)(press * clampf(fp, 0.0f, 1.0f) + 0.5f) : 0;
        int lip = s ? 6 - down : 6;
        if (lip < 2) lip = 2;
        bu_fill_round_rect(r.x, r.y + down, r.w, r.h, ir, mix(C(BU_COL_CARD_BORDER), K_BLACK, 0.2f));
        bu_fill_round_rect(r.x, r.y + down, r.w, r.h - lip, ir, s ? C(BU_COL_CARD_SEL) : C(BU_COL_CARD));
        if (s) bu_fill_rect(r.x + 10, r.y + down + 6, r.w - 20, 4, C(BU_COL_ACCENT));
        draw_icon(r.x + (r.w - 56) / 2, r.y + down + 18, 56, i, s);
        bu_draw_text(BU_FONT_S, item_title(i), r.x + 6, r.y + down + 84, r.w - 12, BU_ALIGN_CENTER,
                     s ? C(BU_COL_TEXT) : C(BU_COL_TEXT_SUB));
    }

    /* SIDE A progress */
    bu_draw_text_vcenter(BU_FONT_S, "SIDE A", 28, 632, 40, 110, BU_ALIGN_LEFT, C(BU_COL_ACCENT));
    int px = 146, pw = 850;
    bu_fill_rect(px, 650, pw, 4, C(BU_COL_PROG_TRACK));
    for (int k = 0; k <= 20; k++) bu_fill_rect(px + k * pw / 20, (k % 5) ? 656 : 644, 2, (k % 5) ? 6 : 18,
                                              with_a(C(BU_COL_TEXT_MUTED), 150));
    int fill = (int)(pw * np_ratio(m));
    if (fill > 0) bu_fill_rect(px, 650, fill, 4, C(BU_COL_PROG_FILL));
    bu_fill_round_rect(px + fill - 6, 642, 12, 20, 3, C(BU_COL_ACCENT));
    if (sel >= 0 && sel < HV_ITEM_COUNT) {
        bu_draw_text(BU_FONT_XS, item_sub(sel, m), 146, 672, 850, BU_ALIGN_LEFT, C(BU_COL_TEXT_MUTED));
    }
}

/* =========================================================================
 * Layout: Magazine
 * ========================================================================= */

static void render_magazine(uint32_t now, const HvModel *m, int sel) {
    const int lay = L_MAGAZINE;
    for (int i = 0; i < HV_ITEM_COUNT; i++) {
        SDL_Rect r = item_rect(lay, i);
        int s = (i == sel && m->focus_visible);
        char no[8];
        snprintf(no, sizeof(no), "%02d", i + 1);
        bu_draw_text(BU_FONT_S, no, r.x, r.y + 14, 50, BU_ALIGN_LEFT, s ? C(BU_COL_ACCENT) : C(BU_COL_TEXT_MUTED));
        bu_draw_text(BU_FONT_XL, item_title(i), r.x + 58, r.y + 4, r.w - 58, BU_ALIGN_LEFT,
                     s ? C(BU_COL_TEXT) : mix(C(BU_COL_TEXT), C(BU_COL_BG), 0.35f));
        bu_draw_text(BU_FONT_XS, item_sub(i, m), r.x + 58, r.y + 58, r.w - 58, BU_ALIGN_LEFT,
                     C(BU_COL_TEXT_SUB));
        if (i < HV_ITEM_COUNT - 1) bu_fill_rect(r.x, r.y + r.h, r.w, 1, C(BU_COL_CARD_BORDER));
    }
    if (m->focus_visible) {
        SDL_Rect f = focus_rect(lay, now);
        bu_fill_rect(f.x + 58, f.y + 50, 200, 4, C(BU_COL_ACCENT));
    }
    bu_fill_rect(578, 92, 1, 610, C(BU_COL_CARD_BORDER));

    /* Feature pane */
    const int fx = 604, fw = 392;
    char no[24];
    snprintf(no, sizeof(no), "NO. %02d / %02d", (sel < 0 ? 0 : sel) + 1, HV_ITEM_COUNT);
    bu_draw_text(BU_FONT_XS, no, fx, 96, fw, BU_ALIGN_LEFT, C(BU_COL_ACCENT));
    int s_i = (sel < 0 || sel >= HV_ITEM_COUNT) ? 0 : sel;
    bu_draw_text(BU_FONT_XL, item_title(s_i), fx, 124, fw, BU_ALIGN_LEFT, C(BU_COL_TEXT));
    bu_draw_text_wrap(BU_FONT_S, item_sub(s_i, m), fx, 180, fw, 64, BU_ALIGN_LEFT, C(BU_COL_TEXT_SUB));
    bu_fill_rect(fx, 252, fw, 2, C(BU_COL_TEXT));

    /* Photo print: tilted when idle, straightens and lifts while playing */
    float t = ease_out_cubic(g_tilt_t);
    float deg = -3.0f + 3.0f * t;
    int lift = (int)(-6.0f * t);
    const int ps = 236, pb = 7;
    int px = 640, py = 290 + lift;
    BuColor paper = g_th->palette_light ? K_WHITE : mix(K_WHITE, C(BU_COL_TEXT), 0.15f);
    solid_rot(px + 6 + (int)(4 * t), py + 10 + (int)(6 * t), ps + pb * 2, ps + pb * 2, deg,
              with_a(K_BLACK, 70 + (int)(50 * t)));
    solid_rot(px, py, ps + pb * 2, ps + pb * 2, deg, paper);
    if (!draw_cover(now, px + pb, py + pb, ps, ps, deg, 0, 255)) {
        solid_rot(px + pb, py + pb, ps, ps, deg, C(BU_COL_CARD));
        bu_draw_text_vcenter(BU_FONT_XL, item_glyph(s_i), px + pb, py + pb, ps, ps, BU_ALIGN_CENTER,
                             C(BU_COL_ACCENT));
    }
    if (m->has_player && m->play) {
        int pl = (m->play->status == BI_PLAY_PLAYING);
        const char *rb = pl ? bu_tr("正在播放", "NOW PLAYING") : bu_tr("已暂停", "PAUSED");
        int rw2 = bu_text_width(BU_FONT_XS, rb) + 24;
        int alpha = pl ? (int)(255 * t) : 255;
        if (alpha > 8) {
            BuColor bg = pl ? C(BU_COL_ACCENT) : C(BU_COL_TEXT_MUTED);
            bu_fill_rect(px + ps + pb * 2 - rw2 + 12, py + 18, rw2, 32, with_a(bg, alpha));
            bu_draw_text_vcenter(BU_FONT_XS, rb, px + ps + pb * 2 - rw2 + 12, py + 18, 32, rw2, BU_ALIGN_CENTER,
                                 with_a(C(BU_COL_BG), alpha));
        }
    }
    bu_draw_text(BU_FONT_M, np_title(m), fx, 562, fw, BU_ALIGN_LEFT, C(BU_COL_TEXT));
    bu_draw_text(BU_FONT_XS, np_artist(m), fx, 600, fw, BU_ALIGN_LEFT, C(BU_COL_TEXT_SUB));
    bu_fill_rect(fx, 640, fw, 2, C(BU_COL_PROG_TRACK));
    bu_fill_rect(fx, 640, (int)(fw * np_ratio(m)), 2, C(BU_COL_PROG_FILL));
    char pos[16], dur[16], tt[40];
    np_times(m, pos, dur, sizeof(pos));
    snprintf(tt, sizeof(tt), "%s — %s", pos, dur);
    bu_draw_text(BU_FONT_MONO, tt, fx, 652, fw, BU_ALIGN_RIGHT, C(BU_COL_TEXT_MUTED));
}

/* =========================================================================
 * Layout: Petal
 * ========================================================================= */

static void draw_petals(void) {
    const int N = 7;
    for (int k = 0; k < N; k++) {
        double period = 11000.0 + k * 900.0;
        double ph = fmod(g_ambient_ms / period + k * 0.137, 1.0);
        float y = (float)(ph * 820.0 - 40.0);
        float x = (float)(60 + k * 140 + 40 * sin(g_ambient_ms / 1700.0 + k));
        float rot = (float)fmod(g_ambient_ms / 30.0 + k * 50.0, 360.0);
        BuColor c = with_a(k % 2 ? C(BU_COL_ACCENT_2) : C(BU_COL_ACCENT), 70);
        solid_rot((int)x, (int)y, 16, 9, rot, c);
        solid_rot((int)x + 3, (int)y + 1, 10, 7, rot + 40.0f, c);
    }
}

static void render_petal(uint32_t now, const HvModel *m, int sel) {
    const int lay = L_PETAL;
    if (g_anim_allowed || g_ambient_ms > 0.0) draw_petals();
    float sc = sel_scale(now);
    int rad = g_th->layout.card_radius;
    for (int i = 0; i < HV_ITEM_COUNT; i++) {
        int s = (i == sel && m->focus_visible);
        SDL_Rect r = s ? scaled(item_rect(lay, i), sc) : item_rect(lay, i);
        int rr = (i < 4) ? rad : item_radius();
        bu_fill_round_rect(r.x, r.y, r.w, r.h, rr, s ? C(BU_COL_CARD_SEL) : with_a(C(BU_COL_CARD), 235));
        bu_draw_round_outline(r.x, r.y, r.w, r.h, rr, s ? g_th->layout.focus_ring_w : g_th->layout.border_w,
                              s ? C(BU_COL_FOCUS_RING) : C(BU_COL_CARD_BORDER));
        if (i < 4) {
            draw_icon(r.x + (r.w - 100) / 2, r.y + 40, 100, i, s);
            bu_draw_text(BU_FONT_L, item_title(i), r.x + 12, r.y + 166, r.w - 24, BU_ALIGN_CENTER, C(BU_COL_TEXT));
            bu_draw_text(BU_FONT_XS, item_sub(i, m), r.x + 12, r.y + 214, r.w - 24, BU_ALIGN_CENTER,
                         C(BU_COL_TEXT_SUB));
        } else {
            draw_icon(r.x + 16, r.y + 16, 60, i, s);
            bu_draw_text(BU_FONT_M, item_title(i), r.x + 92, r.y + 14, r.w - 104, BU_ALIGN_LEFT, C(BU_COL_TEXT));
            bu_draw_text(BU_FONT_XS, item_sub(i, m), r.x + 92, r.y + 52, r.w - 104, BU_ALIGN_LEFT,
                         item_live(i, m) ? C(BU_COL_OK) : C(BU_COL_TEXT_SUB));
        }
    }
    /* Play card with a slowly turning round cover */
    const int cx0 = 676, cy0 = 84, cw = 320, ch = 408;
    bu_fill_round_rect(cx0, cy0, cw, ch, rad, C(BU_COL_BG_ALT));
    bu_draw_round_outline(cx0, cy0, cw, ch, rad, 1, C(BU_COL_CARD_BORDER));
    int ccx = cx0 + cw / 2, ccy = cy0 + 138;
    float angle = (float)fmod(g_spin_ms * 360.0 / 6000.0, 360.0);
    bu_fill_circle(ccx, ccy, 118, with_a(C(BU_COL_ACCENT), 40));
    if (!draw_cover(now, ccx - 110, ccy - 110, 220, 220, angle, 1, 255)) {
        bu_fill_circle(ccx, ccy, 110, C(BU_COL_CARD));
        bu_draw_text_vcenter(BU_FONT_XL, "♪", ccx - 110, ccy - 110, 220, 220, BU_ALIGN_CENTER, C(BU_COL_ACCENT));
    }
    bu_fill_circle(ccx, ccy, 12, C(BU_COL_BG_ALT));
    bu_draw_text(BU_FONT_XS, status_label(m), cx0 + 20, cy0 + 270, cw - 40, BU_ALIGN_CENTER, C(BU_COL_ACCENT));
    bu_draw_text(BU_FONT_M, np_title(m), cx0 + 20, cy0 + 298, cw - 40, BU_ALIGN_CENTER, C(BU_COL_TEXT));
    bu_draw_text(BU_FONT_XS, np_artist(m), cx0 + 20, cy0 + 334, cw - 40, BU_ALIGN_CENTER, C(BU_COL_TEXT_SUB));
    bu_draw_progress_bar(cx0 + 28, cy0 + 374, cw - 56, 8, np_ratio(m), C(BU_COL_PROG_TRACK), C(BU_COL_PROG_FILL));
}

/* =========================================================================
 * Public entry points
 * ========================================================================= */

void home_view_card_frame(uint32_t now, int i, BiSplashFrom *out) {
    g_th = bu_theme_get_active();
    int lay = active_layout(g_th), size, dx, dy;
    SDL_Rect r = item_rect(lay, i);
    out->radius = item_radius();
    switch (lay) {
    case L_JEWEL_CD: size = 64; dx = (r.w - 64) / 2; dy = 16; break;
    case L_CASSETTE: size = 56; dx = (r.w - 56) / 2; dy = 18; break;
    case L_MAGAZINE: size = 0; dx = dy = 0; break;
    case L_PETAL:
        r = scaled(r, sel_scale(now));
        if (i < 4) { size = 100; dx = (r.w - 100) / 2; dy = 40; out->radius = g_th->layout.card_radius; }
        else       { size = 60; dx = dy = 16; }
        break;
    default:         size = 64; dx = 16; dy = 14; break;
    }
    out->x = r.x; out->y = r.y; out->w = r.w; out->h = r.h;
    out->icon_x = r.x + dx; out->icon_y = r.y + dy; out->icon_size = size;
}

int home_view_nav(int sel, BpButton dir) {
    const BuTheme *th = bu_theme_get_active();
    int lay = active_layout(th);
    if (sel < 0 || sel >= HV_ITEM_COUNT) return 0;
    SDL_Rect cur = item_rect(lay, sel);
    int cx = cur.x + cur.w / 2, cy = cur.y + cur.h / 2;
    int best = -1;
    long best_score = 0;
    for (int j = 0; j < HV_ITEM_COUNT; j++) {
        if (j == sel) continue;
        SDL_Rect r = item_rect(lay, j);
        int dx = r.x + r.w / 2 - cx, dy = r.y + r.h / 2 - cy;
        long primary, secondary;
        switch (dir) {
        case BP_BTN_RIGHT: primary = dx;  secondary = dy < 0 ? -dy : dy; break;
        case BP_BTN_LEFT:  primary = -dx; secondary = dy < 0 ? -dy : dy; break;
        case BP_BTN_DOWN:  primary = dy;  secondary = dx < 0 ? -dx : dx; break;
        case BP_BTN_UP:    primary = -dy; secondary = dx < 0 ? -dx : dx; break;
        default: return sel;
        }
        if (primary <= 8) continue;
        long score = primary + secondary * 2;
        if (best < 0 || score < best_score) { best = j; best_score = score; }
    }
    if (best >= 0) return best;
    /* Wrap along a single row / column */
    int horiz = (dir == BP_BTN_LEFT || dir == BP_BTN_RIGHT);
    long far = 0;
    for (int j = 0; j < HV_ITEM_COUNT; j++) {
        if (j == sel) continue;
        SDL_Rect r = item_rect(lay, j);
        int dx = r.x + r.w / 2 - cx, dy = r.y + r.h / 2 - cy;
        int same_line = horiz ? (dy > -24 && dy < 24) : (dx > -24 && dx < 24);
        if (!same_line) continue;
        long d = horiz ? (dir == BP_BTN_RIGHT ? -dx : dx) : (dir == BP_BTN_DOWN ? -dy : dy);
        if (d > far) { far = d; best = j; }
    }
    return best >= 0 ? best : sel;
}

void home_view_render(uint32_t now, const HvModel *m, int sel) {
    g_th = bu_theme_get_active();
    g_m = m;
    int lay = active_layout(g_th);
    ensure_static_tex(lay);
    switch (lay) {
    case L_JEWEL_CD: render_jewel_cd(now, m, sel); break;
    case L_CASSETTE: render_cassette(now, m, sel); break;
    case L_MAGAZINE: render_magazine(now, m, sel); break;
    case L_PETAL:    render_petal(now, m, sel);    break;
    default:         render_turntable(now, m, sel); break;
    }
    if (cover_fade_t(now) >= 1.0f) cover_free(&g_cov_prev);
}

void home_view_shutdown(void) {
    cover_free(&g_cov);
    cover_free(&g_cov_prev);
    SDL_Texture **ts[7] = { &g_vinyl_tex, &g_cd_tex, &g_cd_sheen, &g_white_tex,
                            &g_hv_corner_mask, &g_hv_frost_blur, &g_hv_frost_strip };
    for (int i = 0; i < 7; i++) {
        if (*ts[i]) SDL_DestroyTexture(*ts[i]);
        *ts[i] = NULL;
    }
    g_hv_corner_r = 0;
    g_hv_frost_src = NULL;
    g_hv_frost_sw = g_hv_frost_sh = 0;
    g_cov_rev = 0;
    g_cov_player = -1;
}
