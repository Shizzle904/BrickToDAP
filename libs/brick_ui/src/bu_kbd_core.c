#define _POSIX_C_SOURCE 200809L

#include "bu_internal.h"

#include <stdio.h>
#include <string.h>

static const char *const KBD_ROWS[3][4] = {
    { "1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm._/" },
    { "1234567890", "QWERTYUIOP", "ASDFGHJKL_", "ZXCVBNM:+@" },
    { "!@#$%^&*()", "~`-_=+[]{}", "\\|;:'\",.<>", "/?        " }
};

const char *bu_kbd_row_str(int page, int row) {
    if (page < 0 || page > 2) page = 0;
    if (row < 0 || row > 3) return "";
    return KBD_ROWS[page][row];
}

static void kbd_clamp_cursor(BuKeyboard *kbd) {
    if (!kbd) return;
    if (kbd->len < 0) kbd->len = 0;
    if (kbd->len > (int)sizeof(kbd->buf) - 1) kbd->len = (int)sizeof(kbd->buf) - 1;
    if (kbd->cursor_pos < 0) kbd->cursor_pos = 0;
    if (kbd->cursor_pos > kbd->len) kbd->cursor_pos = kbd->len;
    while (kbd->cursor_pos > 0 && (((unsigned char)kbd->buf[kbd->cursor_pos]) & 0xC0u) == 0x80u) {
        kbd->cursor_pos--;
    }
}

static void kbd_cursor_left(BuKeyboard *kbd) {
    kbd_clamp_cursor(kbd);
    if (kbd->cursor_pos <= 0) return;
    int pos = kbd->cursor_pos - 1;
    while (pos > 0 && (((unsigned char)kbd->buf[pos]) & 0xC0u) == 0x80u) pos--;
    kbd->cursor_pos = pos;
}

static void kbd_cursor_right(BuKeyboard *kbd) {
    kbd_clamp_cursor(kbd);
    if (kbd->cursor_pos >= kbd->len) return;
    int pos = kbd->cursor_pos + 1;
    while (pos < kbd->len && (((unsigned char)kbd->buf[pos]) & 0xC0u) == 0x80u) pos++;
    kbd->cursor_pos = pos;
}

static void kbd_insert_char(BuKeyboard *kbd, char ch) {
    kbd_clamp_cursor(kbd);
    if (kbd->len >= kbd->max_len || kbd->len >= (int)sizeof(kbd->buf) - 1) return;
    int tail = kbd->len - kbd->cursor_pos;
    if (tail > 0) {
        memmove(kbd->buf + kbd->cursor_pos + 1, kbd->buf + kbd->cursor_pos, (size_t)tail);
    }
    kbd->buf[kbd->cursor_pos] = ch;
    kbd->len++;
    kbd->cursor_pos++;
    kbd->buf[kbd->len] = '\0';
}

static void kbd_delete_before_cursor(BuKeyboard *kbd) {
    kbd_clamp_cursor(kbd);
    if (kbd->cursor_pos <= 0) return;
    int start = kbd->cursor_pos - 1;
    while (start > 0 && (((unsigned char)kbd->buf[start]) & 0xC0u) == 0x80u) start--;
    int del_n = kbd->cursor_pos - start;
    int tail = kbd->len - kbd->cursor_pos;
    if (tail > 0) {
        memmove(kbd->buf + start, kbd->buf + kbd->cursor_pos, (size_t)tail);
    }
    kbd->len -= del_n;
    kbd->cursor_pos = start;
    kbd->buf[kbd->len] = '\0';
}

