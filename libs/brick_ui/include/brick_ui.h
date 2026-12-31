#ifndef BRICK_UI_H
#define BRICK_UI_H

/*
 * libbrick_ui — Unified SDL2 UI, Text Cache, Widgets & Extensible 3-Layer Skin Engine
 *
 * Design invariants:
 * - Screen is fixed at 1024x768 (no touch, no mouse: SDL_NOMOUSE=1).
 * - NEVER initializes SDL_INIT_JOYSTICK or SDL_INIT_AUDIO (desktop/UI stays strictly silent).
 * - Worker threads must NEVER call SDL_DestroyTexture(); use bu_tex_defer_destroy().
 * - Define BRICK_UI_NO_SDL before including to use the pure-C skin/layout/easing/LED engine
 *   in headless daemons or host-side unit tests without SDL2 headers.
 * - 3-Layer Skin & Theme Template Engine:
 *     Layer 1: Core Tokens (palette, typography, global/home/settings/player metrics, assets)
 *     Layer 2: Universal Per-Screen Element Placement (screens.<scr>.<elem> + dotted custom props)
 *     Layer 3: Declarative Animations (easing/effects), Popup Styles & 14-LED Choreography
 *   Supports `skin.json` with `extends` inheritance (depth <= 4) and `skin.ini` fallback.
 */

#include <stddef.h>
#include <stdint.h>

#ifndef BRICK_UI_NO_SDL
#include <SDL.h>
#endif

#include "brick_platform.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BU_SCREEN_W           1024
#define BU_SCREEN_H           768
#define BU_MIN_FONT_PX        20
#define BU_TEXT_CACHE_SLOTS   256
#define BU_MAX_SKINS          32
#define BU_MAX_MENU_ITEMS     48
#define BU_PATH_MAX           256
#define BU_SKIN_SCHEMA_VER    1
#define BU_MAX_ELEM_OVERRIDES 128
#define BU_MAX_CUSTOM_PROPS   128
#define BU_SKIN_EXTENDS_DEPTH 4

/* =========================================================================
 * 1. Core Color, Typography, Nine-Slice & Asset Tokens
 * ========================================================================= */

typedef struct {
    uint8_t r, g, b, a;
} BuColor;

typedef enum {
    BU_COL_BG = 0,          /* Root window / desktop background */
    BU_COL_BG_ALT,          /* Secondary / recessed panel background */
    BU_COL_BAR,             /* Top bar & bottom bar background */
    BU_COL_CARD,            /* Unselected card / list row fill */
    BU_COL_CARD_SEL,        /* Selected card / active row fill */
    BU_COL_CARD_BORDER,     /* Subtle card / container border */
    BU_COL_FOCUS_RING,      /* Active gamepad selection outline */
    BU_COL_ACCENT,          /* Primary Hi-Fi accent (progress, active tab) */
    BU_COL_ACCENT_2,        /* Secondary accent (badges, codec tag) */
    BU_COL_TEXT,            /* Primary readable text */
    BU_COL_TEXT_SUB,        /* Secondary metadata text */
    BU_COL_TEXT_MUTED,      /* Disabled / subtle hints */
    BU_COL_PILL_BG,         /* Status capsule background */
    BU_COL_MODAL_BG,        /* Modal / popup panel background */
    BU_COL_MODAL_SCRIM,     /* Dim backdrop behind modals */
    BU_COL_OK,              /* Connected / active / good */
    BU_COL_WARN,            /* Medium battery / thermal / notice */
    BU_COL_DANGER,          /* Error / poweroff / clip */
    BU_COL_PROG_TRACK,      /* Progress bar background track */
    BU_COL_PROG_FILL,       /* Progress bar active fill */
    BU_COL_VU_LOW,          /* VU meter low/mid level */
    BU_COL_VU_PEAK,         /* VU meter peak level */
    BU_COL_COUNT
} BuColorToken;

