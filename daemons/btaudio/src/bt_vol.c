#include "bt_vol.h"
#include "bt_common.h"
#include "cJSON.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

const int bt_vol_avrcp_map[21] = {
    0,  8,  15, 22, 29, 36, 43, 50, 57, 64, 71,
    78, 85, 92, 98, 104, 110, 115, 120, 124, 127
};

static int clamp_level(int v) {
    return v < 0 ? 0 : (v > 20 ? 20 : v);
}

void bt_vol_init(BtVolSync *s) {
    memset(s, 0, sizeof(*s));
    s->store.other_level = -1;
    s->written = -1;
}

static int find_dev(const BtVolStore *st, const char *mac) {
    for (int i = 0; i < st->count; i++) {
        if (strcasecmp(st->dev[i].mac, mac) == 0) return i;
    }
    return -1;
}

int bt_vol_level_of(const BtVolStore *store, const char *mac) {
    int i = find_dev(store, mac);
    return i < 0 ? -1 : store->dev[i].level;
}

/* Move (or add) the headset to the front; the least recently used one drops off. */
static void remember(BtVolSync *s, const char *mac, int level) {
    BtVolStore *st = &s->store;
    int i = find_dev(st, mac);
    if (i == 0 && st->dev[0].level == level) return;
    if (i < 0) i = (st->count < BT_VOL_DEVS) ? st->count++ : BT_VOL_DEVS - 1;
    memmove(&st->dev[1], &st->dev[0], (size_t)i * sizeof(st->dev[0]));
    snprintf(st->dev[0].mac, sizeof(st->dev[0].mac), "%.17s", mac);
    st->dev[0].level = level;
    s->dirty = 1;
}

int bt_vol_load(const char *path, BtVolStore *store) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    char buf[2048];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    cJSON *root = cJSON_Parse(buf);
    if (!root) return -1;

    memset(store, 0, sizeof(*store));
    store->other_level = -1;
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(root, "other_level");
    if (cJSON_IsNumber(v) && v->valueint >= 0 && v->valueint <= 20) store->other_level = v->valueint;
    v = cJSON_GetObjectItemCaseSensitive(root, "on_bt");
    store->on_bt = cJSON_IsTrue(v) ? 1 : 0;

    const cJSON *el = NULL;
    cJSON_ArrayForEach(el, cJSON_GetObjectItemCaseSensitive(root, "devices")) {
        const cJSON *mac = cJSON_GetObjectItemCaseSensitive(el, "mac");
        const cJSON *lv = cJSON_GetObjectItemCaseSensitive(el, "level");
        if (store->count >= BT_VOL_DEVS) break;
        if (!cJSON_IsString(mac) || !bt_is_valid_mac(mac->valuestring) || !cJSON_IsNumber(lv)) continue;
        BtVolDev *d = &store->dev[store->count++];
        snprintf(d->mac, sizeof(d->mac), "%.17s", mac->valuestring);
        d->level = clamp_level(lv->valueint);
    }
    cJSON_Delete(root);
    return 0;
}

int bt_vol_save(const char *path, const BtVolStore *store) {
    cJSON *root = cJSON_CreateObject();
    if (!root) return -1;
    cJSON_AddNumberToObject(root, "other_level", store->other_level);
    cJSON_AddBoolToObject(root, "on_bt", store->on_bt != 0);
    cJSON *arr = cJSON_AddArrayToObject(root, "devices");
    for (int i = 0; i < store->count; i++) {
        cJSON *d = cJSON_CreateObject();
        cJSON_AddStringToObject(d, "mac", store->dev[i].mac);
        cJSON_AddNumberToObject(d, "level", store->dev[i].level);
        cJSON_AddItemToArray(arr, d);
    }
    char *txt = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!txt) return -1;
    int rc = bt_write_file_atomic(path, txt, strlen(txt));
    free(txt);
    return rc;
}

int bt_vol_nearest_level(int avrcp) {
    int best = 0;
    for (int v = 1; v <= 20; v++) {
        if (abs(avrcp - bt_vol_avrcp_map[v]) < abs(avrcp - bt_vol_avrcp_map[best])) best = v;
    }
    return best;
}

void bt_vol_rearm(BtVolSync *s, uint64_t now_ms) {
    s->written = -1;
    s->hold_until_ms = now_ms + BT_VOL_HOLD_MS;
}

int bt_vol_enter(BtVolSync *s, const char *mac, int cur_sys, uint64_t now_ms) {
    s->gone_since_ms = 0;
    if (s->active && strcasecmp(s->mac, mac) == 0) return -1;

    /* While on_bt the system volume is a headset's level, not the one to come back to. */
    if (!s->store.on_bt) {
        s->store.other_level = clamp_level(cur_sys);
        s->store.on_bt = 1;
        s->dirty = 1;
    }
    int level = bt_vol_level_of(&s->store, mac);
    if (level < 0) level = BT_VOL_DEFAULT;

    s->active = 1;
    snprintf(s->mac, sizeof(s->mac), "%.17s", mac);
    s->sys = level;
    remember(s, s->mac, level);
    bt_vol_rearm(s, now_ms);
    return level;
}

int bt_vol_system(BtVolSync *s, int sys) {
    if (!s->active) return 0;
    sys = clamp_level(sys);
    if (sys != s->sys) {
        s->sys = sys;
        remember(s, s->mac, sys);
        return 1;
    }
    return s->written < 0;
}

void bt_vol_wrote(BtVolSync *s, int avrcp, uint64_t now_ms) {
    s->written = avrcp;
    s->echo_until_ms = now_ms + BT_VOL_ECHO_MS;
}

BtVolAction bt_vol_report(BtVolSync *s, int avrcp, uint64_t now_ms, int *level) {
    if (!s->active || s->written < 0 || avrcp < 0 || avrcp > 127) return BT_VOL_NONE;
    if (abs(avrcp - s->written) <= BT_VOL_TOLERANCE) return BT_VOL_NONE;
    if (now_ms < s->echo_until_ms) return BT_VOL_NONE;
    if (now_ms < s->hold_until_ms) return BT_VOL_REASSERT;

    int v = bt_vol_nearest_level(avrcp);
    if (v > s->sys + BT_VOL_MAX_JUMP) return BT_VOL_REASSERT;
    s->written = avrcp;  /* the headset already has it */
    s->sys = v;
    remember(s, s->mac, v);
    if (level) *level = v;
    return BT_VOL_ADOPT;
}

int bt_vol_leave(BtVolSync *s, int immediate, uint64_t now_ms) {
    if (!s->active && !s->store.on_bt) return -1;
    /* Restoring downwards cannot wait: a speaker would play at the headset's higher level. */
    int quieter = s->active && s->store.other_level >= 0 && s->store.other_level < s->sys;
    if (!immediate && !quieter) {
        if (!s->gone_since_ms) s->gone_since_ms = now_ms;
        if (now_ms - s->gone_since_ms < BT_VOL_LEAVE_MS) return -1;
    }
    s->gone_since_ms = 0;
    s->active = 0;
    s->written = -1;
    s->mac[0] = '\0';
    if (!s->store.on_bt) return -1;
    s->store.on_bt = 0;
    s->dirty = 1;
    return s->store.other_level;
}
