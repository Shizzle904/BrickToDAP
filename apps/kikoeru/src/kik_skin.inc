/* Kikoeru layout skins (turntable / jewel CD / cassette / magazine / petal).
 *
 * Included textually by main.c, right before draw_works(), so it shares main.c's statics.
 * The skin follows the desktop (active_theme.conf) unless overridden in the Kikoeru menu;
 * every colour comes from the resolved palette (g_st) - no fixed paper or plastic colours.
 *
 * Works pages keep title, circle, CV, tags and RJ / date / duration visible for every row.
 * Covers are mostly 4:3 (DLsite 560x420); boxes are 4:3 and other ratios are letterboxed.
 * Now pages always show the current track title; lyrics switch between off / bar / context /
 * full (UP) and both / original / translation (DOWN). */

static int  find_lrc_index(const LyricList *ll, int ms);
static void draw_now_topbar(const PlatformStatus *st, const EngineSnap *sn);
static void draw_now_overlays(const EngineSnap *sn, SDL_Color accent, int bar_y, int thumb_x);
static void fmt_rate_khz(int rate, char *buf, size_t sz);

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ============================ small helpers ============================ */
static float kk_clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

static SDL_Color kk_mix(SDL_Color a, SDL_Color b, float t) {
    t = kk_clampf(t, 0.0f, 1.0f);
    SDL_Color o = { (Uint8)(a.r + (b.r - a.r) * t), (Uint8)(a.g + (b.g - a.g) * t),
                    (Uint8)(a.b + (b.b - a.b) * t), (Uint8)(a.a + (b.a - a.a) * t) };
    return o;
}

static SDL_Color kk_a(SDL_Color c, int a) {
    c.a = (Uint8)(a < 0 ? 0 : (a > 255 ? 255 : a));
    return c;
}

static const SDL_Color KK_BLACK = { 0, 0, 0, 255 };
static const SDL_Color KK_WHITE = { 255, 255, 255, 255 };

static float kk_approach(float v, float target, float dt, float dur) {
    float step = dur > 0.0f ? dt / dur : 1.0f;
    if (v < target) { v += step; if (v > target) v = target; }
    else if (v > target) { v -= step; if (v < target) v = target; }
    return v;
}

static float kk_ease(float t) { t = kk_clampf(t, 0, 1); return t < 0.5f ? 2 * t * t : 1 - (-2 * t + 2) * (-2 * t + 2) * 0.5f; }
static float kk_ease_out(float t) { t = kk_clampf(t, 0, 1); float u = 1 - t; return 1 - u * u * u; }
static float kk_lerp(float a, float b, float t) { return a + (b - a) * t; }
/* Height budget for n wrapped lines of a font */
static int kk_lines(int font, int n) { return n * (ui_font_height(font) + 6); }

/* ============================ animation state ============================ */
static struct {
    Uint32 last_ms;
    int    playing, active;
    float  spin_v;            /* 0..1 spin speed (eases in / out) */
    double spin_deg;
    float  arm, lid, tilt;    /* turntable arm / CD tray / magazine photo */
    float  insert;            /* cassette seated */
    float  kplay, kpause;     /* cassette transport keys */
    float  cd_pos;            /* CD rack scroll position (fractional index) */
    int    cd_init;
    float  vu_l, vu_r;        /* smoothed meters */
    int    lay_key;           /* skin * 8 + lyric mode of the last now layout */
    float  lay_from[11], lay_to[11], lay_t;
    int    lay_init;
    int    pt_row;
    int    last_sel;
    Uint32 sel_ms;
    int    last_work;
} g_kk = { .lay_key = -1, .last_sel = -1, .last_work = -1 };

static void kk_theme_changed(void) {
    g_kk.lay_init = 0;
    g_kk.cd_init = 0;
    g_kk.lay_key = -1;
    g_ui_dirty = 1;
}

static int kk_skin(void) { return ui_skin(); }

static void kk_clock(const EngineSnap *sn) {
    Uint32 now = bp_now_ms();
    Uint32 raw = g_kk.last_ms ? now - g_kk.last_ms : 0u;
    g_kk.last_ms = now;
    float dt = (float)(raw > 120u ? 120u : raw);
    int active = sn && sn->valid && !sn->ended;
    int playing = active && !sn->paused && !sn->buffering;
    if (g_now_work.id != g_kk.last_work) {
        if (g_kk.last_work > 0 && g_now_work.id > 0) g_kk.insert = 0.0f;   /* new work = new tape */
        g_kk.last_work = g_now_work.id;
    }
    int sk = kk_skin();
    int drive = playing;
    if (sk == UI_SKIN_TURNTABLE) drive = playing && g_kk.arm > 0.85f;
    if (sk == UI_SKIN_CD)        drive = playing && g_kk.lid > 0.6f;
    if (sk == UI_SKIN_CASSETTE)  drive = playing && g_kk.insert > 0.99f;
    g_kk.spin_v = kk_approach(g_kk.spin_v, drive ? 1.0f : 0.0f, dt, drive ? 900.0f : 1300.0f);
    /* same calm speeds as the desktop and Sonata: vinyl ~11 rpm, CD ~17 rpm, tape reels ~27 rpm */
    float rpm = (sk == UI_SKIN_CD) ? 16.7f : (sk == UI_SKIN_CASSETTE ? 27.0f : 11.1f);
    g_kk.spin_deg += dt * kk_ease(g_kk.spin_v) * rpm * 360.0 / 60000.0;
    if (g_kk.spin_deg > 360000.0) g_kk.spin_deg -= 360000.0;
    g_kk.arm    = kk_approach(g_kk.arm, playing ? 1.0f : 0.0f, dt, 700.0f);
    g_kk.lid    = kk_approach(g_kk.lid, playing ? 1.0f : 0.0f, dt, 560.0f);
    g_kk.tilt   = kk_approach(g_kk.tilt, playing ? 1.0f : 0.0f, dt, 500.0f);
    g_kk.insert = kk_approach(g_kk.insert, active ? 1.0f : 0.0f, dt, active ? 900.0f : 320.0f);
    g_kk.kplay  = kk_approach(g_kk.kplay, playing ? 1.0f : 0.0f, dt, 120.0f);
    g_kk.kpause = kk_approach(g_kk.kpause, (active && !playing) ? 1.0f : 0.0f, dt, 120.0f);
    float vl = 0, vr = 0;
    engine_get_vu(&vl, &vr);
    if (!playing) vl = vr = 0;
    g_kk.vu_l += (vl - g_kk.vu_l) * kk_clampf(dt / 90.0f, 0, 1);
    g_kk.vu_r += (vr - g_kk.vu_r) * kk_clampf(dt / 90.0f, 0, 1);
    if (g_kk.lay_init && g_kk.lay_t < 1.0f) g_kk.lay_t = kk_approach(g_kk.lay_t, 1.0f, dt, 420.0f);
    if (g_kk.cd_init) {
        float tgt = (float)g_works_sel;
        if (g_tab == UI_TAB_LOCAL) tgt = (float)g_local_sel;
        float d = tgt - g_kk.cd_pos;
        if (d > 4.0f) g_kk.cd_pos = tgt - 4.0f;
        if (d < -4.0f) g_kk.cd_pos = tgt + 4.0f;
        g_kk.cd_pos += (tgt - g_kk.cd_pos) * kk_clampf(dt / 110.0f, 0, 1);
        if (fabsf(tgt - g_kk.cd_pos) < 0.004f) g_kk.cd_pos = tgt;
    }
    g_kk.playing = playing;
    g_kk.active = active;
}

/* Frame timing. Logs to stderr every 4 s while /tmp/kikoeru.perf exists (checked every 2 s),
 * and feeds the adaptive animation interval below. */
static struct {
    int    on;
    Uint32 check_ms, win_ms;
    int    n;
    Uint32 draw_sum, draw_max, pres_sum;
    Uint32 last_end, hist[5];   /* frame intervals: <28, 28-38, 39-45, 46-55, 56+ ms */
    int    late_n, late_sum, late_max;   /* how far past its due time an animation frame woke */
    int    force_ms;          /* debug: a number written into /tmp/kikoeru.perf overrides animation pacing */
    float  draw_avg;          /* smoothed CPU-side draw time, used for pacing */
    float  pres_avg;          /* smoothed present time */
} g_kkp;

static void kk_perf_frame(int scr, Uint32 draw_ms, Uint32 present_ms) {
    Uint32 now = bp_now_ms();
    g_kkp.draw_avg += ((float)draw_ms - g_kkp.draw_avg) * 0.2f;
    g_kkp.pres_avg += ((float)present_ms - g_kkp.pres_avg) * 0.2f;
    if (now - g_kkp.check_ms > 2000u) {
        g_kkp.check_ms = now;
        FILE *pf = fopen("/tmp/kikoeru.perf", "r");
        g_kkp.on = (pf != NULL);
        g_kkp.force_ms = 0;
        if (pf) {
            if (fscanf(pf, "%d", &g_kkp.force_ms) != 1 || g_kkp.force_ms < 0 || g_kkp.force_ms > 99) g_kkp.force_ms = 0;
            fclose(pf);
        }
    }
    if (!g_kkp.on) return;
    if (!g_kkp.win_ms) g_kkp.win_ms = now;
    if (g_kkp.last_end) {
        Uint32 d = now - g_kkp.last_end;
        g_kkp.hist[d < 28u ? 0 : d <= 38u ? 1 : d <= 45u ? 2 : d <= 55u ? 3 : 4]++;
    }
    g_kkp.last_end = now;
    g_kkp.n++;
    g_kkp.draw_sum += draw_ms;
    g_kkp.pres_sum += present_ms;
    if (draw_ms > g_kkp.draw_max) g_kkp.draw_max = draw_ms;
    if (now - g_kkp.win_ms >= 4000u) {
        float secs = (now - g_kkp.win_ms) / 1000.0f;
        fprintf(stderr, "[PERF] scr=%d skin=%d lyr=%d fps=%.1f draw=%.1fms max=%ums present=%.1fms iv=%u/%u/%u/%u/%u\n",
                scr, ui_skin(), g_lyr_mode, g_kkp.n / secs, (float)g_kkp.draw_sum / g_kkp.n,
                (unsigned)g_kkp.draw_max, (float)g_kkp.pres_sum / g_kkp.n,
                g_kkp.hist[0], g_kkp.hist[1], g_kkp.hist[2], g_kkp.hist[3], g_kkp.hist[4]);
        if (g_kkp.late_n) fprintf(stderr, "[PERF] wake late avg=%.1fms max=%dms\n", (float)g_kkp.late_sum / g_kkp.late_n, g_kkp.late_max);
        g_kkp.late_n = g_kkp.late_sum = g_kkp.late_max = 0;
        memset(g_kkp.hist, 0, sizeof(g_kkp.hist));
        g_kkp.win_ms = now;
        g_kkp.n = 0;
        g_kkp.draw_sum = g_kkp.draw_max = g_kkp.pres_sum = 0;
    }
}

static void kk_perf_late(int ms) {
    if (!g_kkp.on) return;
    g_kkp.late_n++;
    g_kkp.late_sum += ms;
    if (ms > g_kkp.late_max) g_kkp.late_max = ms;
}

/* Frame pacing for the main loop: 0 = nothing animating, else the wanted frame period in ms,
 * timed from the START of the previous frame (g_kk_frame_ms), so the period does not stretch
 * by however long drawing and present took. Measured on the Brick, present does not wait for
 * vsync (it is a flat ~6 ms flush), so a steady period is what makes motion look even.
 * Moving things get 30 fps while a frame costs under ~14 ms (draw + present), else 20 fps;
 * a page with only lyrics and the progress bar to update gets 4 fps. */
#define KK_FPS30 33
#define KK_FPS20 50
static Uint32 g_kk_frame_ms;

static int kk_motion_ms(void) { return (g_kkp.draw_avg + g_kkp.pres_avg < 14.0f) ? KK_FPS30 : KK_FPS20; }
static int kk_frame_ms_raw(int scr, int playing, int low_power);
static int kk_frame_ms(int scr, int playing, int low_power) {
    int r = kk_frame_ms_raw(scr, playing, low_power);
    if (r > 0 && r < 100 && g_kkp.force_ms > 0) r = g_kkp.force_ms;
    return r;
}

static int kk_frame_ms_raw(int scr, int playing, int low_power) {
    if (low_power) return 0;
    int sk = kk_skin();
    if (sk == UI_SKIN_CLASSIC) return 0;
    int motion = kk_motion_ms();
    if (scr == SCR_WORKS) {
        float tgt = (float)(g_tab == UI_TAB_LOCAL ? g_local_sel : g_works_sel);
        if (sk == UI_SKIN_CD && g_kk.cd_init && g_kk.cd_pos != tgt) return motion;
        if (bp_now_ms() - g_kk.sel_ms < 500u) return 110;   /* pick up the large cover after the debounce */
        return 0;
    }
    if (scr != SCR_NOW) return 0;
    float p = playing ? 1.0f : 0.0f;
    if (g_kk.lay_init && g_kk.lay_t < 1.0f) return motion;
    if (sk == UI_SKIN_TURNTABLE && g_kk.arm != p) return motion;
    if (sk == UI_SKIN_CD && g_kk.lid != p) return motion;
    if (sk == UI_SKIN_MAGAZINE && g_kk.tilt != p) return motion;
    if (sk == UI_SKIN_CASSETTE && (g_kk.insert < 1.0f || g_kk.kplay != p)) return motion;
    if (sk != UI_SKIN_MAGAZINE && (playing || g_kk.spin_v > 0.0f)) return motion;
    if (sk != UI_SKIN_MAGAZINE && (g_kk.vu_l > 0.01f || g_kk.vu_r > 0.01f)) return motion;
    if (playing) return 240;
    return 0;
}
/* ============================ procedural textures ============================ */
static SDL_Texture *kk_tex_rgba(const uint8_t *px, int w, int h) {
    SDL_Renderer *r = ui_renderer();
    if (!r) return NULL;
    SDL_Texture *t = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
    if (!t) return NULL;
    SDL_UpdateTexture(t, NULL, px, w * 4);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    return t;
}

