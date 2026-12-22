#define _POSIX_C_SOURCE 200809L

#include "bu_internal.h"
#include "brick_ipc.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "stb_image.h"

#define DEFER_TEX_CAP   256
#define R_FILL_RAD      32
#define R_OUTLINE_CACHE 24
#define MAX_IMG_DIM     2048

static SDL_Window   *g_win = NULL;
static SDL_Renderer *g_ren = NULL;
static int           g_dim_drawn_this_frame = 0;

#define FROST_DS_STEPS 3
#define FROST_W (BU_SCREEN_W >> FROST_DS_STEPS)
#define FROST_H (BU_SCREEN_H >> FROST_DS_STEPS)
static SDL_Texture  *g_frame_tex = NULL;  /* Offscreen frame while frosted modals are enabled */
static SDL_Texture  *g_frost_ds[FROST_DS_STEPS];
static int           g_frost_enabled = 0;
static int           g_frost_broken = 0; /* Readback unsupported: fall back to the plain scrim */
static SDL_Texture  *g_frost_tex = NULL;
static uint32_t      g_frame_no = 2;
static uint32_t      g_frost_frame = 0;  /* Frame number that last drew the frosted backdrop */
static void          frost_free_targets(void);

static pthread_mutex_t g_defer_mu = PTHREAD_MUTEX_INITIALIZER;
static SDL_Texture   **g_defer_q = NULL;
static int             g_defer_n = 0;
static int             g_defer_cap = 0;

static SDL_Texture *g_round_fill_tex = NULL;
static SDL_Texture *g_disc_tex = NULL;  /* 256px anti-aliased disc for bu_fill_circle */
#define DISC_TEX_RAD 128

typedef struct {
    int          r;
    int          t;
    SDL_Texture *tex;
} RoundOutlineSlot;

static RoundOutlineSlot g_round_outlines[R_OUTLINE_CACHE];
static int              g_round_outline_next = 0;

static void clear_round_caches(void) {
    if (g_round_fill_tex) {
        SDL_DestroyTexture(g_round_fill_tex);
        g_round_fill_tex = NULL;
    }
    if (g_disc_tex) {
        SDL_DestroyTexture(g_disc_tex);
        g_disc_tex = NULL;
    }
    if (g_frost_tex) {
        SDL_DestroyTexture(g_frost_tex);
        g_frost_tex = NULL;
    }
    for (int i = 0; i < R_OUTLINE_CACHE; i++) {
        if (g_round_outlines[i].tex) {
            SDL_DestroyTexture(g_round_outlines[i].tex);
            g_round_outlines[i].tex = NULL;
        }
        g_round_outlines[i].r = 0;
        g_round_outlines[i].t = 0;
    }
    g_round_outline_next = 0;
}

void bu_tex_defer_destroy(SDL_Texture *tex) {
    if (!tex) return;
    pthread_mutex_lock(&g_defer_mu);
    if (g_defer_n >= g_defer_cap) {
        int ncap = g_defer_cap ? (g_defer_cap * 2) : DEFER_TEX_CAP;
        SDL_Texture **nq = (SDL_Texture **)realloc(g_defer_q, (size_t)ncap * sizeof(SDL_Texture *));
        if (nq) {
            g_defer_q = nq;
            g_defer_cap = ncap;
        }
    }
    if (g_defer_n < g_defer_cap) {
        g_defer_q[g_defer_n++] = tex;
    }
    pthread_mutex_unlock(&g_defer_mu);
}

void bu_tex_flush_deferred(void) {
    SDL_Texture **local = NULL;
    int n = 0;
    pthread_mutex_lock(&g_defer_mu);
    if (g_defer_n > 0) {
        n = g_defer_n;
        local = (SDL_Texture **)malloc((size_t)n * sizeof(SDL_Texture *));
        if (local) {
            memcpy(local, g_defer_q, (size_t)n * sizeof(SDL_Texture *));
            g_defer_n = 0;
        }
    }
    pthread_mutex_unlock(&g_defer_mu);
    if (local) {
        for (int i = 0; i < n; i++) {
            if (local[i]) SDL_DestroyTexture(local[i]);
        }
        free(local);
    }
}