typedef enum {
    BU_FONT_XS = 0, /* >= 20px: badges, dense metadata */
    BU_FONT_S,      /* >= 22px: list subtext, hints */
    BU_FONT_M,      /* >= 26px: standard list items, body */
    BU_FONT_L,      /* >= 32px: card titles, section headers */
    BU_FONT_XL,     /* >= 40px: hero now-playing / splash */
    BU_FONT_MONO,   /* >= 20px: bitrates, clocks, telemetry */
    BU_FONT_COUNT
} BuFontSlot;

typedef enum {
    BU_ALIGN_LEFT = 0,
    BU_ALIGN_CENTER = 1,
    BU_ALIGN_RIGHT = 2
} BuTextAlign;

typedef struct {
    int left, top, right, bottom;
} BuNineSlice;

typedef enum {
    BU_HOME_CARDS_ROW = 0,  /* Horizontal large media cards + tool dock */
    BU_HOME_GRID_2X2,       /* 2x2 grid cards */
    BU_HOME_DOCK_HERO,      /* Hero active card + compact bottom dock */
    BU_HOME_LIST_MINIMAL,   /* Minimalist pure-text DAP list */
    BU_HOME_TURNTABLE,      /* Left vinyl platter + tonearm, right vertical menu */
    BU_HOME_JEWEL_CD,       /* Jewel case with opening lid + CD, bottom tile row */
    BU_HOME_CASSETTE,       /* Tape deck with insert animation + piano-key row */
    BU_HOME_MAGAZINE,       /* Editorial list + tilted photo print, no spinning */
    BU_HOME_PETAL,          /* 2x2 soft tiles + round spinning cover card + petals */
    BU_HOME_LAYOUT_COUNT
} BuHomeLayout;

typedef enum {
    BU_TOPBAR_PILLS = 0,    /* Title left, status capsules + mono clock right (Default) */
    BU_TOPBAR_ICONS,        /* Big clock + date left, glyph status icons right */
    BU_TOPBAR_ISLAND,       /* Floating centered capsule, widens with now-playing */
    BU_TOPBAR_TEXT,         /* Editorial text line with hairline rule */
    BU_TOPBAR_COUNTER,      /* Tape-counter digit boxes + lamps + segment battery */
    BU_TOPBAR_STYLE_COUNT
} BuTopbarStyle;

typedef enum {
    BU_SETTINGS_TABS_TOP = 0, /* L1/R1 top tabs (Default) */
    BU_SETTINGS_SIDEBAR_LEFT, /* Left category rail + right detail pane */
    BU_SETTINGS_LAYOUT_COUNT
} BuSettingsLayout;

typedef enum {
    BU_PLAYER_SPLIT_COVER = 0, /* Left square art + right track info & spectrum */
    BU_PLAYER_CENTERED_ART,    /* Centered album art + bottom controls */
    BU_PLAYER_MINIMAL_SPEC,    /* Text + technical audio chain spec focus */
    BU_PLAYER_LAYOUT_COUNT
} BuPlayerLayout;

typedef enum {
    BU_BROWSER_LIST = 0,
    BU_BROWSER_GRID,
    BU_BROWSER_MODE_COUNT
} BuBrowserMode;

typedef enum {
    BU_TOAST_TOP = 0,
    BU_TOAST_BOTTOM,
    BU_TOAST_CENTER
} BuToastPos;

typedef enum {
    BU_ASSET_WALLPAPER = 0,
    BU_ASSET_TOPBAR_BG,
    BU_ASSET_BOTTOMBAR_BG,
    BU_ASSET_CARD_BG,
    BU_ASSET_ICON_SONATA,
    BU_ASSET_ICON_KIKOERU,
    BU_ASSET_ICON_JELLYFIN,
    BU_ASSET_ICON_SETTINGS,
    BU_ASSET_ICON_MTP,
    BU_ASSET_ICON_USB,
    BU_ASSET_ICON_BT,
    BU_ASSET_ICON_WIFI,
    BU_ASSET_COUNT
} BuAssetSlot;

typedef struct {
    char id[48];            /* Folder name, e.g. "hifi-dark" */
    char extends_id[48];    /* Optional parent skin id */
    char name[64];          /* Display name */
    char author[48];
    char version[24];
    int  schema_ver;
    char dir_path[BU_PATH_MAX];
    char name_en[64];       /* Optional English display name (falls back to name) */
    int  hidden;            /* 1 = base/root skin, not listed for users */
    int  order;             /* List order (ascending), then id */
    char palette_hint[48];  /* Recommended global palette id */
} BuSkinMeta;

