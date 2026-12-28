#define _POSIX_C_SOURCE 200809L
#include "pad_input.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef BRICK_GAMEPAD_NO_HW_INPUT
#include <linux/joystick.h>
#endif

#define PAD_BIT(b)      (1u << (unsigned)(b))
#define PAD_DEADZONE    16000
#define PAD_REPEAT_INIT BP_REPEAT_DELAY_MS
#define PAD_REPEAT_STEP BP_REPEAT_STEP_MS

void pad_fsm_init(PadInputFsm *fsm) {
    if (!fsm) return;
    memset(fsm, 0, sizeof(*fsm));
    fsm->ui_held_dir = -1;
}

void pad_fsm_set_passthrough(PadInputFsm *fsm, int on, uint32_t now_ms) {
    if (!fsm) return;
    int next = on ? 1 : 0;
    if (fsm->passthrough == next) return;
    fsm->passthrough      = next;
    fsm->menu_down        = 0;
    fsm->menu_consumed    = (fsm->raw_mask & PAD_BIT(BP_BTN_MENU)) ? 1 : 0;
    fsm->menu_down_ms     = now_ms;
    fsm->menu_pulse_until = 0;
    fsm->ui_held_dir      = -1;
    fsm->prev_mask        = fsm->raw_mask;
    fsm->effective_valid  = 0;
    /* Keys still held from the local UI (e.g. B that closed the menu) must not reach the host. */
    fsm->suppress_mask    = next ? fsm->raw_mask : 0;
}

static int is_dir_btn(BpButton b) {
    return b == BP_BTN_UP || b == BP_BTN_DOWN || b == BP_BTN_LEFT || b == BP_BTN_RIGHT;
}