/* kind: 0 vinyl, 1 cd silver, 2 iridescent sheen, 3 solid white disc, 4 white ring (12% wide) */
static SDL_Texture *kk_make_disc(int kind, int sz) {
    uint8_t *px = (uint8_t *)calloc((size_t)sz * (size_t)sz, 4);
    if (!px) return NULL;
    float R = sz * 0.5f;
    for (int y = 0; y < sz; y++) {
        for (int x = 0; x < sz; x++) {
            float dx = x + 0.5f - R, dy = y + 0.5f - R, r = sqrtf(dx * dx + dy * dy);
            float edge = kk_clampf(R - r, 0.0f, 1.0f);
            if (edge <= 0.0f) continue;
            uint8_t *o = px + ((size_t)y * (size_t)sz + (size_t)x) * 4;
            float rr = r / R, l = 0, a = 1.0f;
            if (kind == 0) {
                if (rr < 0.36f) a = 0.0f;
                else if (rr < 0.39f) l = 26;
                else if (rr > 0.975f) l = 46;
                else {
                    l = 17 + 6.0f * (0.5f + 0.5f * sinf(r * 2.3f));
                    if (fabsf(rr - 0.58f) < 0.006f || fabsf(rr - 0.72f) < 0.006f || fabsf(rr - 0.86f) < 0.006f) l = 9;
                }
                o[0] = (uint8_t)(l + 2); o[1] = (uint8_t)(l + 1); o[2] = (uint8_t)l;
                o[3] = (uint8_t)(255.0f * a * edge);
            } else if (kind == 1) {
                if (rr < 0.12f) a = 0.0f;
                else if (rr < 0.31f) l = 214;
                else if (rr > 0.98f) l = 150;
                else l = 188 + 16.0f * sinf(rr * 9.0f) + 6.0f * sinf(rr * 61.0f);
                o[0] = (uint8_t)kk_clampf(l, 0, 255); o[1] = (uint8_t)kk_clampf(l + 2, 0, 255);
                o[2] = (uint8_t)kk_clampf(l + 6, 0, 255);
                o[3] = (uint8_t)(255.0f * a * edge);
            } else if (kind == 2) {
                if (rr < 0.31f || rr > 0.98f) continue;
                float th = atan2f(dy, dx), band = cosf(2.0f * th - 0.7f);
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
                o[3] = (uint8_t)(110.0f * band * edge);
            } else if (kind == 3) {
                o[0] = o[1] = o[2] = 255;
                o[3] = (uint8_t)(255.0f * edge);
            } else {
                float inner = kk_clampf(r - R * 0.88f, 0.0f, 1.0f);
                o[0] = o[1] = o[2] = 255;
                o[3] = (uint8_t)(255.0f * edge * inner);
            }
        }
    }
    SDL_Texture *t = kk_tex_rgba(px, sz, sz);
    free(px);
    return t;
}

static SDL_Texture *g_kk_tex[5];

static SDL_Texture *kk_disc_tex(int kind) {
    static const int SZ[5] = { 440, 320, 320, 256, 256 };
    if (kind < 0 || kind > 4) return NULL;
    if (!g_kk_tex[kind]) g_kk_tex[kind] = kk_make_disc(kind, SZ[kind]);
    return g_kk_tex[kind];
}

static void kk_tex_free(void) {
    for (int i = 0; i < 5; i++) {
        if (g_kk_tex[i]) SDL_DestroyTexture(g_kk_tex[i]);
        g_kk_tex[i] = NULL;
    }
}

static void kk_blit_disc(int kind, float cx, float cy, float r, double deg, SDL_Color mod) {
    SDL_Texture *t = kk_disc_tex(kind);
    if (!t || r < 1.0f || mod.a == 0) return;
    SDL_SetTextureColorMod(t, mod.r, mod.g, mod.b);
    SDL_SetTextureAlphaMod(t, mod.a);
    SDL_Rect d = { (int)(cx - r), (int)(cy - r), (int)(r * 2), (int)(r * 2) };
    SDL_RenderCopyEx(ui_renderer(), t, NULL, &d, deg, NULL, SDL_FLIP_NONE);
    SDL_SetTextureColorMod(t, 255, 255, 255);
    SDL_SetTextureAlphaMod(t, 255);
}

static void kk_circle(float cx, float cy, float r, SDL_Color c) {
    if (r <= 14.0f) { int d = (int)(r * 2 + 0.5f); ui_fill_round((int)(cx - r), (int)(cy - r), d, d, d / 2, c); return; }
    kk_blit_disc(3, cx, cy, r, 0.0, c);
}

static void kk_ring(float cx, float cy, float r, SDL_Color c) { kk_blit_disc(4, cx, cy, r, 0.0, c); }

static void kk_tri(float x0, float y0, float x1, float y1, float x2, float y2, SDL_Color c) {
    ui_quad(x0, y0, x1, y1, x2, y2, x2, y2, c);
}

/* Disc label: the centre square of the cover, cut round and turning with the disc */
static void kk_cover_disc(SDL_Texture *t, float cx, float cy, float r, double deg, int alpha) {
    if (!t) { kk_circle(cx, cy, r, kk_a(g_st.accent, alpha)); return; }
    int tw = 0, th = 0;
    SDL_QueryTexture(t, NULL, NULL, &tw, &th);
    if (tw <= 0 || th <= 0) return;
    float ru = 0.5f, rv = 0.5f;
    if (tw > th) ru = 0.5f * th / tw; else rv = 0.5f * tw / th;
    ui_draw_tex_disc(t, 0.5f, 0.5f, ru, rv, cx, cy, r, (float)deg, (SDL_Color){ 255, 255, 255, (Uint8)alpha });
}

/* Arc as a polyline; angles in degrees, 0 = right, clockwise (screen space) */
static void kk_arc(float cx, float cy, float r, float a0, float a1, float w, SDL_Color c) {
    float xy[2 * 64];
    int n = (int)(fabsf(a1 - a0) / 6.0f) + 2;
    if (n > 62) n = 62;
    for (int i = 0; i <= n; i++) {
        float a = (a0 + (a1 - a0) * i / n) * (float)M_PI / 180.0f;
        xy[i * 2] = cx + cosf(a) * r;
        xy[i * 2 + 1] = cy + sinf(a) * r;
    }
    ui_polyline(xy, n + 1, w, c);
}

/* Point at fraction f (0..1, clockwise from top centre) along a rounded-rect outline */
static void kk_rrect_point(float x, float y, float w, float h, float r, float f, float *ox, float *oy) {
    float sw = w - 2 * r, sh = h - 2 * r, arc = (float)(M_PI * 0.5) * r;
    float per = 2 * sw + 2 * sh + 4 * arc, d = f * per;
    float seg[8] = { sw * 0.5f, arc, sh, arc, sw, arc, sh, arc };
    float px = x + w * 0.5f, py = y;
    for (int i = 0; i < 9; i++) {
        float L = (i < 8) ? seg[i] : sw * 0.5f;
        float k = (d < L) ? d / (L > 0 ? L : 1) : 1.0f;
        switch (i) {
        case 0: px = x + w * 0.5f + sw * 0.5f * k; py = y; break;
        case 1: { float a = (float)(-M_PI * 0.5 + M_PI * 0.5 * k); px = x + w - r + cosf(a) * r; py = y + r + sinf(a) * r; } break;
        case 2: px = x + w; py = y + r + sh * k; break;
        case 3: { float a = (float)(M_PI * 0.5 * k); px = x + w - r + cosf(a) * r; py = y + h - r + sinf(a) * r; } break;
        case 4: px = x + w - r - sw * k; py = y + h; break;
        case 5: { float a = (float)(M_PI * 0.5 + M_PI * 0.5 * k); px = x + r + cosf(a) * r; py = y + h - r + sinf(a) * r; } break;
        case 6: px = x; py = y + h - r - sh * k; break;
        case 7: { float a = (float)(M_PI + M_PI * 0.5 * k); px = x + r + cosf(a) * r; py = y + r + sinf(a) * r; } break;
        default: px = x + r + sw * 0.5f * k; py = y; break;
        }
        if (d < L) break;
        d -= L;
    }
    *ox = px;
    *oy = py;
}

static void kk_rrect_stroke(float x, float y, float w, float h, float r, float f0, float f1, float lw, SDL_Color c) {
    if (f1 <= f0) return;
    float xy[2 * 128];
    int n = (int)((f1 - f0) * 96) + 2;
    if (n > 126) n = 126;
    for (int i = 0; i <= n; i++) kk_rrect_point(x, y, w, h, r, f0 + (f1 - f0) * i / n, &xy[i * 2], &xy[i * 2 + 1]);
    ui_polyline(xy, n + 1, lw, c);
}

/* ============================ works data access ============================ */
typedef struct {
    const WorkItem *w;
    int    local;
    int    has_lrc;
    int    dl_state;   /* 0 none, 1 partial, 2 full, 3 downloading */
    double resume;
    char   meta[400];
    char   spec[128];
    char   dur[24];
} KkWork;

static int kk_count(void) { return g_tab == UI_TAB_LOCAL ? g_local_count : g_works.count; }
static int kk_sel(void) { return g_tab == UI_TAB_LOCAL ? g_local_sel : g_works_sel; }

static void kk_get(int i, KkWork *o) {
    memset(o, 0, sizeof(*o));
    if (g_tab == UI_TAB_LOCAL) {
        const DlWorkEntry *e = &g_local_works[i];
        o->w = &e->work;
        o->local = 1;
        o->has_lrc = e->has_local_lrc;
        o->dl_state = e->is_downloading ? 3 : ((e->total_work_tracks > 0 && e->downloaded_tracks >= e->total_work_tracks) ? 2 : 1);
    } else {
        o->w = &g_works.items[i];
        o->has_lrc = o->w->has_lyric;
        int dn = 0, tn = 0;
        if (dl_get_work_status(o->w->id, &dn, &tn) == 0 && dn > 0) o->dl_state = (tn > 0 && dn >= tn) ? 2 : 1;
    }
    const ResumeEntry *re = resume_find(o->w->id);
    if (re && re->position_sec >= 8.0) o->resume = re->position_sec;
    const WorkItem *w = o->w;
    if (w->vas[0]) snprintf(o->meta, sizeof(o->meta), "%.140s  ·  CV %.220s", w->circle[0] ? w->circle : "未知社团", w->vas);
    else snprintf(o->meta, sizeof(o->meta), "%.255s", w->circle[0] ? w->circle : "未知社团");
    o->dur[0] = '\0';
    if (w->total_duration > 0) fmt_time(w->total_duration, o->dur, sizeof(o->dur));
    snprintf(o->spec, sizeof(o->spec), "RJ%d%s%s%s%s", w->id, w->release[0] ? "  ·  " : "", w->release,
             o->dur[0] ? "  ·  " : "", o->dur);
}

static int kk_badge(int x, int y, int h, int rad, const char *txt, SDL_Color fg) {
    int fh = ui_font_height(F_XS);
    int w = ui_text_width(F_XS, txt) + 16;
    ui_fill_round(x, y, w, h, rad, kk_mix(g_st.card, fg, 0.16f));
    ui_round_outline(x, y, w, h, rad, 1, kk_mix(g_st.card, fg, 0.45f));
    ui_draw_text(F_XS, txt, x + w / 2, y + (h - fh) / 2, w - 4, ALIGN_CENTER, fg);
    return w;
}

/* Tag row; returns the x after the last badge. right-aligned when align_right. */
static int kk_badges(const KkWork *k, int x, int y, int h, int rad, int maxw, int align_right) {
    const char *t[4];
    SDL_Color c[4];
    char rl[32];
    int n = 0;
    if (k->has_lrc) { t[n] = "字幕"; c[n++] = g_st.accent; }
    if (k->dl_state == 3) { t[n] = "下载中"; c[n++] = g_st.accent; }
    else if (k->dl_state == 2) { t[n] = k->local ? "完整" : "已下载"; c[n++] = g_st.ok; }
    else if (k->dl_state == 1) { t[n] = "部分下"; c[n++] = g_st.accent2; }
    if (k->resume > 0) {
        char tm[20];
        fmt_time(k->resume, tm, sizeof(tm));
        snprintf(rl, sizeof(rl), "续播 %s", tm);
        t[n] = rl;
        c[n++] = g_st.accent2;
    }
    int tot = 0, ws[4];
    for (int i = 0; i < n; i++) { ws[i] = ui_text_width(F_XS, t[i]) + 16; tot += ws[i] + (i ? 6 : 0); }
    int bx = align_right ? x - tot : x;
    for (int i = 0; i < n; i++) {
        if (!align_right && bx + ws[i] > x + maxw) break;
        bx += kk_badge(bx, y, h, rad, t[i], c[i]) + 6;
    }
    return bx;
}

static SDL_Texture *kk_cover_for(int work_id, int prefer_main) {
    SDL_Color acc;
    SDL_Texture *t = NULL;
    if (prefer_main) {
        if (bp_now_ms() - g_kk.sel_ms > 320u) t = cover_get_tex(work_id, 1, &acc);
        if (!t) {
            pthread_mutex_lock(&g_cmu);
            int has = cover_find_slot_locked(work_id, 1) >= 0;
            pthread_mutex_unlock(&g_cmu);
            if (has) t = cover_get_tex(work_id, 1, &acc);
        }
    }
    if (!t) t = cover_get_tex(work_id, 0, &acc);
    return t;
}

static void kk_track_sel(void) {
    int s = kk_sel();
    if (s != g_kk.last_sel) {
        g_kk.last_sel = s;
        g_kk.sel_ms = bp_now_ms();
    }
}