/* Global colour palettes (themes/palettes/<id>.json) override every skin's colours */
#define BU_MAX_PALETTES 24
typedef struct {
    char    id[48];
    char    name[64];
    char    name_en[64];
    int     is_light;
    int     order;
    BuColor swatch[3];      /* bg, card, accent for pickers */
} BuPaletteMeta;

typedef struct {
    char font_primary[BU_PATH_MAX];
    char font_mono[BU_PATH_MAX];
    char font_fallback_dir[BU_PATH_MAX];
    int  size_px[BU_FONT_COUNT]; /* Clamped >= BU_MIN_FONT_PX */
    int  font_scale_pct;         /* 80..130, default 100 */
    int  line_height_pct;        /* 100..160, default 125 */
} BuTypographySpec;

typedef struct {
    int              topbar_h;
    int              bottombar_h;
    int              pad_x;
    int              pad_y;
    int              card_radius;
    int              card_gap;
    int              border_w;
    int              focus_ring_w;
    int              list_row_h;
    int              menu_columns;
    BuToastPos       toast_pos;

    BuHomeLayout     home_layout;
    int              home_card_w;
    int              home_card_h;
    int              home_show_mini_player;
    int              home_mini_player_h;
    int              home_show_wallpaper;
    int              home_wallpaper_dim_alpha;

    BuSettingsLayout settings_layout;
    int              settings_sidebar_w;
    int              settings_tab_h;
    int              settings_row_h;

    BuPlayerLayout   player_layout;
    BuBrowserMode    browser_mode;
    int              player_cover_size;
    int              player_cover_radius;
    int              browser_grid_cols;
    int              osd_alpha_pct;

    BuTopbarStyle    topbar_style;
    int              item_radius;   /* Small rows / keys / pills radius (0 = card_radius) */
    int              icon_radius;   /* App icon tile radius (0 = card_radius) */
} BuLayoutSpec;

/* =========================================================================
 * 2. Layer 2: Universal Per-Screen Element Placement & Custom Properties
 * ========================================================================= */

typedef enum {
    BU_ANCHOR_TL = 0, BU_ANCHOR_TC, BU_ANCHOR_TR,
    BU_ANCHOR_ML,     BU_ANCHOR_MC, BU_ANCHOR_MR,
    BU_ANCHOR_BL,     BU_ANCHOR_BC, BU_ANCHOR_BR
} BuAnchor;

typedef struct {
    int         visible;      /* 1 = draw, 0 = hidden */
    int         z_index;      /* Render order hint */
    BuAnchor    anchor;       /* Reference point inside parent rect */
    int         x;            /* Offset px (or 0.1% unit if x_is_pct) */
    int         y;
    int         w;            /* Size px (or 0.1% unit if w_is_pct; 0 = auto) */
    int         h;
    uint8_t     x_is_pct;     /* 1 = value is 0..1000 permille of parent width */
    uint8_t     y_is_pct;     /* 1 = value is 0..1000 permille of parent height */
    uint8_t     w_is_pct;
    uint8_t     h_is_pct;
    int         pad_x;
    int         pad_y;
    int         radius;
    int         border_w;
    uint8_t     alpha;        /* 0..255 */
    BuTextAlign align;
    BuFontSlot  font;
    uint8_t     has_fg;
    BuColor     fg;
    uint8_t     has_bg;
    BuColor     bg;
    uint8_t     has_border;
    BuColor     border_col;
    float       scale_focus;  /* e.g. 1.03 when focused */
    int         clip_children;
    char        bg_asset[128];
    BuNineSlice bg_slice;
    char        custom_style[48];
} BuElemSpec;

typedef struct {
    char       screen_id[32];
    char       elem_id[48];
    uint32_t   field_mask;    /* Bitmask of fields overridden by skin */
    BuElemSpec spec;
} BuElemEntry;

typedef enum {
    BU_PROP_INT = 0,
    BU_PROP_FLOAT,
    BU_PROP_STR,
    BU_PROP_COLOR
} BuPropKind;

