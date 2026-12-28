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

    /* device name cleanup */
    char dev[96];
    osd_clean_device_name("  TTGK Technology TE-C at usb-sunxi-ehci-1, high speed  ", dev, sizeof(dev));
    assert(!strcmp(dev, "TTGK Technology TE-C"));
    osd_clean_device_name("WF-1000XM4", dev, sizeof(dev));
    assert(!strcmp(dev, "WF-1000XM4"));
    osd_clean_device_name("   ", dev, sizeof(dev));
    assert(dev[0] == '\0');

    /* active audio device label resolution */
    osd_format_audio_device(2, 1, 1, "TTGK Technology TE-C at usb-sunxi-ehci-1", 0, 1, "WF-1000XM4", 1, dev, sizeof(dev));
    assert(!strcmp(dev, "TTGK Technology TE-C"));
    osd_format_audio_device(1, 1, 1, "TE-C", 0, 1, "WF-1000XM4", 1, dev, sizeof(dev));
    assert(!strcmp(dev, "WF-1000XM4"));
    osd_format_audio_device(0, 1, 0, "", 1, 0, "", 1, dev, sizeof(dev));
    assert(!strcmp(dev, "3.5mm \xE8\x80\xB3\xE6\x9C\xBA"));
    osd_format_audio_device(0, 1, 0, "", 0, 0, "", 1, dev, sizeof(dev));
    assert(!strcmp(dev, "\xE6\x9C\xAC\xE6\x9C\xBA\xE6\x89\xAC\xE5\xA3\xB0\xE5\x99\xA8"));
    osd_format_audio_device(0, 1, 0, "", 0, 0, "", 0, dev, sizeof(dev));
    assert(!strcmp(dev, "Built-in Speaker"));

    /* device connect/disconnect toast formatting */
    osd_format_device_toast(1, "usb", "TTGK Technology TE-C at usb-sunxi-ehci-1", 1, dev, sizeof(dev));
    assert(!strcmp(dev, "\xE5\xB7\xB2\xE6\x8E\xA5\xE5\x85\xA5 \xC2\xB7 TTGK Technology TE-C"));
    osd_format_device_toast(0, "bt", "WF-1000XM4", 1, dev, sizeof(dev));
    assert(!strcmp(dev, "\xE5\xB7\xB2\xE6\x96\xAD\xE5\xBC\x80 \xC2\xB7 WF-1000XM4"));
    osd_format_device_toast(1, "jack", "", 1, dev, sizeof(dev));
    assert(!strcmp(dev, "\xE5\xB7\xB2\xE6\x8E\xA5\xE5\x85\xA5 \xC2\xB7 3.5mm \xE8\x80\xB3\xE6\x9C\xBA"));
    osd_format_device_toast(0, "jack", "", 0, dev, sizeof(dev));
    assert(!strcmp(dev, "Removed \xC2\xB7 3.5mm Headphones"));

    /* device toast & volume subtitle parsing */
    assert(parse("{\"type\":\"dev_on\",\"id\":\"bricktodap.device\",\"dev\":\"usb\","
                 "\"name\":\"TTGK Technology TE-C\",\"message\":\"Connected\",\"duration\":2200}", &t) == 0);
    assert(t.kind == OSD_T_DEVICE_ON && !strcmp(t.dev_kind, "usb") &&
           !strcmp(t.subtitle, "TTGK Technology TE-C") && t.duration_ms == 2200);
    assert(parse("{\"type\":\"dev_off\",\"dev\":\"jack\"}", &t) == 0);
    assert(t.kind == OSD_T_DEVICE_OFF && !strcmp(t.dev_kind, "jack"));
    assert(parse("{\"type\":\"volume\",\"message\":\"15 / 20\",\"subtitle\":\"WF-1000XM4\"}", &t) == 0);
    assert(t.kind == OSD_T_VOLUME && t.value == 15 && t.max == 20 && !strcmp(t.subtitle, "WF-1000XM4"));

    /* wifi status toast parsing */
    assert(parse("{\"type\":\"wifi\",\"state\":\"connecting\",\"message\":\"Connecting...\",\"duration\":2000}", &t) == 0);
    assert(t.kind == OSD_T_WIFI && t.wifi_state == 0 && !strcmp(t.text, "Connecting...") && t.duration_ms == 2000);
    assert(parse("{\"type\":\"wifi\",\"state\":\"connected\",\"message\":\"Wi-Fi Connected\"}", &t) == 0);
    assert(t.kind == OSD_T_WIFI && t.wifi_state == 1);
    assert(parse("{\"type\":\"wifi\",\"state\":\"disconnected\",\"message\":\"Wi-Fi Disconnected\"}", &t) == 0);
    assert(t.kind == OSD_T_WIFI && t.wifi_state == 2);
    assert(parse("{\"type\":\"wifi\",\"state\":\"failed\",\"message\":\"Wrong password\"}", &t) == 0);
    assert(t.kind == OSD_T_WIFI && t.wifi_state == 3 && !strcmp(t.text, "Wrong password"));

    puts("test_osd_toast: OK");
    return 0;
}
