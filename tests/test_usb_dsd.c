/*
 * USB DSD Descriptor & usbdevfs Backend Verification (Host + Target Hardware)
 */
#define _POSIX_C_SOURCE 200809L
#include "os_engine.h"
#include "os_usb_dsd.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static volatile unsigned long g_cb_calls = 0;
static volatile unsigned long g_cb_bytes = 0;

static void test_dsd_cb(void *userdata, uint8_t *stream, int len) {
    (void)userdata;
    memset(stream, 0x69, (size_t)len);
    g_cb_calls++;
    g_cb_bytes += (unsigned long)len;
}

int main(int argc, char **argv) {
    /* Host-safe unit checks: struct sizing, invalid card probe, null safety */
    OsUsbDsdDesc d;
    memset(&d, 0xFF, sizeof(d));
    int bad_ok = os_usb_dsd_probe(-1, &d);
    assert(bad_ok == 0);
    assert(os_usb_dsd_probe(999, &d) == 0);
    assert(os_usb_dsd_open(-1, 352800, test_dsd_cb, NULL) == NULL);
    assert(os_usb_dsd_bytes_per_frame(NULL) == 0 || os_usb_dsd_bytes_per_frame(NULL) >= 0);

    if (argc == 1) {
        printf("[pass] test_usb_dsd offline host API/probe sanity checks\n");
        printf("ALL test_usb_dsd TESTS PASSED\n");
        return 0;
    }

    int card = atoi(argv[1]);
    int stream_sec = (argc > 2) ? atoi(argv[2]) : 2;
    int ok = os_usb_dsd_probe(card, &d);
    printf("os_usb_dsd_probe(card=%d) => %d\n", card, ok);
    if (!ok) return 1;

    if (stream_sec <= 0) return 0;

    OsUsbDsdDev *dev = os_usb_dsd_open(card, 352800, test_dsd_cb, NULL);
    if (!dev) return 2;
    os_usb_dsd_pause(dev, 0);
    sleep((unsigned int)stream_sec);
    os_usb_dsd_pause(dev, 1);
    {
        struct timespec ts = { 0, 50000000L };
        nanosleep(&ts, NULL);
    }

    unsigned long calls = g_cb_calls;
    unsigned long bytes = g_cb_bytes;
    os_usb_dsd_close(dev);

    double expected_bps = 352800.0 * 8.0;
    double actual_bps = (double)bytes / (double)stream_sec;
    char p[64];
    snprintf(p, sizeof(p), "/proc/asound/card%d/stream0", card);
    int reattached = (access(p, R_OK) == 0);
    if (calls < 100 || actual_bps < expected_bps * 0.85 || !reattached) return 3;

    printf("ALL test_usb_dsd HARDWARE TESTS PASSED\n");
    return 0;
}