/* Moves the works selection; online lists page across the API page boundary */
static void kk_works_step(int d) {
    if (g_tab == UI_TAB_LOCAL) {
        if (g_local_count <= 0) return;
        int s = g_local_sel + d;
        if (s < 0) s = (d == -1) ? g_local_count - 1 : 0;
        else if (s >= g_local_count) s = (d == 1) ? 0 : g_local_count - 1;
        g_local_sel = s;
        ensure_local_visible();
        return;
    }
    if (g_works.count <= 0) return;
    int s = g_works_sel + d;
    if (s < 0) {
        if (g_page > 1 && !g_api_busy_works) {
            g_page--;
            g_works_nav_tail = 1;
            post_current_works();
            return;
        }
        s = 0;
    } else if (s >= g_works.count) {
        if (g_works.page_size > 0 && g_page * g_works.page_size < g_works.total_count && !g_api_busy_works) {
            g_page++;
            g_works_nav_tail = 0;
            post_current_works();
            return;
        }
        s = g_works.count - 1;
    }
    g_works_sel = s;
    ensure_works_visible();
}

/* D-pad on the works page; returns 1 when the skin handled it */
static int kk_works_dir(int bt) {
    int sk = kk_skin();
    if (sk == UI_SKIN_CLASSIC) return 0;
    int d = 0, sel = kk_sel();
    if (sk == UI_SKIN_CD) {
        if (bt == BT_LEFT || bt == BT_UP) d = -1;
        else if (bt == BT_RIGHT || bt == BT_DOWN) d = 1;
    } else if (sk == UI_SKIN_PETAL) {
        if (bt == BT_LEFT) d = (sel % 4 == 0) ? 0 : -1;
        else if (bt == BT_RIGHT) d = (sel % 4 == 3 || sel + 1 >= kk_count()) ? 0 : 1;
        else if (bt == BT_UP) d = -4;
        else if (bt == BT_DOWN) {
            d = 4;
            if (sel + 4 >= kk_count() && g_tab != UI_TAB_LOCAL &&
                !(g_works.page_size > 0 && g_page * g_works.page_size < g_works.total_count)) d = kk_count() - 1 - sel;
        }
    } else {
        if (bt == BT_UP) d = -1;
        else if (bt == BT_DOWN) d = 1;
    }
    if (d) kk_works_step(d);
    return 1;
}

/* ============================ works: top bar ============================ */
static int kk_tabs(int sk) {
    const int top_fh = ui_font_height(F_S);
    int x = 22;
    if (g_tab < UI_TAB_LOCAL && g_filter_kind != WORK_FILTER_NONE) {
        int bh = 28;
        x += kk_badge(x, 32 - bh / 2, bh, 6, "筛选", g_st.accent2) + 12;
        int fw = ui_text_width(F_S, g_filter_label);
        if (fw > 420) fw = 420;
        ui_draw_text(F_S, g_filter_label, x, 32 - top_fh / 2, 420, ALIGN_LEFT, COL_WHITE);
        return x + fw;
    }
    for (int i = 0; i < UI_TAB_COUNT; i++) {
        int act = ((int)g_tab == i);
        const char *nm = tab_name(i);
        int tw = ui_text_width(sk == UI_SKIN_PETAL || sk == UI_SKIN_CD ? F_XS : F_S, nm);
        if (sk == UI_SKIN_CD || sk == UI_SKIN_PETAL) {
            int fh = ui_font_height(F_XS), pw = tw + 28, ph = 36, py = 32 - ph / 2;
            if (act) ui_fill_round(x, py, pw, ph, ph / 2, g_st.accent);
            else ui_round_outline(x, py, pw, ph, ph / 2, 1, g_st.card_border);
            ui_draw_text(F_XS, nm, x + pw / 2, py + (ph - fh) / 2, pw, ALIGN_CENTER, act ? g_st.bg : COL_GRAY);
            x += pw + 8;
        } else if (sk == UI_SKIN_CASSETTE) {
            int fh = ui_font_height(F_XS), pw = tw + 26, ph = 38, py = 32 - ph / 2 + (act ? 3 : 0);
            ui_fill_round(x, py + 4, pw, ph, 4, KK_BLACK);
            ui_fill_round(x, py, pw, ph, 4, act ? g_st.card_sel : g_st.card);
            ui_round_outline(x, py, pw, ph, 4, 1, act ? g_st.accent : g_st.card_border);
            if (act) ui_fill_round(x + 6, py + 6, 6, 6, 3, g_st.accent);
            ui_draw_text(F_XS, nm, x + pw / 2, py + (ph - fh) / 2, pw, ALIGN_CENTER, act ? COL_WHITE : COL_GRAY);
            x += pw + 6;
        } else {
            ui_draw_text(F_S, nm, x, 32 - top_fh / 2, 100, ALIGN_LEFT, act ? COL_WHITE : COL_DIM);
            if (act) ui_fill_round(x, sk == UI_SKIN_MAGAZINE ? 52 : 56, tw, sk == UI_SKIN_MAGAZINE ? 3 : 4, 2, g_st.accent);
            x += tw + 22;
        }
    }
    return x;
}

static void kk_works_topbar(const PlatformStatus *st, int sk) {
    if (sk == UI_SKIN_MAGAZINE) {
        ui_fill(0, 0, WIN_W, 64, COL_BG);
        ui_fill(24, 62, WIN_W - 48, 2, COL_WHITE);
    } else if (sk == UI_SKIN_PETAL) {
        ui_fill(0, 0, WIN_W, 64, COL_BG);
    } else {
        ui_fill(0, 0, WIN_W, 64, COL_BAR);
        ui_fill(0, 63, WIN_W, 1, g_st.card_border);
    }
    int left_end = kk_tabs(sk);
    char pg[64];
    if (g_tab == UI_TAB_LOCAL) {
        if (g_local_count > 0) snprintf(pg, sizeof(pg), "本地 %d/%d", g_local_sel + 1, g_local_count);
        else snprintf(pg, sizeof(pg), "本地 0部");
    } else {
        int tp = g_works.page_size > 0 ? (g_works.total_count + g_works.page_size - 1) / g_works.page_size : 1;
        if (tp < 1) tp = 1;
        if (g_api_busy_works) snprintf(pg, sizeof(pg), "%s", TR("加载中", "Loading"));
        else if (g_works.count > 0 && g_tab == UI_TAB_RANDOM) snprintf(pg, sizeof(pg), "随机 %d/%d", g_works_sel + 1, g_works.count);
        else if (g_works.count > 0) snprintf(pg, sizeof(pg), "%d/%d页 · %d/%d", g_page, tp, g_works_sel + 1, g_works.count);
        else snprintf(pg, sizeof(pg), "%d/%d页", g_page, tp);
    }
    draw_status_right_bounded(st, pg, left_end + 12);
}

static void kk_works_footer(const EngineSnap *sn, int sk) {
    const char *nav = (sk == UI_SKIN_CD || sk == UI_SKIN_PETAL) ? "十字键 选择  " : "";
    char hint[256];
    if (g_tab == UI_TAB_LOCAL)
        snprintf(hint, sizeof(hint), "%sA 离线打开  X 管理/删除  Y 下载队列  L1/R1 切页签  %s", nav, sn->valid ? "START 回播放页" : "MENU 菜单");
    else if (g_filter_kind != WORK_FILTER_NONE)
        snprintf(hint, sizeof(hint), "%sA 打开  B 返回全部  X 操作  Y 下载队列  L2/R2 翻页  START 播放页", nav);
    else if (g_tab == UI_TAB_RANDOM)
        snprintf(hint, sizeof(hint), "%sA 打开  X 操作/换一批  Y 下载队列  L1/R1 切页签  %s", nav, sn->valid ? "START 播放页" : "MENU 菜单");
    else
        snprintf(hint, sizeof(hint), "%sA 打开  X 操作/跳页  Y 下载队列  L1/R1 切页签  %s", nav, sn->valid ? "START 播放页" : "L2/R2 翻页");
    draw_mini_player(sn);
    draw_footer(hint);
}

/* ============================ works: per-skin bodies ============================ */
/* Thin scroll indicator: track in the border colour, thumb in the accent */
static void kk_scrollbar(int x, int y, int h, int first, int vis, int total) {
    if (total <= vis || vis <= 0 || h < 24) return;
    ui_fill_round(x, y, 4, h, 2, g_st.card_border);
    int th = h * vis / total;
    if (th < 28) th = 28;
    int span = total - vis;
    if (first > span) first = span;
    if (first < 0) first = 0;
    int ty = y + (h - th) * first / span;
    ui_fill_round(x, ty, 4, th, 2, g_st.accent);
}

/* Height of n wrapped lines of a font, for laying out under a clamped title */
static int kk_text_lines_h(int font, int n) { return ui_font_height(font) * n + 2 * (n - 1); }

static int kk_window(int sel, int count, int vis, int lead) {
    int s = sel - lead;
    if (s > count - vis) s = count - vis;
    if (s < 0) s = 0;
    return s;
}

/* Turntable: record crate list (left) + sleeve with the record peeking out (right) */
static void kk_works_turntable(int bottom) {
    int n = kk_count(), sel = kk_sel();
    int vis = 5, step = 118, rh = 112;
    if (bottom < 700) { step = 116; rh = 110; }
    int s0 = kk_window(sel, n, vis, 2);
    for (int i = s0; i < s0 + vis && i < n; i++) {
        KkWork k;
        kk_get(i, &k);
        int y = 72 + (i - s0) * step, is = (i == sel);
        ui_fill_round(24, y, 500, rh, 12, is ? g_st.card_sel : g_st.card);
        ui_round_outline(24, y, 500, rh, 12, is ? 2 : 1, is ? g_st.focus_ring : g_st.card_border);
        cover_draw(kk_cover_for(k.w->id, 0), k.w->id, 34, y + (rh - 90) / 2, 120, 90, 6, COVER_FIT, 255);
        /* list rows: title (2 lines, ellipsised) + tags only; circle / CV live in the right panel */
        ui_draw_text_clamp(F_S, k.w->title, 168, y + 10, 340, 2, ALIGN_LEFT, is ? COL_WHITE : COL_GRAY);
        kk_badges(&k, 168, y + rh - 34, 24, 6, 340, 0);
    }
    kk_scrollbar(531, 72, (vis - 1) * step + rh, s0, vis, n);
    if (n <= 0) return;
    KkWork f;
    kk_get(sel, &f);
    int px = 544, py = 72, pw = 456, ph = bottom - 72 - 6;
    ui_fill_round(px, py, pw, ph, 14, g_st.bg_alt);
    ui_round_outline(px, py, pw, ph, 14, 1, g_st.card_border);
    SDL_Texture *cov = kk_cover_for(f.w->id, 1);
    float dcx = px + 228, dcy = py + 12 + 115;
    kk_blit_disc(0, dcx, dcy, 115, 0.0, KK_WHITE);
    kk_cover_disc(cov, dcx, dcy, 40, 0.0, 255);
    kk_circle(dcx, dcy, 5, g_st.card);
    ui_fill_round(px + 64, py + 118, 336, 252, 4, kk_a(KK_BLACK, 90));
    cover_draw(cov, f.w->id, px + 60, py + 112, 336, 252, 4, COVER_FIT, 255);
    int ty = py + 380;
    int th = ui_draw_text_clamp(F_M, f.w->title, px + 20, ty, 416, 2, ALIGN_LEFT, COL_WHITE);
    ty += (th > 0 ? th : 34) + 10;
    /* the list rows carry no circle / CV any more, so the panel spells them out at a larger size */
    char ln[600];
    snprintf(ln, sizeof(ln), "社团  %s", f.w->circle[0] ? f.w->circle : "未知社团");
    ui_draw_text(F_S, ln, px + 20, ty, 416, ALIGN_LEFT, g_st.accent);
    ty += ui_font_height(F_S) + 6;
    snprintf(ln, sizeof(ln), "声优  %s", f.w->vas[0] ? f.w->vas : "—");
    int vh = ui_draw_text_clamp(F_S, ln, px + 20, ty, 416, 2, ALIGN_LEFT, COL_WHITE);
    ty += (vh > 0 ? vh : ui_font_height(F_S)) + 10;
    kk_badges(&f, px + 20, ty, 26, 6, 416, 0);
    ty += 36;
    ui_draw_text(F_XS, f.spec, px + 20, ty, 416, ALIGN_LEFT, COL_GRAY);
    ty += 26;
    if (ty + 20 < py + ph) {
        char rs[64];
        if (f.resume > 0) { char tm[20]; fmt_time(f.resume, tm, sizeof(tm)); snprintf(rs, sizeof(rs), "上次听到 %s · A 打开后可续播", tm); }
        else snprintf(rs, sizeof(rs), "%s", f.local ? "本地作品 · A 离线打开" : "A 打开作品目录");
        ui_draw_text(F_XS, rs, px + 20, ty, 416, ALIGN_LEFT, COL_DIM);
    }
}

/* Jewel CD: a flipping rack of cases above a 6-row track-list style table */
static void kk_cd_case(SDL_Texture *t, int wid, float cx, float cy, float w, float h, int sel, int dim) {
    int x = (int)(cx - w / 2), y = (int)(cy - h / 2), iw = (int)w, ih = (int)h;
    ui_fill_round(x + 3, y + 6, iw, ih, 5, kk_a(KK_BLACK, 110));
    cover_draw(t, wid, x, y, iw, ih, 4, COVER_FIT, 255);
    int hw = iw / 18 + 2;
    ui_fill(x, y, hw, ih, kk_a(KK_BLACK, 110));
    ui_fill(x + hw - 2, y, 1, ih, kk_a(KK_WHITE, 40));
    ui_quad(x + hw, (float)y, x + hw + w * 0.20f, (float)y, x + hw + w * 0.05f, (float)(y + ih), (float)(x + hw), (float)(y + ih), kk_a(KK_WHITE, 26));
    if (dim > 0) ui_fill_round(x, y, iw, ih, 4, kk_a(g_st.bg, dim));
    if (sel) ui_round_outline(x - 2, y - 2, iw + 4, ih + 4, 6, 2, g_st.focus_ring);
}

