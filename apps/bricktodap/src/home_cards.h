#ifndef BRICKTODAP_HOME_CARDS_H
#define BRICKTODAP_HOME_CARDS_H

/*
 * User-assignable home cards.
 *
 * Slots 1..5 of every layout can hold a built-in (Sonata / Kikoeru / Jellyfin /
 * Settings / USB Music) or any app from /Apps; slot 6 stays "All Apps" so the
 * editor (opened with Y inside the All Apps sheet) is always reachable.
 * Persisted to /mnt/SDCARD/System/bricktodap/home_cards.conf; a missing or broken
 * file means the stock layout.
 */

#include "app_registry.h"
#include "home_view.h"

#include <stdint.h>

typedef struct {
    int open;
    int focus;   /* 0 = slot column, 1 = app list */
    int slot;    /* 0..HV_USER_SLOTS-1, HV_USER_SLOTS = "restore default" row */
    int pick;    /* Highlighted candidate in the app list */
} HcEditor;

void hc_load(void);
void hc_build(HvCard out[HV_ITEM_COUNT], const BtAppEntry *apps, int app_count);

void hc_editor_open(HcEditor *e);
/* Returns 1 when the slot assignment changed (caller rebuilds the cards) */
int  hc_editor_input(HcEditor *e, const BpInputEvent *ev, const BtAppEntry *apps, int app_count);
void hc_editor_render(const HcEditor *e, const BtAppEntry *apps, int app_count);

#endif
