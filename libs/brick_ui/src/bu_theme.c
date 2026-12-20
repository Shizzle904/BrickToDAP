#define _POSIX_C_SOURCE 200809L

#include "bu_internal.h"
#include "brick_ipc.h"
#include "cJSON.h"

#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define MAX_THEME_CBS 8
#define PATH_TEX_CACHE_N 16

typedef struct {
    BuThemeChangeCb cb;
    void           *userdata;
} ThemeCbSlot;

static BuTheme      g_active_theme;
static int          g_theme_inited = 0;
static uint32_t     g_last_ipc_rev = 0;
static ThemeCbSlot  g_cbs[MAX_THEME_CBS];
static BuLang       g_active_lang = BU_LANG_ZH;
static int          g_lang_inited = 0;

#ifndef BRICK_UI_NO_SDL
typedef struct {
    char         path[BU_PATH_MAX];
    SDL_Texture *tex;
} SkinTexSlot;
static SkinTexSlot  g_asset_tex[BU_ASSET_COUNT];
static SkinTexSlot  g_path_tex[PATH_TEX_CACHE_N];
static int          g_path_tex_next = 0;
#endif

/* =========================================================================
 * Parsing & Lookup Tables
 * ========================================================================= */

static const char *COLOR_NAMES[BU_COL_COUNT] = {
    "bg", "bg_alt", "bar", "card", "card_sel", "card_border", "focus_ring",
    "accent", "accent_2", "text", "text_sub", "text_muted", "pill_bg",
    "modal_bg", "modal_scrim", "ok", "warn", "danger",
    "prog_track", "prog_fill", "vu_low", "vu_peak"
};

static const char *ASSET_NAMES[BU_ASSET_COUNT] = {
    "wallpaper", "topbar_bg", "bottombar_bg", "card_bg",
    "icon_sonata", "icon_kikoeru", "icon_jellyfin", "icon_settings",
    "icon_mtp", "icon_usb", "icon_bt", "icon_wifi"
};

static const char *ANIM_SLOT_NAMES[BU_ANIM_SLOT_COUNT] = {
    "screen_transition", "focus_move", "card_select",
    "popup_open", "popup_close", "toast_in", "toast_out",
    "list_scroll", "cover_change", "lyric_scroll", "idle_ambient"
};

static const char *LED_TRIG_NAMES[BU_LED_TRIG_COUNT] = {
    "idle", "playing", "key_press", "focus_change", "popup_open",
    "volume_change", "low_battery", "charging", "screen_off"
};

static BuColor make_col(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    BuColor c = { r, g, b, a };
    return c;
}

static int parse_hex_color(const char *s, BuColor *out) {
    if (!s || !out) return 0;
    if (*s == '#') s++;
    size_t len = strlen(s);
    if (len != 6 && len != 8) return 0;
    for (size_t i = 0; i < len; i++) {
        if (!isxdigit((unsigned char)s[i])) return 0;
    }
    unsigned int v = (unsigned int)strtoul(s, NULL, 16);
    if (len == 6) {
        out->r = (uint8_t)((v >> 16) & 0xFFu);
        out->g = (uint8_t)((v >> 8) & 0xFFu);
        out->b = (uint8_t)(v & 0xFFu);
        out->a = 255;
    } else {
        out->r = (uint8_t)((v >> 24) & 0xFFu);
        out->g = (uint8_t)((v >> 16) & 0xFFu);
        out->b = (uint8_t)((v >> 8) & 0xFFu);
        out->a = (uint8_t)(v & 0xFFu);
    }
    return 1;
}

static BuEaseKind parse_ease(const char *s) {
    if (!s) return BU_EASE_OUT_CUBIC;
    if (strcmp(s, "linear") == 0)      return BU_EASE_LINEAR;
    if (strcmp(s, "out_quad") == 0)    return BU_EASE_OUT_QUAD;
    if (strcmp(s, "in_out_quad") == 0) return BU_EASE_IN_OUT_QUAD;
    if (strcmp(s, "out_cubic") == 0)   return BU_EASE_OUT_CUBIC;
    if (strcmp(s, "out_expo") == 0)    return BU_EASE_OUT_EXPO;
    if (strcmp(s, "out_back") == 0)    return BU_EASE_OUT_BACK;
    if (strcmp(s, "spring") == 0)      return BU_EASE_SPRING;
    if (strcmp(s, "step") == 0)        return BU_EASE_STEP;
    return BU_EASE_OUT_CUBIC;
}

static BuAnimEffect parse_anim_effect(const char *s) {
    if (!s) return BU_ANIM_FADE;
    if (strcmp(s, "none") == 0)        return BU_ANIM_NONE;
    if (strcmp(s, "fade") == 0)        return BU_ANIM_FADE;
    if (strcmp(s, "slide_up") == 0)    return BU_ANIM_SLIDE_UP;
    if (strcmp(s, "slide_down") == 0)  return BU_ANIM_SLIDE_DOWN;
    if (strcmp(s, "slide_left") == 0)  return BU_ANIM_SLIDE_LEFT;
    if (strcmp(s, "slide_right") == 0) return BU_ANIM_SLIDE_RIGHT;
    if (strcmp(s, "scale") == 0)       return BU_ANIM_SCALE;
    if (strcmp(s, "zoom_fade") == 0)   return BU_ANIM_ZOOM_FADE;
    if (strcmp(s, "glow_pulse") == 0)  return BU_ANIM_GLOW_PULSE;
    if (strcmp(s, "rotate") == 0)      return BU_ANIM_ROTATE;
    if (strcmp(s, "shimmer") == 0)     return BU_ANIM_SHIMMER;
    return BU_ANIM_FADE;
}

static BuAnchor parse_anchor(const char *s) {
    if (!s) return BU_ANCHOR_TL;
    if (strcmp(s, "tc") == 0) return BU_ANCHOR_TC;
    if (strcmp(s, "tr") == 0) return BU_ANCHOR_TR;
    if (strcmp(s, "ml") == 0) return BU_ANCHOR_ML;
    if (strcmp(s, "mc") == 0) return BU_ANCHOR_MC;
    if (strcmp(s, "mr") == 0) return BU_ANCHOR_MR;
    if (strcmp(s, "bl") == 0) return BU_ANCHOR_BL;
    if (strcmp(s, "bc") == 0) return BU_ANCHOR_BC;
    if (strcmp(s, "br") == 0) return BU_ANCHOR_BR;
    return BU_ANCHOR_TL;
}

static BuTextAlign parse_align(const char *s) {
    if (!s) return BU_ALIGN_LEFT;
    if (strcmp(s, "center") == 0) return BU_ALIGN_CENTER;
    if (strcmp(s, "right") == 0)  return BU_ALIGN_RIGHT;
    return BU_ALIGN_LEFT;
}

static BuFontSlot parse_font_slot(const char *s) {
    if (!s) return BU_FONT_M;
    if (strcmp(s, "xs") == 0)   return BU_FONT_XS;
    if (strcmp(s, "s") == 0)    return BU_FONT_S;
    if (strcmp(s, "m") == 0)    return BU_FONT_M;
    if (strcmp(s, "l") == 0)    return BU_FONT_L;
    if (strcmp(s, "xl") == 0)   return BU_FONT_XL;
    if (strcmp(s, "mono") == 0) return BU_FONT_MONO;
    return BU_FONT_M;
}

static BuPopupPlacement parse_popup_placement(const char *s) {
    if (!s) return BU_POPUP_CENTER;
    if (strcmp(s, "bottom_sheet") == 0) return BU_POPUP_BOTTOM_SHEET;
    if (strcmp(s, "right_drawer") == 0) return BU_POPUP_RIGHT_DRAWER;
    if (strcmp(s, "left_drawer") == 0)  return BU_POPUP_LEFT_DRAWER;
    if (strcmp(s, "top_drop") == 0)     return BU_POPUP_TOP_DROP;
    return BU_POPUP_CENTER;
}

static BuLedEffect parse_led_effect(const char *s) {
    if (!s) return BU_LED_FX_STATIC;
    if (strcmp(s, "off") == 0)         return BU_LED_FX_OFF;
    if (strcmp(s, "static") == 0)      return BU_LED_FX_STATIC;
    if (strcmp(s, "breath") == 0)      return BU_LED_FX_BREATH;
    if (strcmp(s, "vu_stereo") == 0)   return BU_LED_FX_VU_STEREO;
    if (strcmp(s, "album_glow") == 0)  return BU_LED_FX_ALBUM_GLOW;
    if (strcmp(s, "marquee") == 0)     return BU_LED_FX_MARQUEE;
    if (strcmp(s, "chase") == 0)       return BU_LED_FX_CHASE;
    if (strcmp(s, "ripple") == 0)      return BU_LED_FX_RIPPLE;
    if (strcmp(s, "volume_bar") == 0)  return BU_LED_FX_VOLUME_BAR;
    if (strcmp(s, "battery_bar") == 0) return BU_LED_FX_BATTERY_BAR;
    return BU_LED_FX_STATIC;
}

/* =========================================================================
 * Default Initialization
 * ========================================================================= */

void bu_elem_spec_default(BuElemSpec *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->visible = 1;
    out->anchor = BU_ANCHOR_TL;
    out->alpha = 255;
    out->align = BU_ALIGN_LEFT;
    out->font = BU_FONT_M;
    out->scale_focus = 1.0f;
}