static void kk_works_cd(int bottom) {
    int n = kk_count(), sel = kk_sel();
    if (!g_kk.cd_init) { g_kk.cd_pos = (float)sel; g_kk.cd_init = 1; }
    /* rack: |d| = 0..3 -> offset / scale / dim, interpolated for the flip animation */
    static const float OFF[5] = { 0, 206, 352, 456, 540 }, SC[5] = { 1.0f, 0.78f, 0.60f, 0.46f, 0.36f }, DM[5] = { 0, 95, 140, 175, 255 };
    int order[16], m = 0;
    int i0 = (int)floorf(g_kk.cd_pos) - 4, i1 = (int)ceilf(g_kk.cd_pos) + 4;
    for (int far = 4; far >= 0; far--) {
        for (int i = i0; i <= i1; i++) {
            if (i < 0 || i >= n) continue;
            float d = fabsf(i - g_kk.cd_pos);
            int b = (int)(d + 0.5f);
            if (b == far && m < 16) order[m++] = i;
        }
    }
    for (int q = 0; q < m; q++) {
        int i = order[q];
        float d = i - g_kk.cd_pos, ad = fabsf(d);
        if (ad > 3.6f) continue;
        int a = (int)ad;
        float fr = ad - a;
        if (a > 3) { a = 3; fr = 1; }
        float off = kk_lerp(OFF[a], OFF[a + 1], fr), sc = kk_lerp(SC[a], SC[a + 1], fr), dm = kk_lerp(DM[a], DM[a + 1], fr);
        float cx = 512 + (d < 0 ? -off : off), w = 216 * sc, h = 162 * sc;
        if (cx - w / 2 > WIN_W || cx + w / 2 < 0) continue;
        const WorkItem *wi = (g_tab == UI_TAB_LOCAL) ? &g_local_works[i].work : &g_works.items[i];
        kk_cd_case(kk_cover_for(wi->id, i == sel), wi->id, cx, 72 + 81, w, h, i == sel && ad < 0.5f, (int)dm);
    }
    ui_fill_round(32, 240, 960, 3, 1, g_st.card_border);
    ui_fill_round(412, 240, 200, 3, 1, g_st.accent);

    int vis = bottom >= 700 ? 8 : 7, s0 = kk_window(sel, n, vis, 2), y = 250;
    int big = 84, small = 48;
    if (bottom < 700) { big = 80; small = 46; }
    for (int i = s0; i < s0 + vis && i < n; i++) {
        KkWork k;
        kk_get(i, &k);
        int is = (i == sel), h = is ? big : small;
        ui_fill_round(32, y, 960, h, 8, is ? g_st.card_sel : g_st.card);
        ui_round_outline(32, y, 960, h, 8, is ? 2 : 1, is ? g_st.focus_ring : g_st.card_border);
        if (is) {
            int thh = h - 10, thw = thh * 4 / 3;
            cover_draw(kk_cover_for(k.w->id, 0), k.w->id, 40, y + 5, thw, thh, 3, COVER_FIT, 255);
            ui_fill(40, y + 5, 5, thh, kk_a(KK_BLACK, 90));
            int tx = 40 + thw + 14;
            ui_draw_text(F_S, k.w->title, tx, y + 8, 500, ALIGN_LEFT, COL_WHITE);
            ui_draw_text(F_XS, k.meta, tx, y + h - 26, 500, ALIGN_LEFT, g_st.accent);
            kk_badges(&k, 978, y + 6, 24, 12, 300, 1);
            ui_draw_text(F_XS, k.spec, 978, y + 34, 330, ALIGN_RIGHT, COL_WHITE);
            char rs[64] = "";
            if (k.resume > 0) { char tm[20]; fmt_time(k.resume, tm, sizeof(tm)); snprintf(rs, sizeof(rs), "上次听到 %s", tm); }
            if (rs[0] && h >= 80) ui_draw_text(F_XS, rs, 978, y + 56, 300, ALIGN_RIGHT, COL_GRAY);
        } else {
            int thh = h - 8, thw = thh * 4 / 3;
            cover_draw(kk_cover_for(k.w->id, 0), k.w->id, 40, y + 4, thw, thh, 3, COVER_FIT, 255);
            int tx = 40 + thw + 12;
            ui_draw_text(F_XS, k.w->title, tx, y + 3, 560, ALIGN_LEFT, COL_WHITE);
            ui_draw_text(F_XS, k.meta, tx, y + h / 2 + 1, 560, ALIGN_LEFT, COL_DIM);
            int bx = 900 - 6;
            kk_badges(&k, bx, y + (h - 24) / 2, 24, 12, 240, 1);
            ui_draw_text(F_XS, k.dur[0] ? k.dur : "--:--", 978, y + (h - ui_font_height(F_XS)) / 2, 80, ALIGN_RIGHT, COL_GRAY);
        }
        y += h + 4;
    }
    kk_scrollbar(1000, 250, y - 4 - 250, s0, vis, n);
}

/* Cassette: a stack of tape spines (left) + the tape and its J-card (right) */
static void kk_tape_label(SDL_Texture *cov, int wid, const char *title, const char *dur, const char *rel, int x, int y, int w, int h) {
    SDL_Color paper = kk_mix(g_st.card_sel, g_st.text, 0.05f);
    ui_fill_round(x, y, w, h, 6, paper);
    ui_round_outline(x, y, w, h, 6, 1, g_st.card_border);
    int strip = 34;
    ui_fill(x + 6, y + strip - 2, w - 12, 2, g_st.accent);
    ui_draw_text(F_XS, title, x + 12, y + (strip - ui_font_height(F_XS)) / 2, w - 24, ALIGN_LEFT, COL_WHITE);
    int ch = h - strip - 10, cw = ch * 4 / 3, cx = x + (w - cw) / 2;
    cover_draw(cov, wid, cx, y + strip + 5, cw, ch, 2, COVER_FIT, 255);
    int side = cx - x;
    ui_draw_text(F_L, "A", x + side / 2, y + strip + 14, side, ALIGN_CENTER, g_st.accent);
    ui_draw_text(F_XS, "SIDE", x + side / 2, y + strip + 54, side, ALIGN_CENTER, COL_DIM);
    int rx = cx + cw, rw = x + w - rx;
    ui_draw_text(F_XS, dur && dur[0] ? dur : "--:--", rx + rw / 2, y + strip + 16, rw - 6, ALIGN_CENTER, COL_WHITE);
    if (rel && rel[0]) ui_draw_text(F_XS, rel, rx + rw / 2, y + strip + 42, rw - 6, ALIGN_CENTER, COL_DIM);
}

static void kk_reel(float cx, float cy, float r, double deg) {
    kk_circle(cx, cy, r, kk_mix(g_st.text, g_st.card, 0.15f));
    kk_circle(cx, cy, r * 0.62f, kk_mix(g_st.card, KK_BLACK, 0.25f));
    float sp[3 * 4];
    for (int k = 0; k < 3; k++) {
        float a = (float)((deg + k * 120.0) * M_PI / 180.0);
        sp[k * 4] = cx;
        sp[k * 4 + 1] = cy;
        sp[k * 4 + 2] = cx + cosf(a) * r * 0.62f;
        sp[k * 4 + 3] = cy + sinf(a) * r * 0.62f;
    }
    ui_segments(sp, 3, r * 0.22f, kk_mix(g_st.text, g_st.card, 0.15f));
    kk_circle(cx, cy, r * 0.22f, kk_mix(g_st.card, KK_BLACK, 0.4f));
}

static void kk_shell(int x, int y, int w, int h, SDL_Texture *cov, int wid, const char *title, const char *dur, const char *rel, double deg) {
    SDL_Color plastic = kk_mix(g_st.bg_alt, g_st.text, 0.07f);
    ui_fill_round(x, y + 8, w, h, 16, kk_a(KK_BLACK, 90));
    ui_fill_round(x, y, w, h, 16, plastic);
    ui_round_outline(x, y, w, h, 16, 1, g_st.card_border);
    int lw = w - 60, lh = (int)(h * 0.715f);
    kk_tape_label(cov, wid, title, dur, rel, x + 30, y + 14, lw, lh);
    int wy = y + 14 + lh + 8, wh = h - (wy - y) - 22;
    if (wh < 30) wh = 30;
    int ww = 200, wx = x + (w - ww) / 2;
    ui_fill_round(wx, wy, ww, wh, 10, kk_mix(g_st.bg, KK_BLACK, 0.5f));
    ui_fill(wx + 50, wy + wh / 2 - 7, 100, 14, kk_mix(g_st.accent, KK_BLACK, 0.65f));
    float rr = wh * 0.42f;
    kk_reel(wx + 30, wy + wh / 2.0f, rr, deg);
    kk_reel(wx + ww - 30, wy + wh / 2.0f, rr, deg * 0.8);
    ui_fill_round(x + (w - 220) / 2, y + h - 14, 220, 14, 4, kk_mix(plastic, KK_BLACK, 0.25f));
}

static void kk_works_cassette(int bottom) {
    int n = kk_count(), sel = kk_sel();
    int vis = 8, step = 72, s0 = kk_window(sel, n, vis, 3);
    if (bottom < 700) step = 71;
    for (int i = s0; i < s0 + vis && i < n; i++) {
        KkWork k;
        kk_get(i, &k);
        int is = (i == sel), y = 72 + (i - s0) * step, x = is ? 50 : 24, w = 420, h = 62;
        SDL_Color acc = g_st.accent;
        cover_peek_accent(k.w->id, &acc);
        if (is) ui_fill_round(x + 6, y + 6, w, h, 5, kk_a(KK_BLACK, 90));
        ui_fill_round(x, y, w, h, 5, is ? g_st.card_sel : g_st.card);
        ui_round_outline(x, y, w, h, 5, is ? 2 : 1, is ? g_st.focus_ring : g_st.card_border);
        ui_fill_round(x, y, 14, h, 4, acc);
        ui_fill_round(x + 24, y + 6, w - 128, h - 12, 3, kk_mix(g_st.pill_bg, g_st.text, 0.04f));
        ui_draw_text(F_XS, k.w->title, x + 32, y + 8, w - 144, ALIGN_LEFT, is ? COL_WHITE : COL_GRAY);
        ui_draw_text(F_XS, k.meta, x + 32, y + 32, w - 144, ALIGN_LEFT, COL_DIM);
        ui_draw_text(F_XS, k.dur[0] ? k.dur : "--:--", x + w - 14, y + 8, 90, ALIGN_RIGHT, COL_GRAY);
        SDL_Color leds[3] = { k.has_lrc ? g_st.accent : g_st.card_border, k.dl_state ? g_st.ok : g_st.card_border,
                              k.resume > 0 ? g_st.accent2 : g_st.card_border };
        for (int q = 0; q < 3; q++) ui_fill_round(x + w - 54 + q * 16, y + 40, 10, 10, 5, leds[q]);
    }
    kk_scrollbar(475, 72, (vis - 1) * step + 62, s0, vis, n);
    if (n <= 0) return;
    KkWork f;
    kk_get(sel, &f);
    SDL_Texture *cov = kk_cover_for(f.w->id, 1);
    kk_shell(484, 76, 516, 324, cov, f.w->id, f.w->title, f.dur, f.w->release, 0.0);
    int jy = 416, jh = bottom - jy - 6;
    ui_fill_round(484, jy, 516, jh, 8, g_st.card);
    ui_round_outline(484, jy, 516, jh, 8, 1, g_st.card_border);
    ui_fill(484, jy + 10, 4, jh - 20, g_st.accent);
    int ty = jy + 14;
    int th = ui_draw_text_clamp(F_S, f.w->title, 504, ty, 476, 2, ALIGN_LEFT, COL_WHITE);
    ty += (th > 0 ? th : 26) + 8;
    ui_draw_text(F_XS, f.meta, 504, ty, 476, ALIGN_LEFT, g_st.accent);
    ty += 28;
    kk_badges(&f, 504, ty, 24, 4, 476, 0);
    ty += 34;
    ui_draw_text(F_XS, f.spec, 504, ty, 476, ALIGN_LEFT, COL_GRAY);
    ty += 26;
    if (f.resume > 0 && ty + 20 < jy + jh) {
        char tm[20], rs[64];
        fmt_time(f.resume, tm, sizeof(tm));
        snprintf(rs, sizeof(rs), "上次听到 %s", tm);
        ui_draw_text(F_XS, rs, 504, ty, 476, ALIGN_LEFT, COL_DIM);
    }
}

/* Magazine: one issue's table of contents, a framed photo per article */
static SDL_Color kk_photo_edge(void) { return g_st.is_light ? KK_WHITE : kk_mix(g_st.card, g_st.text, 0.16f); }

static int g_kk_bottom = 716;
static int kk_mag_tw(int bottom) {
    int rh = (bottom - 76) / 4 - 8, pw = (rh - 12) * 4 / 3 + 10;
    return 988 - (100 + pw + 22);
}