int bu_gfx_init(const char *title) {
    if (g_win && g_ren) return 0;

    SDL_setenv("SDL_NOMOUSE", "1", 1);
    /* Strictly SDL_INIT_VIDEO ONLY: zero SDL_INIT_JOYSTICK, zero SDL_INIT_AUDIO */
    if (SDL_Init(SDL_INIT_VIDEO) < 0) return -1;
    if (TTF_Init() < 0) {
        SDL_Quit();
        return -1;
    }

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    g_win = SDL_CreateWindow(title ? title : "BrickToDAP",
                             SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                             BU_SCREEN_W, BU_SCREEN_H, SDL_WINDOW_SHOWN);
    if (!g_win) {
        TTF_Quit();
        SDL_Quit();
        return -1;
    }

    g_ren = SDL_CreateRenderer(g_win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!g_ren) {
        g_ren = SDL_CreateRenderer(g_win, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!g_ren) {
        SDL_DestroyWindow(g_win);
        g_win = NULL;
        TTF_Quit();
        SDL_Quit();
        return -1;
    }

    SDL_SetRenderDrawBlendMode(g_ren, SDL_BLENDMODE_BLEND);
    SDL_ShowCursor(SDL_DISABLE);

    const BuTheme *th = bu_theme_get_active();
    (void)bu_font_reload(th);
    bi_splash_arm_ready();
    return 0;
}

void bu_gfx_shutdown(void) {
    if (g_win) bi_splash_wait();
    bu_theme_invalidate_asset_textures();
    bu_tex_flush_deferred();
    clear_round_caches();
    bu_font_internal_shutdown();
    if (g_ren) {
        frost_free_targets();
        g_frost_enabled = 0;
        SDL_DestroyRenderer(g_ren);
        g_ren = NULL;
    }
    if (g_win) {
        SDL_DestroyWindow(g_win);
        g_win = NULL;
    }
    TTF_Quit();
    SDL_Quit();
}

SDL_Window   *bu_gfx_window(void)   { return g_win; }
SDL_Renderer *bu_gfx_renderer(void) { return g_ren; }

void bu_gfx_clear(BuColor col) {
    g_dim_drawn_this_frame = 0;
    if (!g_ren) return;
    /* Every frame starts from the library's blend state, so a stray NONE can't leak across frames */
    if (g_frame_tex) SDL_SetRenderTarget(g_ren, g_frame_tex);
    SDL_SetRenderDrawBlendMode(g_ren, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(g_ren, col.r, col.g, col.b, col.a);
    SDL_RenderClear(g_ren);
}

void bu_gfx_skip_dim_overlay(void) { g_dim_drawn_this_frame = 1; }

void bu_gfx_draw_dim_overlay_once(void) {
    if (g_dim_drawn_this_frame || !g_ren) return;
    if (bp_dim_is_active()) {
        int a = bp_dim_overlay_alpha();
        if (a > 0) {
            SDL_SetRenderDrawBlendMode(g_ren, SDL_BLENDMODE_BLEND);
            SDL_SetRenderDrawColor(g_ren, 0, 0, 0, (Uint8)a);
            SDL_Rect r = { 0, 0, BU_SCREEN_W, BU_SCREEN_H };
            SDL_RenderFillRect(g_ren, &r);
        }
        g_dim_drawn_this_frame = 1;
    }
}

void bu_gfx_present(void) {
    if (!g_ren) return;
    if (g_frame_tex && SDL_GetRenderTarget(g_ren) == g_frame_tex) {
        SDL_SetRenderTarget(g_ren, NULL);
        SDL_RenderCopy(g_ren, g_frame_tex, NULL, NULL);
    }
    bu_gfx_draw_dim_overlay_once();
    SDL_RenderPresent(g_ren);
    bi_splash_frame_done();
    g_dim_drawn_this_frame = 0;
    g_frame_no++;
}

/* =========================================================================
 * Frosted-glass modal backdrop
 * ========================================================================= */

/* Frames are drawn into g_frame_tex and copied to the screen at present. When a modal opens, the
 * frame so far is halved three times on the GPU (each bilinear 2:1 step is an exact 2x2 average),
 * only the 128x96 result (48 KB) is read back and box-blurred on the CPU, and the bilinear upscale
 * of that tiny texture supplies the remaining softness. Every later frame costs one textured quad.
 * (Reading the full 1024x768 frame back instead took ~75 ms on the A133P.) */
static void frost_blur_pass(uint8_t *img, uint8_t *tmp, int w, int h, int r) {
    const int win = 2 * r + 1;
    for (int y = 0; y < h; y++) {
        const uint8_t *row = img + (size_t)y * w * 4;
        uint8_t *out = tmp + (size_t)y * w * 4;
        for (int c = 0; c < 3; c++) {
            int sum = 0;
            for (int k = -r; k <= r; k++) {
                int xx = k < 0 ? 0 : (k >= w ? w - 1 : k);
                sum += row[xx * 4 + c];
            }
            for (int x = 0; x < w; x++) {
                out[x * 4 + c] = (uint8_t)(sum / win);
                int xa = x + r + 1, xr = x - r;
                if (xa >= w) xa = w - 1;
                if (xr < 0) xr = 0;
                sum += row[xa * 4 + c] - row[xr * 4 + c];
            }
        }
    }
    for (int x = 0; x < w; x++) {
        for (int c = 0; c < 3; c++) {
            int sum = 0;
            for (int k = -r; k <= r; k++) {
                int yy = k < 0 ? 0 : (k >= h ? h - 1 : k);
                sum += tmp[((size_t)yy * w + x) * 4 + c];
            }
            for (int y = 0; y < h; y++) {
                img[((size_t)y * w + x) * 4 + c] = (uint8_t)(sum / win);
                int ya = y + r + 1, yr = y - r;
                if (ya >= h) ya = h - 1;
                if (yr < 0) yr = 0;
                sum += tmp[((size_t)ya * w + x) * 4 + c] - tmp[((size_t)yr * w + x) * 4 + c];
            }
        }
    }
}

static int frost_capture(void) {
    if (!g_frame_tex || SDL_GetRenderTarget(g_ren) != g_frame_tex) return -1;

    static uint8_t small[FROST_W * FROST_H * 4];
    static uint8_t tmp[FROST_W * FROST_H * 4];
    SDL_Texture *src = g_frame_tex;
    int rc = 0;
    for (int i = 0; i < FROST_DS_STEPS && rc == 0; i++) {
        rc |= SDL_SetRenderTarget(g_ren, g_frost_ds[i]);
        rc |= SDL_RenderCopy(g_ren, src, NULL, NULL);
        src = g_frost_ds[i];
    }
    if (rc == 0) rc = SDL_RenderReadPixels(g_ren, NULL, SDL_PIXELFORMAT_ABGR8888, small, FROST_W * 4);
    SDL_SetRenderTarget(g_ren, g_frame_tex); /* Resume the frame being drawn */
    if (rc != 0) return -1;
    for (int i = 0; i < FROST_W * FROST_H; i++) small[i * 4 + 3] = 255;

    for (int pass = 0; pass < 3; pass++) frost_blur_pass(small, tmp, FROST_W, FROST_H, 2);

    if (!g_frost_tex) {
        g_frost_tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC,
                                        FROST_W, FROST_H);
        if (!g_frost_tex) return -1;
        SDL_SetTextureBlendMode(g_frost_tex, SDL_BLENDMODE_BLEND);
    }
    return SDL_UpdateTexture(g_frost_tex, NULL, small, FROST_W * 4) == 0 ? 0 : -1;
}

static void frost_free_targets(void) {
    if (g_frame_tex) {
        SDL_SetRenderTarget(g_ren, NULL);
        SDL_DestroyTexture(g_frame_tex);
        g_frame_tex = NULL;
    }
    for (int i = 0; i < FROST_DS_STEPS; i++) {
        if (g_frost_ds[i]) SDL_DestroyTexture(g_frost_ds[i]);
        g_frost_ds[i] = NULL;
    }
}

void bu_gfx_set_frosted_modals(int on) {
    g_frost_enabled = 0;
    if (!on) {
        if (g_ren) frost_free_targets();
        return;
    }
    if (!g_ren) return;
    SDL_RendererInfo info;
    if (SDL_GetRendererInfo(g_ren, &info) != 0 || !(info.flags & SDL_RENDERER_TARGETTEXTURE)) return;
    if (!g_frame_tex) {
        /* Scale quality "1" (set at init) makes the 2:1 steps average 2x2 texels */
        g_frame_tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET,
                                        BU_SCREEN_W, BU_SCREEN_H);
        for (int i = 0; i < FROST_DS_STEPS; i++) {
            g_frost_ds[i] = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET,
                                              BU_SCREEN_W >> (i + 1), BU_SCREEN_H >> (i + 1));
        }
        int ok = g_frame_tex != NULL;
        for (int i = 0; i < FROST_DS_STEPS; i++) ok = ok && g_frost_ds[i];
        if (!ok) {
            frost_free_targets();
            return;
        }
        SDL_SetTextureBlendMode(g_frame_tex, SDL_BLENDMODE_NONE);
        for (int i = 0; i < FROST_DS_STEPS; i++) SDL_SetTextureBlendMode(g_frost_ds[i], SDL_BLENDMODE_NONE);

        /* Warm-up: the first FBO pass + readback costs ~100 ms extra on this GPU driver; pay it at
         * startup instead of on the first popup. Nothing here reaches the screen. */
        SDL_SetRenderTarget(g_ren, g_frame_tex);
        SDL_SetRenderDrawColor(g_ren, 0, 0, 0, 255);
        SDL_RenderClear(g_ren);
        if (frost_capture() != 0) g_frost_broken = 1;
        SDL_SetRenderTarget(g_ren, NULL);
    }
    g_frost_enabled = 1;
}