void bu_theme_init_default(BuTheme *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    snprintf(out->meta.id, sizeof(out->meta.id), "hifi-dark");
    snprintf(out->meta.name, sizeof(out->meta.name), "Hi-Fi Obsidian Dark");
    snprintf(out->meta.author, sizeof(out->meta.author), "BrickToDAP");
    snprintf(out->meta.version, sizeof(out->meta.version), "1.0.0");
    out->meta.schema_ver = BU_SKIN_SCHEMA_VER;

    out->colors[BU_COL_BG]          = make_col(0x0F, 0x12, 0x16, 0xFF);
    out->colors[BU_COL_BG_ALT]      = make_col(0x14, 0x19, 0x20, 0xFF);
    out->colors[BU_COL_BAR]         = make_col(0x1B, 0x21, 0x2B, 0xE8);
    out->colors[BU_COL_CARD]        = make_col(0x1D, 0x24, 0x30, 0xFF);
    out->colors[BU_COL_CARD_SEL]    = make_col(0x25, 0x30, 0x42, 0xFF);
    out->colors[BU_COL_CARD_BORDER] = make_col(0x2E, 0x3B, 0x50, 0xFF);
    out->colors[BU_COL_FOCUS_RING]  = make_col(0x00, 0xDC, 0xFF, 0xFF);
    out->colors[BU_COL_ACCENT]      = make_col(0x00, 0xDC, 0xFF, 0xFF);
    out->colors[BU_COL_ACCENT_2]    = make_col(0xA8, 0xC8, 0xFF, 0xFF);
    out->colors[BU_COL_TEXT]        = make_col(0xF2, 0xF5, 0xF8, 0xFF);
    out->colors[BU_COL_TEXT_SUB]    = make_col(0x9A, 0xA6, 0xB2, 0xFF);
    out->colors[BU_COL_TEXT_MUTED]  = make_col(0x63, 0x70, 0x80, 0xFF);
    out->colors[BU_COL_PILL_BG]     = make_col(0x28, 0x33, 0x44, 0xFF);
    out->colors[BU_COL_MODAL_BG]    = make_col(0x1A, 0x20, 0x2A, 0xF5);
    out->colors[BU_COL_MODAL_SCRIM] = make_col(0x00, 0x00, 0x00, 0xB4);
    out->colors[BU_COL_OK]          = make_col(0x4A, 0xDE, 0x80, 0xFF);
    out->colors[BU_COL_WARN]        = make_col(0xFB, 0xBF, 0x24, 0xFF);
    out->colors[BU_COL_DANGER]      = make_col(0xF8, 0x71, 0x71, 0xFF);
    out->colors[BU_COL_PROG_TRACK]  = make_col(0x2A, 0x34, 0x44, 0xFF);
    out->colors[BU_COL_PROG_FILL]   = make_col(0x00, 0xDC, 0xFF, 0xFF);
    out->colors[BU_COL_VU_LOW]      = make_col(0x00, 0xDC, 0xFF, 0xFF);
    out->colors[BU_COL_VU_PEAK]     = make_col(0xFB, 0xBF, 0x24, 0xFF);

    out->typo.size_px[BU_FONT_XS]   = 20;
    out->typo.size_px[BU_FONT_S]    = 22;
    out->typo.size_px[BU_FONT_M]    = 26;
    out->typo.size_px[BU_FONT_L]    = 32;
    out->typo.size_px[BU_FONT_XL]   = 40;
    out->typo.size_px[BU_FONT_MONO] = 20;
    out->typo.font_scale_pct        = 100;
    out->typo.line_height_pct       = 125;

    out->layout.topbar_h = 64;
    out->layout.bottombar_h = 48;
    out->layout.pad_x = 28;
    out->layout.pad_y = 20;
    out->layout.card_radius = 14;
    out->layout.card_gap = 18;
    out->layout.border_w = 1;
    out->layout.focus_ring_w = 3;
    out->layout.list_row_h = 56;
    out->layout.menu_columns = 2;
    out->layout.toast_pos = BU_TOAST_TOP;

    out->layout.home_layout = BU_HOME_CARDS_ROW;
    out->layout.home_card_w = 290;
    out->layout.home_card_h = 340;
    out->layout.home_show_mini_player = 1;
    out->layout.home_mini_player_h = 84;
    out->layout.home_show_wallpaper = 0;
    out->layout.home_wallpaper_dim_alpha = 140;

    out->layout.settings_layout = BU_SETTINGS_TABS_TOP;
    out->layout.settings_sidebar_w = 240;
    out->layout.settings_tab_h = 48;
    out->layout.settings_row_h = 56;

    out->layout.player_layout = BU_PLAYER_SPLIT_COVER;
    out->layout.browser_mode = BU_BROWSER_LIST;
    out->layout.player_cover_size = 340;
    out->layout.player_cover_radius = 16;
    out->layout.browser_grid_cols = 4;
    out->layout.osd_alpha_pct = 55;

    for (int i = 0; i < BU_ANIM_SLOT_COUNT; i++) {
        out->anims[i].effect = BU_ANIM_FADE;
        out->anims[i].ease = BU_EASE_OUT_CUBIC;
        out->anims[i].duration_ms = 160;
        out->anims[i].scale_from = 0.96f;
        out->anims[i].scale_to = 1.0f;
    }
    out->anims[BU_ANIM_FOCUS_MOVE].effect = BU_ANIM_SCALE;
    out->anims[BU_ANIM_FOCUS_MOVE].duration_ms = 110;
    out->anims[BU_ANIM_FOCUS_MOVE].scale_from = 1.0f;
    out->anims[BU_ANIM_FOCUS_MOVE].scale_to = 1.03f;
    out->anims[BU_ANIM_POPUP_OPEN].effect = BU_ANIM_ZOOM_FADE;
    out->anims[BU_ANIM_POPUP_OPEN].duration_ms = 180;
    out->anims[BU_ANIM_POPUP_OPEN].scale_from = 0.94f;
    out->anims[BU_ANIM_TOAST_IN].effect = BU_ANIM_SLIDE_DOWN;
    out->anims[BU_ANIM_TOAST_IN].distance_px = 24.0f;
    out->anims[BU_ANIM_IDLE_AMBIENT].effect = BU_ANIM_GLOW_PULSE;
    out->anims[BU_ANIM_IDLE_AMBIENT].duration_ms = 2400;
    out->anims[BU_ANIM_IDLE_AMBIENT].loop = 1;

    out->popup.placement = BU_POPUP_CENTER;
    out->popup.backdrop_dim_alpha = 175;
    out->popup.panel_radius = 16;
    out->popup.border_w = 2;
    out->popup.shadow_spread = 18;
    out->popup.shadow_alpha = 110;
    out->popup.item_h = 52;
    out->popup.columns = 2;
    out->popup.open_anim = out->anims[BU_ANIM_POPUP_OPEN];
    out->popup.close_anim = out->anims[BU_ANIM_POPUP_CLOSE];

    for (int i = 0; i < BU_LED_TRIG_COUNT; i++) {
        out->led[i].effect = BU_LED_FX_STATIC;
        out->led[i].use_accent = 1;
        out->led[i].brightness_pct = 45;
        out->led[i].speed_ms = 2400;
        out->led[i].zone_mask = 0x3FFFu;
    }
    out->led[BU_LED_TRIG_IDLE].effect = BU_LED_FX_BREATH;
    out->led[BU_LED_TRIG_IDLE].brightness_pct = 25;
    out->led[BU_LED_TRIG_IDLE].speed_ms = 3200;
    out->led[BU_LED_TRIG_PLAYING].effect = BU_LED_FX_VU_STEREO;
    out->led[BU_LED_TRIG_PLAYING].use_album_art = 1;
    out->led[BU_LED_TRIG_PLAYING].brightness_pct = 75;
    out->led[BU_LED_TRIG_KEY_PRESS].effect = BU_LED_FX_RIPPLE;
    out->led[BU_LED_TRIG_KEY_PRESS].duration_ms = 280;
    out->led[BU_LED_TRIG_LOW_BATTERY].effect = BU_LED_FX_BREATH;
    out->led[BU_LED_TRIG_LOW_BATTERY].use_accent = 0;
    out->led[BU_LED_TRIG_LOW_BATTERY].color_a = out->colors[BU_COL_DANGER];
    out->led[BU_LED_TRIG_CHARGING].effect = BU_LED_FX_BATTERY_BAR;
    out->led[BU_LED_TRIG_CHARGING].use_accent = 0;
    out->led[BU_LED_TRIG_CHARGING].color_a = out->colors[BU_COL_OK];
    out->led[BU_LED_TRIG_SCREEN_OFF].effect = BU_LED_FX_OFF;
    out->led[BU_LED_TRIG_SCREEN_OFF].brightness_pct = 0;

    out->revision = 1;
}

/* =========================================================================
 * JSON & INI Merging + Extends Inheritance
 * ========================================================================= */

static void resolve_skin_rel_path(const char *skin_dir, const char *rel,
                                  char *out, size_t out_sz) {
    if (!rel || !rel[0]) {
        out[0] = '\0';
        return;
    }
    if (rel[0] == '/' || !skin_dir || !skin_dir[0]) {
        snprintf(out, out_sz, "%s", rel);
    } else {
        snprintf(out, out_sz, "%s/%s", skin_dir, rel);
    }
}

static void parse_anim_json(const cJSON *obj, BuAnimSpec *dst) {
    if (!cJSON_IsObject(obj) || !dst) return;
    const cJSON *it;
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "effect")) && cJSON_IsString(it)) {
        dst->effect = parse_anim_effect(it->valuestring);
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "ease")) && cJSON_IsString(it)) {
        dst->ease = parse_ease(it->valuestring);
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "duration_ms")) && cJSON_IsNumber(it)) {
        dst->duration_ms = (it->valueint >= 0) ? (uint32_t)it->valueint : 0u;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "delay_ms")) && cJSON_IsNumber(it)) {
        dst->delay_ms = (it->valueint >= 0) ? (uint32_t)it->valueint : 0u;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "distance_px")) && cJSON_IsNumber(it)) {
        dst->distance_px = (float)it->valuedouble;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "scale_from")) && cJSON_IsNumber(it)) {
        dst->scale_from = (float)it->valuedouble;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "scale_to")) && cJSON_IsNumber(it)) {
        dst->scale_to = (float)it->valuedouble;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "loop")) && (cJSON_IsBool(it) || cJSON_IsNumber(it))) {
        dst->loop = cJSON_IsBool(it) ? (cJSON_IsTrue(it) ? 1 : 0) : (it->valueint != 0);
    }
}

static void parse_slice_json(const cJSON *obj, BuNineSlice *dst) {
    if (!cJSON_IsObject(obj) || !dst) return;
    const cJSON *it;
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "left"))   && cJSON_IsNumber(it)) dst->left   = it->valueint;
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "top"))    && cJSON_IsNumber(it)) dst->top    = it->valueint;
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "right"))  && cJSON_IsNumber(it)) dst->right  = it->valueint;
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "bottom")) && cJSON_IsNumber(it)) dst->bottom = it->valueint;
}

static BuElemEntry *find_or_add_elem(BuTheme *t, const char *scr, const char *el) {
    for (int i = 0; i < t->elem_count; i++) {
        if (strcmp(t->elems[i].screen_id, scr) == 0 &&
            strcmp(t->elems[i].elem_id, el) == 0) {
            return &t->elems[i];
        }
    }
    if (t->elem_count >= BU_MAX_ELEM_OVERRIDES) return NULL;
    BuElemEntry *e = &t->elems[t->elem_count++];
    memset(e, 0, sizeof(*e));
    snprintf(e->screen_id, sizeof(e->screen_id), "%s", scr);
    snprintf(e->elem_id, sizeof(e->elem_id), "%s", el);
    bu_elem_spec_default(&e->spec);
    return e;
}

static void set_custom_prop(BuTheme *t, const char *key, const cJSON *val) {
    if (!t || !key || !val) return;
    BuCustomProp *slot = NULL;
    for (int i = 0; i < t->prop_count; i++) {
        if (strcmp(t->props[i].key, key) == 0) {
            slot = &t->props[i];
            break;
        }
    }
    if (!slot) {
        if (t->prop_count >= BU_MAX_CUSTOM_PROPS) return;
        slot = &t->props[t->prop_count++];
        memset(slot, 0, sizeof(*slot));
        snprintf(slot->key, sizeof(slot->key), "%s", key);
    }
    if (cJSON_IsBool(val)) {
        slot->kind = BU_PROP_INT;
        slot->i_val = cJSON_IsTrue(val) ? 1 : 0;
        slot->f_val = (float)slot->i_val;
    } else if (cJSON_IsNumber(val)) {
        double d = val->valuedouble;
        slot->f_val = (float)d;
        slot->i_val = (int)d;
        slot->kind = (fabs(d - (double)slot->i_val) > 1e-6) ? BU_PROP_FLOAT : BU_PROP_INT;
    } else if (cJSON_IsString(val) && val->valuestring) {
        BuColor c;
        if (val->valuestring[0] == '#' && parse_hex_color(val->valuestring, &c)) {
            slot->kind = BU_PROP_COLOR;
            slot->c_val = c;
        } else {
            slot->kind = BU_PROP_STR;
        }
        snprintf(slot->s_val, sizeof(slot->s_val), "%s", val->valuestring);
    }
}

