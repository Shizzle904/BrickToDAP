#ifndef USB_LOGIC_H
#define USB_LOGIC_H

/* Pure, side-effect-free logic helpers extracted from usbaudio_daemon
 * so host unit tests can exercise multi-click timing, FIFO line buffering,
 * and route arbitration directly. */

#include "brick_ipc.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. KEY_PLAYPAUSE Multi-Click State Machine (1x=toggle, 2x=next, 3x=prev)
 * ========================================================================= */

#define USB_MULTICLICK_WINDOW_MS 380

typedef enum {
    USB_MC_NONE   = 0,
    USB_MC_TOGGLE = 1,
    USB_MC_NEXT   = 2,
    USB_MC_PREV   = 3
} UsbMultiClickAction;

typedef struct {
    int     clicks;
    int64_t deadline_ms;
    char    dev[32];
} UsbMultiClick;

static inline void usb_mc_reset(UsbMultiClick *mc) {
    if (!mc) return;
    mc->clicks = 0;
    mc->deadline_ms = 0;
    mc->dev[0] = '\0';
}

/* Returns USB_MC_PREV immediately on the 3rd click, otherwise USB_MC_NONE. */
static inline UsbMultiClickAction usb_mc_press(UsbMultiClick *mc, int64_t now_ms, const char *dev_name) {
    if (!mc) return USB_MC_NONE;
    mc->clicks++;
    if (dev_name && dev_name[0]) {
        strncpy(mc->dev, dev_name, sizeof(mc->dev) - 1);
        mc->dev[sizeof(mc->dev) - 1] = '\0';
    }
    if (mc->clicks >= 3) {
        mc->clicks = 0;
        mc->deadline_ms = 0;
        return USB_MC_PREV;
    }
    mc->deadline_ms = now_ms + USB_MULTICLICK_WINDOW_MS;
    return USB_MC_NONE;
}

/* Call when poll() returns or periodically; returns action once window expires. */
static inline UsbMultiClickAction usb_mc_poll(UsbMultiClick *mc, int64_t now_ms) {
    if (!mc || mc->clicks <= 0 || now_ms < mc->deadline_ms) return USB_MC_NONE;
    UsbMultiClickAction act = (mc->clicks == 1) ? USB_MC_TOGGLE : USB_MC_NEXT;
    mc->clicks = 0;
    mc->deadline_ms = 0;
    return act;
}

static inline int64_t usb_mc_remaining_ms(const UsbMultiClick *mc, int64_t now_ms) {
    if (!mc || mc->clicks <= 0) return -1;
    int64_t rem = mc->deadline_ms - now_ms;
    return (rem > 0) ? rem : 0;
}

/* =========================================================================
 * 2. Cross-read Line Buffer for /tmp/usbaudio_cmd FIFO
 * ========================================================================= */

#define USB_LINEBUF_CAP 1024

typedef void (*UsbLineCallback)(const char *line, void *userdata);

typedef struct {
    char   buf[USB_LINEBUF_CAP];
    size_t len;
    int    discard_until_nl;
} UsbLineBuf;

static inline void usb_linebuf_init(UsbLineBuf *lb) {
    if (!lb) return;
    lb->len = 0;
    lb->buf[0] = '\0';
    lb->discard_until_nl = 0;
}

/* Feeds arbitrary byte chunks from read(), emitting complete '\n'-terminated lines.
 * Lines exceeding USB_LINEBUF_CAP - 1 bytes are dropped cleanly until the next '\n'.
 * Returns the number of complete lines emitted. */
static inline int usb_linebuf_feed(UsbLineBuf *lb, const char *data, size_t n,
                                   UsbLineCallback cb, void *userdata) {
    if (!lb || !data || n == 0) return 0;
    int emitted = 0;
    for (size_t i = 0; i < n; i++) {
        char ch = data[i];
        if (ch == '\r') continue;
        if (ch == '\n') {
            if (!lb->discard_until_nl && lb->len > 0) {
                lb->buf[lb->len] = '\0';
                if (cb) cb(lb->buf, userdata);
                emitted++;
            }
            lb->len = 0;
            lb->discard_until_nl = 0;
            continue;
        }
        if (lb->discard_until_nl) continue;
        if (lb->len + 1 < sizeof(lb->buf)) {
            lb->buf[lb->len++] = ch;
        } else {
            /* Line too long: drop until newline to avoid executing truncated prefix */
            lb->len = 0;
            lb->discard_until_nl = 1;
        }
    }
    return emitted;
}

/* =========================================================================
 * 3. Unified Audio Route Arbitration (usb > bt > builtin + manual override)
 * ========================================================================= */

static inline void usb_arbitrate_route(int usb_avail, int bt_avail,
                                       int manual_override, BiAudioRoute manual_route,
                                       BiAudioRoute *out_auto, BiAudioRoute *out_eff) {
    BiAudioRoute auto_r = usb_avail ? BI_ROUTE_USB : (bt_avail ? BI_ROUTE_BT : BI_ROUTE_BUILTIN);
    int manual_ok = (manual_route == BI_ROUTE_BUILTIN) ||
                    (manual_route == BI_ROUTE_USB && usb_avail) ||
                    (manual_route == BI_ROUTE_BT  && bt_avail);
    BiAudioRoute eff_r = (manual_override && manual_ok) ? manual_route : auto_r;
    if (out_auto) *out_auto = auto_r;
    if (out_eff)  *out_eff  = eff_r;
}

#ifdef __cplusplus
}
#endif

#endif /* USB_LOGIC_H */