typedef struct {
    char       key[64];       /* Dotted key, e.g. "sonata.lyrics.glow_blur" */
    BuPropKind kind;
    int        i_val;
    float      f_val;
    BuColor    c_val;
    char       s_val[96];
} BuCustomProp;

/* =========================================================================
 * 3. Layer 3: Declarative Animations, Popup Styles & LED Choreography
 * ========================================================================= */

typedef enum {
    BU_EASE_LINEAR = 0,
    BU_EASE_OUT_QUAD,
    BU_EASE_IN_OUT_QUAD,
    BU_EASE_OUT_CUBIC,
    BU_EASE_OUT_EXPO,
    BU_EASE_OUT_BACK,         /* Subtle overshoot bounce */
    BU_EASE_SPRING,           /* Damped spring */
    BU_EASE_STEP,             /* Instant cut (reduced motion) */
    BU_EASE_COUNT
} BuEaseKind;

typedef enum {
    BU_ANIM_NONE = 0,
    BU_ANIM_FADE,
    BU_ANIM_SLIDE_UP,
    BU_ANIM_SLIDE_DOWN,
    BU_ANIM_SLIDE_LEFT,
    BU_ANIM_SLIDE_RIGHT,
    BU_ANIM_SCALE,
    BU_ANIM_ZOOM_FADE,
    BU_ANIM_GLOW_PULSE,
    BU_ANIM_ROTATE,
    BU_ANIM_SHIMMER,
    BU_ANIM_EFFECT_COUNT
} BuAnimEffect;

typedef enum {
    BU_ANIM_SCREEN_TRANSITION = 0,
    BU_ANIM_FOCUS_MOVE,
    BU_ANIM_CARD_SELECT,
    BU_ANIM_POPUP_OPEN,
    BU_ANIM_POPUP_CLOSE,
    BU_ANIM_TOAST_IN,
    BU_ANIM_TOAST_OUT,
    BU_ANIM_LIST_SCROLL,
    BU_ANIM_COVER_CHANGE,
    BU_ANIM_LYRIC_SCROLL,
    BU_ANIM_IDLE_AMBIENT,
    BU_ANIM_SLOT_COUNT
} BuAnimSlot;

typedef struct {
    BuAnimEffect effect;
    BuEaseKind   ease;
    uint32_t     duration_ms; /* 0 = instant */
    uint32_t     delay_ms;
    float        distance_px; /* Slide travel or glow spread */
    float        scale_from;  /* e.g. 0.92 -> 1.0 */
    float        scale_to;
    int          loop;        /* 1 for ambient/pulse loops */
} BuAnimSpec;

typedef struct {
    float   progress;         /* Eased 0.0..1.0 (may overshoot slightly for BACK/SPRING) */
    float   dx;
    float   dy;
    float   scale;
    float   alpha_mul;        /* 0.0..1.0 */
    float   glow_alpha;       /* 0.0..1.0 */
    float   angle_deg;
    int     finished;
} BuAnimEval;

typedef enum {
    BU_POPUP_CENTER = 0,
    BU_POPUP_BOTTOM_SHEET,
    BU_POPUP_RIGHT_DRAWER,
    BU_POPUP_LEFT_DRAWER,
    BU_POPUP_TOP_DROP,
    BU_POPUP_PLACE_COUNT
} BuPopupPlacement;

typedef struct {
    BuPopupPlacement placement;
    int              backdrop_dim_alpha; /* 0..240 */
    int              panel_radius;
    int              border_w;
    int              shadow_spread;
    int              shadow_alpha;
    int              item_h;
    int              columns;            /* 1 or 2 */
    BuAnimSpec       open_anim;
    BuAnimSpec       close_anim;
    char             panel_asset[128];
    BuNineSlice      panel_slice;
} BuPopupStyle;