enum {
    EF_VISIBLE     = 1u << 0,
    EF_Z           = 1u << 1,
    EF_ANCHOR      = 1u << 2,
    EF_X           = 1u << 3,
    EF_Y           = 1u << 4,
    EF_W           = 1u << 5,
    EF_H           = 1u << 6,
    EF_PAD_X       = 1u << 7,
    EF_PAD_Y       = 1u << 8,
    EF_RADIUS      = 1u << 9,
    EF_BORDER_W    = 1u << 10,
    EF_ALPHA       = 1u << 11,
    EF_ALIGN       = 1u << 12,
    EF_FONT        = 1u << 13,
    EF_FG          = 1u << 14,
    EF_BG          = 1u << 15,
    EF_BORDER_COL  = 1u << 16,
    EF_SCALE_FOCUS = 1u << 17,
    EF_CLIP        = 1u << 18,
    EF_BG_ASSET    = 1u << 19,
    EF_BG_SLICE    = 1u << 20,
    EF_STYLE       = 1u << 21
};

static void merge_elem_json(BuTheme *t, const char *scr, const char *el,
                            const cJSON *obj, const char *skin_dir) {
    if (!cJSON_IsObject(obj)) return;
    BuElemEntry *ent = find_or_add_elem(t, scr, el);
    if (!ent) return;
    BuElemSpec *s = &ent->spec;
    const cJSON *it;

    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "visible")) && (cJSON_IsBool(it) || cJSON_IsNumber(it))) {
        s->visible = cJSON_IsBool(it) ? (cJSON_IsTrue(it) ? 1 : 0) : (it->valueint != 0);
        ent->field_mask |= EF_VISIBLE;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "z_index")) && cJSON_IsNumber(it)) {
        s->z_index = it->valueint;
        ent->field_mask |= EF_Z;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "anchor")) && cJSON_IsString(it)) {
        s->anchor = parse_anchor(it->valuestring);
        ent->field_mask |= EF_ANCHOR;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "x")) && cJSON_IsNumber(it)) {
        s->x = it->valueint; s->x_is_pct = 0; ent->field_mask |= EF_X;
    } else if ((it = cJSON_GetObjectItemCaseSensitive(obj, "x_pct")) && cJSON_IsNumber(it)) {
        s->x = (int)(it->valuedouble * 10.0); s->x_is_pct = 1; ent->field_mask |= EF_X;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "y")) && cJSON_IsNumber(it)) {
        s->y = it->valueint; s->y_is_pct = 0; ent->field_mask |= EF_Y;
    } else if ((it = cJSON_GetObjectItemCaseSensitive(obj, "y_pct")) && cJSON_IsNumber(it)) {
        s->y = (int)(it->valuedouble * 10.0); s->y_is_pct = 1; ent->field_mask |= EF_Y;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "w")) && cJSON_IsNumber(it)) {
        s->w = it->valueint; s->w_is_pct = 0; ent->field_mask |= EF_W;
    } else if ((it = cJSON_GetObjectItemCaseSensitive(obj, "w_pct")) && cJSON_IsNumber(it)) {
        s->w = (int)(it->valuedouble * 10.0); s->w_is_pct = 1; ent->field_mask |= EF_W;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "h")) && cJSON_IsNumber(it)) {
        s->h = it->valueint; s->h_is_pct = 0; ent->field_mask |= EF_H;
    } else if ((it = cJSON_GetObjectItemCaseSensitive(obj, "h_pct")) && cJSON_IsNumber(it)) {
        s->h = (int)(it->valuedouble * 10.0); s->h_is_pct = 1; ent->field_mask |= EF_H;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "pad_x")) && cJSON_IsNumber(it)) {
        s->pad_x = it->valueint; ent->field_mask |= EF_PAD_X;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "pad_y")) && cJSON_IsNumber(it)) {
        s->pad_y = it->valueint; ent->field_mask |= EF_PAD_Y;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "radius")) && cJSON_IsNumber(it)) {
        s->radius = it->valueint; ent->field_mask |= EF_RADIUS;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "border_w")) && cJSON_IsNumber(it)) {
        s->border_w = it->valueint; ent->field_mask |= EF_BORDER_W;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "alpha")) && cJSON_IsNumber(it)) {
        int a = it->valueint;
        if (a < 0) a = 0;
        if (a > 255) a = 255;
        s->alpha = (uint8_t)a;
        ent->field_mask |= EF_ALPHA;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "align")) && cJSON_IsString(it)) {
        s->align = parse_align(it->valuestring); ent->field_mask |= EF_ALIGN;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "font")) && cJSON_IsString(it)) {
        s->font = parse_font_slot(it->valuestring); ent->field_mask |= EF_FONT;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "fg")) && cJSON_IsString(it)) {
        if (parse_hex_color(it->valuestring, &s->fg)) { s->has_fg = 1; ent->field_mask |= EF_FG; }
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "bg")) && cJSON_IsString(it)) {
        if (parse_hex_color(it->valuestring, &s->bg)) { s->has_bg = 1; ent->field_mask |= EF_BG; }
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "border_col")) && cJSON_IsString(it)) {
        if (parse_hex_color(it->valuestring, &s->border_col)) {
            s->has_border = 1; ent->field_mask |= EF_BORDER_COL;
        }
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "scale_focus")) && cJSON_IsNumber(it)) {
        s->scale_focus = (float)it->valuedouble; ent->field_mask |= EF_SCALE_FOCUS;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "clip_children")) && (cJSON_IsBool(it) || cJSON_IsNumber(it))) {
        s->clip_children = cJSON_IsBool(it) ? (cJSON_IsTrue(it) ? 1 : 0) : (it->valueint != 0); ent->field_mask |= EF_CLIP;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "bg_asset")) && cJSON_IsString(it)) {
        resolve_skin_rel_path(skin_dir, it->valuestring, s->bg_asset, sizeof(s->bg_asset));
        ent->field_mask |= EF_BG_ASSET;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "bg_slice")) && cJSON_IsObject(it)) {
        parse_slice_json(it, &s->bg_slice); ent->field_mask |= EF_BG_SLICE;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(obj, "custom_style")) && cJSON_IsString(it)) {
        snprintf(s->custom_style, sizeof(s->custom_style), "%s", it->valuestring);
        ent->field_mask |= EF_STYLE;
    }
}