int bu_draw_frosted_backdrop(float alpha_mul) {
    if (!g_frost_enabled || g_frost_broken || !g_ren) return 0;
    if (g_frost_frame == g_frame_no) return 0; /* Nested modal in this frame: its parent owns the blur */
    if (!g_frost_tex || g_frost_frame + 1u != g_frame_no) {
        /* Not drawn last frame = a modal just opened: snapshot the page underneath */
        if (frost_capture() != 0) {
            fprintf(stderr, "[frost] capture failed, using plain scrim: %s\n", SDL_GetError());
            g_frost_broken = 1;
            return 0;
        }
    }
    g_frost_frame = g_frame_no;
    if (alpha_mul < 0.0f) alpha_mul = 0.0f;
    if (alpha_mul > 1.0f) alpha_mul = 1.0f;
    SDL_SetTextureAlphaMod(g_frost_tex, (Uint8)(alpha_mul * 255.0f + 0.5f));
    SDL_RenderCopy(g_ren, g_frost_tex, NULL, NULL);
    return 1;
}

void bu_screen_off(void) {
    if (g_ren) {
        if (g_frame_tex) SDL_SetRenderTarget(g_ren, NULL);
        SDL_SetRenderDrawColor(g_ren, 0, 0, 0, 255);
        SDL_RenderClear(g_ren);
        SDL_RenderPresent(g_ren);
    }
    bp_screen_off(NULL);
}

