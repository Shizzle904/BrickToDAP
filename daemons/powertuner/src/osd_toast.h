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
    OSD_T_BATTERY_LOW
} OsdToastKind;

typedef struct {
    OsdToastKind kind;
    int  value, max;          /* level toasts ("11 / 20") and battery percent; -1 = none */
    int  duration_ms;
    int  x, y, w, h;          /* writer's placement hint; -1 = none */
    char text[192];           /* trimmed message */
} OsdToast;

/* 0 = show it, -1 = nothing to show (malformed, or a blank message used to clear a panel). */
int osd_toast_parse(const char *json, size_t len, OsdToast *out);

#endif