static void merge_skin_json_obj(BuTheme *t, const cJSON *root, const char *skin_dir) {
    const cJSON *it;

    if ((it = cJSON_GetObjectItemCaseSensitive(root, "schema")) && cJSON_IsNumber(it)) {
        t->meta.schema_ver = it->valueint;
    }
    if ((it = cJSON_GetObjectItemCaseSensitive(root, "extends")) && cJSON_IsString(it)) {
        snprintf(t->meta.extends_id, sizeof(t->meta.extends_id), "%s", it->valuestring);
    }

    const cJSON *meta = cJSON_GetObjectItemCaseSensitive(root, "meta");
    if (cJSON_IsObject(meta)) {
        if ((it = cJSON_GetObjectItemCaseSensitive(meta, "id")) && cJSON_IsString(it)) {
            snprintf(t->meta.id, sizeof(t->meta.id), "%s", it->valuestring);
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(meta, "name")) && cJSON_IsString(it)) {
            snprintf(t->meta.name, sizeof(t->meta.name), "%s", it->valuestring);
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(meta, "author")) && cJSON_IsString(it)) {
            snprintf(t->meta.author, sizeof(t->meta.author), "%s", it->valuestring);
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(meta, "version")) && cJSON_IsString(it)) {
            snprintf(t->meta.version, sizeof(t->meta.version), "%s", it->valuestring);
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(meta, "name_en")) && cJSON_IsString(it)) {
            snprintf(t->meta.name_en, sizeof(t->meta.name_en), "%s", it->valuestring);
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(meta, "hidden")) && (cJSON_IsBool(it) || cJSON_IsNumber(it))) {
            t->meta.hidden = cJSON_IsBool(it) ? (cJSON_IsTrue(it) ? 1 : 0) : (it->valueint != 0);
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(meta, "order")) && cJSON_IsNumber(it)) {
            t->meta.order = it->valueint;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(meta, "palette")) && cJSON_IsString(it)) {
            snprintf(t->meta.palette_hint, sizeof(t->meta.palette_hint), "%s", it->valuestring);
        }
    }
    if (skin_dir && skin_dir[0]) {
        snprintf(t->meta.dir_path, sizeof(t->meta.dir_path), "%s", skin_dir);
    }

    const cJSON *pal = cJSON_GetObjectItemCaseSensitive(root, "palette");
    if (cJSON_IsObject(pal)) {
        for (int i = 0; i < BU_COL_COUNT; i++) {
            it = cJSON_GetObjectItemCaseSensitive(pal, COLOR_NAMES[i]);
            if (cJSON_IsString(it)) (void)parse_hex_color(it->valuestring, &t->colors[i]);
        }
    }

    const cJSON *typo = cJSON_GetObjectItemCaseSensitive(root, "typography");
    if (cJSON_IsObject(typo)) {
        if ((it = cJSON_GetObjectItemCaseSensitive(typo, "font_primary")) && cJSON_IsString(it)) {
            resolve_skin_rel_path(skin_dir, it->valuestring, t->typo.font_primary, sizeof(t->typo.font_primary));
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(typo, "font_mono")) && cJSON_IsString(it)) {
            resolve_skin_rel_path(skin_dir, it->valuestring, t->typo.font_mono, sizeof(t->typo.font_mono));
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(typo, "font_fallback_dir")) && cJSON_IsString(it)) {
            resolve_skin_rel_path(skin_dir, it->valuestring, t->typo.font_fallback_dir, sizeof(t->typo.font_fallback_dir));
        }
        static const char *SZ_KEYS[BU_FONT_COUNT] = {
            "size_xs", "size_s", "size_m", "size_l", "size_xl", "size_mono"
        };
        for (int i = 0; i < BU_FONT_COUNT; i++) {
            if ((it = cJSON_GetObjectItemCaseSensitive(typo, SZ_KEYS[i])) && cJSON_IsNumber(it)) {
                int px = it->valueint;
                if (px < BU_MIN_FONT_PX) px = BU_MIN_FONT_PX;
                t->typo.size_px[i] = px;
            }
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(typo, "font_scale_pct")) && cJSON_IsNumber(it)) {
            int sc = it->valueint;
            if (sc < 80) sc = 80;
            if (sc > 130) sc = 130;
            t->typo.font_scale_pct = sc;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(typo, "line_height_pct")) && cJSON_IsNumber(it)) {
            int lh = it->valueint;
            if (lh < 100) lh = 100;
            if (lh > 160) lh = 160;
            t->typo.line_height_pct = lh;
        }
    }

    const cJSON *lay = cJSON_GetObjectItemCaseSensitive(root, "layout");
    if (cJSON_IsObject(lay)) {
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "topbar_h"))    && cJSON_IsNumber(it)) t->layout.topbar_h = it->valueint;
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "bottombar_h")) && cJSON_IsNumber(it)) t->layout.bottombar_h = it->valueint;
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "pad_x"))       && cJSON_IsNumber(it)) t->layout.pad_x = it->valueint;
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "pad_y"))       && cJSON_IsNumber(it)) t->layout.pad_y = it->valueint;
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "card_radius")) && cJSON_IsNumber(it)) t->layout.card_radius = it->valueint;
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "card_gap"))    && cJSON_IsNumber(it)) t->layout.card_gap = it->valueint;
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "border_w"))    && cJSON_IsNumber(it)) t->layout.border_w = it->valueint;
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "focus_ring_w"))&& cJSON_IsNumber(it)) t->layout.focus_ring_w = it->valueint;
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "list_row_h"))  && cJSON_IsNumber(it)) t->layout.list_row_h = it->valueint;
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "menu_columns"))&& cJSON_IsNumber(it)) {
            t->layout.menu_columns = (it->valueint == 1) ? 1 : 2;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "toast_pos")) && cJSON_IsString(it)) {
            if (strcmp(it->valuestring, "bottom") == 0) t->layout.toast_pos = BU_TOAST_BOTTOM;
            else if (strcmp(it->valuestring, "center") == 0) t->layout.toast_pos = BU_TOAST_CENTER;
            else t->layout.toast_pos = BU_TOAST_TOP;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "home_layout")) && cJSON_IsString(it)) {
            if (strcmp(it->valuestring, "grid_2x2") == 0)     t->layout.home_layout = BU_HOME_GRID_2X2;
            else if (strcmp(it->valuestring, "dock_hero") == 0) t->layout.home_layout = BU_HOME_DOCK_HERO;
            else if (strcmp(it->valuestring, "list_minimal") == 0) t->layout.home_layout = BU_HOME_LIST_MINIMAL;
            else if (strcmp(it->valuestring, "turntable") == 0) t->layout.home_layout = BU_HOME_TURNTABLE;
            else if (strcmp(it->valuestring, "jewel_cd") == 0) t->layout.home_layout = BU_HOME_JEWEL_CD;
            else if (strcmp(it->valuestring, "cassette") == 0) t->layout.home_layout = BU_HOME_CASSETTE;
            else if (strcmp(it->valuestring, "magazine") == 0) t->layout.home_layout = BU_HOME_MAGAZINE;
            else if (strcmp(it->valuestring, "petal") == 0) t->layout.home_layout = BU_HOME_PETAL;
            else t->layout.home_layout = BU_HOME_CARDS_ROW;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "topbar_style")) && cJSON_IsString(it)) {
            if (strcmp(it->valuestring, "icons") == 0)        t->layout.topbar_style = BU_TOPBAR_ICONS;
            else if (strcmp(it->valuestring, "island") == 0)  t->layout.topbar_style = BU_TOPBAR_ISLAND;
            else if (strcmp(it->valuestring, "text") == 0)    t->layout.topbar_style = BU_TOPBAR_TEXT;
            else if (strcmp(it->valuestring, "counter") == 0) t->layout.topbar_style = BU_TOPBAR_COUNTER;
            else t->layout.topbar_style = BU_TOPBAR_PILLS;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "item_radius")) && cJSON_IsNumber(it)) t->layout.item_radius = it->valueint;
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "icon_radius")) && cJSON_IsNumber(it)) t->layout.icon_radius = it->valueint;
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "home_card_w")) && cJSON_IsNumber(it)) t->layout.home_card_w = it->valueint;
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "home_card_h")) && cJSON_IsNumber(it)) t->layout.home_card_h = it->valueint;
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "home_show_mini_player")) && (cJSON_IsBool(it) || cJSON_IsNumber(it))) t->layout.home_show_mini_player = cJSON_IsBool(it) ? (cJSON_IsTrue(it) ? 1 : 0) : (it->valueint != 0);
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "home_mini_player_h")) && cJSON_IsNumber(it)) t->layout.home_mini_player_h = it->valueint;
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "home_show_wallpaper")) && (cJSON_IsBool(it) || cJSON_IsNumber(it))) t->layout.home_show_wallpaper = cJSON_IsBool(it) ? (cJSON_IsTrue(it) ? 1 : 0) : (it->valueint != 0);
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "home_wallpaper_dim_alpha")) && cJSON_IsNumber(it)) t->layout.home_wallpaper_dim_alpha = it->valueint;
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "settings_layout")) && cJSON_IsString(it)) {
            t->layout.settings_layout = (strcmp(it->valuestring, "sidebar_left") == 0) ? BU_SETTINGS_SIDEBAR_LEFT : BU_SETTINGS_TABS_TOP;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "settings_sidebar_w")) && cJSON_IsNumber(it)) t->layout.settings_sidebar_w = it->valueint;
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "settings_tab_h")) && cJSON_IsNumber(it)) t->layout.settings_tab_h = it->valueint;
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "settings_row_h")) && cJSON_IsNumber(it)) t->layout.settings_row_h = it->valueint;
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "player_layout")) && cJSON_IsString(it)) {
            if (strcmp(it->valuestring, "centered_art") == 0)     t->layout.player_layout = BU_PLAYER_CENTERED_ART;
            else if (strcmp(it->valuestring, "minimal_spec") == 0) t->layout.player_layout = BU_PLAYER_MINIMAL_SPEC;
            else t->layout.player_layout = BU_PLAYER_SPLIT_COVER;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "browser_mode")) && cJSON_IsString(it)) {
            t->layout.browser_mode = (strcmp(it->valuestring, "grid") == 0) ? BU_BROWSER_GRID : BU_BROWSER_LIST;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "player_cover_size")) && cJSON_IsNumber(it)) t->layout.player_cover_size = it->valueint;
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "player_cover_radius")) && cJSON_IsNumber(it)) t->layout.player_cover_radius = it->valueint;
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "browser_grid_cols")) && cJSON_IsNumber(it)) t->layout.browser_grid_cols = it->valueint;
        if ((it = cJSON_GetObjectItemCaseSensitive(lay, "osd_alpha_pct")) && cJSON_IsNumber(it)) t->layout.osd_alpha_pct = it->valueint;
    }

    const cJSON *assets = cJSON_GetObjectItemCaseSensitive(root, "assets");
    if (cJSON_IsObject(assets)) {
        for (int i = 0; i < BU_ASSET_COUNT; i++) {
            it = cJSON_GetObjectItemCaseSensitive(assets, ASSET_NAMES[i]);
            if (cJSON_IsString(it) && it->valuestring[0]) {
                resolve_skin_rel_path(skin_dir, it->valuestring, t->assets[i], sizeof(t->assets[i]));
            }
        }
    }

    const cJSON *anims = cJSON_GetObjectItemCaseSensitive(root, "animations");
    if (cJSON_IsObject(anims)) {
        for (int i = 0; i < BU_ANIM_SLOT_COUNT; i++) {
            const cJSON *slot = cJSON_GetObjectItemCaseSensitive(anims, ANIM_SLOT_NAMES[i]);
            if (slot) parse_anim_json(slot, &t->anims[i]);
        }
    }

    const cJSON *pop = cJSON_GetObjectItemCaseSensitive(root, "popup");
    if (cJSON_IsObject(pop)) {
        if ((it = cJSON_GetObjectItemCaseSensitive(pop, "placement")) && cJSON_IsString(it)) {
            t->popup.placement = parse_popup_placement(it->valuestring);
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(pop, "backdrop_dim_alpha")) && cJSON_IsNumber(it)) {
            t->popup.backdrop_dim_alpha = it->valueint;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(pop, "panel_radius")) && cJSON_IsNumber(it)) {
            t->popup.panel_radius = it->valueint;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(pop, "border_w")) && cJSON_IsNumber(it)) {
            t->popup.border_w = it->valueint;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(pop, "shadow_spread")) && cJSON_IsNumber(it)) {
            t->popup.shadow_spread = it->valueint;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(pop, "shadow_alpha")) && cJSON_IsNumber(it)) {
            t->popup.shadow_alpha = it->valueint;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(pop, "item_h")) && cJSON_IsNumber(it)) {
            t->popup.item_h = it->valueint;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(pop, "columns")) && cJSON_IsNumber(it)) {
            t->popup.columns = (it->valueint == 1) ? 1 : 2;
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(pop, "open_anim")) && cJSON_IsObject(it)) {
            parse_anim_json(it, &t->popup.open_anim);
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(pop, "close_anim")) && cJSON_IsObject(it)) {
            parse_anim_json(it, &t->popup.close_anim);
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(pop, "panel_asset")) && cJSON_IsString(it)) {
            resolve_skin_rel_path(skin_dir, it->valuestring, t->popup.panel_asset, sizeof(t->popup.panel_asset));
        }
        if ((it = cJSON_GetObjectItemCaseSensitive(pop, "panel_slice")) && cJSON_IsObject(it)) {
            parse_slice_json(it, &t->popup.panel_slice);
        }
    }

    const cJSON *led = cJSON_GetObjectItemCaseSensitive(root, "led");
    if (cJSON_IsObject(led)) {
        for (int i = 0; i < BU_LED_TRIG_COUNT; i++) {
            const cJSON *lr = cJSON_GetObjectItemCaseSensitive(led, LED_TRIG_NAMES[i]);
            if (!cJSON_IsObject(lr)) continue;
            BuLedRule *dst = &t->led[i];
            if ((it = cJSON_GetObjectItemCaseSensitive(lr, "effect")) && cJSON_IsString(it)) {
                dst->effect = parse_led_effect(it->valuestring);
            }
            if ((it = cJSON_GetObjectItemCaseSensitive(lr, "use_accent")) && (cJSON_IsBool(it) || cJSON_IsNumber(it))) {
                dst->use_accent = cJSON_IsBool(it) ? (cJSON_IsTrue(it) ? 1 : 0) : (it->valueint != 0);
            }
            if ((it = cJSON_GetObjectItemCaseSensitive(lr, "use_album_art")) && (cJSON_IsBool(it) || cJSON_IsNumber(it))) {
                dst->use_album_art = cJSON_IsBool(it) ? (cJSON_IsTrue(it) ? 1 : 0) : (it->valueint != 0);
            }
            if ((it = cJSON_GetObjectItemCaseSensitive(lr, "color_a")) && cJSON_IsString(it)) {
                if (parse_hex_color(it->valuestring, &dst->color_a)) dst->use_accent = 0;
            }
            if ((it = cJSON_GetObjectItemCaseSensitive(lr, "color_b")) && cJSON_IsString(it)) {
                (void)parse_hex_color(it->valuestring, &dst->color_b);
            }
            if ((it = cJSON_GetObjectItemCaseSensitive(lr, "brightness_pct")) && cJSON_IsNumber(it)) {
                int bp = it->valueint;
                if (bp < 0) bp = 0;
                if (bp > 100) bp = 100;
                dst->brightness_pct = bp;
            }
            if ((it = cJSON_GetObjectItemCaseSensitive(lr, "speed_ms")) && cJSON_IsNumber(it)) {
                dst->speed_ms = (it->valueint > 10) ? (uint32_t)it->valueint : 10u;
            }
            if ((it = cJSON_GetObjectItemCaseSensitive(lr, "duration_ms")) && cJSON_IsNumber(it)) {
                dst->duration_ms = (it->valueint >= 0) ? (uint32_t)it->valueint : 0u;
            }
            if ((it = cJSON_GetObjectItemCaseSensitive(lr, "zone_mask")) && cJSON_IsNumber(it)) {
                dst->zone_mask = (uint32_t)it->valueint & 0x3FFFu;
            }
        }
    }

    const cJSON *screens = cJSON_GetObjectItemCaseSensitive(root, "screens");
    if (cJSON_IsObject(screens)) {
        const cJSON *scr = NULL;
        cJSON_ArrayForEach(scr, screens) {
            if (!cJSON_IsObject(scr) || !scr->string) continue;
            const cJSON *el = NULL;
            cJSON_ArrayForEach(el, scr) {
                if (cJSON_IsObject(el) && el->string) {
                    merge_elem_json(t, scr->string, el->string, el, skin_dir);
                }
            }
        }
    }

    const cJSON *props = cJSON_GetObjectItemCaseSensitive(root, "props");
    if (cJSON_IsObject(props)) {
        const cJSON *pr = NULL;
        cJSON_ArrayForEach(pr, props) {
            if (pr->string) set_custom_prop(t, pr->string, pr);
        }
    }
}