static void pump_sdl_events(BpInputEvent *out_ev, int max_ev, int *cnt) {
    SDL_Event sev;
    while (SDL_PollEvent(&sev)) {
        if (sev.type == SDL_QUIT && out_ev && *cnt < max_ev) {
            out_ev[*cnt].kind = BP_EV_QUIT;
            out_ev[*cnt].btn = BP_BTN_COUNT;
            out_ev[*cnt].value = 1;
            (*cnt)++;
        } else if ((sev.type == SDL_KEYDOWN || sev.type == SDL_KEYUP) && out_ev && *cnt < max_ev) {
            if (sev.type == SDL_KEYDOWN && sev.key.repeat) continue;
            int down = (sev.type == SDL_KEYDOWN);
            BpInputEvent ev = { BP_EV_NONE, BP_BTN_COUNT, down ? 1 : 0 };
            switch (sev.key.keysym.sym) {
            case SDLK_UP:     ev.kind = down ? BP_EV_DIR_PRESS : BP_EV_DIR_RELEASE; ev.btn = BP_BTN_UP; break;
            case SDLK_DOWN:   ev.kind = down ? BP_EV_DIR_PRESS : BP_EV_DIR_RELEASE; ev.btn = BP_BTN_DOWN; break;
            case SDLK_LEFT:   ev.kind = down ? BP_EV_DIR_PRESS : BP_EV_DIR_RELEASE; ev.btn = BP_BTN_LEFT; break;
            case SDLK_RIGHT:  ev.kind = down ? BP_EV_DIR_PRESS : BP_EV_DIR_RELEASE; ev.btn = BP_BTN_RIGHT; break;
            case SDLK_RETURN: if (down) { ev.kind = BP_EV_PRESS; ev.btn = BP_BTN_A; } break;
            case SDLK_BACKSPACE: if (down) { ev.kind = BP_EV_PRESS; ev.btn = BP_BTN_B; } break;
            case SDLK_ESCAPE: if (down) { ev.kind = BP_EV_PRESS; ev.btn = BP_BTN_MENU; } break;
            default: break;
            }
            if (ev.kind != BP_EV_NONE) out_ev[(*cnt)++] = ev;
        }
    }
}

int bu_loop_wait(int timeout_ms, BpInputEvent *out_ev, int max_ev, int *out_dirty) {
    bu_tex_flush_deferred();
    if (bu_theme_reload_if_changed()) {
        (void)bu_font_reload(bu_theme_get_active());
        if (out_dirty) *out_dirty = 1;
    }

    if (timeout_ms < 1) timeout_ms = 16;
    /* Buttons, FN/F1/F2 and the power key all wake poll() below, so long idle waits stay responsive */
    if (timeout_ms > 1000) timeout_ms = 1000;

    int cnt = 0;
    pump_sdl_events(out_ev, max_ev, &cnt);

    if (out_ev && cnt < max_ev) {
        cnt += bp_js0_poll_fg(out_ev + cnt, max_ev - cnt);
    }

    if (cnt == 0) {
        (void)bp_input_wait_timeout(timeout_ms);
        pump_sdl_events(out_ev, max_ev, &cnt);
        if (out_ev && cnt < max_ev) {
            cnt += bp_js0_poll_fg(out_ev + cnt, max_ev - cnt);
        }
    }

    /* brick_idle dims from another process; a still page would otherwise not show it until the
     * clock in the top bar next changed, up to a minute later */
    static int s_dim_seen = 0;
    int dim = bp_dim_is_active();
    if (dim != s_dim_seen) {
        s_dim_seen = dim;
        if (out_dirty) *out_dirty = 1;
    }
    if (cnt > 0 && out_dirty) *out_dirty = 1;
    return cnt;
}