PadSpecialAction pad_fsm_step(PadInputFsm *fsm, uint32_t raw_mask, int fn_on,
                              int fn_is_hold, uint32_t now_ms,
                              int *out_hid_dirty, int *out_fn_changed,
                              BpInputEvent *out_ui_ev, int max_ui_ev, int *out_ui_n) {
    if (out_hid_dirty)  *out_hid_dirty  = 0;
    if (out_fn_changed) *out_fn_changed = 0;
    if (out_ui_n)       *out_ui_n       = 0;
    if (!fsm) return PAD_ACT_NONE;

    int fn = fn_on ? 1 : 0;
    if (fn != fsm->prev_fn_on) {
        fsm->prev_fn_on = fn;
        fsm->fn_on = fn;
        if (out_fn_changed) *out_fn_changed = 1;
    }
    fsm->raw_mask = raw_mask;
    fsm->suppress_mask &= raw_mask;

    if (fsm->passthrough) {
        PadSpecialAction act = PAD_ACT_NONE;
        int menu_now  = (raw_mask & PAD_BIT(BP_BTN_MENU))  != 0;
        int start_now = (raw_mask & PAD_BIT(BP_BTN_START)) != 0;

        if (!menu_now) {
            if (fsm->menu_down && !fsm->menu_consumed) {
                /* Short tap on MENU: emit a synthetic Guide/Home press pulse */
                fsm->menu_pulse_until = now_ms + PAD_MENU_PULSE_MS;
            }
            fsm->menu_down = 0;
            fsm->menu_consumed = 0;
        } else {
            if (!fsm->menu_down) {
                fsm->menu_down = 1;
                fsm->menu_down_ms = now_ms;
            }
            if (!fsm->menu_consumed) {
                if (start_now || (uint32_t)(now_ms - fsm->menu_down_ms) >= PAD_MENU_HOLD_MS) {
                    fsm->menu_consumed = 1;
                    fsm->menu_pulse_until = 0;
                    act = PAD_ACT_OPEN_MENU;
                }
            }
        }

        PadRawState eff;
        memset(&eff, 0, sizeof(eff));
        eff.fn_on = fn;

        if (act == PAD_ACT_OPEN_MENU || (fn_is_hold && fn)) {
            eff.btn_mask = 0;
        } else {
            /* Suppress raw MENU while deciding short-tap vs hold/chord */
            eff.btn_mask = raw_mask & ~(PAD_BIT(BP_BTN_MENU) | fsm->suppress_mask);
            if (fsm->menu_pulse_until != 0) {
                if ((int32_t)(fsm->menu_pulse_until - now_ms) > 0) {
                    eff.btn_mask |= PAD_BIT(BP_BTN_MENU);
                } else {
                    fsm->menu_pulse_until = 0;
                }
            }
        }

        if (!fsm->effective_valid ||
            eff.btn_mask != fsm->effective.btn_mask ||
            eff.fn_on    != fsm->effective.fn_on) {
            fsm->effective = eff;
            fsm->effective_valid = 1;
            if (out_hid_dirty) *out_hid_dirty = 1;
        }
        fsm->prev_mask = raw_mask;
        return act;
    }

    /* Local UI navigation mode: edge-detect raw_mask into BpInputEvent stream */
    int cnt = 0;
    uint32_t pressed  = raw_mask & ~fsm->prev_mask;
    uint32_t released = fsm->prev_mask & ~raw_mask;
    fsm->prev_mask = raw_mask;

    static const BpButton k_order[] = {
        BP_BTN_UP, BP_BTN_DOWN, BP_BTN_LEFT, BP_BTN_RIGHT,
        BP_BTN_A, BP_BTN_B, BP_BTN_X, BP_BTN_Y,
        BP_BTN_L1, BP_BTN_R1, BP_BTN_L2, BP_BTN_R2,
        BP_BTN_SELECT, BP_BTN_START, BP_BTN_MENU, BP_BTN_F1, BP_BTN_F2
    };
    for (size_t i = 0; i < sizeof(k_order) / sizeof(k_order[0]) && cnt < max_ui_ev; i++) {
        BpButton b = k_order[i];
        uint32_t bit = PAD_BIT(b);
        if (pressed & bit) {
            if (is_dir_btn(b)) {
                out_ui_ev[cnt++] = (BpInputEvent){ .kind = BP_EV_DIR_PRESS, .btn = b, .value = 1 };
                fsm->ui_held_dir  = (int)b;
                fsm->ui_repeat_at = now_ms + PAD_REPEAT_INIT;
            } else {
                out_ui_ev[cnt++] = (BpInputEvent){ .kind = BP_EV_PRESS, .btn = b, .value = 1 };
            }
        } else if ((released & bit) && is_dir_btn(b)) {
            out_ui_ev[cnt++] = (BpInputEvent){ .kind = BP_EV_DIR_RELEASE, .btn = b, .value = 0 };
            if (fsm->ui_held_dir == (int)b) fsm->ui_held_dir = -1;
        }
    }

    if (fsm->ui_held_dir >= 0 && cnt < max_ui_ev) {
        if (!(raw_mask & PAD_BIT(fsm->ui_held_dir))) {
            fsm->ui_held_dir = -1;
        } else if ((int32_t)(now_ms - fsm->ui_repeat_at) >= 0) {
            out_ui_ev[cnt++] = (BpInputEvent){
                .kind  = BP_EV_DIR_PRESS,
                .btn   = (BpButton)fsm->ui_held_dir,
                .value = 1
            };
            fsm->ui_repeat_at = now_ms + PAD_REPEAT_STEP;
        }
    }

    if (out_ui_n) *out_ui_n = cnt;
    return PAD_ACT_NONE;
}

/* ---------------- Hardware /dev/input/js0 + FN gpio243 reader ---------------- */

#ifndef BRICK_GAMEPAD_NO_HW_INPUT

static int      s_js_fd = -1;
static int      s_gpio_fd = -1;
static uint32_t s_hw_mask = 0;
static int      s_hw_fn = 0;
static int      s_gpio_ok = 0;
static int      s_ax_x = 0, s_ax_y = 0, s_hat_x = 0, s_hat_y = 0;

static const BpButton k_js_btn_to_bp[12] = {
    BP_BTN_B,      /* 0 */
    BP_BTN_A,      /* 1 */
    BP_BTN_Y,      /* 2 */
    BP_BTN_X,      /* 3 */
    BP_BTN_L1,     /* 4 */
    BP_BTN_R1,     /* 5 */
    BP_BTN_SELECT, /* 6 */
    BP_BTN_START,  /* 7 */
    BP_BTN_MENU,   /* 8 */
    BP_BTN_F1,     /* 9: BTN_THUMBL */
    BP_BTN_F2,     /* 10: BTN_THUMBR */
    BP_BTN_COUNT
};

static int read_fn_gpio(int *out_val) {
    char c = '0';
    ssize_t n = -1;
    if (s_gpio_fd >= 0) {
        n = pread(s_gpio_fd, &c, 1, 0);
        if (n != 1) {
            close(s_gpio_fd);
            s_gpio_fd = -1;
        }
    }
    if (n != 1) {
        int fd = open("/sys/class/gpio/gpio243/value", O_RDONLY | O_CLOEXEC);
        if (fd < 0) return -1;
        n = pread(fd, &c, 1, 0);
        if (n == 1) s_gpio_fd = fd;
        else close(fd);
    }
    if (n != 1) return -1;
    if (out_val) *out_val = (c == '0') ? 1 : 0; /* Brick FN switch is active-low */
    return 0;
}

