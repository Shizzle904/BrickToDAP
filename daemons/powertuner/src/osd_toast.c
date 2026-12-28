#include "osd_toast.h"
#include "cJSON.h"

#include <ctype.h>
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
    if (!dst || !n) return;
    if (!src) { dst[0] = '\0'; return; }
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

/* Case-insensitive substring search without non-standard strcasestr. */
static const char *find_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return NULL;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) return p;
    }
    return NULL;
}

void osd_clean_device_name(const char *raw, char *out, size_t out_sz) {
    if (!out || !out_sz) return;
    char tmp[192];
    copy_trimmed(tmp, sizeof(tmp), raw);
    const char *cut = find_ci(tmp, " at usb-");
    if (cut) {
        size_t len = (size_t)(cut - tmp);
        while (len > 0 && (unsigned char)tmp[len - 1] <= ' ') len--;
        tmp[len] = '\0';
    }
    copy_trimmed(out, out_sz, tmp);
}

void osd_format_audio_device(int route_eff, int route_ok,
                             int usb_conn, const char *usb_name, int hp_plugged,
                             int bt_conn, const char *bt_name,
                             int is_zh, char *out, size_t out_sz) {
    if (!out || !out_sz) return;
    out[0] = '\0';
    int use_usb = (route_ok && route_eff == 2 && usb_conn) || (!route_ok && usb_conn);
    int use_bt  = !use_usb && ((route_ok && route_eff == 1 && bt_conn) || (!route_ok && bt_conn));
    if (use_usb) {
        osd_clean_device_name(usb_name, out, out_sz);
        if (!out[0]) snprintf(out, out_sz, "%s", "USB DAC");
    } else if (use_bt) {
        osd_clean_device_name(bt_name, out, out_sz);
        if (!out[0]) snprintf(out, out_sz, "%s", is_zh ? "\xE8\x93\x9D\xE7\x89\x99\xE9\x9F\xB3\xE9\xA2\x91" : "Bluetooth Audio");
    } else if (hp_plugged) {
        snprintf(out, out_sz, "%s", is_zh ? "3.5mm \xE8\x80\xB3\xE6\x9C\xBA" : "3.5mm Headphones");
    } else {
        snprintf(out, out_sz, "%s", is_zh ? "\xE6\x9C\xAC\xE6\x9C\xBA\xE6\x89\xAC\xE5\xA3\xB0\xE5\x99\xA8" : "Built-in Speaker");
    }
}

void osd_format_device_toast(int connected, const char *dev_kind, const char *raw_name,
                             int is_zh, char *out, size_t out_sz) {
    if (!out || !out_sz) return;
    const char *kind = dev_kind ? dev_kind : "";
    char clean[96];
    osd_clean_device_name(raw_name, clean, sizeof(clean));
    if (strcmp(kind, "jack") == 0 && !clean[0]) {
        if (is_zh) {
            snprintf(out, out_sz, "%s",
                     connected ? "\xE5\xB7\xB2\xE6\x8E\xA5\xE5\x85\xA5 \xC2\xB7 3.5mm \xE8\x80\xB3\xE6\x9C\xBA"
                               : "\xE5\xB7\xB2\xE6\x8B\x94\xE5\x87\xBA \xC2\xB7 3.5mm \xE8\x80\xB3\xE6\x9C\xBA");
        } else {
            snprintf(out, out_sz, "%s",
                     connected ? "Connected \xC2\xB7 3.5mm Headphones"
                               : "Removed \xC2\xB7 3.5mm Headphones");
        }
        return;
    }
    if (!clean[0]) {
        if (strcmp(kind, "bt") == 0) {
            snprintf(clean, sizeof(clean), "%s", is_zh ? "\xE8\x93\x9D\xE7\x89\x99\xE9\x9F\xB3\xE9\xA2\x91" : "Bluetooth Audio");
        } else if (strcmp(kind, "usb") == 0) {
            snprintf(clean, sizeof(clean), "%s", "USB DAC");
        } else {
            snprintf(clean, sizeof(clean), "%s", is_zh ? "\xE9\x9F\xB3\xE9\xA2\x91\xE8\xAE\xBE\xE5\xA4\x87" : "Audio Device");
        }
    }
    if (is_zh) {
        snprintf(out, out_sz, "%s \xC2\xB7 %s",
                 connected ? "\xE5\xB7\xB2\xE6\x8E\xA5\xE5\x85\xA5" : "\xE5\xB7\xB2\xE6\x96\xAD\xE5\xBC\x80",
                 clean);
    } else {
        snprintf(out, out_sz, "%s \xC2\xB7 %s",
                 connected ? "Connected" : "Disconnected",
                 clean);
    }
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
    else if (!strcmp(type, "dev_on"))     out->kind = OSD_T_DEVICE_ON;
    else if (!strcmp(type, "dev_off"))    out->kind = OSD_T_DEVICE_OFF;
    else if (!strcmp(type, "wifi"))       out->kind = OSD_T_WIFI;
    else                                  out->kind = OSD_T_TEXT;

    if (out->kind == OSD_T_WIFI) {
        const char *st = json_str(root, "state");
        if (!strcmp(st, "connected"))         out->wifi_state = 1;
        else if (!strcmp(st, "disconnected")) out->wifi_state = 2;
        else if (!strcmp(st, "failed"))       out->wifi_state = 3;
        else                                  out->wifi_state = 0;
    }

    /* stock scripts say "message", bi_osd_toast_send says "msg" */
    const char *msg = json_str(root, "message");
    if (!msg[0]) msg = json_str(root, "msg");
    copy_trimmed(out->text, sizeof(out->text), msg);

    const char *sub = json_str(root, "subtitle");
    if (!sub[0]) sub = json_str(root, "device");
    if (!sub[0]) sub = json_str(root, "name");
    copy_trimmed(out->subtitle, sizeof(out->subtitle), sub);

    copy_trimmed(out->dev_kind, sizeof(out->dev_kind), json_str(root, "dev"));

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
    } else if (out->kind >= OSD_T_CHARGER_ON && out->kind <= OSD_T_BATTERY_LOW &&
               sscanf(out->text, "%d", &v) == 1) {
        out->max = 100;
        out->value = v < 0 ? 0 : v > 100 ? 100 : v;
    }
    if (out->kind == OSD_T_DEVICE_ON || out->kind == OSD_T_DEVICE_OFF) {
        return (out->text[0] || out->subtitle[0] || out->dev_kind[0]) ? 0 : -1;
    }
    return out->text[0] ? 0 : -1;
}
