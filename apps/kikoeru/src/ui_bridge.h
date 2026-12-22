#ifndef UI_BRIDGE_H
#define UI_BRIDGE_H

#include "brick_ui.h"
#include <SDL.h>
#include <stddef.h>
#include <stdint.h>

#define WIN_W 1024
#define WIN_H 768

enum {
    F_XL = 0,
    F_L,
    F_M,
    F_S,
    F_XS,
    F_COUNT
};

enum {
    ALIGN_LEFT = 0,
    ALIGN_CENTER = 1,
    ALIGN_RIGHT = 2
};

#define TR(zh, en) bu_tr((zh), (en))

typedef struct {
    SDL_Color bg;
    SDL_Color bg_alt;
    SDL_Color bar;
    SDL_Color card;
    SDL_Color card_sel;
    SDL_Color card_border;
    SDL_Color focus_ring;
    SDL_Color accent;
    SDL_Color accent2;
    SDL_Color text;
    SDL_Color text_dim;
    SDL_Color text_muted;
    SDL_Color pill_bg;
    SDL_Color modal_bg;
    SDL_Color modal_scrim;
    SDL_Color ok;
    SDL_Color warn;
    SDL_Color err;
    SDL_Color prog_track;
    SDL_Color vu_low;
    SDL_Color vu_peak;
    int       panel_radius;
    int       card_radius;
    int       is_light;
} KikoeruStyle;

int           ui_init(void);
void          ui_shutdown(void);
void          ui_final_shutdown(void);
int           ui_is_inited(void);
SDL_Renderer *ui_renderer(void);
void          ui_clear(SDL_Color bg);
void          ui_present(void);

/* A10 System Theme & i18n integration */
void          ui_get_style(KikoeruStyle *out);
int           ui_theme_poll(uint32_t now_ms, int force);
/* Palette options: 0 = follow the desktop, 1.. = global palettes (themes/palettes/<id>.json) */
int           ui_palette_count(void);
const char   *ui_palette_name(int idx);
int           ui_palette_get(void);
void          ui_palette_set(int idx);
const char   *ui_pal_ovr_id(void);
void          ui_pal_ovr_set_id(const char *id);

/* Layout skins shared with the desktop and Sonata */
enum {
    UI_SKIN_CLASSIC = 0,
    UI_SKIN_TURNTABLE,
    UI_SKIN_CD,
    UI_SKIN_CASSETTE,
    UI_SKIN_MAGAZINE,
    UI_SKIN_PETAL,
    UI_SKIN_COUNT
};
const BuTheme *ui_theme(void);          /* desktop theme with the palette override applied */
int           ui_skin(void);               /* resolved: override, else the desktop skin */
const char   *ui_skin_name(int sk);
int           ui_skin_opt_count(void);     /* 0 = follow desktop, 1 = classic, 2.. = skins */
const char   *ui_skin_opt_name(int idx);
int           ui_skin_opt_get(void);
void          ui_skin_opt_set(int idx);
const char   *ui_skin_ovr_id(void);
void          ui_skin_ovr_set_id(const char *id);
int           ui_lang_is_zh(void);
void          ui_lang_set(int is_zh);

int           ui_font_height(int font_idx);
int           ui_text_width(int font_idx, const char *s);
int           ui_draw_text(int font_idx, const char *s, int x, int y, int maxw, int align, SDL_Color col);
int           ui_draw_text_marquee(int font_idx, const char *s, int x, int y, int maxw, SDL_Color col, Uint32 elapsed_ms);
int           ui_draw_text_wrap_align(int font_idx, const char *s, int x, int y, int maxw, int maxh, int align, SDL_Color col);
int           ui_draw_text_wrap(int font_idx, const char *s, int x, int y, int maxw, int maxh, SDL_Color col);
int           ui_measure_text_wrap(int font_idx, const char *s, int maxw, int maxh, SDL_Color col);

void          ui_fill(int x, int y, int w, int h, SDL_Color col);
void          ui_fill_round(int x, int y, int w, int h, int r, SDL_Color col);
void          ui_rect_outline(int x, int y, int w, int h, int thickness, SDL_Color col);
void          ui_round_outline(int x, int y, int w, int h, int r, int thickness, SDL_Color col);
void          ui_draw_cover_glow(int x, int y, int sz, int r, int spread, SDL_Color accent,
                                 float vu_l, float vu_r, float intensity);
void          ui_draw_cover_rim(int x, int y, int sz, int r, SDL_Color accent,
                                float vu_l, float vu_r, float intensity);
void          ui_draw_placeholder(int x, int y, int sz, int big);

uint8_t      *ui_decode_image_rgba(const uint8_t *buf, size_t len, int target_size, int round_r,
                                    int *out_w, int *out_h, SDL_Color *out_accent);
/* Keeps the source aspect ratio: scales to fit inside max_w x max_h, never crops */
uint8_t      *ui_decode_image_fit(const uint8_t *buf, size_t len, int max_w, int max_h,
                                  int *out_w, int *out_h, SDL_Color *out_accent);
uint8_t      *ui_make_blur_rgba(const uint8_t *rgba, int w, int h, int out_sz);
SDL_Texture  *ui_tex_from_rgba(const uint8_t *rgba, int w, int h);

/* Draws the texture region (u0,v0)-(u1,v1) into a rounded rect, clipping the corners
 * geometrically so it works over any background. col modulates colour and alpha. */
void          ui_draw_tex_round(SDL_Texture *t, float u0, float v0, float u1, float v1,
                                int x, int y, int w, int h, int r, SDL_Color col);
/* Circular cut of a texture (uv centre uc,vc and radii ru,rv), rotated by deg: disc labels */
void          ui_draw_tex_disc(SDL_Texture *t, float uc, float vc, float ru, float rv,
                               float cx, float cy, float r, float deg, SDL_Color col);
/* Wrapped text clamped to lines lines; the last line ends in "..." when text is left over */
int           ui_draw_text_clamp(int font_idx, const char *s, int x, int y, int maxw, int lines, int align, SDL_Color col);
/* Thick polyline (xy pairs) in one draw call */
void          ui_polyline(const float *xy, int n, float w, SDL_Color c);
void          ui_segments(const float *seg, int n, float w, SDL_Color c);
int           ui_text_prewarm(int font_idx, const char *s, int maxw, int lines);
/* Filled convex quad / thick line, used by the skinned layouts */
void          ui_quad(float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3, SDL_Color c);
void          ui_line(float x0, float y0, float x1, float y1, float w, SDL_Color c);

#endif