/* =========================================================================
 * Drawing Primitives
 * ========================================================================= */

static SDL_Texture *get_round_fill_tex(void) {
    if (g_round_fill_tex || !g_ren) return g_round_fill_tex;
    const int sz = R_FILL_RAD * 2;
    uint8_t *px = malloc((size_t)sz * (size_t)sz * 4);
    if (!px) return NULL;
    float r = (float)R_FILL_RAD;
    for (int y = 0; y < sz; y++) {
        float dy = (float)y + 0.5f - r;
        for (int x = 0; x < sz; x++) {
            float dx = (float)x + 0.5f - r;
            float d = sqrtf(dx * dx + dy * dy) - (r - 0.5f);
            float a = (d <= -0.5f) ? 1.0f : (d >= 0.5f) ? 0.0f : (0.5f - d);
            uint8_t *o = px + ((size_t)y * (size_t)sz + (size_t)x) * 4;
            o[0] = 255; o[1] = 255; o[2] = 255;
            o[3] = (uint8_t)(a * 255.0f + 0.5f);
        }
    }
    g_round_fill_tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, sz, sz);
    if (g_round_fill_tex) {
        SDL_UpdateTexture(g_round_fill_tex, NULL, px, sz * 4);
        SDL_SetTextureBlendMode(g_round_fill_tex, SDL_BLENDMODE_BLEND);
    }
    free(px);
    return g_round_fill_tex;
}

static SDL_Texture *get_round_outline_tex(int r, int t) {
    if (!g_ren || r <= 0 || t <= 0) return NULL;
    for (int i = 0; i < R_OUTLINE_CACHE; i++) {
        if (g_round_outlines[i].tex && g_round_outlines[i].r == r && g_round_outlines[i].t == t) {
            return g_round_outlines[i].tex;
        }
    }
    int sz = r * 2;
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
    SDL_Texture *tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, sz, sz);
    if (tex) {
        SDL_UpdateTexture(tex, NULL, px, sz * 4);
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        RoundOutlineSlot *slot = &g_round_outlines[g_round_outline_next];
        g_round_outline_next = (g_round_outline_next + 1) % R_OUTLINE_CACHE;
        if (slot->tex) SDL_DestroyTexture(slot->tex);
        slot->r = r; slot->t = t; slot->tex = tex;
    }
    free(px);
    return tex;
}

void bu_fill_rect(int x, int y, int w, int h, BuColor col) {
    if (!g_ren || w <= 0 || h <= 0 || col.a == 0) return;
    SDL_SetRenderDrawColor(g_ren, col.r, col.g, col.b, col.a);
    SDL_Rect rc = { x, y, w, h };
    SDL_RenderFillRect(g_ren, &rc);
}

void bu_draw_rect_outline(int x, int y, int w, int h, int thickness, BuColor col) {
    if (!g_ren || w <= 0 || h <= 0 || thickness <= 0 || col.a == 0) return;
    if (thickness * 2 > w) thickness = w / 2;
    if (thickness * 2 > h) thickness = h / 2;
    SDL_SetRenderDrawColor(g_ren, col.r, col.g, col.b, col.a);
    SDL_Rect r[4] = {
        { x, y, w, thickness },
        { x, y + h - thickness, w, thickness },
        { x, y + thickness, thickness, h - 2 * thickness },
        { x + w - thickness, y + thickness, thickness, h - 2 * thickness }
    };
    SDL_RenderFillRects(g_ren, r, 4);
}