typedef enum {
    BU_LED_TRIG_IDLE = 0,
    BU_LED_TRIG_PLAYING,
    BU_LED_TRIG_KEY_PRESS,
    BU_LED_TRIG_FOCUS_CHANGE,
    BU_LED_TRIG_POPUP_OPEN,
    BU_LED_TRIG_VOLUME_CHANGE,
    BU_LED_TRIG_LOW_BATTERY,
    BU_LED_TRIG_CHARGING,
    BU_LED_TRIG_SCREEN_OFF,
    BU_LED_TRIG_COUNT
} BuLedTrigger;

typedef enum {
    BU_LED_FX_OFF = 0,
    BU_LED_FX_STATIC,
    BU_LED_FX_BREATH,
    BU_LED_FX_VU_STEREO,
    BU_LED_FX_ALBUM_GLOW,
    BU_LED_FX_MARQUEE,
    BU_LED_FX_CHASE,
    BU_LED_FX_RIPPLE,
    BU_LED_FX_VOLUME_BAR,
    BU_LED_FX_BATTERY_BAR,
    BU_LED_FX_COUNT
} BuLedEffect;

typedef struct {
    BuLedEffect effect;
    int         use_accent;    /* 1 = use theme BU_COL_ACCENT */
    int         use_album_art; /* 1 = follow album dominant color */
    BuColor     color_a;
    BuColor     color_b;
    int         brightness_pct;/* 0..100 */
    uint32_t    speed_ms;      /* Cycle duration */
    uint32_t    duration_ms;   /* Transient burst duration (0 = continuous) */
    uint32_t    zone_mask;     /* Bitmask over 14 LEDs (0x3FFF = all) */
} BuLedRule;

typedef struct {
    BuSkinMeta       meta;
    BuColor          colors[BU_COL_COUNT];
    BuTypographySpec typo;
    BuLayoutSpec     layout;
    char             assets[BU_ASSET_COUNT][BU_PATH_MAX];
    BuElemEntry      elems[BU_MAX_ELEM_OVERRIDES];
    int              elem_count;
    BuCustomProp     props[BU_MAX_CUSTOM_PROPS];
    int              prop_count;
    BuAnimSpec       anims[BU_ANIM_SLOT_COUNT];
    BuPopupStyle     popup;
    BuLedRule        led[BU_LED_TRIG_COUNT];
    int              reduced_motion;
    uint32_t         revision;
    char             palette_id[48]; /* Applied global palette ("" = skin's own colours) */
    int              palette_light;  /* 1 if the applied palette is a light scheme */
} BuTheme;

typedef void (*BuThemeChangeCb)(const BuTheme *theme, void *userdata);

/* Core Skin Loading, Inheritance & Hot-Reload */
void           bu_theme_init_default(BuTheme *out);
int            bu_theme_load_file(const char *path, BuTheme *out);
int            bu_theme_load_skin(const char *skin_id, BuTheme *out);
int            bu_theme_list_skins(BuSkinMeta *out_list, int max_count);
int            bu_theme_set_active_skin(const char *skin_id);
const BuTheme *bu_theme_get_active(void);
int            bu_theme_reload_if_changed(void);
void           bu_theme_set_reduced_motion(int enabled);

/* Global palettes: listed sorted by order; set persists to active_theme.conf ("palette = id") */
int            bu_palette_list(BuPaletteMeta *out_list, int max_count);
int            bu_palette_set_active(const char *palette_id);
const char    *bu_palette_active_id(void);
int            bu_palette_apply(const char *palette_id, BuTheme *inout); /* 0 ok, -1 missing */
const char    *bu_skin_display_name(const BuSkinMeta *m);
const char    *bu_palette_display_name(const BuPaletteMeta *m);

BuColor        bu_theme_color(BuColorToken tok);
const char    *bu_theme_asset_path(BuAssetSlot slot);
void           bu_theme_register_change_cb(BuThemeChangeCb cb, void *userdata);

/* Global i18n (zh_CN default / en_US switchable via settings) */
typedef enum {
    BU_LANG_ZH = 0, /* Simplified Chinese (Default) */
    BU_LANG_EN = 1  /* English */
} BuLang;

BuLang      bu_lang_get(void);
int         bu_lang_set(BuLang lang);
int         bu_lang_reload(void);
const char *bu_tr(const char *zh, const char *en);