static void sync_dpad_bits(void) {
    int dx = s_hat_x != 0 ? s_hat_x : s_ax_x;
    int dy = s_hat_y != 0 ? s_hat_y : s_ax_y;
    s_hw_mask &= ~(PAD_BIT(BP_BTN_UP) | PAD_BIT(BP_BTN_DOWN) |
                   PAD_BIT(BP_BTN_LEFT) | PAD_BIT(BP_BTN_RIGHT));
    if (dx < 0) s_hw_mask |= PAD_BIT(BP_BTN_LEFT);
    if (dx > 0) s_hw_mask |= PAD_BIT(BP_BTN_RIGHT);
    if (dy < 0) s_hw_mask |= PAD_BIT(BP_BTN_UP);
    if (dy > 0) s_hw_mask |= PAD_BIT(BP_BTN_DOWN);
}

static void apply_js_event(const struct js_event *ev) {
    uint8_t t = (uint8_t)(ev->type & ~JS_EVENT_INIT);
    if (t == JS_EVENT_BUTTON) {
        if (ev->number < 11) {
            BpButton b = k_js_btn_to_bp[ev->number];
            if (b < BP_BTN_COUNT) {
                if (ev->value) s_hw_mask |= PAD_BIT(b);
                else           s_hw_mask &= ~PAD_BIT(b);
            }
        }
    } else if (t == JS_EVENT_AXIS) {
        int dir = ev->value > PAD_DEADZONE ? 1 : ev->value < -PAD_DEADZONE ? -1 : 0;
        switch (ev->number) {
        case 0: s_ax_x = dir; sync_dpad_bits(); break;
        case 1: s_ax_y = dir; sync_dpad_bits(); break;
        case 6: s_hat_x = dir; sync_dpad_bits(); break;
        case 7: s_hat_y = dir; sync_dpad_bits(); break;
        case 2:
            if (ev->value > PAD_DEADZONE) s_hw_mask |= PAD_BIT(BP_BTN_L2);
            else                          s_hw_mask &= ~PAD_BIT(BP_BTN_L2);
            break;
        case 5:
            if (ev->value > PAD_DEADZONE) s_hw_mask |= PAD_BIT(BP_BTN_R2);
            else                          s_hw_mask &= ~PAD_BIT(BP_BTN_R2);
            break;
        default:
            break;
        }
    }
}

int pad_hw_open(void) {
    if (s_js_fd >= 0) return 0;
    s_hw_mask = 0;
    s_ax_x = s_ax_y = s_hat_x = s_hat_y = 0;
    s_gpio_ok = (read_fn_gpio(&s_hw_fn) == 0);
    s_js_fd = open("/dev/input/js0", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (s_js_fd < 0) return -1;
    /* Drain initial synthetic state */
    struct js_event ev;
    while (read(s_js_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
        if (ev.type & JS_EVENT_INIT) apply_js_event(&ev);
    }
    return 0;
}

void pad_hw_close(void) {
    if (s_js_fd >= 0) {
        close(s_js_fd);
        s_js_fd = -1;
    }
    if (s_gpio_fd >= 0) {
        close(s_gpio_fd);
        s_gpio_fd = -1;
    }
    s_hw_mask = 0;
}

int pad_hw_fd(void) {
    return s_js_fd;
}

/* Stops after each button-state change so a press+release queued together is not merged
 * away; returns 1 when the caller should call again. */
int pad_hw_poll(uint32_t *out_mask, int *out_fn_on) {
    int more = 0;
    if (s_js_fd < 0) (void)pad_hw_open();
    if (s_js_fd >= 0) {
        struct js_event ev;
        for (;;) {
            ssize_t n = read(s_js_fd, &ev, sizeof(ev));
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                pad_hw_close();
                break;
            }
            if (n != (ssize_t)sizeof(ev)) break;
            uint32_t before = s_hw_mask;
            apply_js_event(&ev);
            if (s_hw_mask != before) { more = 1; break; }
        }
    }
    if (s_gpio_ok) (void)read_fn_gpio(&s_hw_fn);
    if (out_mask)  *out_mask  = s_hw_mask;
    if (out_fn_on) *out_fn_on = s_hw_fn;
    return more;
}

#endif /* !BRICK_GAMEPAD_NO_HW_INPUT */
