#include "osd_toast.h"
#include "cJSON.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int json_int(const cJSON *root, const char *key, int fallback) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(root, key);
    return cJSON_IsNumber(v) ? v->valueint : fallback;
}

static const char *json_str(const cJSON *root, const char *key) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(root, key);
    return cJSON_IsString(v) && v->valuestring ? v->valuestring : "";
}

/* Copy without leading/trailing blanks; control characters become spaces. */
static void copy_trimmed(char *dst, size_t n, const char *src) {
    while (*src && (unsigned char)*src <= ' ') src++;
    size_t len = strlen(src);
    while (len > 0 && (unsigned char)src[len - 1] <= ' ') len--;
    if (len >= n) {
        len = n - 1;
        while (len > 0 && ((unsigned char)src[len] & 0xC0) == 0x80) len--;   /* keep UTF-8 whole */
    }
    for (size_t i = 0; i < len; i++) dst[i] = (unsigned char)src[i] < ' ' ? ' ' : src[i];
    dst[len] = '\0';
}

int osd_toast_parse(const char *json, size_t len, OsdToast *out) {
    if (!json || !len || !out) return -1;
    char buf[2048];
    if (len >= sizeof(buf)) return -1;
    memcpy(buf, json, len);
    buf[len] = '\0';
    cJSON *root = cJSON_Parse(buf);
    if (!root) return -1;

    memset(out, 0, sizeof(*out));
    const char *type = json_str(root, "type");
    if      (!strcmp(type, "volume"))     out->kind = OSD_T_VOLUME;
    else if (!strcmp(type, "backlight"))  out->kind = OSD_T_BRIGHTNESS;
    else if (!strcmp(type, "chargeron"))  out->kind = OSD_T_CHARGER_ON;
    else if (!strcmp(type, "chargeroff")) out->kind = OSD_T_CHARGER_OFF;
    else if (!strcmp(type, "batterylow")) out->kind = OSD_T_BATTERY_LOW;
    else                                  out->kind = OSD_T_TEXT;

    /* stock scripts say "message", bi_osd_toast_send says "msg" */
    const char *msg = json_str(root, "message");
    if (!msg[0]) msg = json_str(root, "msg");
    copy_trimmed(out->text, sizeof(out->text), msg);

    out->duration_ms = json_int(root, "duration", 1500);
    if (out->duration_ms < 200) out->duration_ms = 200;
    if (out->duration_ms > 10000) out->duration_ms = 10000;
    out->x = json_int(root, "x", -1);
    out->y = json_int(root, "y", -1);
    out->w = json_int(root, "w", -1);
    out->h = json_int(root, "h", -1);
    cJSON_Delete(root);

    out->value = out->max = -1;
    int v = 0, m = 0;
    if ((out->kind == OSD_T_VOLUME || out->kind == OSD_T_BRIGHTNESS) &&
        sscanf(out->text, "%d / %d", &v, &m) == 2 && m > 0) {
        out->max = m;
        out->value = v < 0 ? 0 : v > m ? m : v;
    } else if (out->kind >= OSD_T_CHARGER_ON && sscanf(out->text, "%d", &v) == 1) {
        out->max = 100;
        out->value = v < 0 ? 0 : v > 100 ? 100 : v;
    }
    return out->text[0] ? 0 : -1;
}