/* Layer 2: Universal Element Placement & Custom Props */
void           bu_elem_spec_default(BuElemSpec *out);
int            bu_skin_elem(const char *screen_id, const char *elem_id,
                            const BuElemSpec *fallback, BuElemSpec *out);
void           bu_skin_elem_rect(const BuElemSpec *spec,
                                 int parent_x, int parent_y, int parent_w, int parent_h,
                                 int *out_x, int *out_y, int *out_w, int *out_h);
int            bu_skin_prop_int(const char *key, int def_val);
float          bu_skin_prop_float(const char *key, float def_val);
const char    *bu_skin_prop_str(const char *key, const char *def_val);
BuColor        bu_skin_prop_color(const char *key, BuColor def_val);

/* Layer 3: Pure-C Animation, Popup & Reactive LED Evaluators */
float          bu_anim_ease(BuEaseKind ease, float t);
void           bu_anim_eval(const BuAnimSpec *spec, uint32_t elapsed_ms,
                            int reduced_motion, BuAnimEval *out);
/* 1 if any non-looping animation was evaluated mid-flight since the last call (clears the flag).
 * Event-driven loops call it after presenting and keep redrawing while it returns 1. */
int            bu_anim_take_pending(void);
void           bu_anim_apply_rect(const BuAnimEval *ev,
                                  int in_x, int in_y, int in_w, int in_h,
                                  int *out_x, int *out_y, int *out_w, int *out_h);
const BuAnimSpec   *bu_theme_anim(BuAnimSlot slot);
const BuPopupStyle *bu_theme_popup_style(void);

void           bu_theme_led_eval(const BuTheme *theme, BuLedTrigger trig,
                                 uint32_t now_ms, float vu_l, float vu_r,
                                 BuColor album_accent, int level_pct,
                                 uint8_t out_r[BP_RGB_LED_COUNT],
                                 uint8_t out_g[BP_RGB_LED_COUNT],
                                 uint8_t out_b[BP_RGB_LED_COUNT]);

/* CPU-only stb_image helpers (capped max dimensions to prevent OOM on 1GB RAM) */
uint8_t       *bu_decode_image_rgba(const uint8_t *buf, size_t len, int target_size, int round_r,
                                    int *out_w, int *out_h, BuColor *out_accent);

typedef enum {
    BU_KBD_LOWER = 0,
    BU_KBD_UPPER,
    BU_KBD_SYMBOL
} BuKbdPage;

typedef enum {
    BU_KBD_RES_EDITING = 0,
    BU_KBD_RES_SUBMITTED,
    BU_KBD_RES_CANCELLED
} BuKbdResult;

typedef struct {
    int       open;
    char      title[64];
    char      buf[256];
    int       len;
    int       max_len;
    int       mask_input;
    BuKbdPage page;
    int       cursor_row;
    int       cursor_col;
    int       cursor_pos;
} BuKeyboard;

void        bu_kbd_init(BuKeyboard *kbd, const char *title, const char *initial,
                        int max_len, int mask_input);
BuKbdResult bu_kbd_handle_input(BuKeyboard *kbd, const BpInputEvent *ev);

#ifndef BRICK_UI_NO_SDL

static inline SDL_Color bu_color_to_sdl(BuColor c) {
    SDL_Color sc = { c.r, c.g, c.b, c.a };
    return sc;
}

SDL_Color      bu_theme_color_sdl(BuColorToken tok);
SDL_Texture   *bu_theme_asset_texture(BuAssetSlot slot);
SDL_Texture   *bu_skin_asset_texture_by_path(const char *rel_or_abs_path);

/* =========================================================================
 * 4. Graphics Context, Deferred Texture Queue & Main Loop (bu_gfx.c)
 * ========================================================================= */

int            bu_gfx_init(const char *title);
void           bu_gfx_shutdown(void);
SDL_Window    *bu_gfx_window(void);
SDL_Renderer  *bu_gfx_renderer(void);
void           bu_gfx_clear(BuColor col);
void           bu_gfx_skip_dim_overlay(void); /* call after bu_gfx_clear() for pages that are already dark */
void           bu_gfx_present(void); /* Applies dim overlay if bp_dim_is_active(), then presents */
void           bu_screen_off(void);  /* Clears black frame & safely turns off /dev/disp backlight */