static void kk_works_magazine(int bottom) {
    int n = kk_count(), sel = kk_sel();
    int vis = 4, step = (bottom - 76) / 4, s0 = kk_window(sel, n, vis, 1);
    int rh = step - 8;
    g_kk_bottom = bottom;
    for (int i = s0; i < s0 + vis && i < n; i++) {
        KkWork k;
        kk_get(i, &k);
        int is = (i == sel), y = 76 + (i - s0) * step;
        char num[8];
        snprintf(num, sizeof(num), "%02d", (i + 1) % 100);
        ui_draw_text(F_L, num, 36, y + 4, 60, ALIGN_LEFT, is ? g_st.accent : COL_DIM);
        if (is) ui_fill(36, y + 50, 44, 4, g_st.accent);
        int ph = rh - 12, pw = ph * 4 / 3 + 10;
        if (is) ui_fill(103, y + 9, pw, ph, kk_a(KK_BLACK, 70));
        ui_fill(100, y + 4, pw, ph, kk_photo_edge());
        cover_draw(kk_cover_for(k.w->id, 0), k.w->id, 105, y + 9, pw - 10, ph - 10, 0, COVER_FIT, 255);
        int tx = 100 + pw + 22, tw = 988 - tx;
        ui_draw_text(F_XS, k.w->circle[0] ? k.w->circle : "未知社团", tx, y + 4, tw, ALIGN_LEFT, g_st.accent);
        ui_draw_text_clamp(F_S, k.w->title, tx, y + 26, tw, 2, ALIGN_LEFT, is ? COL_WHITE : COL_GRAY);
        char cv[300];
        snprintf(cv, sizeof(cv), "声 ／ %s", k.w->vas[0] ? k.w->vas : "—");
        ui_draw_text(F_XS, cv, tx, y + rh - 46, tw, ALIGN_LEFT, COL_GRAY);
        char foot[200];
        snprintf(foot, sizeof(foot), "%s%s%s%s%s", k.has_lrc ? "字幕  ·  " : "",
                 k.dl_state == 2 ? "已下载  ·  " : (k.dl_state == 1 ? "部分下载  ·  " : (k.dl_state == 3 ? "下载中  ·  " : "")),
                 k.resume > 0 ? "续播  ·  " : "", k.spec, "");
        ui_draw_text(F_XS, foot, tx, y + rh - 22, tw, ALIGN_LEFT, COL_DIM);
        ui_fill(36, y + rh + 3, 952, 1, g_st.card_border);
    }
    kk_scrollbar(1000, 76, vis * step - 8, s0, vis, n);
}

#define KK_PETAL_TW 208

/* Petal: 4 x 2 rounded cards, 4:3 cover on top, title / circle / tags below */
static void kk_works_petal(int bottom) {
    int n = kk_count(), sel = kk_sel();
    int row = sel / 4;
    if (row < g_kk.pt_row) g_kk.pt_row = row;
    if (row > g_kk.pt_row + 1) g_kk.pt_row = row - 1;
    if (g_kk.pt_row * 4 >= n) g_kk.pt_row = 0;
    if (g_kk.pt_row < 0) g_kk.pt_row = 0;
    int ch = (bottom - 72 - 14) / 2;
    if (ch > 290) ch = 290;
    for (int i = g_kk.pt_row * 4; i < g_kk.pt_row * 4 + 8 && i < n; i++) {
        KkWork k;
        kk_get(i, &k);
        int is = (i == sel), col = i % 4, r = i / 4 - g_kk.pt_row;
        int x = 24 + col * 248, y = 72 + r * (ch + 12), w = 232, h = ch;
        if (is) { x -= 4; y -= 4; w += 8; h += 8; }
        if (is) ui_fill_round(x - 4, y - 4, w + 8, h + 8, 22, kk_a(g_st.focus_ring, 50));
        ui_fill_round(x, y, w, h, 18, is ? g_st.card_sel : g_st.card);
        int cvw = w - 16, cvh = cvw * 3 / 4;
        cover_draw(kk_cover_for(k.w->id, is), k.w->id, x + 8, y + 8, cvw, cvh, 12, COVER_FIT, 255);
        cvh += 8;
        if (is) ui_round_outline(x, y, w, h, 18, 2, g_st.focus_ring);
        int ty = y + cvh + 8;
        /* title: two lines, ellipsised; meta and tags sit at fixed offsets so cards line up.
         * The text width stays KK_PETAL_TW when the card grows, so selecting a card reuses
         * the cached glyphs instead of re-wrapping its title. */
        int tx = x + (w - KK_PETAL_TW) / 2;
        ui_draw_text_clamp(F_XS, k.w->title, tx, ty, KK_PETAL_TW, 2, ALIGN_LEFT, is ? COL_WHITE : COL_GRAY);
        int my = ty + kk_text_lines_h(F_XS, 2) + 4;
        ui_draw_text(F_XS, k.meta, tx, my, KK_PETAL_TW, ALIGN_LEFT, COL_DIM);
        int byy = my + ui_font_height(F_XS) + 4;
        if (byy + 22 <= y + h - 4) kk_badges(&k, tx, byy, 22, 11, KK_PETAL_TW, 0);
    }
    kk_scrollbar(1012, 72, 2 * ch + 12, g_kk.pt_row, 2, (n + 3) / 4);
}

/* ---- idle-time text prewarm ----
 * Rasterising CJK titles costs 5-20 ms each at 600 MHz, which is what makes the first visit
 * to a row or page hitch. While the works page sits idle, the main loop calls this once per
 * wait; it rasterises the strings of the next few unseen items (with the exact font / width
 * keys the skin draws them with), at most one item that needed real work per call, so a
 * button press is never queued behind more than one item. */
static struct { int sel, tab, skin, k; } g_kkpw = { -1, -1, -1, 0 };

static int kk_prewarm_item(int sk, int i, int as_sel) {
    KkWork k;
    kk_get(i, &k);
    const char *t = k.w->title;
    int made = 0;
    char ln[600];
    switch (sk) {
    case UI_SKIN_TURNTABLE:
        made += ui_text_prewarm(F_S, t, 340, 2);
        if (as_sel) {
            made += ui_text_prewarm(F_M, t, 416, 2);
            snprintf(ln, sizeof(ln), "社团  %s", k.w->circle[0] ? k.w->circle : "未知社团");
            made += ui_text_prewarm(F_S, ln, 416, 0);
            snprintf(ln, sizeof(ln), "声优  %s", k.w->vas[0] ? k.w->vas : "—");
            made += ui_text_prewarm(F_S, ln, 416, 2);
            made += ui_text_prewarm(F_XS, k.spec, 416, 0);
        }
        break;
    case UI_SKIN_CD:
        made += ui_text_prewarm(F_XS, t, 560, 0);
        made += ui_text_prewarm(F_XS, k.meta, 560, 0);
        if (as_sel) {
            made += ui_text_prewarm(F_S, t, 500, 0);
            made += ui_text_prewarm(F_XS, k.meta, 500, 0);
            made += ui_text_prewarm(F_XS, k.spec, 330, 0);
        }
        break;
    case UI_SKIN_CASSETTE:
        made += ui_text_prewarm(F_XS, t, 276, 0);
        made += ui_text_prewarm(F_XS, k.meta, 276, 0);
        if (as_sel) {
            made += ui_text_prewarm(F_S, t, 476, 2);
            made += ui_text_prewarm(F_XS, k.meta, 476, 0);
            made += ui_text_prewarm(F_XS, k.spec, 476, 0);
        }
        break;
    case UI_SKIN_MAGAZINE: {
        int tw = kk_mag_tw(g_kk_bottom);
        made += ui_text_prewarm(F_XS, k.w->circle[0] ? k.w->circle : "未知社团", tw, 0);
        made += ui_text_prewarm(F_S, t, tw, 2);
        snprintf(ln, sizeof(ln), "声 ／ %s", k.w->vas[0] ? k.w->vas : "—");
        made += ui_text_prewarm(F_XS, ln, tw, 0);
        break;
    }
    case UI_SKIN_PETAL:
        made += ui_text_prewarm(F_XS, t, KK_PETAL_TW, 2);
        made += ui_text_prewarm(F_XS, k.meta, KK_PETAL_TW, 0);
        break;
    default:
        break;
    }
    return made;
}

/* returns 1 while there is more to warm (the caller then keeps its wait short) */
static int kk_prewarm_works(void) {
    int sk = kk_skin();
    if (sk == UI_SKIN_CLASSIC) return 0;
    int n = kk_count(), sel = kk_sel();
    if (n <= 0) return 0;
    if (bp_now_ms() - g_kk.sel_ms < 180u) return 1;   /* let a burst of key presses finish first */
    if (g_kkpw.sel != sel || g_kkpw.tab != (int)g_tab || g_kkpw.skin != sk) {
        g_kkpw.sel = sel;
        g_kkpw.tab = (int)g_tab;
        g_kkpw.skin = sk;
        g_kkpw.k = 0;
    }
    /* visit order: sel+1 .. sel+12, then sel-1 .. sel-8 (the next page/row is the usual move) */
    while (g_kkpw.k < 20) {
        int k = g_kkpw.k++;
        int i = k < 12 ? sel + 1 + k : sel - 1 - (k - 12);
        if (i < 0 || i >= n) continue;
        int near = (i == sel + 1 || i == sel - 1 || (sk == UI_SKIN_PETAL && (i == sel + 4 || i == sel - 4)));
        if (kk_prewarm_item(sk, i, near) > 0) return 1;
    }
    return 0;
}

static int kk_draw_works(const PlatformStatus *st, const EngineSnap *sn) {
    int sk = kk_skin();
    if (sk == UI_SKIN_CLASSIC) return 0;
    kk_clock(sn);
    kk_track_sel();
    kk_works_topbar(st, sk);
    int bottom = (sn && sn->valid) ? 676 : 716;
    if (g_tab == UI_TAB_LOCAL) {
        if (g_local_count == 0) {
            ui_draw_text(F_M, "暂无已下载作品", WIN_W / 2, 315, 600, ALIGN_CENTER, COL_GRAY);
            ui_draw_text(F_S, "在作品列表或目录中按 X 即可下载到本地", WIN_W / 2, 368, 760, ALIGN_CENTER, COL_DIM);
            kk_works_footer(sn, sk);
            return 1;
        }
    } else if (g_api_busy_works) {
        int dots = (int)((bp_now_ms() / 350u) % 3u) + 1;
        char lt[32];
        snprintf(lt, sizeof(lt), "%s%.*s", TR("加载中", "Loading"), dots, "...");
        ui_draw_text(F_M, lt, WIN_W / 2, 340, 600, ALIGN_CENTER, COL_GRAY);
        kk_works_footer(sn, sk);
        return 1;
    } else if (g_works_err[0] && g_works.count == 0) {
        ui_draw_text(F_M, g_works_err, WIN_W / 2, 305, 880, ALIGN_CENTER, COL_ERR);
        ui_draw_text(F_S, "按 X 刷新重试，或按 L1/R1 切换到「本地」离线收听", WIN_W / 2, 360, 820, ALIGN_CENTER, COL_GRAY);
        kk_works_footer(sn, sk);
        return 1;
    } else if (g_works.count == 0) {
        ui_draw_text(F_M, "当前分类暂无作品", WIN_W / 2, 340, 600, ALIGN_CENTER, COL_GRAY);
        kk_works_footer(sn, sk);
        return 1;
    }
    switch (sk) {
    case UI_SKIN_TURNTABLE: kk_works_turntable(bottom); break;
    case UI_SKIN_CD:        kk_works_cd(bottom); break;
    case UI_SKIN_CASSETTE:  kk_works_cassette(bottom); break;
    case UI_SKIN_MAGAZINE:  kk_works_magazine(bottom); break;
    default:                kk_works_petal(bottom); break;
    }
    kk_works_footer(sn, sk);
    return 1;
}

/* ============================ now page: layout table ============================ */
/* Per skin and lyric mode: visual group (x, y, scale), info (x, y, w, title px), lyric box */
typedef struct { float v[3], i[4], l[4]; } KkLay;

static KkLay kk_layout(int sk, int mode) {
    KkLay L;
    memset(&L, 0, sizeof(L));
#define KV(a, b, c) do { L.v[0] = a; L.v[1] = b; L.v[2] = c; } while (0)
#define KI(a, b, c, d) do { L.i[0] = a; L.i[1] = b; L.i[2] = c; L.i[3] = d; } while (0)
#define KL(a, b, c, d) do { L.l[0] = a; L.l[1] = b; L.l[2] = c; L.l[3] = d; } while (0)
    switch (sk) {
    case UI_SKIN_TURNTABLE:
        KV(24, 76, 1); KI(512, 84, 488, 32);
        if (mode == LYR_BAR) KL(512, 470, 488, 150);
        if (mode == LYR_CTX) KL(512, 300, 488, 330);
        if (mode == LYR_FULL) { KV(24, 76, 0.42f); KI(240, 84, 760, 32); KL(24, 316, 976, 318); }
        break;
    case UI_SKIN_CD:
        KV(32, 80, 1); KI(584, 92, 408, 26);
        if (mode == LYR_BAR) KL(32, 496, 960, 136);
        if (mode == LYR_CTX) KL(32, 398, 960, 238);
        if (mode == LYR_FULL) { KV(32, 76, 0.5f); KI(320, 90, 672, 32); KL(32, 244, 960, 390); }
        break;
    case UI_SKIN_CASSETTE:
        KV(24, 74, 1); KI(648, 78, 352, 26);
        if (mode == LYR_BAR) KL(24, 560, 976, 76);
        if (mode == LYR_CTX) KL(648, 276, 352, 268);
        if (mode == LYR_FULL) { KV(24, 74, 0.48f); KI(332, 78, 668, 32); KL(24, 314, 976, 320); }
        break;
    case UI_SKIN_MAGAZINE:
        KV(40, 88, 1); KI(520, 92, 464, 32);
        if (mode == LYR_BAR) KL(40, 480, 944, 156);
        if (mode == LYR_CTX) KL(40, 470, 944, 166);
        if (mode == LYR_FULL) { KV(40, 88, 0.48f); KI(280, 92, 704, 32); KL(40, 300, 944, 334); }
        break;
    default: /* petal */
        KV(236, 72, 0.92f); KI(112, 426, 800, 26);
        if (mode == LYR_BAR) { KV(272, 72, 0.8f); KI(112, 384, 800, 26); KL(112, 530, 800, 104); }
        if (mode == LYR_CTX) { KV(362, 72, 0.5f); KI(112, 268, 800, 26); KL(112, 420, 800, 216); }
        if (mode == LYR_FULL) { KV(404, 70, 0.36f); KI(112, 204, 800, 26); KL(80, 282, 864, 352); }
        break;
    }
#undef KV
#undef KI
#undef KL
    return L;
}