static int load_skin_json_recursive(const char *themes_dir, const char *skin_id,
                                    BuTheme *out, int depth,
                                    char visited[][48], int visited_n) {
    if (depth > BU_SKIN_EXTENDS_DEPTH || !skin_id || !skin_id[0]) return -1;
    for (int i = 0; i < visited_n; i++) {
        if (strcmp(visited[i], skin_id) == 0) return -1; /* Cycle guard */
    }
    snprintf(visited[visited_n], 48, "%s", skin_id);

    char skin_dir[BU_PATH_MAX], path[BU_PATH_MAX + 16];
    snprintf(skin_dir, sizeof(skin_dir), "%s/%s", themes_dir, skin_id);
    snprintf(path, sizeof(path), "%s/skin.json", skin_dir);

    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 512 * 1024) {
        fclose(f);
        return -1;
    }
    char *buf = malloc((size_t)sz + 1);
    if (!buf) {
        fclose(f);
        return -1;
    }
    size_t nr = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[nr] = '\0';

    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (!root) return -1;

    const cJSON *ext = cJSON_GetObjectItemCaseSensitive(root, "extends");
    if (cJSON_IsString(ext) && ext->valuestring[0]) {
        (void)load_skin_json_recursive(themes_dir, ext->valuestring, out,
                                       depth + 1, visited, visited_n + 1);
    }

    /* Listing metadata belongs to each skin itself, never inherited from its base */
    out->meta.hidden = 0;
    out->meta.order = 0;
    out->meta.name_en[0] = '\0';
    out->meta.palette_hint[0] = '\0';
    merge_skin_json_obj(out, root, skin_dir);
    cJSON_Delete(root);
    return 0;
}

static int load_ini_file(const char *path, BuTheme *out) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;

    char skin_dir[BU_PATH_MAX] = "";
    snprintf(skin_dir, sizeof(skin_dir), "%s", path);
    char *sl = strrchr(skin_dir, '/');
    if (sl) *sl = '\0';
    else skin_dir[0] = '\0';

    char sec[48] = "";
    char line[320];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#' || line[0] == ';' || line[0] == '\n' || line[0] == '\r') continue;
        if (line[0] == '[') {
            char *end = strchr(line, ']');
            if (end) {
                *end = '\0';
                snprintf(sec, sizeof(sec), "%.47s", line + 1);
            }
            continue;
        }
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = line;
        char *v = eq + 1;
        k[strcspn(k, " \t\r\n")] = '\0';
        while (*v == ' ' || *v == '\t') v++;
        v[strcspn(v, "\r\n")] = '\0';
        size_t vl = strlen(v);
        while (vl > 0 && (v[vl - 1] == ' ' || v[vl - 1] == '\t')) v[--vl] = '\0';

        if (strcmp(sec, "palette") == 0) {
            for (int i = 0; i < BU_COL_COUNT; i++) {
                if (strcmp(k, COLOR_NAMES[i]) == 0) (void)parse_hex_color(v, &out->colors[i]);
            }
        } else if (strcmp(sec, "theme") == 0) {
            if (strcmp(k, "bg_color") == 0)           (void)parse_hex_color(v, &out->colors[BU_COL_BG]);
            else if (strcmp(k, "panel_color") == 0)   (void)parse_hex_color(v, &out->colors[BU_COL_BG_ALT]);
            else if (strcmp(k, "bar_color") == 0)     (void)parse_hex_color(v, &out->colors[BU_COL_BAR]);
            else if (strcmp(k, "card_color") == 0)    (void)parse_hex_color(v, &out->colors[BU_COL_CARD]);
            else if (strcmp(k, "card_selected") == 0) (void)parse_hex_color(v, &out->colors[BU_COL_CARD_SEL]);
            else if (strcmp(k, "accent_color") == 0)  (void)parse_hex_color(v, &out->colors[BU_COL_ACCENT]);
            else if (strcmp(k, "accent_secondary") == 0) (void)parse_hex_color(v, &out->colors[BU_COL_ACCENT_2]);
            else if (strcmp(k, "text_primary") == 0)  (void)parse_hex_color(v, &out->colors[BU_COL_TEXT]);
            else if (strcmp(k, "text_secondary") == 0)(void)parse_hex_color(v, &out->colors[BU_COL_TEXT_SUB]);
            else if (strcmp(k, "topbar_height") == 0) out->layout.topbar_h = atoi(v);
            else if (strcmp(k, "bottombar_height") == 0) out->layout.bottombar_h = atoi(v);
        } else if (strcmp(sec, "meta") == 0) {
            if (strcmp(k, "id") == 0) snprintf(out->meta.id, sizeof(out->meta.id), "%s", v);
            else if (strcmp(k, "name") == 0) snprintf(out->meta.name, sizeof(out->meta.name), "%s", v);
        } else if (strcmp(sec, "assets") == 0) {
            for (int i = 0; i < BU_ASSET_COUNT; i++) {
                if (strcmp(k, ASSET_NAMES[i]) == 0 && v[0]) {
                    resolve_skin_rel_path(skin_dir, v, out->assets[i], sizeof(out->assets[i]));
                }
            }
        }
    }
    fclose(f);
    return 0;
}

int bu_theme_load_file(const char *path, BuTheme *out) {
    if (!path || !out) return -1;
    bu_theme_init_default(out);

    size_t len = strlen(path);
    if (len >= 5 && strcmp(path + len - 5, ".json") == 0) {
        FILE *f = fopen(path, "rb");
        if (!f) return -1;
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (sz <= 0 || sz > 512 * 1024) { fclose(f); return -1; }
        char *buf = malloc((size_t)sz + 1);
        if (!buf) { fclose(f); return -1; }
        size_t nr = fread(buf, 1, (size_t)sz, f);
        fclose(f);
        buf[nr] = '\0';
        cJSON *root = cJSON_Parse(buf);
        free(buf);
        if (!root) return -1;

        char dir[BU_PATH_MAX] = "";
        snprintf(dir, sizeof(dir), "%s", path);
        char *sl = strrchr(dir, '/');
        if (sl) *sl = '\0';
        else dir[0] = '\0';

        merge_skin_json_obj(out, root, dir);
        cJSON_Delete(root);
        return 0;
    }
    return load_ini_file(path, out);
}

static void resolve_themes_dir(char *out, size_t out_sz) {
    if (bi_resolve_asset_path(BI_ASSET_THEME_DIR, "shared/themes", out, out_sz) != 0) {
        snprintf(out, out_sz, "shared/themes");
    }
}

int bu_theme_load_skin(const char *skin_id, BuTheme *out) {
    if (!out) return -1;
    bu_theme_init_default(out);
    if (!skin_id || !skin_id[0]) return -1;

    char themes_dir[BU_PATH_MAX];
    resolve_themes_dir(themes_dir, sizeof(themes_dir));

    char visited[BU_SKIN_EXTENDS_DEPTH + 2][48];
    memset(visited, 0, sizeof(visited));
    if (load_skin_json_recursive(themes_dir, skin_id, out, 0, visited, 0) == 0) {
        return 0;
    }

    char ini_path[BU_PATH_MAX + 64];
    snprintf(ini_path, sizeof(ini_path), "%s/%s/skin.ini", themes_dir, skin_id);
    return load_ini_file(ini_path, out);
}

static int cmp_skin_meta(const void *a, const void *b) {
    const BuSkinMeta *x = (const BuSkinMeta *)a, *y = (const BuSkinMeta *)b;
    if (x->order != y->order) return (x->order < y->order) ? -1 : 1;
    return strcmp(x->id, y->id);
}

int bu_theme_list_skins(BuSkinMeta *out_list, int max_count) {
    if (!out_list || max_count <= 0) return 0;
    char themes_dir[BU_PATH_MAX];
    resolve_themes_dir(themes_dir, sizeof(themes_dir));

    DIR *d = opendir(themes_dir);
    if (!d) return 0;

    int count = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && count < max_count) {
        if (de->d_name[0] == '.') continue;
        if (strcmp(de->d_name, "palettes") == 0) continue;
        char sdir[BU_PATH_MAX + 64];
        snprintf(sdir, sizeof(sdir), "%s/%.48s", themes_dir, de->d_name);
        struct stat st;
        if (stat(sdir, &st) != 0 || !S_ISDIR(st.st_mode)) continue;

        char jpath[BU_PATH_MAX + 96], ipath[BU_PATH_MAX + 96];
        snprintf(jpath, sizeof(jpath), "%s/skin.json", sdir);
        snprintf(ipath, sizeof(ipath), "%s/skin.ini", sdir);
        if (access(jpath, R_OK) != 0 && access(ipath, R_OK) != 0) continue;

        BuTheme *tmp = (BuTheme *)malloc(sizeof(BuTheme));
        if (!tmp) break;
        if (bu_theme_load_skin(de->d_name, tmp) == 0 && !tmp->meta.hidden) {
            out_list[count++] = tmp->meta;
        }
        free(tmp);
    }
    closedir(d);
    if (count > 1) qsort(out_list, (size_t)count, sizeof(BuSkinMeta), cmp_skin_meta);
    return count;
}

const char *bu_skin_display_name(const BuSkinMeta *m) {
    if (!m) return "";
    if (bu_lang_get() == BU_LANG_EN && m->name_en[0]) return m->name_en;
    return m->name[0] ? m->name : m->id;
}

/* -------------------------------------------------------------------------
 * active_theme.conf: "skin = <id>" + "palette = <id>"
 * ------------------------------------------------------------------------- */

#define BU_DEFAULT_SKIN    "turntable"
#define BU_DEFAULT_PALETTE "vinyl"

static char g_active_palette[48] = "";

static void read_active_conf(char *skin, size_t skin_sz, char *pal, size_t pal_sz) {
    if (skin) snprintf(skin, skin_sz, "%s", BU_DEFAULT_SKIN);
    if (pal) snprintf(pal, pal_sz, "%s", BU_DEFAULT_PALETTE);
    char themes_dir[BU_PATH_MAX], conf_path[BU_PATH_MAX + 32];
    resolve_themes_dir(themes_dir, sizeof(themes_dir));
    snprintf(conf_path, sizeof(conf_path), "%s/active_theme.conf", themes_dir);

    FILE *f = fopen(conf_path, "r");
    if (!f) return;
    int saw_palette = 0;
    char line[160];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = line, *v = eq + 1;
        k[strcspn(k, " \t\r\n")] = '\0';
        while (*v == ' ' || *v == '\t') v++;
        v[strcspn(v, " \t\r\n")] = '\0';
        if (strcmp(k, "skin") == 0 && v[0] && skin) {
            snprintf(skin, skin_sz, "%s", v);
        } else if (strcmp(k, "palette") == 0 && pal) {
            snprintf(pal, pal_sz, "%s", v); /* "" or "none" = keep skin colours */
            saw_palette = 1;
        }
    }
    fclose(f);
    /* Legacy conf (skin only): keep that skin's own colours */
    if (!saw_palette && pal) pal[0] = '\0';
    if (pal && strcmp(pal, "none") == 0) pal[0] = '\0';
}

static int write_active_conf(const char *skin, const char *pal) {
    char themes_dir[BU_PATH_MAX], conf_path[BU_PATH_MAX + 32];
    resolve_themes_dir(themes_dir, sizeof(themes_dir));
    snprintf(conf_path, sizeof(conf_path), "%s/active_theme.conf", themes_dir);
    char body[256];
    int n = snprintf(body, sizeof(body),
                     "# Active BrickToDAP skin (layout/motion) + global colour palette\n"
                     "skin = %s\npalette = %s\n",
                     (skin && skin[0]) ? skin : BU_DEFAULT_SKIN,
                     (pal && pal[0]) ? pal : "none");
    if (n <= 0 || (size_t)n >= sizeof(body)) return -1;
    return bi_write_file_atomic(conf_path, body, (size_t)n);
}