/* Frosted-glass modal backdrop (opt-in per app). When enabled, the first modal drawn in a frame
 * snapshots the frame drawn so far once, blurs it at 1/8 resolution and reuses it while the modal
 * stays open. Returns 1 if the blurred backdrop was drawn (0: disabled, nested modal, or no readback). */
void           bu_gfx_set_frosted_modals(int on);
int            bu_draw_frosted_backdrop(float alpha_mul);
/* Standard modal backdrop: frosted glass + light theme tint when enabled, plain theme scrim otherwise */
void           bu_draw_modal_backdrop(float alpha_mul);

/* EGL thread-safety: worker threads push old textures here; main loop frees them */
void           bu_tex_defer_destroy(SDL_Texture *tex);
void           bu_tex_flush_deferred(void);

/* Power-saving event loop helper: clamps timeout <= 80ms, flushes textures, checks theme reload */
int            bu_loop_wait(int timeout_ms, BpInputEvent *out_ev, int max_ev, int *out_dirty);

/* Drawing primitives & 9-slice skin renderer */
void           bu_fill_rect(int x, int y, int w, int h, BuColor col);
void           bu_fill_round_rect(int x, int y, int w, int h, int radius, BuColor col);
void           bu_draw_rect_outline(int x, int y, int w, int h, int thickness, BuColor col);
void           bu_draw_round_outline(int x, int y, int w, int h, int radius, int thickness, BuColor col);
void           bu_draw_progress_bar(int x, int y, int w, int h, float ratio, BuColor track, BuColor fill);
void           bu_draw_pill(int x, int y, int w, int h, BuColor bg, BuColor border,
                            BuFontSlot font, const char *text, BuColor text_col);
void           bu_draw_nine_slice(SDL_Texture *tex, int x, int y, int w, int h,
                                  const BuNineSlice *slice, uint8_t alpha);
void           bu_fill_circle(int cx, int cy, int r, BuColor col);
void           bu_draw_ring(int cx, int cy, int r, int thickness, BuColor col);
/* Draws tex into (x,y,w,h) rotated around its centre (GPU path via SDL_RenderCopyEx) */
void           bu_draw_tex_ex(SDL_Texture *tex, int x, int y, int w, int h, float angle_deg, uint8_t alpha);
/* Filled convex quad (vertices in order); used for tonearms, needles, petals */
void           bu_fill_quad(float x0, float y0, float x1, float y1, float x2, float y2,
                            float x3, float y3, BuColor col);

/* CPU-only texture upload helper */
SDL_Texture   *bu_tex_from_rgba(const uint8_t *rgba, int w, int h);

/* =========================================================================
 * 5. CJK Font Fallback Chain & LRU Text Cache (bu_font_cache.c)
 * ========================================================================= */

int  bu_font_reload(const BuTheme *theme);
void bu_text_cache_clear(void);

int  bu_font_height(BuFontSlot slot);
int  bu_text_width(BuFontSlot slot, const char *utf8);
int  bu_draw_text(BuFontSlot slot, const char *utf8, int x, int y, int maxw,
                  BuTextAlign align, BuColor col);
int  bu_draw_text_vcenter(BuFontSlot slot, const char *utf8, int x, int box_y, int box_h,
                          int maxw, BuTextAlign align, BuColor col);
int  bu_draw_text_marquee(BuFontSlot slot, const char *utf8, int x, int y, int maxw,
                          BuColor col, uint32_t elapsed_ms);
int  bu_draw_text_wrap(BuFontSlot slot, const char *utf8, int x, int y, int maxw, int maxh,
                       BuTextAlign align, BuColor col);
int  bu_measure_text_wrap(BuFontSlot slot, const char *utf8, int maxw, int maxh);

/* =========================================================================
 * 6. Theme-Driven Standard Widgets & Virtual Keyboard (bu_widgets.c)
 * ========================================================================= */