static void kk_layout_step(int sk, int mode, float out[11]) {
    KkLay L = kk_layout(sk, mode);
    float to[11] = { L.v[0], L.v[1], L.v[2], L.i[0], L.i[1], L.i[2], L.i[3], L.l[0], L.l[1], L.l[2], L.l[3] };
    int key = sk * 8 + mode;
    if (!g_kk.lay_init || g_kk.lay_key / 8 != sk) {
        memcpy(g_kk.lay_from, to, sizeof(to));
        memcpy(g_kk.lay_to, to, sizeof(to));
        g_kk.lay_t = 1.0f;
        g_kk.lay_init = 1;
        g_kk.lay_key = key;
    } else if (key != g_kk.lay_key) {
        float e = kk_ease(g_kk.lay_t);
        for (int i = 0; i < 11; i++) g_kk.lay_from[i] = kk_lerp(g_kk.lay_from[i], g_kk.lay_to[i], e);
        /* lyric box grows from its new position instead of flying in from (0,0) */
        if (g_kk.lay_from[9] <= 0.0f) { g_kk.lay_from[7] = to[7]; g_kk.lay_from[8] = to[8] + 30; g_kk.lay_from[10] = to[10]; }
        memcpy(g_kk.lay_to, to, sizeof(to));
        g_kk.lay_t = 0.0f;
        g_kk.lay_key = key;
    }
    float e = kk_ease(g_kk.lay_t);
    for (int i = 0; i < 11; i++) out[i] = kk_lerp(g_kk.lay_from[i], g_kk.lay_to[i], e);
    if (mode == LYR_OFF && g_kk.lay_t >= 1.0f) out[9] = 0;
}

/* ============================ now page: visual groups ============================ */
typedef struct { float x, y, s; } KkT;
#define TXf(v) (T.x + (v) * T.s)
#define TYf(v) (T.y + (v) * T.s)
#define TS(v)  ((v) * T.s)
#define TXi(v) ((int)(TXf(v) + 0.5f))
#define TYi(v) ((int)(TYf(v) + 0.5f))
#define TSi(v) ((int)(TS(v) + 0.5f))

static void kk_now_turntable(KkT T, SDL_Texture *cov, int wid) {
    ui_fill_round(TXi(0), TYi(150), TSi(460), TSi(400), TSi(16), g_st.bg_alt);
    ui_round_outline(TXi(0), TYi(150), TSi(460), TSi(400), TSi(16) > 2 ? TSi(16) : 2, 1, g_st.card_border);
    float e = kk_ease(g_kk.arm);
    float disc_y = kk_lerp(90, 166, e);
    float cx = TXf(230), cy = TYf(disc_y + 190), r = TS(190);
    kk_blit_disc(0, cx, cy + TS(6), r, 0.0, kk_a(KK_BLACK, 120));
    kk_blit_disc(0, cx, cy, r, g_kk.spin_deg, KK_WHITE);
    kk_cover_disc(cov, cx, cy, TS(70), g_kk.spin_deg, 255);
    kk_circle(cx, cy, TS(6) > 2 ? TS(6) : 2, g_st.card);
    ui_fill_round(TXi(44), TYi(10), TSi(380), TSi(285), TSi(4), kk_a(KK_BLACK, 110));
    cover_draw(cov, wid, TXi(40), TYi(0), TSi(380), TSi(285), TSi(4), COVER_FIT, 255);
    float px = TXf(430), py = TYf(190);
    kk_circle(px, py, TS(18), g_st.pill_bg);
    kk_ring(px, py, TS(18), g_st.card_border);
    float a = kk_lerp(4, 30, e) * (float)M_PI / 180.0f;
    float ex = px - sinf(a) * TS(236), ey = py + cosf(a) * TS(236);
    ui_line(px, py, ex, ey, TS(8) > 2 ? TS(8) : 2, g_st.text_dim);
    float hx = ex - sinf(a) * TS(24), hy = ey + cosf(a) * TS(24);
    ui_line(ex, ey, hx, hy, TS(20) > 4 ? TS(20) : 4, COL_WHITE);
}

static void kk_now_cd(KkT T, SDL_Texture *cov, int wid) {
    float e = kk_ease(g_kk.lid);
    float dx = kk_lerp(100, 252, e);
    float cx = TXf(dx + 135), cy = TYf(9 + 135), r = TS(135);
    kk_blit_disc(1, cx, cy, r, g_kk.spin_deg, KK_WHITE);
    kk_blit_disc(2, cx, cy, r, g_kk.spin_deg, KK_WHITE);
    kk_cover_disc(cov, cx, cy, TS(78), g_kk.spin_deg, 220);
    kk_circle(cx, cy, TS(18), (SDL_Color){ 217, 222, 227, 255 });
    kk_circle(cx, cy, TS(13), g_st.bg);
    ui_fill_round(TXi(5), TYi(12), TSi(384), TSi(288), TSi(6), kk_a(KK_BLACK, 110));
    kk_cd_case(cov, wid, TXf(192), TYf(144), TS(384), TS(288), 0, 0);
}

static void kk_now_cassette(KkT T, SDL_Texture *cov, int wid) {
    ui_fill_round(TXi(0), TYi(0), TSi(600), TSi(470), TSi(14), g_st.card);
    ui_round_outline(TXi(0), TYi(0), TSi(600), TSi(470), TSi(14) > 2 ? TSi(14) : 2, 1, g_st.card_border);
    ui_fill_round(TXi(24), TYi(20), TSi(552), TSi(340), TSi(10), kk_mix(g_st.card, KK_BLACK, 0.3f));
    float ins = kk_ease_out(g_kk.insert);
    float off = (1.0f - ins) * -70.0f;
    if (T.s > 0.7f) {
        kk_shell(TXi(50), TYi(34 + off), TSi(500), TSi(312), cov, wid, g_now_work.title, "", g_now_work.release, g_kk.spin_deg);
    } else {
        /* small: plain tape face, no label text */
        int x = TXi(50), y = TYi(34 + off), w = TSi(500), h = TSi(312);
        ui_fill_round(x, y, w, h, TSi(16), kk_mix(g_st.bg_alt, g_st.text, 0.07f));
        cover_draw(cov, wid, x + TSi(130), y + TSi(30), TSi(240), TSi(180), 2, COVER_FIT, 255);
        kk_reel(TXf(220), TYf(34 + off + 270), TS(22), g_kk.spin_deg);
        kk_reel(TXf(380), TYf(34 + off + 270), TS(22), g_kk.spin_deg * 0.8);
    }
    static const char *KL[5] = { "REW", "PLAY", "PAUSE", "STOP", "FF" };
    float kw = (552 - 4 * 8) / 5.0f;
    for (int k = 0; k < 5; k++) {
        float down = (k == 1) ? g_kk.kplay : (k == 2 ? g_kk.kpause : 0.0f);
        int x = TXi(24 + k * (kw + 8)), y = TYi(380 + down * 6), w = TSi(kw), h = TSi(72);
        ui_fill_round(x, y + TSi(7 - down * 6), w, h, TSi(6), kk_a(KK_BLACK, 130));
        ui_fill_round(x, y, w, h, TSi(6), down > 0.5f ? g_st.card_sel : g_st.bg_alt);
        ui_round_outline(x, y, w, h, TSi(6) > 2 ? TSi(6) : 2, 1, down > 0.5f ? g_st.accent : g_st.card_border);
        float gx = x + w / 2.0f, gy = y + h * 0.40f, g = TS(9);
        SDL_Color gc = down > 0.5f ? g_st.accent : COL_WHITE;
        if (k == 0) { kk_tri(gx, gy - g, gx, gy + g, gx - g * 1.2f, gy, gc); kk_tri(gx + g * 1.2f, gy - g, gx + g * 1.2f, gy + g, gx, gy, gc); }
        else if (k == 1) kk_tri(gx - g * 0.7f, gy - g, gx - g * 0.7f, gy + g, gx + g, gy, gc);
        else if (k == 2) { ui_fill((int)(gx - g * 0.8f), (int)(gy - g), (int)(g * 0.6f), (int)(g * 2), gc); ui_fill((int)(gx + g * 0.2f), (int)(gy - g), (int)(g * 0.6f), (int)(g * 2), gc); }
        else if (k == 3) ui_fill((int)(gx - g * 0.8f), (int)(gy - g * 0.8f), (int)(g * 1.6f), (int)(g * 1.6f), gc);
        else { kk_tri(gx - g * 1.2f, gy - g, gx - g * 1.2f, gy + g, gx, gy, gc); kk_tri(gx, gy - g, gx, gy + g, gx + g * 1.2f, gy, gc); }
        if (T.s > 0.7f) ui_draw_text(F_XS, KL[k], (int)gx, y + h - 24, w, ALIGN_CENTER, COL_DIM);
    }
}

static void kk_now_magazine(KkT T, SDL_Texture *cov, int wid) {
    float e = kk_ease(g_kk.tilt);
    float deg = kk_lerp(-2.5f, 0.0f, e), lift = kk_lerp(0, -6, e);
    float w = TS(440), h = TS(335), cx = TXf(220), cy = TYf(167.5f + lift);
    float rad = deg * (float)M_PI / 180.0f, cs = cosf(rad), sn = sinf(rad);
    float hx = w / 2, hy = h / 2;
    float px[4] = { -hx, hx, hx, -hx }, py[4] = { -hy, -hy, hy, hy }, qx[4], qy[4];
    for (int i = 0; i < 4; i++) { qx[i] = cx + px[i] * cs - py[i] * sn; qy[i] = cy + px[i] * sn + py[i] * cs; }
    float sh = kk_lerp(6, 18, e);
    ui_quad(qx[0] + 2, qy[0] + sh, qx[1] + 2, qy[1] + sh, qx[2] + 2, qy[2] + sh, qx[3] + 2, qy[3] + sh, kk_a(KK_BLACK, 60));
    ui_quad(qx[0], qy[0], qx[1], qy[1], qx[2], qy[2], qx[3], qy[3], kk_photo_edge());
    if (cov) {
        int tw = 0, th = 0;
        SDL_QueryTexture(cov, NULL, NULL, &tw, &th);
        float bw = w - TS(20), bh = h - TS(20), ta = th > 0 ? (float)tw / th : 1.333f, ba = bw / bh;
        SDL_Rect src = { 0, 0, tw, th };
        if (ta > ba) { src.w = (int)(th * ba); src.x = (tw - src.w) / 2; }
        else         { src.h = (int)(tw / ba); src.y = (th - src.h) / 2; }
        SDL_Rect d = { (int)(cx - bw / 2), (int)(cy - bh / 2), (int)bw, (int)bh };
        SDL_RenderCopyEx(ui_renderer(), cov, &src, &d, deg, NULL, SDL_FLIP_NONE);
    } else {
        cover_draw(NULL, wid, (int)(cx - (w - TS(20)) / 2), (int)(cy - (h - TS(20)) / 2), (int)(w - TS(20)), (int)(h - TS(20)), 0, COVER_FIT, 255);
    }
    if (T.s > 0.7f) {
        char cap[300];
        snprintf(cap, sizeof(cap), "封面 · RJ%d · %s", g_now_work.id, g_now_work.circle);
        ui_draw_text(F_XS, cap, TXi(0), TYi(350), TSi(440), ALIGN_LEFT, COL_DIM);
    }
}

static void kk_now_petal(KkT T, SDL_Texture *cov, int wid, double frac) {
    float br = g_kk.playing ? 1.0f + 0.010f * sinf((float)(bp_now_ms() % 4000u) / 4000.0f * 2.0f * (float)M_PI) : 1.0f;
    float lv = kk_clampf(g_kk.vu_l * 1.4f, 0, 1), rv = kk_clampf(g_kk.vu_r * 1.4f, 0, 1);
    kk_circle(TXf(20), TYf(188), TS(20 + 10 * lv), kk_a(g_st.accent, 40 + (int)(60 * lv)));
    kk_circle(TXf(20), TYf(188), TS(16), kk_mix(g_st.card, g_st.accent, 0.4f + 0.6f * lv));
    kk_circle(TXf(580), TYf(188), TS(20 + 10 * rv), kk_a(g_st.accent2, 40 + (int)(60 * rv)));
    kk_circle(TXf(580), TYf(188), TS(16), kk_mix(g_st.card, g_st.accent2, 0.4f + 0.6f * rv));
    if (T.s > 0.6f) {
        ui_draw_text(F_XS, "左", TXi(20), TYi(214), 40, ALIGN_CENTER, COL_DIM);
        ui_draw_text(F_XS, "右", TXi(580), TYi(214), 40, ALIGN_CENTER, COL_DIM);
    }
    float cw = TS(480) * br, chh = TS(360) * br;
    float cx = TXf(300), cy = TYf(188);
    ui_fill_round((int)(cx - cw / 2), (int)(cy - chh / 2 + TS(14)), (int)cw, (int)chh, TSi(24), kk_a(KK_BLACK, 90));
    cover_draw(cov, wid, (int)(cx - cw / 2), (int)(cy - chh / 2), (int)cw, (int)chh, TSi(24), COVER_FIT, 255);
    float rx = TXf(56), ry = TYf(4), rw = TS(488), rh = TS(368), rr = TS(30), lw = TS(6) > 2 ? TS(6) : 2;
    kk_rrect_stroke(rx, ry, rw, rh, rr, 0.0f, 1.0f, lw, g_st.prog_track);
    if (frac > 0.002) kk_rrect_stroke(rx, ry, rw, rh, rr, 0.0f, (float)frac, lw, g_st.accent);
}