/* -------------------------------------------------------------------------
 * Global palettes: themes/palettes/<id>.json
 * { "meta": {"id","name","name_en","light","order"}, "palette": { <colour tokens> } }
 * ------------------------------------------------------------------------- */

static cJSON *load_palette_json(const char *palette_id) {
    if (!palette_id || !palette_id[0] || strchr(palette_id, '/') || strstr(palette_id, "..")) return NULL;
    char themes_dir[BU_PATH_MAX], path[BU_PATH_MAX + 96];
    resolve_themes_dir(themes_dir, sizeof(themes_dir));
    snprintf(path, sizeof(path), "%s/palettes/%.48s.json", themes_dir, palette_id);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 64 * 1024) { fclose(f); return NULL; }
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t nr = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[nr] = '\0';
    cJSON *root = cJSON_Parse(buf);
    free(buf);
    return root;
}

static void palette_meta_from_json(const cJSON *root, const char *id, BuPaletteMeta *m) {
    memset(m, 0, sizeof(*m));
    snprintf(m->id, sizeof(m->id), "%s", id);
    snprintf(m->name, sizeof(m->name), "%s", id);
    const cJSON *meta = cJSON_GetObjectItemCaseSensitive(root, "meta");
    const cJSON *it;
    if (cJSON_IsObject(meta)) {
        if ((it = cJSON_GetObjectItemCaseSensitive(meta, "name")) && cJSON_IsString(it))
            snprintf(m->name, sizeof(m->name), "%s", it->valuestring);
        if ((it = cJSON_GetObjectItemCaseSensitive(meta, "name_en")) && cJSON_IsString(it))
            snprintf(m->name_en, sizeof(m->name_en), "%s", it->valuestring);
        if ((it = cJSON_GetObjectItemCaseSensitive(meta, "light")) && (cJSON_IsBool(it) || cJSON_IsNumber(it)))
            m->is_light = cJSON_IsBool(it) ? (cJSON_IsTrue(it) ? 1 : 0) : (it->valueint != 0);
        if ((it = cJSON_GetObjectItemCaseSensitive(meta, "order")) && cJSON_IsNumber(it))
            m->order = it->valueint;
    }
    const cJSON *pal = cJSON_GetObjectItemCaseSensitive(root, "palette");
    static const BuColorToken SW[3] = { BU_COL_BG, BU_COL_CARD, BU_COL_ACCENT };
    for (int i = 0; i < 3; i++) {
        it = cJSON_IsObject(pal) ? cJSON_GetObjectItemCaseSensitive(pal, COLOR_NAMES[SW[i]]) : NULL;
        if (!cJSON_IsString(it) || !parse_hex_color(it->valuestring, &m->swatch[i])) {   /* returns 1 on success */
            m->swatch[i] = make_col(0x80, 0x80, 0x80, 0xFF);
        }
    }
}

int bu_palette_apply(const char *palette_id, BuTheme *inout) {
    if (!inout) return -1;
    cJSON *root = load_palette_json(palette_id);
    if (!root) return -1;
    const cJSON *pal = cJSON_GetObjectItemCaseSensitive(root, "palette");
    if (!cJSON_IsObject(pal)) { cJSON_Delete(root); return -1; }
    for (int i = 0; i < BU_COL_COUNT; i++) {
        const cJSON *it = cJSON_GetObjectItemCaseSensitive(pal, COLOR_NAMES[i]);
        if (cJSON_IsString(it)) (void)parse_hex_color(it->valuestring, &inout->colors[i]);
    }
    BuPaletteMeta pm;
    palette_meta_from_json(root, palette_id, &pm);
    snprintf(inout->palette_id, sizeof(inout->palette_id), "%s", palette_id);
    inout->palette_light = pm.is_light;
    cJSON_Delete(root);
    return 0;
}

static int cmp_palette_meta(const void *a, const void *b) {
    const BuPaletteMeta *x = (const BuPaletteMeta *)a, *y = (const BuPaletteMeta *)b;
    if (x->order != y->order) return (x->order < y->order) ? -1 : 1;
    return strcmp(x->id, y->id);
}

int bu_palette_list(BuPaletteMeta *out_list, int max_count) {
    if (!out_list || max_count <= 0) return 0;
    char themes_dir[BU_PATH_MAX], pdir[BU_PATH_MAX + 16];
    resolve_themes_dir(themes_dir, sizeof(themes_dir));
    snprintf(pdir, sizeof(pdir), "%s/palettes", themes_dir);
    DIR *d = opendir(pdir);
    if (!d) return 0;
    int count = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && count < max_count) {
        size_t len = strlen(de->d_name);
        if (de->d_name[0] == '.' || len < 6 || len > 52 || strcmp(de->d_name + len - 5, ".json") != 0) continue;
        char id[48];
        snprintf(id, sizeof(id), "%.*s", (int)(len - 5), de->d_name);
        cJSON *root = load_palette_json(id);
        if (!root) continue;
        if (cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(root, "palette"))) {
            palette_meta_from_json(root, id, &out_list[count++]);
        }
        cJSON_Delete(root);
    }
    closedir(d);
    if (count > 1) qsort(out_list, (size_t)count, sizeof(BuPaletteMeta), cmp_palette_meta);
    return count;
}

const char *bu_palette_display_name(const BuPaletteMeta *m) {
    if (!m) return "";
    if (bu_lang_get() == BU_LANG_EN && m->name_en[0]) return m->name_en;
    return m->name[0] ? m->name : m->id;
}

/* Loads skin, then overlays the global palette (if any). Falls back to the default skin. */
static int load_active_combo(const char *skin_id, const char *palette_id, BuTheme *out) {
    int rc = bu_theme_load_skin(skin_id, out);
    if (rc != 0 && strcmp(skin_id, BU_DEFAULT_SKIN) != 0) rc = bu_theme_load_skin(BU_DEFAULT_SKIN, out);
    if (rc != 0) rc = bu_theme_load_skin("hifi-dark", out);
    if (rc != 0) return rc;
    out->palette_id[0] = '\0';
    out->palette_light = 0;
    if (palette_id && palette_id[0]) (void)bu_palette_apply(palette_id, out);
    return 0;
}

static void notify_theme_changed(void) {
#ifndef BRICK_UI_NO_SDL
    bu_theme_invalidate_asset_textures();
#endif
    for (int i = 0; i < MAX_THEME_CBS; i++) {
        if (g_cbs[i].cb) g_cbs[i].cb(&g_active_theme, g_cbs[i].userdata);
    }
}

static void resolve_lang_conf_path(char *out, size_t sz) {
    char cfg_dir[BI_MAX_PATH] = "";
    (void)bi_resolve_asset_path(BI_ASSET_CONFIG_DIR, "/mnt/SDCARD/System/bricktodap",
                                cfg_dir, sizeof(cfg_dir));
    snprintf(out, sz, "%s/lang.conf", cfg_dir[0] ? cfg_dir : "/mnt/SDCARD/System/bricktodap");
}

int bu_lang_reload(void) {
    char path[BI_MAX_PATH + 32];
    resolve_lang_conf_path(path, sizeof(path));
    g_lang_inited = 1;
    FILE *f = fopen(path, "r");
    if (!f) {
        g_active_lang = BU_LANG_ZH;
        return 0;
    }
    char buf[64] = "";
    if (fgets(buf, sizeof(buf), f)) {}
    fclose(f);
    buf[strcspn(buf, " \t\r\n")] = '\0';
    if (strncmp(buf, "en", 2) == 0 || strcmp(buf, "EN") == 0) {
        g_active_lang = BU_LANG_EN;
    } else {
        g_active_lang = BU_LANG_ZH;
    }
    return 0;
}

BuLang bu_lang_get(void) {
    if (!g_lang_inited) (void)bu_lang_reload();
    return g_active_lang;
}

int bu_lang_set(BuLang lang) {
    g_active_lang = (lang == BU_LANG_EN) ? BU_LANG_EN : BU_LANG_ZH;
    g_lang_inited = 1;

    char cfg_dir[BI_MAX_PATH] = "";
    (void)bi_resolve_asset_path(BI_ASSET_CONFIG_DIR, "/mnt/SDCARD/System/bricktodap",
                                cfg_dir, sizeof(cfg_dir));
    if (cfg_dir[0]) {
        mkdir("/mnt/SDCARD/System", 0755);
        mkdir(cfg_dir, 0755);
    }
    char path[BI_MAX_PATH + 32];
    snprintf(path, sizeof(path), "%s/lang.conf", cfg_dir[0] ? cfg_dir : "/mnt/SDCARD/System/bricktodap");
    const char *body = (g_active_lang == BU_LANG_EN) ? "en\n" : "zh\n";
    (void)bi_write_file_atomic(path, body, strlen(body));
    g_last_ipc_rev = bi_theme_bump_rev();
    return 0;
}

const char *bu_tr(const char *zh, const char *en) {
    if (bu_lang_get() == BU_LANG_EN) {
        return en ? en : (zh ? zh : "");
    }
    return zh ? zh : (en ? en : "");
}

static void ensure_theme_loaded(void) {
    if (g_theme_inited) return;
    g_theme_inited = 1;
    (void)bu_lang_reload();
    char skin_id[64];
    read_active_conf(skin_id, sizeof(skin_id), g_active_palette, sizeof(g_active_palette));
    if (load_active_combo(skin_id, g_active_palette, &g_active_theme) != 0) {
        bu_theme_init_default(&g_active_theme);
        if (g_active_palette[0]) (void)bu_palette_apply(g_active_palette, &g_active_theme);
    }
    g_last_ipc_rev = bi_theme_read_rev();
    g_active_theme.revision = g_last_ipc_rev ? g_last_ipc_rev : 1u;
}

const char *bu_palette_active_id(void) {
    ensure_theme_loaded();
    return g_active_palette;
}

int bu_palette_set_active(const char *palette_id) {
    ensure_theme_loaded();
    const char *pid = (palette_id && strcmp(palette_id, "none") != 0) ? palette_id : "";
    BuTheme *next = (BuTheme *)malloc(sizeof(BuTheme));
    if (!next) return -1;
    if (load_active_combo(g_active_theme.meta.id, pid, next) != 0 ||
        (pid[0] && strcmp(next->palette_id, pid) != 0)) {
        free(next);
        return -1;
    }
    (void)write_active_conf(next->meta.id, pid);
    snprintf(g_active_palette, sizeof(g_active_palette), "%s", pid);
    uint32_t rev = bi_theme_bump_rev();
    next->revision = rev ? rev : (g_active_theme.revision + 1u);
    next->reduced_motion = g_active_theme.reduced_motion;
    g_active_theme = *next;
    free(next);
    g_last_ipc_rev = rev;
    notify_theme_changed();
    return 0;
}

int bu_theme_set_active_skin(const char *skin_id) {
    if (!skin_id || !skin_id[0]) return -1;
    ensure_theme_loaded();
    BuTheme *next = (BuTheme *)malloc(sizeof(BuTheme));
    if (!next) return -1;
    if (bu_theme_load_skin(skin_id, next) != 0) {
        free(next);
        return -1;
    }
    if (g_active_palette[0]) (void)bu_palette_apply(g_active_palette, next);
    (void)write_active_conf(skin_id, g_active_palette);

    uint32_t rev = bi_theme_bump_rev();
    next->revision = rev ? rev : (g_active_theme.revision + 1u);
    g_active_theme = *next;
    free(next);
    g_theme_inited = 1;
    g_last_ipc_rev = rev;
    notify_theme_changed();
    return 0;
}

const BuTheme *bu_theme_get_active(void) {
    ensure_theme_loaded();
    return &g_active_theme;
}