void bu_fill_round_rect(int x, int y, int w, int h, int r, BuColor col) {
    if (!g_ren || w <= 0 || h <= 0 || col.a == 0) return;
    if (r <= 0) { bu_fill_rect(x, y, w, h, col); return; }
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (r <= 0) { bu_fill_rect(x, y, w, h, col); return; }

    SDL_Texture *tex = get_round_fill_tex();
    if (!tex) { bu_fill_rect(x, y, w, h, col); return; }

    SDL_SetRenderDrawColor(g_ren, col.r, col.g, col.b, col.a);
    SDL_Rect body[3] = {
        { x + r, y, w - 2 * r, h },
        { x, y + r, r, h - 2 * r },
        { x + w - r, y + r, r, h - 2 * r }
    };
    SDL_RenderFillRects(g_ren, body, 3);

    SDL_SetTextureColorMod(tex, col.r, col.g, col.b);
    SDL_SetTextureAlphaMod(tex, col.a);
    const int k = R_FILL_RAD;
    SDL_Rect src[4] = { {0, 0, k, k}, {k, 0, k, k}, {0, k, k, k}, {k, k, k, k} };
    SDL_Rect dst[4] = {
        { x, y, r, r }, { x + w - r, y, r, r },
        { x, y + h - r, r, r }, { x + w - r, y + h - r, r, r }
    };
    for (int i = 0; i < 4; i++) SDL_RenderCopy(g_ren, tex, &src[i], &dst[i]);
}

void bu_draw_round_outline(int x, int y, int w, int h, int r, int thickness, BuColor col) {
    if (!g_ren || w <= 0 || h <= 0 || thickness <= 0 || col.a == 0) return;
    if (r <= 0) { bu_draw_rect_outline(x, y, w, h, thickness, col); return; }
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (thickness > r) thickness = r;

    SDL_Texture *tex = get_round_outline_tex(r, thickness);
    if (!tex) { bu_draw_rect_outline(x, y, w, h, thickness, col); return; }

    SDL_SetRenderDrawColor(g_ren, col.r, col.g, col.b, col.a);
    SDL_Rect edges[4] = {
        { x + r, y, w - 2 * r, thickness },
        { x + r, y + h - thickness, w - 2 * r, thickness },
        { x, y + r, thickness, h - 2 * r },
        { x + w - thickness, y + r, thickness, h - 2 * r }
    };
    SDL_RenderFillRects(g_ren, edges, 4);

    SDL_SetTextureColorMod(tex, col.r, col.g, col.b);
    SDL_SetTextureAlphaMod(tex, col.a);
    SDL_Rect src[4] = { {0, 0, r, r}, {r, 0, r, r}, {0, r, r, r}, {r, r, r, r} };
    SDL_Rect dst[4] = {
        { x, y, r, r }, { x + w - r, y, r, r },
        { x, y + h - r, r, r }, { x + w - r, y + h - r, r, r }
    };
    for (int i = 0; i < 4; i++) SDL_RenderCopy(g_ren, tex, &src[i], &dst[i]);
}

static SDL_Texture *get_disc_tex(void) {
    if (g_disc_tex || !g_ren) return g_disc_tex;
    const int sz = DISC_TEX_RAD * 2;
    uint8_t *px = malloc((size_t)sz * (size_t)sz * 4);
    if (!px) return NULL;
    float r = (float)DISC_TEX_RAD;
    for (int y = 0; y < sz; y++) {
        float dy = (float)y + 0.5f - r;
        for (int x = 0; x < sz; x++) {
            float dx = (float)x + 0.5f - r;
            float d = sqrtf(dx * dx + dy * dy) - (r - 1.0f);
            float a = (d <= -1.0f) ? 1.0f : (d >= 1.0f) ? 0.0f : (1.0f - d) * 0.5f;
            uint8_t *o = px + ((size_t)y * (size_t)sz + (size_t)x) * 4;
            o[0] = 255; o[1] = 255; o[2] = 255;
            o[3] = (uint8_t)(a * 255.0f + 0.5f);
        }
    }
    g_disc_tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, sz, sz);
    if (g_disc_tex) {
        SDL_UpdateTexture(g_disc_tex, NULL, px, sz * 4);
        SDL_SetTextureBlendMode(g_disc_tex, SDL_BLENDMODE_BLEND);
    }
    free(px);
    return g_disc_tex;
}

void bu_fill_circle(int cx, int cy, int r, BuColor col) {
    if (!g_ren || r <= 0 || col.a == 0) return;
    SDL_Texture *tex = get_disc_tex();
    if (!tex) { bu_fill_round_rect(cx - r, cy - r, r * 2, r * 2, r, col); return; }
    SDL_SetTextureColorMod(tex, col.r, col.g, col.b);
    SDL_SetTextureAlphaMod(tex, col.a);
    SDL_Rect dst = { cx - r, cy - r, r * 2, r * 2 };
    SDL_RenderCopy(g_ren, tex, NULL, &dst);
}