void bu_kbd_init(BuKeyboard *kbd, const char *title, const char *initial,
                 int max_len, int mask_input) {
    if (!kbd) return;
    memset(kbd, 0, sizeof(*kbd));
    kbd->open = 1;
    snprintf(kbd->title, sizeof(kbd->title), "%s", title ? title : "Input");
    kbd->max_len = (max_len > 0 && max_len <= (int)sizeof(kbd->buf) - 1) ? max_len : 128;
    if (initial && initial[0]) {
        snprintf(kbd->buf, (size_t)kbd->max_len + 1u, "%s", initial);
        kbd->len = (int)strlen(kbd->buf);
        /* Avoid leaving broken multi-byte UTF-8 tail if truncated */
        if (kbd->len > 0 && (size_t)kbd->len == (size_t)kbd->max_len) {
            int p = kbd->len;
            while (p > 0 && (((unsigned char)kbd->buf[p - 1]) & 0xC0u) == 0x80u) p--;
            if (p > 0 && (((unsigned char)kbd->buf[p - 1]) & 0x80u) != 0) {
                unsigned char lead = (unsigned char)kbd->buf[p - 1];
                int expect = ((lead & 0xE0u) == 0xC0u) ? 2 : (((lead & 0xF0u) == 0xE0u) ? 3 : 4);
                if (kbd->len - (p - 1) < expect) {
                    kbd->len = p - 1;
                    kbd->buf[kbd->len] = '\0';
                }
            }
        }
    }
    kbd->cursor_pos = kbd->len;
    kbd->mask_input = (mask_input != 0);
}

BuKbdResult bu_kbd_handle_input(BuKeyboard *kbd, const BpInputEvent *ev) {
    if (!kbd || !kbd->open || !ev) return BU_KBD_RES_CANCELLED;
    if (ev->kind == BP_EV_DIR_PRESS) {
        if (ev->btn == BP_BTN_UP)    kbd->cursor_row = (kbd->cursor_row + 4) % 5;
        if (ev->btn == BP_BTN_DOWN)  kbd->cursor_row = (kbd->cursor_row + 1) % 5;
        int step = ev->btn == BP_BTN_LEFT ? -1 : ev->btn == BP_BTN_RIGHT ? 1 : 0;
        if (step && kbd->cursor_row < 4) {
            kbd->cursor_col = (kbd->cursor_col + 10 + step) % 10;
        } else if (step) {
            /* The action row has four wide keys starting at these columns. */
            static const int first_col[4] = { 0, 3, 6, 8 };
            int key = kbd->cursor_col <= 2 ? 0 : kbd->cursor_col <= 5 ? 1 : kbd->cursor_col <= 7 ? 2 : 3;
            kbd->cursor_col = first_col[(key + 4 + step) % 4];
        }
        return BU_KBD_RES_EDITING;
    }
    if (ev->kind != BP_EV_PRESS) return BU_KBD_RES_EDITING;

    if (ev->btn == BP_BTN_L1) {
        kbd_cursor_left(kbd);
    } else if (ev->btn == BP_BTN_R1) {
        kbd_cursor_right(kbd);
    } else if (ev->btn == BP_BTN_B) {
        if (kbd->len > 0) {
            kbd_delete_before_cursor(kbd);
        } else {
            kbd->open = 0;
            return BU_KBD_RES_CANCELLED;
        }
    } else if (ev->btn == BP_BTN_Y) {
        kbd->page = (BuKbdPage)((kbd->page + 1) % 3);
    } else if (ev->btn == BP_BTN_X) {
        kbd_insert_char(kbd, ' ');
    } else if (ev->btn == BP_BTN_START) {
        kbd->open = 0;
        return BU_KBD_RES_SUBMITTED;
    } else if (ev->btn == BP_BTN_MENU) {
        kbd->open = 0;
        return BU_KBD_RES_CANCELLED;
    } else if (ev->btn == BP_BTN_A) {
        if (kbd->cursor_row < 4) {
            const char *row_s = bu_kbd_row_str((int)kbd->page, kbd->cursor_row);
            int col = (kbd->cursor_col >= 0 && kbd->cursor_col < 10) ? kbd->cursor_col : 0;
            kbd_insert_char(kbd, row_s[col]);
        } else {
            /* Action row 4: 0..2 Shift, 3..5 Space, 6..7 Del, 8..9 OK */
            if (kbd->cursor_col <= 2) {
                kbd->page = (BuKbdPage)((kbd->page + 1) % 3);
            } else if (kbd->cursor_col <= 5) {
                kbd_insert_char(kbd, ' ');
            } else if (kbd->cursor_col <= 7) {
                kbd_delete_before_cursor(kbd);
            } else {
                kbd->open = 0;
                return BU_KBD_RES_SUBMITTED;
            }
        }
    }
    return BU_KBD_RES_EDITING;
}