int bu_theme_reload_if_changed(void) {
    ensure_theme_loaded();
    uint32_t rev = bi_theme_read_rev();
    if (rev == 0 || rev == g_last_ipc_rev) return 0;

    BuLang prev_lang = g_active_lang;
    (void)bu_lang_reload();
    int lang_changed = (g_active_lang != prev_lang);

    char skin_id[64];
    read_active_conf(skin_id, sizeof(skin_id), g_active_palette, sizeof(g_active_palette));
    BuTheme *next = (BuTheme *)malloc(sizeof(BuTheme));
    if (!next) {
        g_last_ipc_rev = rev;
        return lang_changed ? 1 : 0;
    }
    if (load_active_combo(skin_id, g_active_palette, next) != 0) {
        if (!lang_changed) {
            free(next);
            g_last_ipc_rev = rev;
            return 0;
        }
        *next = g_active_theme;
    }

    g_last_ipc_rev = rev;
    next->revision = rev;
    next->reduced_motion = g_active_theme.reduced_motion;
    g_active_theme = *next;
    free(next);
    notify_theme_changed();
    return 1;
}

void bu_theme_set_reduced_motion(int enabled) {
    ensure_theme_loaded();
    g_active_theme.reduced_motion = (enabled != 0);
}

BuColor bu_theme_color(BuColorToken tok) {
    ensure_theme_loaded();
    if (tok < 0 || tok >= BU_COL_COUNT) tok = BU_COL_TEXT;
    return g_active_theme.colors[tok];
}

const char *bu_theme_asset_path(BuAssetSlot slot) {
    ensure_theme_loaded();
    if (slot < 0 || slot >= BU_ASSET_COUNT) return "";
    return g_active_theme.assets[slot];
}

void bu_theme_register_change_cb(BuThemeChangeCb cb, void *userdata) {
    if (!cb) return;
    for (int i = 0; i < MAX_THEME_CBS; i++) {
        if (g_cbs[i].cb == cb && g_cbs[i].userdata == userdata) return;
    }
    for (int i = 0; i < MAX_THEME_CBS; i++) {
        if (!g_cbs[i].cb) {
            g_cbs[i].cb = cb;
            g_cbs[i].userdata = userdata;
            return;
        }
    }
}

/* =========================================================================
 * Layer 2: Universal Element Placement & Dotted Custom Properties
 * ========================================================================= */

int bu_skin_elem(const char *screen_id, const char *elem_id,
                 const BuElemSpec *fallback, BuElemSpec *out) {
    ensure_theme_loaded();
    if (!out) return 0;
    if (fallback) *out = *fallback;
    else bu_elem_spec_default(out);

    if (!screen_id || !elem_id) return 0;
    for (int i = 0; i < g_active_theme.elem_count; i++) {
        const BuElemEntry *ent = &g_active_theme.elems[i];
        if (strcmp(ent->screen_id, screen_id) == 0 &&
            strcmp(ent->elem_id, elem_id) == 0) {
            const BuElemSpec *ov = &ent->spec;
            uint32_t m = ent->field_mask;
            if (m & EF_VISIBLE)     out->visible = ov->visible;
            if (m & EF_Z)           out->z_index = ov->z_index;
            if (m & EF_ANCHOR)      out->anchor = ov->anchor;
            if (m & EF_X)           { out->x = ov->x; out->x_is_pct = ov->x_is_pct; }
            if (m & EF_Y)           { out->y = ov->y; out->y_is_pct = ov->y_is_pct; }
            if (m & EF_W)           { out->w = ov->w; out->w_is_pct = ov->w_is_pct; }
            if (m & EF_H)           { out->h = ov->h; out->h_is_pct = ov->h_is_pct; }
            if (m & EF_PAD_X)       out->pad_x = ov->pad_x;
            if (m & EF_PAD_Y)       out->pad_y = ov->pad_y;
            if (m & EF_RADIUS)      out->radius = ov->radius;
            if (m & EF_BORDER_W)    out->border_w = ov->border_w;
            if (m & EF_ALPHA)       out->alpha = ov->alpha;
            if (m & EF_ALIGN)       out->align = ov->align;
            if (m & EF_FONT)        out->font = ov->font;
            if (m & EF_FG)          { out->has_fg = 1; out->fg = ov->fg; }
            if (m & EF_BG)          { out->has_bg = 1; out->bg = ov->bg; }
            if (m & EF_BORDER_COL)  { out->has_border = 1; out->border_col = ov->border_col; }
            if (m & EF_SCALE_FOCUS) out->scale_focus = ov->scale_focus;
            if (m & EF_CLIP)        out->clip_children = ov->clip_children;
            if (m & EF_BG_ASSET)    snprintf(out->bg_asset, sizeof(out->bg_asset), "%s", ov->bg_asset);
            if (m & EF_BG_SLICE)    out->bg_slice = ov->bg_slice;
            if (m & EF_STYLE)       snprintf(out->custom_style, sizeof(out->custom_style), "%s", ov->custom_style);
            return 1;
        }
    }
    return 0;
}

void bu_skin_elem_rect(const BuElemSpec *spec,
                       int px, int py, int pw, int ph,
                       int *out_x, int *out_y, int *out_w, int *out_h) {
    if (!spec) return;
    int w = spec->w_is_pct ? (pw * spec->w) / 1000 : spec->w;
    int h = spec->h_is_pct ? (ph * spec->h) / 1000 : spec->h;
    int ox = spec->x_is_pct ? (pw * spec->x) / 1000 : spec->x;
    int oy = spec->y_is_pct ? (ph * spec->y) / 1000 : spec->y;

    int x = px + ox, y = py + oy;
    switch (spec->anchor) {
    case BU_ANCHOR_TL: x = px + ox;               y = py + oy;               break;
    case BU_ANCHOR_TC: x = px + (pw - w) / 2 + ox; y = py + oy;              break;
    case BU_ANCHOR_TR: x = px + pw - w + ox;      y = py + oy;               break;
    case BU_ANCHOR_ML: x = px + ox;               y = py + (ph - h) / 2 + oy;break;
    case BU_ANCHOR_MC: x = px + (pw - w) / 2 + ox; y = py + (ph - h) / 2 + oy;break;
    case BU_ANCHOR_MR: x = px + pw - w + ox;      y = py + (ph - h) / 2 + oy;break;
    case BU_ANCHOR_BL: x = px + ox;               y = py + ph - h + oy;      break;
    case BU_ANCHOR_BC: x = px + (pw - w) / 2 + ox; y = py + ph - h + oy;     break;
    case BU_ANCHOR_BR: x = px + pw - w + ox;      y = py + ph - h + oy;      break;
    }
    if (out_x) *out_x = x;
    if (out_y) *out_y = y;
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
}

static const BuCustomProp *find_prop(const char *key) {
    ensure_theme_loaded();
    if (!key) return NULL;
    for (int i = 0; i < g_active_theme.prop_count; i++) {
        if (strcmp(g_active_theme.props[i].key, key) == 0) {
            return &g_active_theme.props[i];
        }
    }
    return NULL;
}

int bu_skin_prop_int(const char *key, int def_val) {
    const BuCustomProp *p = find_prop(key);
    return p ? p->i_val : def_val;
}

float bu_skin_prop_float(const char *key, float def_val) {
    const BuCustomProp *p = find_prop(key);
    return p ? p->f_val : def_val;
}

const char *bu_skin_prop_str(const char *key, const char *def_val) {
    const BuCustomProp *p = find_prop(key);
    return (p && p->s_val[0]) ? p->s_val : def_val;
}

BuColor bu_skin_prop_color(const char *key, BuColor def_val) {
    const BuCustomProp *p = find_prop(key);
    return (p && p->kind == BU_PROP_COLOR) ? p->c_val : def_val;
}

/* =========================================================================
 * Layer 3: Animation Easing, Rect Application & Reactive LED Evaluator
 * ========================================================================= */

float bu_anim_ease(BuEaseKind ease, float t) {
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;

    switch (ease) {
    case BU_EASE_LINEAR:
        return t;
    case BU_EASE_OUT_QUAD: {
        float u = 1.0f - t;
        return 1.0f - u * u;
    }
    case BU_EASE_IN_OUT_QUAD:
        return (t < 0.5f) ? (2.0f * t * t) : (1.0f - powf(-2.0f * t + 2.0f, 2.0f) * 0.5f);
    case BU_EASE_OUT_CUBIC: {
        float u = 1.0f - t;
        return 1.0f - u * u * u;
    }
    case BU_EASE_OUT_EXPO:
        return 1.0f - powf(2.0f, -10.0f * t);
    case BU_EASE_OUT_BACK: {
        const float c1 = 1.70158f;
        const float c3 = c1 + 1.0f;
        float u = t - 1.0f;
        return 1.0f + c3 * u * u * u + c1 * u * u;
    }
    case BU_EASE_SPRING: {
        float damp = expf(-6.0f * t);
        return 1.0f - damp * cosf(t * (float)(3.0 * M_PI));
    }
    case BU_EASE_STEP:
    default:
        return (t >= 1.0f) ? 1.0f : 0.0f;
    }
}

static int g_anim_pending = 0;

int bu_anim_take_pending(void) {
    int p = g_anim_pending;
    g_anim_pending = 0;
    return p;
}

void bu_anim_eval(const BuAnimSpec *spec, uint32_t elapsed_ms,
                  int reduced_motion, BuAnimEval *out) {
    if (!out) return;
    if (spec && !spec->loop && spec->effect != BU_ANIM_NONE && spec->duration_ms > 0 && !reduced_motion &&
        elapsed_ms < spec->delay_ms + spec->duration_ms) {
        g_anim_pending = 1;
    }
    memset(out, 0, sizeof(*out));
    out->scale = 1.0f;
    out->alpha_mul = 1.0f;
    out->finished = 1;

    if (!spec || spec->effect == BU_ANIM_NONE || spec->duration_ms == 0 ||
        (reduced_motion && !spec->loop)) {
        out->progress = 1.0f;
        return;
    }

    if (elapsed_ms < spec->delay_ms) {
        out->progress = 0.0f;
        out->finished = 0;
        if (spec->effect == BU_ANIM_FADE || spec->effect == BU_ANIM_ZOOM_FADE) {
            out->alpha_mul = 0.0f;
        }
        return;
    }

    uint32_t active_ms = elapsed_ms - spec->delay_ms;
    float raw_t;
    if (spec->loop) {
        uint32_t cycle = active_ms % spec->duration_ms;
        float half = (float)cycle / (float)spec->duration_ms;
        raw_t = (half < 0.5f) ? (half * 2.0f) : (2.0f - half * 2.0f);
        out->finished = 0;
    } else if (active_ms >= spec->duration_ms) {
        raw_t = 1.0f;
        out->finished = 1;
    } else {
        raw_t = (float)active_ms / (float)spec->duration_ms;
        out->finished = 0;
    }

    float p = bu_anim_ease(spec->ease, raw_t);
    out->progress = p;
    float inv = 1.0f - p;
    float dist = (spec->distance_px != 0.0f) ? spec->distance_px : 24.0f;
    float s0 = (spec->scale_from > 0.0f) ? spec->scale_from : 0.94f;
    float s1 = (spec->scale_to > 0.0f)   ? spec->scale_to   : 1.0f;

    switch (spec->effect) {
    case BU_ANIM_FADE:
        out->alpha_mul = (p < 0.0f) ? 0.0f : ((p > 1.0f) ? 1.0f : p);
        break;
    case BU_ANIM_SLIDE_UP:
        out->dy = dist * inv;
        out->alpha_mul = (p < 0.0f) ? 0.0f : ((p > 1.0f) ? 1.0f : p);
        break;
    case BU_ANIM_SLIDE_DOWN:
        out->dy = -dist * inv;
        out->alpha_mul = (p < 0.0f) ? 0.0f : ((p > 1.0f) ? 1.0f : p);
        break;
    case BU_ANIM_SLIDE_LEFT:
        out->dx = dist * inv;
        out->alpha_mul = (p < 0.0f) ? 0.0f : ((p > 1.0f) ? 1.0f : p);
        break;
    case BU_ANIM_SLIDE_RIGHT:
        out->dx = -dist * inv;
        out->alpha_mul = (p < 0.0f) ? 0.0f : ((p > 1.0f) ? 1.0f : p);
        break;
    case BU_ANIM_SCALE:
        out->scale = s0 + (s1 - s0) * p;
        break;
    case BU_ANIM_ZOOM_FADE:
        out->scale = s0 + (s1 - s0) * p;
        out->alpha_mul = (p < 0.0f) ? 0.0f : ((p > 1.0f) ? 1.0f : p);
        break;
    case BU_ANIM_GLOW_PULSE:
        out->glow_alpha = p;
        break;
    case BU_ANIM_ROTATE:
        out->angle_deg = 360.0f * p;
        break;
    case BU_ANIM_SHIMMER:
        out->glow_alpha = p;
        break;
    default:
        break;
    }
}

