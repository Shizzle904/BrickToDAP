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
static const char *item_glyph(int i) {
    static const char *G_ZH[] = { "S", "K", "J", "设", "U", "全" };
    static const char *G_EN[] = { "S", "K", "J", "S", "U", "A" };
    static char app_g[HV_ITEM_COUNT][8];
    const HvCard *c = card_at(i);
    if (c->kind != HV_K_APP) return (bu_lang_get() == BU_LANG_EN) ? G_EN[c->kind] : G_ZH[c->kind];
    const unsigned char *s = (const unsigned char *)item_title(i);
    int n = 1;
    if (s[0] >= 0xF0) n = 4; else if (s[0] >= 0xE0) n = 3; else if (s[0] >= 0xC0) n = 2;
    char *o = app_g[i];
    int k = 0;
    for (; k < n && s[k]; k++) o[k] = (char)s[k];
    o[k] = '\0';
    if (k == 1 && o[0] >= 'a' && o[0] <= 'z') o[0] = (char)(o[0] - 32);
    return o;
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

static void draw_icon(int x, int y, int size, int i, int sel) {
    int slot = item_icon_slot(i);
    SDL_Texture *ico = (slot >= 0) ? bu_theme_asset_texture((BuAssetSlot)slot) : NULL;
    if (ico) {
        bu_draw_nine_slice(ico, x, y, size, size, NULL, 255);
        return;
    }
    int rad = icon_radius();
    if (rad * 2 > size) rad = size / 2;
    bu_fill_round_rect(x, y, size, size, rad, sel ? C(BU_COL_ACCENT) : C(BU_COL_PILL_BG));
    if (!sel) bu_draw_round_outline(x, y, size, size, rad, 1, C(BU_COL_CARD_BORDER));
    bu_draw_text_vcenter(size >= 80 ? BU_FONT_XL : BU_FONT_L, item_glyph(i), x, y, size, size,
                         BU_ALIGN_CENTER, sel ? C(BU_COL_BG) : C(BU_COL_ACCENT));
}

/* =========================================================================
 * Procedural textures & cover textures
 * ========================================================================= */

static SDL_Texture *g_vinyl_tex;   /* 420px groove disc */
static SDL_Texture *g_cd_tex;      /* 300px silver disc */
static SDL_Texture *g_cd_sheen;    /* 300px static iridescent sheen */
static SDL_Texture *g_white_tex;   /* 4x4 white for rotated solid rects */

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

static SDL_Texture *make_disc_tex(int kind, int sz) {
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
    SDL_Texture *t = bu_tex_from_rgba(px, sz, sz);
    free(px);
    if (t) SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    return t;
}

static void ensure_static_tex(void) {
    if (!g_vinyl_tex) g_vinyl_tex = make_disc_tex(0, 420);
    if (!g_cd_tex)    g_cd_tex = make_disc_tex(1, 300);
    if (!g_cd_sheen)  g_cd_sheen = make_disc_tex(2, 300);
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

static void cover_free(CoverTex *c) {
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
    ensure_static_tex();
    uint32_t dt_raw = g_last_ms ? (uint32_t)(now - g_last_ms) : 0u;
    g_last_ms = now;
    float dt = (float)(dt_raw > 120u ? 120u : dt_raw); /* Never jump after screen-off gaps */

    int lay = active_layout(g_th);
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

    /* Menu rows with a sliding focus plate */
    int ir = item_radius();
    if (m->focus_visible) {
        SDL_Rect f = focus_rect(lay, now);
        bu_fill_round_rect(f.x, f.y, f.w, f.h, ir, C(BU_COL_CARD_SEL));
        bu_draw_round_outline(f.x, f.y, f.w, f.h, ir, g_th->layout.focus_ring_w, C(BU_COL_FOCUS_RING));
    }
    for (int i = 0; i < HV_ITEM_COUNT; i++) {
        SDL_Rect r = item_rect(lay, i);
        int s = (i == sel && m->focus_visible);
        if (!s) {
            bu_fill_round_rect(r.x, r.y, r.w, r.h, ir, C(BU_COL_CARD));
            bu_draw_round_outline(r.x, r.y, r.w, r.h, ir, g_th->layout.border_w, C(BU_COL_CARD_BORDER));
        }
        draw_icon(r.x + 16, r.y + 14, 64, i, s);
        bu_draw_text(BU_FONT_M, item_title(i), r.x + 98, r.y + 14, r.w - 120, BU_ALIGN_LEFT, C(BU_COL_TEXT));
        bu_draw_text(BU_FONT_XS, item_sub(i, m), r.x + 98, r.y + 52, r.w - 120, BU_ALIGN_LEFT,
                     item_live(i, m) ? C(BU_COL_OK) : C(BU_COL_TEXT_SUB));
        if (i == 3) bu_fill_rect(r.x + 8, r.y - 7, r.w - 16, 1, with_a(C(BU_COL_CARD_BORDER), 160));
    }
}

/* =========================================================================
 * Layout: Jewel case CD
 * ========================================================================= */

static void render_jewel_cd(uint32_t now, const HvModel *m, int sel) {
    const int lay = L_JEWEL_CD;
    const int bx = 72, by = 92, bw = 400, bh = 352, hinge = 18;
    BuColor tray = mix(C(BU_COL_BG_ALT), C(BU_COL_CARD), 0.5f);
    bu_fill_round_rect(bx + 6, by + 8, bw, bh, 8, with_a(K_BLACK, 90)); /* Shadow */
    bu_fill_round_rect(bx, by, bw, bh, 6, tray);
    bu_draw_round_outline(bx, by, bw, bh, 6, 1, C(BU_COL_CARD_BORDER));
    bu_fill_rect(bx, by, hinge, bh, C(BU_COL_PILL_BG));
    for (int k = by + 14; k < by + bh - 10; k += 22) {
        bu_fill_rect(bx + 4, k, hinge - 8, 2, with_a(C(BU_COL_CARD_BORDER), 200));
    }

    const int cx = bx + hinge + (bw - hinge) / 2, cy = by + bh / 2;
    float angle = (float)fmod(g_spin_ms * 360.0 / 3600.0, 360.0); /* ~17 rpm */
    /* Tray hub teeth (visible when the disc is out of the way) */
    bu_fill_circle(cx, cy, 30, mix(tray, C(BU_COL_TEXT), 0.12f));
    if (g_cd_tex) bu_draw_tex_ex(g_cd_tex, cx - 150, cy - 150, 300, 300, 0.0f, 255);
    (void)draw_cover(now, cx - 146, cy - 146, 292, 292, angle, 1, 225);
    if (g_cd_sheen) bu_draw_tex_ex(g_cd_sheen, cx - 150, cy - 150, 300, 300, 0.0f, 255);
    bu_fill_circle(cx, cy, 40, with_a(mix(C(BU_COL_BG_ALT), K_WHITE, 0.18f), 235));
    bu_draw_ring(cx, cy, 40, 2, with_a(K_WHITE, 90));
    float a = angle * (float)M_PI / 180.0f;
    bu_fill_circle(cx + (int)(28 * cosf(a)), cy + (int)(28 * sinf(a)), 4, with_a(C(BU_COL_TEXT_MUTED), 200));
    bu_draw_ring(cx, cy, 22, 2, with_a(C(BU_COL_TEXT_MUTED), 160));
    bu_fill_circle(cx, cy, 11, C(BU_COL_BG));

    /* Lid with booklet: hinged on the left, folds open while playing */
    float lt = ease_out_cubic(g_lid_t);
    int lid_full = bw - hinge;
    int lid_w = (int)(lid_full * (1.0f - 0.95f * lt));
    int lx = bx + hinge;
    if (lid_w > 2) {
        SDL_Rect clip = { lx, by, lid_w, bh };
        if (g_cov.sq || g_cov_prev.sq) {
            (void)draw_cover(now, clip.x + 4, clip.y + 4, clip.w - 8, clip.h - 8, 0.0f, 0, 255);
        } else {
            bu_fill_rect(clip.x + 4, clip.y + 4, clip.w - 8, clip.h - 8, C(BU_COL_CARD));
            if (lid_w > 220) {
                bu_draw_text_vcenter(BU_FONT_L, "BrickToDAP", clip.x, clip.y + 120, 60, clip.w,
                                     BU_ALIGN_CENTER, C(BU_COL_ACCENT));
                bu_draw_text_vcenter(BU_FONT_XS, bu_tr("插入一张唱片开始聆听", "Play something to open the case"),
                                     clip.x, clip.y + 180, 40, clip.w, BU_ALIGN_CENTER, C(BU_COL_TEXT_SUB));
            }
        }
        bu_fill_rect(clip.x, clip.y, clip.w, clip.h, with_a(K_WHITE, 16));
        bu_fill_quad(clip.x + clip.w * 0.55f, clip.y, clip.x + clip.w * 0.75f, clip.y,
                     clip.x + clip.w * 0.35f, clip.y + clip.h, clip.x + clip.w * 0.15f, clip.y + clip.h,
                     with_a(K_WHITE, 18));
        bu_fill_rect(clip.x + clip.w - 2, clip.y, 2, clip.h, with_a(K_WHITE, 70));
    }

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

    /* Tile row */
    int ir = item_radius();
    float sc = sel_scale(now);
    for (int i = 0; i < HV_ITEM_COUNT; i++) {
        int s = (i == sel && m->focus_visible);
        SDL_Rect r = s ? scaled(item_rect(lay, i), sc) : item_rect(lay, i);
        bu_fill_round_rect(r.x, r.y, r.w, r.h, ir, s ? C(BU_COL_CARD_SEL) : C(BU_COL_CARD));
        bu_draw_round_outline(r.x, r.y, r.w, r.h, ir, s ? g_th->layout.focus_ring_w : g_th->layout.border_w,
                              s ? C(BU_COL_FOCUS_RING) : C(BU_COL_CARD_BORDER));
        draw_icon(r.x + (r.w - 64) / 2, r.y + 16, 64, i, s);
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
 * Layout: Cassette deck
 * ========================================================================= */

static void draw_reel(int cx, int cy, int pack_d, float deg) {
    BuColor tape = mix(C(BU_COL_TEXT_MUTED), K_BLACK, 0.68f);
    if (pack_d > 0) bu_fill_circle(cx, cy, pack_d / 2, with_a(tape, 255));
    bu_fill_circle(cx, cy, 19, C(BU_COL_CARD_SEL));
    bu_draw_ring(cx, cy, 19, 2, C(BU_COL_CARD_BORDER));
    for (int k = 0; k < 6; k++) {
        float a = (deg + k * 60.0f) * (float)M_PI / 180.0f;
        int tx = cx + (int)(12 * cosf(a)), ty = cy + (int)(12 * sinf(a));
        solid_rot(tx - 4, ty - 2, 8, 4, deg + k * 60.0f, C(BU_COL_TEXT_SUB));
    }
    bu_fill_circle(cx, cy, 7, C(BU_COL_BG));
}

static void draw_cassette_shell(uint32_t now, const HvModel *m, int x, int y) {
    const int w = 520, h = 316;
    bu_fill_round_rect(x, y, w, h, 12, C(BU_COL_CARD));
    bu_draw_round_outline(x, y, w, h, 12, 2, C(BU_COL_CARD_BORDER));
    for (int k = 0; k < 4; k++) {
        int sx = (k % 2) ? x + w - 16 : x + 16, sy = (k / 2) ? y + h - 16 : y + 16;
        bu_fill_circle(sx, sy, 5, C(BU_COL_BG_ALT));
        bu_fill_rect(sx - 3, sy, 7, 1, C(BU_COL_CARD_BORDER));
    }
    /* Label band (cover) + title strip */
    SDL_Rect band = { x + 26, y + 20, w - 52, 116 };
    bu_fill_rect(band.x, band.y, band.w, band.h, C(BU_COL_BG_ALT));
    SDL_Renderer *ren = bu_gfx_renderer();
    SDL_Texture *cv = g_cov.sq ? g_cov.sq : g_cov_prev.sq;
    if (cv && ren) {
        int tw = 0, th = 0;
        SDL_QueryTexture(cv, NULL, NULL, &tw, &th);
        SDL_Rect src = { 0, th / 2 - (th * band.h / band.w) / 2, tw, th * band.h / band.w };
        SDL_SetTextureAlphaMod(cv, 255);
        SDL_RenderCopy(ren, cv, &src, &band);
    } else {
        for (int k = 0; k < 4; k++) {
            bu_fill_rect(band.x, band.y + 18 + k * 24, band.w, 10,
                         with_a(k % 2 ? C(BU_COL_ACCENT_2) : C(BU_COL_ACCENT), 120));
        }
    }
    bu_fill_rect(band.x, band.y + band.h, band.w, 38, C(BU_COL_BG));
    bu_fill_round_rect(band.x + 8, band.y + band.h + 6, 26, 26, 4, C(BU_COL_ACCENT));
    bu_draw_text_vcenter(BU_FONT_S, "A", band.x + 8, band.y + band.h + 6, 26, 26, BU_ALIGN_CENTER, C(BU_COL_BG));
    bu_draw_text_vcenter(BU_FONT_XS, np_title(m), band.x + 44, band.y + band.h, 38, band.w - 170,
                         BU_ALIGN_LEFT, C(BU_COL_TEXT));
    if (m->has_player && m->play && m->play->format[0]) {
        bu_draw_text_vcenter(BU_FONT_MONO, m->play->format, band.x + band.w - 128, band.y + band.h, 38, 120,
                             BU_ALIGN_RIGHT, C(BU_COL_TEXT_SUB));
    }
    /* Tape window with two reels */
    const int wx = x + (w - 300) / 2, wy = y + 190;
    bu_fill_round_rect(wx - 14, wy - 8, 328, 112, 40, C(BU_COL_BG_ALT));
    bu_fill_round_rect(wx, wy, 300, 96, 30, mix(C(BU_COL_BG), K_BLACK, 0.3f));
    float p = np_ratio(m);
    float deg = (float)fmod(g_spin_ms * 360.0 / 2200.0, 360.0);
    draw_reel(wx + 54, wy + 48, (int)(92 - 44 * p), deg);
    draw_reel(wx + 246, wy + 48, (int)(48 + 44 * p), deg);
    bu_fill_rect(wx + 54, wy + 90, 192, 3, mix(C(BU_COL_TEXT_MUTED), K_BLACK, 0.6f));
    bu_fill_round_rect(wx, wy, 300, 96, 30, with_a(K_WHITE, 14));
    /* Head opening in the bottom edge, tape running across it */
    const int cx = x + w / 2, by = y + h;
    bu_fill_quad(cx - 96, by - 1, cx + 96, by - 1, cx + 76, by - 24, cx - 76, by - 24,
                 mix(C(BU_COL_BG), K_BLACK, 0.45f));
    bu_fill_rect(cx - 80, by - 20, 160, 3, mix(C(BU_COL_TEXT_MUTED), K_BLACK, 0.55f));
    (void)now;
}

/* Deck mechanism under the shell: erase head, play head and pinch roller rise into the
 * opening while playing and drop away on pause/stop. */
static void draw_deck_heads(int shell_x, int shell_y) {
    const int cx = shell_x + 260, tape_y = shell_y + 316 - 20;
    float e = ease_out_cubic(g_head_t);
    int off = (int)((1.0f - e) * 30.0f + 0.5f);
    BuColor metal = mix(C(BU_COL_TEXT_SUB), K_WHITE, 0.25f);
    BuColor metal_dk = mix(metal, K_BLACK, 0.45f);
    /* Erase head (small) */
    bu_fill_round_rect(cx - 66, tape_y + 2 + off, 20, 26, 4, metal_dk);
    /* Play head */
    bu_fill_round_rect(cx - 22, tape_y + off, 44, 34, 8, metal);
    bu_fill_rect(cx - 2, tape_y + off + 2, 4, 10, metal_dk);
    bu_draw_round_outline(cx - 22, tape_y + off, 44, 34, 8, 1, metal_dk);
    /* Pinch roller (rubber) + capstan */
    int ry = tape_y + 12 + off;
    bu_fill_circle(cx + 56, ry, 12, mix(C(BU_COL_BG), K_BLACK, 0.55f));
    bu_draw_ring(cx + 56, ry, 12, 2, mix(C(BU_COL_TEXT_MUTED), K_BLACK, 0.3f));
    bu_fill_circle(cx + 56, ry, 3, metal);
    /* Tape pressed against the head: bright contact glint once engaged */
    if (e > 0.95f) bu_fill_rect(cx - 18, tape_y - 1, 36, 2, with_a(C(BU_COL_ACCENT), 160));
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
        int sy = well.y + 20 - (int)((1.0f - e) * 380.0f);
        if (ren) SDL_RenderSetClipRect(ren, &well);
        draw_cassette_shell(now, m, well.x + 18, sy);
        if (it > 0.99f) draw_deck_heads(well.x + 18, sy);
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
    ensure_static_tex();
    switch (active_layout(g_th)) {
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
    SDL_Texture **ts[4] = { &g_vinyl_tex, &g_cd_tex, &g_cd_sheen, &g_white_tex };
    for (int i = 0; i < 4; i++) {
        if (*ts[i]) SDL_DestroyTexture(*ts[i]);
        *ts[i] = NULL;
    }
    g_cov_rev = 0;
    g_cov_player = -1;
}
