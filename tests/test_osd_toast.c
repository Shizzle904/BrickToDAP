/* Host test: the toast payloads written by stock keymon scripts and BrickToDAP daemons. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "osd_toast.h"

static int parse(const char *json, OsdToast *t) {
    return osd_toast_parse(json, strlen(json), t);
}

int main(void) {
    OsdToast t;

    /* Captured from the device: /usr/trimui/osd/show_volume_msg.sh 11 */
    assert(parse("\n{ \n \"type\":\"volume\", \n \"id\":\"com.trimui.osd.msg.volumeglobal\", \n \"duration\":1000, \n"
                 " \"size\":0, \n \"x\":40, \n \"y\":80, \n \"w\":300, \n \"h\":80, \n \"message\":\"11 / 20\", \n"
                 " \"font\":\"\", \n \"bg\":\"\", \n \"icon\":\"\", \n \"fontsize\":24, \n \"fontcolor\":\"FFFFFFFF\" \n} \n", &t) == 0);
    assert(t.kind == OSD_T_VOLUME && t.value == 11 && t.max == 20 && t.duration_ms == 1000 && t.x == 40 && t.y == 80);

    assert(parse("{\"type\":\"backlight\",\"message\":\"  6 / 10\",\"duration\":1000}", &t) == 0);
    assert(t.kind == OSD_T_BRIGHTNESS && t.value == 6 && t.max == 10);

    assert(parse("{\"type\":\"batterylow\",\"message\":\" 9%\",\"duration\":2000}", &t) == 0);
    assert(t.kind == OSD_T_BATTERY_LOW && t.value == 9 && !strcmp(t.text, "9%"));

    assert(parse("{\"type\":\"chargeron\",\"message\":\" 85%\"}", &t) == 0);
    assert(t.kind == OSD_T_CHARGER_ON && t.value == 85 && t.duration_ms == 1500 && t.x == -1);

    /* bi_osd_toast_send() shape */
    assert(parse("{\"id\":\"demo\",\"msg\":\"Hello \\\"OSD\\\"\",\"duration\":1200}", &t) == 0);
    assert(t.kind == OSD_T_TEXT && !strcmp(t.text, "Hello \"OSD\"") && t.duration_ms == 1200);

    /* powertuner clears its panel with a blank 1 ms toast */
    assert(parse("{\"type\":\"default\",\"duration\":1,\"message\":\" \"}", &t) == -1);
    assert(parse("not json", &t) == -1);
    assert(parse("{\"type\":\"volume\"}", &t) == -1);

    /* out-of-range level is clamped; a long CJK message is cut on a character boundary */
    assert(parse("{\"type\":\"volume\",\"message\":\"25 / 20\"}", &t) == 0 && t.value == 20);
    char big[900] = "{\"message\":\"";
    for (int i = 0; i < 100; i++) strcat(big, "\xE9\x9F\xB3");
    strcat(big, "\"}");
    assert(parse(big, &t) == 0);
    assert(strlen(t.text) < sizeof(t.text) && strlen(t.text) % 3 == 0);

    puts("test_osd_toast: OK");
    return 0;
}