/* ============================ now page: extras ============================ */
static void kk_vu_meters(int x, int y, int w) {
    int gap = 16, mw = (w - gap) / 2, mh = 150;
    float lv[2] = { g_kk.vu_l, g_kk.vu_r };
    for (int c = 0; c < 2; c++) {
        int mx = x + c * (mw + gap);
        SDL_Color face = kk_mix(g_st.card_sel, g_st.text, 0.08f);
        ui_fill_round(mx, y, mw, mh, 10, face);
        ui_round_outline(mx, y, mw, mh, 10, 1, g_st.card_border);
        float pcx = mx + mw / 2.0f, pcy = y + 128.0f, R = 92;
        kk_arc(pcx, pcy, R, 222, 318, 2, g_st.text_dim);
        kk_arc(pcx, pcy, R, 296, 318, 4, g_st.err);
        float tk[7 * 4];
        for (int t = 0; t <= 6; t++) {
            float a = (222 + 96.0f * t / 6) * (float)M_PI / 180.0f;
            tk[t * 4] = pcx + cosf(a) * (R - 8);
            tk[t * 4 + 1] = pcy + sinf(a) * (R - 8);
            tk[t * 4 + 2] = pcx + cosf(a) * R;
            tk[t * 4 + 3] = pcy + sinf(a) * R;
        }
        ui_segments(tk, 7, 2, g_st.text_dim);
        float v = kk_clampf(lv[c] * 1.25f, 0, 1);
        float a = (-42 + 84 * v) * (float)M_PI / 180.0f;
        ui_line(pcx, pcy, pcx + sinf(a) * (R + 4), pcy - cosf(a) * (R + 4), 2, COL_WHITE);
        kk_circle(pcx, pcy, 8, COL_WHITE);
        ui_draw_text(F_XS, c ? "R" : "L", mx + 14, y + mh - 26, 20, ALIGN_LEFT, COL_GRAY);
    }
}

static int kk_chips(const EngineSnap *sn, char out[4][96]) {
    int n = 0;
    if (g_queue && g_queue_n > 0) {
        if (sn->valid && sn->track_idx >= 0 && sn->track_idx < g_queue_n) {
            const char *u = g_queue[sn->track_idx].stream_url;
            snprintf(out[n++], 96, "%s", (strncmp(u, "http://", 7) == 0 || strncmp(u, "https://", 8) == 0) ? "在线串流" : "本地文件");
        }
    }
    EngineAudioInfo ai;
    engine_get_audio_info(&ai);
    if (ai.playing_valid) {
        char sr[24] = "";
        if (ai.src_sample_rate > 0) fmt_rate_khz(ai.src_sample_rate, sr, sizeof(sr));
        snprintf(out[n++], 96, "%s%s%s", ai.src_codec[0] ? ai.src_codec : "STREAM", sr[0] ? " · " : "", sr);
        const char *route = (ai.out_route == ENGINE_ROUTE_USB) ? "USB DAC" : (ai.out_route == ENGINE_ROUTE_BT) ? (ai.bt_codec[0] ? ai.bt_codec : "蓝牙")
                          : (ai.out_route == ENGINE_ROUTE_BUILTIN_DIRECT ? "内置直通" : "系统混音");
        char osr[24] = "";
        fmt_rate_khz(ai.sample_rate, osr, sizeof(osr));
        snprintf(out[n++], 96, "%s · %d-bit · %s", route, ai.hw_bit_depth, osr);
    }
    if (g_lrc_offset_ms != 0) snprintf(out[n++], 96, "字幕偏移 %+.1fs", (double)g_lrc_offset_ms / 1000.0);
    return n;
}

static void kk_draw_chips(const EngineSnap *sn, int x, int y, int w, int rad) {
    char c[4][96];
    int n = kk_chips(sn, c), cx = x, cy = y, fh = ui_font_height(F_XS);
    for (int i = 0; i < n; i++) {
        int cw = ui_text_width(F_XS, c[i]) + 24;
        if (cx + cw > x + w) { cx = x; cy += 38; }
        ui_fill_round(cx, cy, cw, 30, rad, g_st.pill_bg);
        ui_round_outline(cx, cy, cw, 30, rad, 1, g_st.card_border);
        ui_draw_text(F_XS, c[i], cx + cw / 2, cy + (30 - fh) / 2, cw, ALIGN_CENTER, COL_GRAY);
        cx += cw + 8;
    }
}

static void kk_spectrum(int x, int y, int w, int h) {
    if (h < 8) return;
    const int N = 48;
    float bw = (w - (N - 1) * 4) / (float)N;
    float t = (float)(bp_now_ms() % 100000u) / 1000.0f;
    float lv = kk_clampf((g_kk.vu_l + g_kk.vu_r) * 0.7f, 0, 1);
    /* 4 colour bands, one batched fill per band (48 rounded rects cost ~240 draw calls) */
    SDL_Rect rc[4][48];
    int cnt[4] = { 0, 0, 0, 0 };
    for (int b = 0; b < N; b++) {
        float base = 0.25f + 0.75f * fabsf(sinf(b * 0.37f) * cosf(b * 0.13f));
        float wob = 0.55f + 0.45f * sinf(t * (2.1f + (b % 5) * 0.6f) + b * 0.9f);
        float v = g_kk.playing ? base * (0.25f + 0.75f * lv) * wob : 0.03f;
        int bh = (int)(h * kk_clampf(v, 0.03f, 1.0f));
        int band = (int)((float)bh / h * 3.99f);
        if (band < 0) band = 0;
        if (band > 3) band = 3;
        rc[band][cnt[band]++] = (SDL_Rect){ (int)(x + b * (bw + 4)), y + h - bh, (int)bw, bh };
    }
    SDL_Renderer *rr = ui_renderer();
    for (int k = 0; k < 4; k++) {
        if (!cnt[k]) continue;
        SDL_Color c = kk_mix(g_st.bg, kk_mix(g_st.vu_low, g_st.vu_peak, k / 3.0f), 0.65f);
        SDL_SetRenderDrawColor(rr, c.r, c.g, c.b, c.a);
        SDL_RenderFillRects(rr, rc[k], cnt[k]);
    }
}

static void kk_tape_panel(const EngineSnap *sn, int x, int y, int w, int h, double el) {
    ui_fill_round(x, y, w, h, 10, g_st.card);
    ui_round_outline(x, y, w, h, 10, 1, g_st.card_border);
    ui_draw_text(F_XS, "TAPE COUNTER", x + 18, y + 14, w - 36, ALIGN_LEFT, COL_DIM);
    int s = el > 0 ? (int)el : 0, mm = (s / 60) % 100, ss = s % 60;
    char d[12];
    snprintf(d, sizeof(d), "%02d%02d", mm, ss);
    for (int i = 0; i < 4; i++) {
        int dx = x + 18 + i * 52;
        ui_fill_round(dx, y + 42, 46, 58, 4, kk_mix(g_st.bg, KK_BLACK, 0.55f));
        char ch[2] = { d[i], 0 };
        ui_draw_text(F_L, ch, dx + 23, y + 50, 46, ALIGN_CENTER, g_st.accent);
    }
    float lv[2] = { g_kk.vu_l, g_kk.vu_r };
    for (int c = 0; c < 2; c++) {
        int ly = y + 120 + c * 30;
        ui_draw_text(F_XS, c ? "R" : "L", x + 18, ly - 2, 20, ALIGN_LEFT, COL_GRAY);
        int segs = (w - 70) / 13, on = (int)(segs * kk_clampf(lv[c] * 1.3f, 0, 1) + 0.5f);
        for (int q = 0; q < segs; q++)
            ui_fill(x + 44 + q * 13, ly, 10, 14, q < on ? (q > segs * 0.8f ? g_st.err : g_st.accent) : g_st.card_border);
    }
    char c[4][96];
    int n = kk_chips(sn, c);
    if (n > 1 && h > 200) ui_draw_text(F_XS, c[1], x + 18, y + h - 34, w - 36, ALIGN_LEFT, COL_GRAY);
}

static void kk_toc(int x, int y, int w, int cur) {
    char hdr[64];
    snprintf(hdr, sizeof(hdr), "本作目录 · 共 %d 轨", g_queue_n);
    ui_draw_text(F_S, hdr, x, y, w, ALIGN_LEFT, COL_WHITE);
    ui_fill(x, y + 30, w, 2, COL_WHITE);
    int n = g_queue_n, s0 = cur - 3;
    if (s0 > n - 8) s0 = n - 8;
    if (s0 < 0) s0 = 0;
    int cw = (w - 40) / 2;
    for (int i = s0; i < s0 + 8 && i < n; i++) {
        int k = i - s0, cx = x + (k / 4) * (cw + 40), cy = y + 42 + (k % 4) * 30;
        int is = (i == cur);
        char dur[24] = "";
        if (g_queue[i].duration > 0) fmt_time(g_queue[i].duration, dur, sizeof(dur));
        int dw = ui_text_width(F_XS, dur);
        ui_draw_text(F_XS, g_queue[i].title, cx, cy, cw - dw - 14, ALIGN_LEFT, is ? g_st.accent : COL_GRAY);
        ui_draw_text(F_XS, dur, cx + cw, cy, dw + 4, ALIGN_RIGHT, is ? g_st.accent : COL_DIM);
    }
}

static void kk_petal_controls(int cx, int y) {
    SDL_Color fg = COL_WHITE;
    float g = 8;
    kk_circle((float)cx - 82, y + 27.0f, 22, g_st.pill_bg);
    kk_tri(cx - 86 + g * 0.6f, y + 27 - g, cx - 86 + g * 0.6f, y + 27 + g, cx - 86 - g * 0.8f, y + 27.0f, fg);
    ui_fill(cx - 86 - (int)(g * 0.8f) - 3, y + 27 - (int)g, 3, (int)(g * 2), fg);
    kk_circle((float)cx, y + 27.0f, 27, g_st.accent);
    if (g_kk.playing) {
        ui_fill(cx - 8, y + 17, 6, 20, g_st.bg);
        ui_fill(cx + 3, y + 17, 6, 20, g_st.bg);
    } else {
        kk_tri(cx - 6.0f, y + 15.0f, cx - 6.0f, y + 39.0f, cx + 12.0f, y + 27.0f, g_st.bg);
    }
    kk_circle((float)cx + 82, y + 27.0f, 22, g_st.pill_bg);
    kk_tri(cx + 78 - g * 0.6f, y + 27 - g, cx + 78 - g * 0.6f, y + 27 + g, cx + 78 + g * 0.8f, y + 27.0f, fg);
    ui_fill(cx + 78 + (int)(g * 0.8f), y + 27 - (int)g, 3, (int)(g * 2), fg);
}

/* ============================ now page: lyrics ============================ */
typedef struct { const char *p, *s; } KkLine;

static KkLine kk_lyr_line(int idx) {
    KkLine o = { "", "" };
    if (idx < 0 || idx >= g_now_lrc.count) return o;
    const char *src = g_now_lrc.lines[idx].text ? g_now_lrc.lines[idx].text : "";
    const char *tr = g_now_lrc.lines[idx].trans ? g_now_lrc.lines[idx].trans : "";
    if (g_lyr_lang == LYR_LANG_SRC) o.p = src;
    else if (g_lyr_lang == LYR_LANG_TR) o.p = tr[0] ? tr : src;
    else { o.p = src; o.s = tr; }
    return o;
}

typedef struct { SDL_Color bg, bd, cur, side1, side2, tr; int r, align, quote; } KkLyrStyle;

static KkLyrStyle kk_lyr_style(int sk) {
    KkLyrStyle s;
    s.bg = kk_a(g_st.bg_alt, 235);
    s.bd = g_st.card_border;
    s.cur = COL_WHITE;
    s.side1 = COL_GRAY;
    s.side2 = COL_DIM;
    s.tr = g_st.accent2;
    s.r = 14;
    s.align = ALIGN_CENTER;
    s.quote = 0;
    if (sk == UI_SKIN_CD) { s.bg = g_st.card; s.r = 10; }
    if (sk == UI_SKIN_CASSETTE) {
        /* VFD: always a dark glass, glyphs in the palette accent (lifted on light palettes) */
        SDL_Color v = g_st.is_light ? kk_mix(g_st.accent, KK_WHITE, 0.3f) : g_st.accent;
        s.bg = g_st.is_light ? kk_mix(g_st.text, KK_BLACK, 0.45f) : kk_mix(g_st.bg, KK_BLACK, 0.6f);
        s.r = 6;
        s.cur = v;
        s.side1 = kk_mix(s.bg, v, 0.7f);
        s.side2 = kk_mix(s.bg, v, 0.45f);
        s.tr = kk_mix(v, g_st.text, 0.5f);
    }
    if (sk == UI_SKIN_MAGAZINE) { s.bg = kk_a(g_st.bg, 0); s.r = 0; s.align = ALIGN_LEFT; s.quote = 1; s.tr = g_st.accent; }
    if (sk == UI_SKIN_PETAL) { s.bg = kk_a(g_st.card, 220); s.r = 28; }
    return s;
}