void bu_anim_apply_rect(const BuAnimEval *ev,
                        int in_x, int in_y, int in_w, int in_h,
                        int *out_x, int *out_y, int *out_w, int *out_h) {
    if (!ev) {
        if (out_x) *out_x = in_x;
        if (out_y) *out_y = in_y;
        if (out_w) *out_w = in_w;
        if (out_h) *out_h = in_h;
        return;
    }
    int nw = (int)((float)in_w * ev->scale + 0.5f);
    int nh = (int)((float)in_h * ev->scale + 0.5f);
    int cx = in_x + in_w / 2 + (int)(ev->dx + 0.5f);
    int cy = in_y + in_h / 2 + (int)(ev->dy + 0.5f);
    if (out_x) *out_x = cx - nw / 2;
    if (out_y) *out_y = cy - nh / 2;
    if (out_w) *out_w = nw;
    if (out_h) *out_h = nh;
}

const BuAnimSpec *bu_theme_anim(BuAnimSlot slot) {
    ensure_theme_loaded();
    if (slot < 0 || slot >= BU_ANIM_SLOT_COUNT) slot = BU_ANIM_SCREEN_TRANSITION;
    return &g_active_theme.anims[slot];
}

const BuPopupStyle *bu_theme_popup_style(void) {
    ensure_theme_loaded();
    return &g_active_theme.popup;
}

static void hsv_to_rgb(float h, float s, float v, uint8_t *r, uint8_t *g, uint8_t *b) {
    float c = v * s;
    float x = c * (1.0f - fabsf(fmodf(h * 6.0f, 2.0f) - 1.0f));
    float m = v - c;
    float rr = 0, gg = 0, bb = 0;
    int seg = ((int)(h * 6.0f)) % 6;
    switch (seg) {
    case 0: rr = c; gg = x; break;
    case 1: rr = x; gg = c; break;
    case 2: gg = c; bb = x; break;
    case 3: gg = x; bb = c; break;
    case 4: rr = x; bb = c; break;
    case 5: rr = c; bb = x; break;
    }
    *r = (uint8_t)((rr + m) * 255.0f + 0.5f);
    *g = (uint8_t)((gg + m) * 255.0f + 0.5f);
    *b = (uint8_t)((bb + m) * 255.0f + 0.5f);
}

void bu_theme_led_eval(const BuTheme *theme, BuLedTrigger trig,
                       uint32_t now_ms, float vu_l, float vu_r,
                       BuColor album_accent, int level_pct,
                       uint8_t out_r[BP_RGB_LED_COUNT],
                       uint8_t out_g[BP_RGB_LED_COUNT],
                       uint8_t out_b[BP_RGB_LED_COUNT]) {
    if (!out_r || !out_g || !out_b) return;
    memset(out_r, 0, BP_RGB_LED_COUNT);
    memset(out_g, 0, BP_RGB_LED_COUNT);
    memset(out_b, 0, BP_RGB_LED_COUNT);

    if (!theme) theme = bu_theme_get_active();
    if (trig < 0 || trig >= BU_LED_TRIG_COUNT) trig = BU_LED_TRIG_IDLE;
    const BuLedRule *rule = &theme->led[trig];
    if (rule->effect == BU_LED_FX_OFF || rule->brightness_pct <= 0) return;

    BuColor base = rule->use_album_art ? album_accent
                 : (rule->use_accent ? theme->colors[BU_COL_ACCENT] : rule->color_a);
    float master = (float)rule->brightness_pct / 100.0f;
    uint32_t spd = rule->speed_ms ? rule->speed_ms : 2000u;
    float phase = (float)(now_ms % spd) / (float)spd;

    for (int i = 0; i < BP_RGB_LED_COUNT; i++) {
        if (rule->zone_mask != 0 && !(rule->zone_mask & (1u << i))) continue;
        float k = 1.0f;
        uint8_t cr = base.r, cg = base.g, cb = base.b;

        switch (rule->effect) {
        case BU_LED_FX_STATIC:
            k = 1.0f;
            break;
        case BU_LED_FX_BREATH:
            k = 0.20f + 0.80f * (0.5f - 0.5f * cosf(phase * (float)(2.0 * M_PI)));
            break;
        case BU_LED_FX_ALBUM_GLOW:
            cr = album_accent.r; cg = album_accent.g; cb = album_accent.b;
            k = 0.45f + 0.55f * ((vu_l + vu_r) * 0.5f);
            break;
        case BU_LED_FX_VU_STEREO:
            if (i < 4)       k = 0.15f + 0.85f * (vu_l * ((float)(4 - i) / 4.0f));
            else if (i < 8)  k = 0.15f + 0.85f * (vu_r * ((float)(i - 3) / 4.0f));
            else if (i == 10 || i == 11) k = 0.20f + 0.80f * vu_l;
            else if (i == 12 || i == 13) k = 0.20f + 0.80f * vu_r;
            else             k = 0.20f + 0.60f * ((vu_l + vu_r) * 0.5f);
            break;
        case BU_LED_FX_MARQUEE:
            hsv_to_rgb(fmodf(phase + (float)i / (float)BP_RGB_LED_COUNT, 1.0f),
                       0.90f, 1.0f, &cr, &cg, &cb);
            k = 1.0f;
            break;
        case BU_LED_FX_CHASE: {
            int head = (int)(phase * (float)BP_RGB_LED_COUNT) % BP_RGB_LED_COUNT;
            k = (i == head) ? 1.0f : ((i == (head + BP_RGB_LED_COUNT - 1) % BP_RGB_LED_COUNT) ? 0.35f : 0.05f);
            break;
        }
        case BU_LED_FX_RIPPLE: {
            float center = 3.5f;
            float dist = fabsf((float)(i < 8 ? i : (i - 6)) - center) / 4.0f;
            float wave = 1.0f - fabsf(phase - dist * 0.6f) * 2.5f;
            k = (wave > 0.0f) ? wave : 0.0f;
            break;
        }
        case BU_LED_FX_VOLUME_BAR:
        case BU_LED_FX_BATTERY_BAR: {
            int pct = level_pct < 0 ? 0 : (level_pct > 100 ? 100 : level_pct);
            int lit = (pct * 8 + 50) / 100;
            if (pct > 0 && lit == 0) lit = 1;
            k = (i < 8) ? ((i < lit) ? 1.0f : 0.05f) : 0.25f;
            break;
        }
        default:
            k = 0.0f;
            break;
        }

        if (k < 0.0f) k = 0.0f;
        if (k > 1.0f) k = 1.0f;
        k *= master;
        out_r[i] = (uint8_t)((float)cr * k + 0.5f);
        out_g[i] = (uint8_t)((float)cg * k + 0.5f);
        out_b[i] = (uint8_t)((float)cb * k + 0.5f);
    }
}

/* =========================================================================
 * SDL Texture Helpers (skipped under BRICK_UI_NO_SDL)
 * ========================================================================= */

#ifndef BRICK_UI_NO_SDL

SDL_Color bu_theme_color_sdl(BuColorToken tok) {
    return bu_color_to_sdl(bu_theme_color(tok));
}

void bu_theme_invalidate_asset_textures(void) {
    for (int i = 0; i < BU_ASSET_COUNT; i++) {
        if (g_asset_tex[i].tex) {
            bu_tex_defer_destroy(g_asset_tex[i].tex);
            g_asset_tex[i].tex = NULL;
        }
        g_asset_tex[i].path[0] = '\0';
    }
    for (int i = 0; i < PATH_TEX_CACHE_N; i++) {
        if (g_path_tex[i].tex) {
            bu_tex_defer_destroy(g_path_tex[i].tex);
            g_path_tex[i].tex = NULL;
        }
        g_path_tex[i].path[0] = '\0';
    }
    g_path_tex_next = 0;
}

SDL_Texture *bu_skin_asset_texture_by_path(const char *rel_or_abs_path) {
    if (!rel_or_abs_path || !rel_or_abs_path[0] || !bu_gfx_renderer()) return NULL;
    char full[BU_PATH_MAX];
    const BuTheme *t = bu_theme_get_active();
    resolve_skin_rel_path(t->meta.dir_path, rel_or_abs_path, full, sizeof(full));

    for (int i = 0; i < PATH_TEX_CACHE_N; i++) {
        if (g_path_tex[i].tex && strcmp(g_path_tex[i].path, full) == 0) {
            return g_path_tex[i].tex;
        }
    }

    FILE *f = fopen(full, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 4 * 1024 * 1024) {
        fclose(f);
        return NULL;
    }
    uint8_t *buf = malloc((size_t)sz);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t nr = fread(buf, 1, (size_t)sz, f);
    fclose(f);

    int w = 0, h = 0;
    uint8_t *rgba = bu_decode_image_rgba(buf, nr, 0, 0, &w, &h, NULL);
    free(buf);
    if (!rgba) return NULL;
    SDL_Texture *tex = bu_tex_from_rgba(rgba, w, h);
    free(rgba);
    if (tex) {
        int slot = g_path_tex_next;
        g_path_tex_next = (g_path_tex_next + 1) % PATH_TEX_CACHE_N;
        if (g_path_tex[slot].tex) bu_tex_defer_destroy(g_path_tex[slot].tex);
        snprintf(g_path_tex[slot].path, sizeof(g_path_tex[slot].path), "%s", full);
        g_path_tex[slot].tex = tex;
    }
    return tex;
}

SDL_Texture *bu_theme_asset_texture(BuAssetSlot slot) {
    if (slot < 0 || slot >= BU_ASSET_COUNT) return NULL;
    const char *p = bu_theme_asset_path(slot);
    if (!p || !p[0]) return NULL;
    if (g_asset_tex[slot].tex && strcmp(g_asset_tex[slot].path, p) == 0) {
        return g_asset_tex[slot].tex;
    }
    if (g_asset_tex[slot].tex) {
        bu_tex_defer_destroy(g_asset_tex[slot].tex);
        g_asset_tex[slot].tex = NULL;
    }
    SDL_Texture *tex = bu_skin_asset_texture_by_path(p);
    if (tex) {
        snprintf(g_asset_tex[slot].path, sizeof(g_asset_tex[slot].path), "%s", p);
        g_asset_tex[slot].tex = tex;
    }
    return tex;
}

#endif /* BRICK_UI_NO_SDL */