typedef struct {
    const char *title;
    const char *subtitle;
    int         bat_pct;
    int         charging;
    int         wifi_up;
    int         bt_connected;
    const char *bt_codec;     /* Nullable, e.g. "LDAC" */
    int         usb_dac;      /* 1 if USB DAC connected */
    const char *route_label;  /* "USB" / "BT" / "SPK" */
    int         tailscale_up;
    const char *clock_str;
    int         hold_active;
    /* Optional now-playing hint (island / counter styles); 0 = none, 1 = playing, 2 = paused */
    int         now_state;
    const char *now_title;
} BuTopbarModel;

typedef struct {
    const char *key_label;
    const char *action_label;
} BuHintItem;

void bu_draw_topbar(const BuTopbarModel *m);
void bu_draw_bottombar(const BuHintItem *hints, int count);

typedef enum {
    BU_TOAST_INFO = 0,
    BU_TOAST_OK,
    BU_TOAST_WARN,
    BU_TOAST_ERR
} BuToastTone;

void bu_toast_show(const char *msg, BuToastTone tone, uint32_t duration_ms);
int  bu_toast_is_active(uint32_t now_ms);
void bu_toast_render(uint32_t now_ms);

typedef enum {
    BU_MODAL_NONE = 0,
    BU_MODAL_CONFIRM,
    BU_MODAL_POWEROFF,
    BU_MODAL_INFO
} BuModalKind;

typedef enum {
    BU_MODAL_RES_PENDING = 0,
    BU_MODAL_RES_PRIMARY,   /* Confirm / Poweroff */
    BU_MODAL_RES_SECONDARY, /* Cancel / Reboot */
    BU_MODAL_RES_TERTIARY,  /* Deep Sleep */
    BU_MODAL_RES_CANCELLED
} BuModalResult;

typedef struct {
    int         open;
    BuModalKind kind;
    char        title[96];
    char        body[256];
    char        primary_label[32];
    char        secondary_label[32];
    char        tertiary_label[32];
    int         button_count; /* 2 (default) or 3 (Poweroff + Deep Sleep + Cancel) */
    int         selected_idx; /* 0 = primary, 1 = secondary (or tertiary in 3-btn), 2 = secondary */
    uint32_t    open_ms;
} BuModal;

void          bu_modal_open(BuModal *m, BuModalKind kind, const char *title, const char *body,
                            const char *primary_label, const char *secondary_label);
void          bu_modal_open_poweroff(BuModal *m);
BuModalResult bu_modal_handle_input(BuModal *m, const BpInputEvent *ev);
void          bu_modal_render(const BuModal *m, uint32_t now_ms);

#define BU_MAX_MENU_CHOICES 12

typedef struct {
    int         id;
    int         column;       /* 0 = left, 1 = right (used in 2-column mode) */
    const char *label;
    char        value[64];
    const char *choices[BU_MAX_MENU_CHOICES];
    int         choice_count; /* > 1 marks multi-option selector (< value > + L1/R1 + submenu) */
    int         choice_idx;
    int         disabled;
} BuMenuItem;

typedef struct {
    int         open;
    char        title[64];
    BuMenuItem  items[BU_MAX_MENU_ITEMS];
    int         count;
    int         selected;
    uint32_t    open_ms;
    int         sub_open;
    int         sub_item_idx;
    int         sub_selected;
    uint32_t    sub_open_ms;
} BuMenu;

void bu_menu_init(BuMenu *menu, const char *title);
int  bu_menu_add_item(BuMenu *menu, int id, int column, const char *label, const char *value);
int  bu_menu_add_choice(BuMenu *menu, int id, int column, const char *label,
                        const char *const *choices, int choice_count, int current_idx);
int  bu_menu_set_item_value(BuMenu *menu, int id, const char *value);
int  bu_menu_set_item_choice(BuMenu *menu, int id, int choice_idx);
int  bu_menu_get_item_choice(const BuMenu *menu, int id);
int  bu_menu_handle_input(BuMenu *menu, const BpInputEvent *ev, int *out_activated_id);
void bu_menu_render(const BuMenu *menu, uint32_t now_ms);

void        bu_kbd_render(const BuKeyboard *kbd);

#endif /* BRICK_UI_NO_SDL */

#ifdef __cplusplus
}
#endif

#endif /* BRICK_UI_H */