void bu_draw_ring(int cx, int cy, int r, int thickness, BuColor col) {
    if (!g_ren || r <= 0 || thickness <= 0 || col.a == 0) return;
    if (thickness > r) thickness = r;
    SDL_Texture *tex = get_round_outline_tex(r, thickness);
    if (!tex) return;
    SDL_SetTextureColorMod(tex, col.r, col.g, col.b);
    SDL_SetTextureAlphaMod(tex, col.a);
    SDL_Rect dst = { cx - r, cy - r, r * 2, r * 2 };
    SDL_RenderCopy(g_ren, tex, NULL, &dst);
}

void bu_draw_tex_ex(SDL_Texture *tex, int x, int y, int w, int h, float angle_deg, uint8_t alpha) {
    if (!g_ren || !tex || w <= 0 || h <= 0 || alpha == 0) return;
    SDL_SetTextureAlphaMod(tex, alpha);
    SDL_Rect dst = { x, y, w, h };
    if (angle_deg == 0.0f) {
        SDL_RenderCopy(g_ren, tex, NULL, &dst);
    } else {
        SDL_RenderCopyEx(g_ren, tex, NULL, &dst, (double)angle_deg, NULL, SDL_FLIP_NONE);
    }
    SDL_SetTextureAlphaMod(tex, 255);
}

void bu_fill_quad(float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3, BuColor col) {
    if (!g_ren || col.a == 0) return;
#if SDL_VERSION_ATLEAST(2, 0, 18)
    SDL_Vertex v[4];
    float xs[4] = { x0, x1, x2, x3 }, ys[4] = { y0, y1, y2, y3 };
    for (int i = 0; i < 4; i++) {
        v[i].position.x = xs[i];
        v[i].position.y = ys[i];
        v[i].color.r = col.r; v[i].color.g = col.g; v[i].color.b = col.b; v[i].color.a = col.a;
        v[i].tex_coord.x = 0.0f; v[i].tex_coord.y = 0.0f;
    }
    const int idx[6] = { 0, 1, 2, 0, 2, 3 };
    SDL_RenderGeometry(g_ren, NULL, v, 4, idx, 6);
#else
    /* Fallback: axis-aligned bounding fill */
    float mnx = x0, mxx = x0, mny = y0, mxy = y0;
    float xs[3] = { x1, x2, x3 }, ys[3] = { y1, y2, y3 };
    for (int i = 0; i < 3; i++) {
        if (xs[i] < mnx) mnx = xs[i];
        if (xs[i] > mxx) mxx = xs[i];
        if (ys[i] < mny) mny = ys[i];
        if (ys[i] > mxy) mxy = ys[i];
    }
    bu_fill_rect((int)mnx, (int)mny, (int)(mxx - mnx), (int)(mxy - mny), col);
#endif
}

void bu_draw_progress_bar(int x, int y, int w, int h, float ratio, BuColor track, BuColor fill) {
    if (w <= 0 || h <= 0) return;
    if (ratio < 0.0f) ratio = 0.0f;
    if (ratio > 1.0f) ratio = 1.0f;
    int r = h / 2;
    bu_fill_round_rect(x, y, w, h, r, track);
    int fw = (int)((float)w * ratio + 0.5f);
    if (fw > 0) {
        if (fw < h && w >= h) fw = h;
        bu_fill_round_rect(x, y, fw, h, r, fill);
    }
}

void bu_draw_pill(int x, int y, int w, int h, BuColor bg, BuColor border,
                  BuFontSlot font, const char *text, BuColor text_col) {
    int fh = bu_font_height(font);
    int min_h = fh + 6;
    if (h < min_h) h = min_h;
    int r = h / 2;
    bu_fill_round_rect(x, y, w, h, r, bg);
    if (border.a > 0) bu_draw_round_outline(x, y, w, h, r, 1, border);
    if (text && text[0]) {
        bu_draw_text_vcenter(font, text, x + 8, y, h, w - 16, BU_ALIGN_CENTER, text_col);
    }
}

