#ifndef BRICKTODAP_HOME_VIEW_H
#define BRICKTODAP_HOME_VIEW_H

/*
 * Theme-driven desktop home screen.
 *
 * The active skin's layout.home_layout picks one of the "record machine"
 * layouts (turntable / jewel_cd / cassette / magazine / petal); every other
 * value falls back to the turntable. Colours always come from the global
 * palette, motion from animations.focus_move / cover_change.
 *
 * Power rules: continuous animation (platter, reels, petals) only advances
 * while the screen is on, not dimmed, and something is actually moving;
 * home_view_frame_ms() tells the main loop when (and how often) to redraw.
 */

#include "brick_ipc.h"
#include "brick_platform.h"

#include <stdint.h>

/* Six card slots in every layout. Slots 0..4 are user-assignable (home_cards.conf),
 * the last slot is always "All Apps" so the editor stays reachable. */
#define HV_ITEM_COUNT   6
#define HV_USER_SLOTS   5
#define HV_SLOT_ALL     5

/* What a card launches */
typedef enum {
    HV_K_SONATA = 0,
    HV_K_KIKOERU,
    HV_K_JELLYFIN,
    HV_K_SETTINGS,
    HV_K_MTP,
    HV_K_ALL_APPS,
    HV_K_APP          /* Any other /Apps entry, by registry id */
} HvKind;

typedef struct {
    HvKind kind;
    int    installed;   /* App kinds: present in /Apps */
    char   app_id[64];  /* HV_K_APP: registry id */
    char   title[96];   /* HV_K_APP: label */
    char   sub[96];     /* HV_K_APP: description */
} HvCard;

typedef struct {
    const BiPlayerState *play;
    int                  has_player;
    HvCard               cards[HV_ITEM_COUNT];
    int                  mtp_active;
    int                  focus_visible;/* 0 while a popup owns input */
} HvModel;

void home_view_shutdown(void);

/* Display name of a card (localised for built-ins, label for apps) */
const char *home_view_card_title(const HvCard *c);

/* Letter drawn on a card's icon */
void home_view_card_glyph(const HvCard *c, char out[8]);

/* Where card i is drawn while selected, for the launch transition */
void home_view_card_frame(uint32_t now_ms, int i, BiSplashFrom *out);

/* Directional navigation inside the active layout; returns the new selection */
int  home_view_nav(int sel, BpButton dir);

/* Advance clocks / transitions and sync the exported cover. anim_allowed = screen on && !dim. */
void home_view_update(uint32_t now_ms, const HvModel *m, int sel, int anim_allowed);

/* Redraw interval in ms while something on screen is moving, 0 when the view is static */
int  home_view_frame_ms(uint32_t now_ms);

void home_view_render(uint32_t now_ms, const HvModel *m, int sel);

#endif
