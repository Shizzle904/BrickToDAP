#ifndef PAD_INPUT_H
#define PAD_INPUT_H

#include "brick_platform.h"
#include "pad_mapper.h"

#include <stdint.h>

#define PAD_MENU_HOLD_MS   800u
#define PAD_MENU_PULSE_MS  60u

typedef enum {
    PAD_ACT_NONE = 0,
    PAD_ACT_OPEN_MENU
} PadSpecialAction;

typedef struct {
    uint32_t raw_mask;          /* Physical buttons currently held */
    uint32_t prev_mask;         /* Previous physical buttons (for UI edge detection) */
    uint32_t suppress_mask;     /* Held when passthrough began; hidden from host until released */
    int      fn_on;             /* Physical FN toggle state */
    int      prev_fn_on;
    int      passthrough;       /* 1 = forwarding to BT host, 0 = local UI navigation */

    /* MENU long-press / chord guard in passthrough mode */
    int      menu_down;
    int      menu_consumed;     /* 1 = already triggered open_menu; ignore until released */
    uint32_t menu_down_ms;
    uint32_t menu_pulse_until;  /* Synthetic short-tap Guide pulse end timestamp */

    /* UI direction key auto-repeat */
    int      ui_held_dir;       /* BpButton (0..3) or -1 */
    uint32_t ui_repeat_at;

    /* Last emitted passthrough state */
    PadRawState effective;
    int         effective_valid;
} PadInputFsm;

void pad_fsm_init(PadInputFsm *fsm);
void pad_fsm_set_passthrough(PadInputFsm *fsm, int on, uint32_t now_ms);

/* Feed latest physical button bitmask + FN state.
 * - In passthrough mode: updates fsm->effective, sets *out_hid_dirty=1 if HID output changed,
 *   and may return PAD_ACT_OPEN_MENU (on MENU hold >= 800ms or MENU+START chord).
 * - In UI mode: fills out_ui_ev[0..max_ui_ev-1] and sets *out_ui_n.
 * - Always sets *out_fn_changed=1 when FN switch toggled. */
PadSpecialAction pad_fsm_step(PadInputFsm *fsm, uint32_t raw_mask, int fn_on,
                              int fn_is_hold, uint32_t now_ms,
                              int *out_hid_dirty, int *out_fn_changed,
                              BpInputEvent *out_ui_ev, int max_ui_ev, int *out_ui_n);

/* Hardware input driver reading /dev/input/js0 + gpio243 directly (no SDL joystick). */
int  pad_hw_open(void);
void pad_hw_close(void);
int  pad_hw_fd(void);
int  pad_hw_poll(uint32_t *out_mask, int *out_fn_on); /* 1 = more events pending */

#endif