void bu_draw_nine_slice(SDL_Texture *tex, int x, int y, int w, int h,
                        const BuNineSlice *slice, uint8_t alpha) {
    if (!g_ren || !tex || w <= 0 || h <= 0) return;
    int tw = 0, th = 0;
    if (SDL_QueryTexture(tex, NULL, NULL, &tw, &th) != 0 || tw <= 0 || th <= 0) return;

    SDL_SetTextureAlphaMod(tex, alpha);
    if (!slice || (slice->left <= 0 && slice->top <= 0 && slice->right <= 0 && slice->bottom <= 0)) {
        SDL_Rect dst = { x, y, w, h };
        SDL_RenderCopy(g_ren, tex, NULL, &dst);
        return;
    }

    int sl = slice->left, st = slice->top, sr = slice->right, sb = slice->bottom;
    if (sl + sr > tw) { sl = tw / 2; sr = tw - sl; }
    if (st + sb > th) { st = th / 2; sb = th - st; }
    int dl = (sl * 2 > w) ? w / 2 : sl;
    int dr = (sr * 2 > w) ? w / 2 : sr;
    int dt = (st * 2 > h) ? h / 2 : st;
    int db = (sb * 2 > h) ? h / 2 : sb;

    int sx[3] = { 0, sl, tw - sr };
    int sw[3] = { sl, tw - sl - sr, sr };
    int sy[3] = { 0, st, th - sb };
    int sh[3] = { st, th - st - sb, sb };

    int dx[3] = { x, x + dl, x + w - dr };
    int dw[3] = { dl, w - dl - dr, dr };
    int dy[3] = { y, y + dt, y + h - db };
    int dh[3] = { dt, h - dt - db, db };

    for (int r = 0; r < 3; r++) {
        if (sh[r] <= 0 || dh[r] <= 0) continue;
        for (int c = 0; c < 3; c++) {
            if (sw[c] <= 0 || dw[c] <= 0) continue;
            SDL_Rect src_r = { sx[c], sy[r], sw[c], sh[r] };
            SDL_Rect dst_r = { dx[c], dy[r], dw[c], dh[r] };
            SDL_RenderCopy(g_ren, tex, &src_r, &dst_r);
        }
    }
}

/* =========================================================================
 * CPU-Only Image Decoding (capped at MAX_IMG_DIM to protect 1 GB RAM)
 * ========================================================================= */

uint8_t *bu_decode_image_rgba(const uint8_t *buf, size_t len, int target_size, int round_r,
                               int *out_w, int *out_h, BuColor *out_accent) {
    if (!buf || len == 0 || len > 16 * 1024 * 1024) return NULL;
    int iw = 0, ih = 0, ic = 0;
    if (!stbi_info_from_memory(buf, (int)len, &iw, &ih, &ic)) return NULL;
    if (iw <= 0 || ih <= 0 || iw > MAX_IMG_DIM || ih > MAX_IMG_DIM) return NULL;

    uint8_t *raw = stbi_load_from_memory(buf, (int)len, &iw, &ih, &ic, 4);
    if (!raw) return NULL;

    if (out_accent) {
        uint64_t sr = 0, sg = 0, sb = 0, cnt = 0;
        for (int y = 0; y < ih; y += 4) {
            for (int x = 0; x < iw; x += 4) {
                const uint8_t *p = raw + ((size_t)y * (size_t)iw + (size_t)x) * 4;
                sr += p[0]; sg += p[1]; sb += p[2]; cnt++;
            }
        }
        if (cnt > 0) {
            out_accent->r = (uint8_t)(sr / cnt);
            out_accent->g = (uint8_t)(sg / cnt);
            out_accent->b = (uint8_t)(sb / cnt);
            out_accent->a = 255;
        }
    }

    if (target_size <= 0) {
        if (out_w) *out_w = iw;
        if (out_h) *out_h = ih;
        return raw;
    }

    uint8_t *dst = malloc((size_t)target_size * (size_t)target_size * 4);
    if (!dst) { stbi_image_free(raw); return NULL; }

    for (int y = 0; y < target_size; y++) {
        int sy = (y * ih) / target_size;
        for (int x = 0; x < target_size; x++) {
            int sx = (x * iw) / target_size;
            const uint8_t *sp = raw + ((size_t)sy * (size_t)iw + (size_t)sx) * 4;
            uint8_t *dp = dst + ((size_t)y * (size_t)target_size + (size_t)x) * 4;
            dp[0] = sp[0]; dp[1] = sp[1]; dp[2] = sp[2]; dp[3] = sp[3];
            if (round_r > 0) {
                int cx = (x < round_r) ? (round_r - 1 - x) : ((x >= target_size - round_r) ? (x - (target_size - round_r)) : -1);
                int cy = (y < round_r) ? (round_r - 1 - y) : ((y >= target_size - round_r) ? (y - (target_size - round_r)) : -1);
                if (cx >= 0 && cy >= 0 && (cx * cx + cy * cy > round_r * round_r)) {
                    dp[3] = 0;
                }
            }
        }
    }
    stbi_image_free(raw);
    if (out_w) *out_w = target_size;
    if (out_h) *out_h = target_size;
    return dst;
}

SDL_Texture *bu_tex_from_rgba(const uint8_t *rgba, int w, int h) {
    if (!g_ren || !rgba || w <= 0 || h <= 0) return NULL;
    SDL_Texture *t = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
    if (t) {
        SDL_UpdateTexture(t, NULL, rgba, w * 4);
        SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    }
    return t;
}