static void kk_lyr_box(int sk, int x, int y, int w, int h, int mode, const EngineSnap *sn) {
    if (w < 40 || h < 30) return;
    KkLyrStyle s = kk_lyr_style(sk);
    if (sk == UI_SKIN_MAGAZINE) {
        ui_fill(x, y, w, 2, COL_WHITE);
        ui_fill(x, y + h - 1, w, 1, g_st.card_border);
    } else {
        ui_fill_round(x, y, w, h, s.r, s.bg);
        ui_round_outline(x, y, w, h, s.r, sk == UI_SKIN_CASSETTE ? 2 : 1, s.bd);
    }
    int pad = (sk == UI_SKIN_MAGAZINE) ? 8 : 24, tw = w - pad * 2;
    int tx = (s.align == ALIGN_CENTER) ? x + pad : x + pad;
    if (g_api_busy_lrc || g_now_lrc.count <= 0) {
        const char *m = g_api_busy_lrc ? "正在加载字幕..." : "当前音轨无字幕";
        ui_draw_text(F_S, m, s.align == ALIGN_CENTER ? x + w / 2 : x + pad, y + h / 2 - 12, tw, s.align, s.side2);
        return;
    }
    double el = g_seek_pending ? g_seek_target : sn->elapsed;
    int ms = (int)(el * 1000.0) + g_lrc_offset_ms;
    int li = find_lrc_index(&g_now_lrc, ms);
    int cur = li >= 0 ? li : 0;
    int narrow = w < 520;
    if (mode == LYR_BAR) {
        KkLine c = kk_lyr_line(cur);
        char q[600];
        if (s.quote) snprintf(q, sizeof(q), "“%s”", c.p); else snprintf(q, sizeof(q), "%s", c.p);
        int fm = narrow ? F_S : F_M;
        int mh1 = h - 12 > ui_font_height(fm) + 4 ? h - 12 : ui_font_height(fm) + 4;
        int h1 = ui_measure_text_wrap(fm, q, tw, mh1, s.cur);
        int h2 = (c.s && c.s[0] && h1 + kk_lines(F_XS, 1) <= h - 8) ? ui_measure_text_wrap(F_XS, c.s, tw, h - 8 - h1 - 6, s.tr) : 0;
        int ty = y + (h - h1 - (h2 ? h2 + 6 : 0)) / 2;
        if (ty < y + 6) ty = y + 6;
        ui_draw_text_wrap_align(fm, q, tx, ty, tw, mh1, s.align, s.cur);
        if (h2) ui_draw_text_wrap_align(F_XS, c.s, tx, ty + h1 + 6, tw, h2, s.align, s.tr);
        return;
    }
    int full = (mode == LYR_FULL), span = full ? 3 : 2;
    int fc = full ? F_L : (narrow ? F_S : F_M), fsd = full ? F_S : (narrow ? F_XS : F_S);
    int gap = full ? 14 : 10;
    int nidx = 2 * span + 1;
    const char *tx_[7];
    int fn[7], hs[7], act[7], mh[7];
    SDL_Color cl[7];
    KkLine curl = kk_lyr_line(cur);
    int htr = (curl.s && curl.s[0]) ? ui_measure_text_wrap(fsd, curl.s, tw, 56, s.tr) : 0;
    for (int k = 0; k < nidx; k++) {
        int off = k - span, idx = cur + off;
        KkLine l = kk_lyr_line(idx);
        tx_[k] = l.p;
        fn[k] = off == 0 ? fc : fsd;
        mh[k] = off == 0 ? (full ? 150 : 100) : 50;
        cl[k] = off == 0 ? s.cur : (off == -1 || off == 1 ? s.side1 : s.side2);
        hs[k] = (l.p && l.p[0]) ? ui_measure_text_wrap(fn[k], l.p, tw, mh[k], cl[k]) : 0;
        act[k] = hs[k] > 0;
    }
    /* drop the outermost lines until everything fits */
    for (int d = span; d >= 1; d--) {
        int tot = htr ? htr + 4 : 0, cnt = 0;
        for (int k = 0; k < nidx; k++) if (act[k]) { tot += hs[k]; cnt++; }
        tot += (cnt > 1 ? (cnt - 1) * gap : 0);
        if (tot <= h - 16) break;
        if (d == span || 1) { act[span + d] = 0; }
        tot = htr ? htr + 4 : 0; cnt = 0;
        for (int k = 0; k < nidx; k++) if (act[k]) { tot += hs[k]; cnt++; }
        tot += (cnt > 1 ? (cnt - 1) * gap : 0);
        if (tot <= h - 16) break;
        act[span - d] = 0;
    }
    int tot = htr ? htr + 4 : 0, cnt = 0;
    for (int k = 0; k < nidx; k++) if (act[k]) { tot += hs[k]; cnt++; }
    tot += (cnt > 1 ? (cnt - 1) * gap : 0);
    int ty = y + (h - tot) / 2;
    if (ty < y + 8) ty = y + 8;
    for (int k = 0; k < nidx; k++) {
        if (!act[k]) continue;
        if (ty + hs[k] > y + h) break;
        ui_draw_text_wrap_align(fn[k], tx_[k], tx, ty, tw, mh[k], s.align, cl[k]);
        ty += hs[k];
        if (k == span && htr) {
            ui_draw_text_wrap_align(fsd, curl.s, tx, ty + 4, tw, 56, s.align, s.tr);
            ty += htr + 4;
        }
        ty += gap;
    }
}

/* ============================ now page ============================ */
static int kk_draw_now(const PlatformStatus *st, const EngineSnap *sn) {
    int sk = kk_skin();
    if (sk == UI_SKIN_CLASSIC) return 0;
    kk_clock(sn);
    SDL_Color accent = COL_ACCENT;
    SDL_Texture *cov = cover_get_tex(g_now_work.id, 1, &accent);
    if (!cov) cov = cover_get_tex(g_now_work.id, 0, NULL);
    int mode = g_lyr_mode;
    float L[11];
    kk_layout_step(sk, mode, L);
    double el = g_seek_pending ? g_seek_target : sn->elapsed;
    double frac = (sn->dur > 0.0) ? el / sn->dur : 0.0;
    if (frac < 0) frac = 0;
    if (frac > 1) frac = 1;

    if (sk == UI_SKIN_PETAL) {
        SDL_Texture *bl = cover_get_blur_tex(g_now_work.id);
        if (bl) {
            float op = kk_lerp(0.16f, 0.45f, mode == LYR_FULL ? kk_ease(g_kk.lay_t) : 1.0f - (g_kk.lay_key % 8 == LYR_FULL ? 0.0f : 1.0f));
            if (mode != LYR_FULL) op = 0.16f;
            ui_draw_tex_round(bl, 0, 0, 1, 1, -60, -60, WIN_W + 120, WIN_H + 120, 0, (SDL_Color){ 255, 255, 255, (Uint8)(op * 255) });
            ui_fill(0, 0, WIN_W, WIN_H, kk_a(g_st.bg, 120));
        }
    }

    KkT T = { L[0], L[1], L[2] };
    int wid = g_now_work.id;
    switch (sk) {
    case UI_SKIN_TURNTABLE: kk_now_turntable(T, cov, wid); break;
    case UI_SKIN_CD:        kk_now_cd(T, cov, wid); break;
    case UI_SKIN_CASSETTE:  kk_now_cassette(T, cov, wid); break;
    case UI_SKIN_MAGAZINE:  kk_now_magazine(T, cov, wid); break;
    default:                kk_now_petal(T, cov, wid, frac); break;
    }

    /* extras that live where the lyric box goes in other modes */
    int calm = (mode == LYR_OFF || mode == LYR_BAR);
    if (sk == UI_SKIN_TURNTABLE && calm) kk_vu_meters(512, 300, 488);
    if (sk == UI_SKIN_TURNTABLE && mode == LYR_OFF) kk_draw_chips(sn, 512, 474, 488, 4);
    if (sk == UI_SKIN_CD && calm) kk_spectrum(32, 398, 960, mode == LYR_BAR ? 84 : 238);
    if (sk == UI_SKIN_CASSETTE && calm) kk_tape_panel(sn, 648, 276, 352, 268, el);
    if (sk == UI_SKIN_CASSETTE && mode == LYR_OFF) kk_draw_chips(sn, 24, 572, 976, 3);
    if (sk == UI_SKIN_MAGAZINE && mode == LYR_OFF) kk_toc(40, 470, 944, sn->valid ? sn->track_idx : 0);
    if (sk == UI_SKIN_PETAL && mode == LYR_OFF) kk_petal_controls(512, 580);

    /* info block: only the current track title is guaranteed; the rest steps aside */
    {
        int ix = (int)L[3], iy = (int)L[4], iw = (int)L[5], ts = (int)L[6];
        int center = (sk == UI_SKIN_PETAL);
        int al = center ? ALIGN_CENTER : ALIGN_LEFT, ax = center ? ix : ix;
        const char *track = (sn->valid && sn->track_idx >= 0 && sn->track_idx < g_queue_n) ? g_queue[sn->track_idx].title : "";
        char kick[96];
        int ti = sn->track_idx + 1, tn = g_queue_n;
        if (sk == UI_SKIN_TURNTABLE)      snprintf(kick, sizeof(kick), "SIDE A · 第 %d / %d 轨", ti, tn);
        else if (sk == UI_SKIN_CD)        snprintf(kick, sizeof(kick), "TRACK %02d / %02d", ti, tn);
        else if (sk == UI_SKIN_CASSETTE)  snprintf(kick, sizeof(kick), "A 面 · 第 %d / %d 轨", ti, tn);
        else if (sk == UI_SKIN_MAGAZINE)  snprintf(kick, sizeof(kick), "第 %d / %d 篇 · %s", ti, tn, sn->paused ? "已暂停" : "正在播放");
        else                              snprintf(kick, sizeof(kick), "第 %d / %d 轨", ti, tn);
        if (sn->paused && sk != UI_SKIN_MAGAZINE) strncat(kick, " · 已暂停", sizeof(kick) - strlen(kick) - 1);
        int y = iy;
        if (sk == UI_SKIN_MAGAZINE) {
            int kw = ui_text_width(F_XS, kick) + 20;
            ui_fill(ix, y, kw, 28, sn->paused ? g_st.text_muted : g_st.accent);
            ui_draw_text(F_XS, kick, ix + 10, y + (28 - ui_font_height(F_XS)) / 2, kw, ALIGN_LEFT, g_st.is_light ? KK_WHITE : g_st.bg);
        } else {
            ui_draw_text(F_XS, kick, center ? ix + iw / 2 : ix, y, iw, al, g_st.accent);
        }
        y += 34;
        int tf = ts >= 30 ? F_L : F_M, lh = ui_font_height(tf) + 6;
        int full_petal = (sk == UI_SKIN_PETAL && mode == LYR_FULL);
        int th = ui_draw_text_wrap_align(tf, track, ax, y, iw, lh * (full_petal ? 2 : 3), al, COL_WHITE);
        y += (th > 0 ? th : lh) + 8;
        if (!full_petal) {
            int wh = ui_draw_text_wrap_align(F_S, g_now_work.title, ax, y, iw, 56, al, COL_GRAY);
            y += (wh > 0 ? wh : 26) + 6;
            char meta[400];
            if (g_now_work.vas[0]) snprintf(meta, sizeof(meta), "%.140s  ·  CV %.220s", g_now_work.circle, g_now_work.vas);
            else snprintf(meta, sizeof(meta), "%.255s", g_now_work.circle);
            ui_draw_text(F_XS, meta, center ? ix + iw / 2 : ix, y, iw, al, COL_DIM);
            y += 26;
        }
        if (sn->error[0]) ui_draw_text(F_XS, sn->error, center ? ix + iw / 2 : ix, y, iw, al, COL_ERR);
        else if (sn->buffering) ui_draw_text(F_XS, "正在缓冲音频流...", center ? ix + iw / 2 : ix, y, iw, al, g_st.accent);
    }

    if (L[9] > 40.0f && mode != LYR_OFF) kk_lyr_box(sk, (int)L[7], (int)L[8], (int)L[9], (int)L[10], mode, sn);

    /* progress */
    {
        char t_cur[24], t_dur[24];
        fmt_time(el, t_cur, sizeof(t_cur));
        fmt_time(sn->dur, t_dur, sizeof(t_dur));
        int by = 686, bh = (sk == UI_SKIN_MAGAZINE) ? 2 : 6, br = (sk == UI_SKIN_CASSETTE) ? 1 : bh / 2;
        ui_draw_text(F_XS, t_cur, 36, 652, 160, ALIGN_LEFT, g_seek_pending ? g_st.accent : COL_WHITE);
        ui_draw_text(F_XS, sn->paused ? "已暂停" : (sn->buffering ? "缓冲中" : "正在播放"), WIN_W / 2, 652, 200, ALIGN_CENTER, sn->paused ? COL_GRAY : g_st.accent);
        ui_draw_text(F_XS, sn->dur > 0 ? t_dur : "--:--", WIN_W - 36, 652, 160, ALIGN_RIGHT, COL_WHITE);
        ui_fill_round(36, by, WIN_W - 72, bh, br, g_st.prog_track);
        int fw = (int)((WIN_W - 72) * frac);
        if (fw > 0) ui_fill_round(36, by, fw < bh ? bh : fw, bh, br, g_st.accent);
        if (sk != UI_SKIN_MAGAZINE) {
            int tx = 36 + fw;
            kk_circle((float)tx, by + bh / 2.0f, g_seek_pending ? 9 : 6, COL_WHITE);
        }
        draw_now_overlays(sn, g_st.accent, by, 36 + fw);
    }
    draw_now_topbar(st, sn);
    draw_footer(sn->paused ? "A 播放  左右 ±10s  L2/R2 ±30s  L1/R1 切轨  上 字幕模式  下 字幕语言  X 快捷  Y 循环  B 返回"
                           : "A 暂停  左右 ±10s  L2/R2 ±30s  L1/R1 切轨  上 字幕模式  下 字幕语言  X 快捷  Y 循环  B 返回");
    return 1;
}

/* UP / DOWN on a skinned now page */
static int kk_now_dir(int bt) {
    if (kk_skin() == UI_SKIN_CLASSIC) return 0;
    static const char *MN[LYR_MODE_COUNT] = { "关", "字幕条", "上下文", "沉浸" };
    static const char *LN[LYR_LANG_COUNT] = { "双语", "仅原文", "仅译文" };
    char msg[64];
    if (bt == BT_UP) {
        g_lyr_mode = (g_lyr_mode + 1) % LYR_MODE_COUNT;
    } else if (bt == BT_DOWN) {
        g_lyr_lang = (g_lyr_lang + 1) % LYR_LANG_COUNT;
    } else {
        return 0;
    }
    snprintf(msg, sizeof(msg), "字幕：%s · %s", MN[g_lyr_mode], LN[g_lyr_lang]);
    show_toast(msg);
    settings_save();
    return 1;
}

#undef TXf
#undef TYf
#undef TS
#undef TXi
#undef TYi
#undef TSi
