#ifndef PAD_UI_VIEW_H
#define PAD_UI_VIEW_H

#include "bt_hid.h"
#include "pad_mapper.h"

#include <stdint.h>

/* Draws the waiting / pairing screen (left handheld BT illustration + right pairing steps / paired host list). */
void pad_ui_draw_waiting(const BtHidStatus *st, const PadCfg *cfg, int host_sel);

/* Draws the active connected screen:
 * - PAD_MODE_GAMEPAD : live TrimUI Brick button & D-Pad/Stick visualizer + status badges
 * - PAD_MODE_MEDIA / PAD_MODE_KEYBOARD : 2-column 10-key live-highlighted cheat-sheet cards */
void pad_ui_draw_connected(const BtHidStatus *st, const PadCfg *cfg,
                           const PadRawState *raw, int hold_locked);

/* Link signal shown on the connected screen; returns 1 when what is shown changed. */
int pad_ui_set_signal(int known, int db);

/* Returns localized short label for the current control mode. */
const char *pad_ui_mode_label(const PadCfg *cfg);

#endif
