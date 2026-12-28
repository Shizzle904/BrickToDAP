/* Parser for the toast file trimui_osdd consumes (/tmp/trimui_osd/osd_toast_msg).
 * Writers: stock keymon scripts (volume, backlight, charger, battery), BrickToDAP daemons. */
#ifndef BRICK_OSD_TOAST_H
#define BRICK_OSD_TOAST_H

#include <stddef.h>

typedef enum {
    OSD_T_TEXT = 0,
    OSD_T_VOLUME,
    OSD_T_BRIGHTNESS,
    OSD_T_CHARGER_ON,
    OSD_T_CHARGER_OFF,
    OSD_T_BATTERY_LOW,
    OSD_T_DEVICE_ON,
    OSD_T_DEVICE_OFF,
    OSD_T_WIFI
} OsdToastKind;

typedef struct {
    OsdToastKind kind;
    int  value, max;          /* level toasts ("11 / 20") and battery percent; -1 = none */
    int  duration_ms;
    int  x, y, w, h;          /* writer's placement hint; -1 = none */
    int  wifi_state;          /* 0=connecting, 1=connected, 2=disconnected, 3=failed */
    char text[192];           /* trimmed message */
    char subtitle[96];        /* volume OSD device label, or raw device name */
    char dev_kind[16];        /* "usb" / "bt" / "jack" */
} OsdToast;

/* 0 = show it, -1 = nothing to show (malformed, or a blank message used to clear a panel). */
int  osd_toast_parse(const char *json, size_t len, OsdToast *out);

/* Device name cleanup & label helpers (pure, zero external deps). */
void osd_clean_device_name(const char *raw, char *out, size_t out_sz);
void osd_format_audio_device(int route_eff, int route_ok,
                             int usb_conn, const char *usb_name, int hp_plugged,
                             int bt_conn, const char *bt_name,
                             int is_zh, char *out, size_t out_sz);
void osd_format_device_toast(int connected, const char *dev_kind, const char *raw_name,
                             int is_zh, char *out, size_t out_sz);

#endif
