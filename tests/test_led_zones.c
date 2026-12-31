/* Host test: zone effects, status colours and their place in led.conf. */
#define _GNU_SOURCE
#include "brick_platform.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint8_t r[14], g[14], b[14];

static void base(void) { memset(r, 1, 14); memset(g, 1, 14); memset(b, 1, 14); }
static int untouched(int i) { return r[i] == 1 && g[i] == 1 && b[i] == 1; }

int main(void) {
    BpLedConfig c;
    bp_led_config_default(&c);
    BpLedStatus st = { .format = "DSD64", .output = "SPK", .playing = 1,
                       .sleep_rem_ms = 60000u, .bat_pct = 13 };

    /* defaults leave a frame exactly as it was */
    base();
    bp_led_apply_zones(&c, 1000, 50, 90, 200, 250, r, g, b);
    bp_led_apply_status(&c, &st, 1000, r, g, b);
    for (int i = 0; i < 14; i++) assert(untouched(i));
    assert(bp_led_zones_interval(&c, &st) == 0);

    c.bright_pct = 100;
    c.zone[BP_ZONE_SHOULDER].fx = BP_ZFX_STATIC;
    c.zone[BP_ZONE_SHOULDER].color_idx = 3;       /* amber */
    c.zone[BP_ZONE_F].fx = BP_ZFX_OFF;
    base();
    bp_led_apply_zones(&c, 1000, 50, 90, 200, 250, r, g, b);
    assert(untouched(0) && untouched(7));
    assert(r[10] == 255 && g[13] == 188 && b[10] == 64);
    assert(r[8] == 0 && g[9] == 0);

    c.status = 1;
    base();
    bp_led_apply_status(&c, &st, 2500, r, g, b);
    assert(r[0] > g[0] && g[0] > b[0]);           /* DSD amber on the top bar */
    assert(b[10] > r[10]);                        /* sleep blue on the shoulders */
    assert(r[8] > g[8]);                          /* low battery red on the F keys */
    assert(bp_led_zones_interval(&c, &st) == 100u);

    st.output = "LDAC";
    st.sleep_rem_ms = 0;
    st.bat_pct = 80;
    st.charge_hold = 1;
    base();
    bp_led_apply_status(&c, &st, 0, r, g, b);
    assert(b[0] > r[0] && r[0] > g[0]);           /* codec colour wins over the file format */
    assert(untouched(10));
    assert(g[8] > r[8]);                          /* charge held: faint green */

    st.playing = 0;
    st.charge_hold = 0;
    base();
    bp_led_apply_status(&c, &st, 0, r, g, b);
    for (int i = 0; i < 14; i++) assert(untouched(i));

    char path[] = "/tmp/test_led_zones_XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    assert(bp_led_config_save(path, &c) == 0);
    BpLedConfig got;
    assert(bp_led_config_load(path, &got) == 0);
    assert(got.status == 1 && got.zone[BP_ZONE_TOP].fx == BP_ZFX_FOLLOW);
    assert(got.zone[BP_ZONE_SHOULDER].fx == BP_ZFX_STATIC && got.zone[BP_ZONE_SHOULDER].color_idx == 3);
    assert(got.zone[BP_ZONE_F].fx == BP_ZFX_OFF);
    unlink(path);

    puts("test_led_zones: all tests passed");
    return 0;
}
