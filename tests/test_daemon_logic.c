#define _POSIX_C_SOURCE 200809L

#include "usb_logic.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    char lines[16][128];
    int  count;
} LineSink;

static void on_line(const char *line, void *ud) {
    LineSink *s = (LineSink *)ud;
    if (s->count < 16) {
        snprintf(s->lines[s->count], sizeof(s->lines[0]), "%s", line);
        s->count++;
    }
}

static void test_multiclick(void) {
    UsbMultiClick mc;
    usb_mc_reset(&mc);

    /* 1x click -> toggle after 380ms */
    assert(usb_mc_press(&mc, 1000, "dac0") == USB_MC_NONE);
    assert(usb_mc_remaining_ms(&mc, 1200) == 180);
    assert(usb_mc_poll(&mc, 1379) == USB_MC_NONE);
    assert(usb_mc_poll(&mc, 1380) == USB_MC_TOGGLE);
    assert(strcmp(mc.dev, "dac0") == 0);
    assert(usb_mc_poll(&mc, 2000) == USB_MC_NONE);

    /* 2x clicks -> next after window expires */
    assert(usb_mc_press(&mc, 2000, "dac1") == USB_MC_NONE);
    assert(usb_mc_press(&mc, 2150, "dac1") == USB_MC_NONE);
    assert(usb_mc_poll(&mc, 2529) == USB_MC_NONE);
    assert(usb_mc_poll(&mc, 2530) == USB_MC_NEXT);

    /* 3x clicks -> immediate prev */
    assert(usb_mc_press(&mc, 3000, "dac2") == USB_MC_NONE);
    assert(usb_mc_press(&mc, 3100, "dac2") == USB_MC_NONE);
    assert(usb_mc_press(&mc, 3200, "dac2") == USB_MC_PREV);
    assert(usb_mc_poll(&mc, 4000) == USB_MC_NONE);

    /* Disconnect resets pending clicks */
    assert(usb_mc_press(&mc, 5000, "dac3") == USB_MC_NONE);
    usb_mc_reset(&mc);
    assert(usb_mc_remaining_ms(&mc, 5100) == -1);
    assert(usb_mc_poll(&mc, 6000) == USB_MC_NONE);
    printf("[PASS] test_multiclick\n");
}

static void test_linebuf(void) {
    UsbLineBuf lb;
    LineSink sink;
    memset(&sink, 0, sizeof(sink));
    usb_linebuf_init(&lb);

    /* Split across read boundaries + CRLF + coalesced lines */
    const char *p1 = "eq_set usb ";
    const char *p2 = "1\r\nreload\neq_pre";
    const char *p3 = "set bt harman\n";
    assert(usb_linebuf_feed(&lb, p1, strlen(p1), on_line, &sink) == 0);
    assert(usb_linebuf_feed(&lb, p2, strlen(p2), on_line, &sink) == 2);
    assert(usb_linebuf_feed(&lb, p3, strlen(p3), on_line, &sink) == 1);
    assert(sink.count == 3);
    assert(strcmp(sink.lines[0], "eq_set usb 1") == 0);
    assert(strcmp(sink.lines[1], "reload") == 0);
    assert(strcmp(sink.lines[2], "eq_preset bt harman") == 0);

    /* Overlong line (> USB_LINEBUF_CAP) is discarded cleanly; next valid line emits */
    char huge[USB_LINEBUF_CAP + 64];
    memset(huge, 'A', sizeof(huge) - 1);
    huge[sizeof(huge) - 1] = '\n';
    assert(usb_linebuf_feed(&lb, huge, sizeof(huge), on_line, &sink) == 0);
    const char *ok = "reload\n";
    assert(usb_linebuf_feed(&lb, ok, strlen(ok), on_line, &sink) == 1);
    assert(sink.count == 4 && strcmp(sink.lines[3], "reload") == 0);
    printf("[PASS] test_linebuf\n");
}

static void test_route_arbitration(void) {
    BiAudioRoute auto_r, eff_r;

    /* Default priority: usb > bt > builtin */
    usb_arbitrate_route(0, 0, 0, BI_ROUTE_BUILTIN, &auto_r, &eff_r);
    assert(auto_r == BI_ROUTE_BUILTIN && eff_r == BI_ROUTE_BUILTIN);
    usb_arbitrate_route(0, 1, 0, BI_ROUTE_BUILTIN, &auto_r, &eff_r);
    assert(auto_r == BI_ROUTE_BT && eff_r == BI_ROUTE_BT);
    usb_arbitrate_route(1, 1, 0, BI_ROUTE_BUILTIN, &auto_r, &eff_r);
    assert(auto_r == BI_ROUTE_USB && eff_r == BI_ROUTE_USB);

    /* Manual override honored when target available */
    usb_arbitrate_route(1, 1, 1, BI_ROUTE_BUILTIN, &auto_r, &eff_r);
    assert(auto_r == BI_ROUTE_USB && eff_r == BI_ROUTE_BUILTIN);
    usb_arbitrate_route(1, 1, 1, BI_ROUTE_BT, &auto_r, &eff_r);
    assert(auto_r == BI_ROUTE_USB && eff_r == BI_ROUTE_BT);

    /* Manual override falls back to auto when target unavailable */
    usb_arbitrate_route(0, 1, 1, BI_ROUTE_USB, &auto_r, &eff_r);
    assert(auto_r == BI_ROUTE_BT && eff_r == BI_ROUTE_BT);
    usb_arbitrate_route(1, 0, 1, BI_ROUTE_BT, &auto_r, &eff_r);
    assert(auto_r == BI_ROUTE_USB && eff_r == BI_ROUTE_USB);
    printf("[PASS] test_route_arbitration\n");
}

int main(void) {
    test_multiclick();
    test_linebuf();
    test_route_arbitration();
    printf("ALL test_daemon_logic TESTS PASSED\n");
    return 0;
}
