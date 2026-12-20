#define _POSIX_C_SOURCE 200809L

#include "usbaudio_internal.h"
#include "brick_ipc.h"
#include "i18n.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef struct {
    const char *id;
    const char *name_zh;
    const char *name_en;
} BuiltinPresetLabel;

static const BuiltinPresetLabel BUILTIN_LABELS[USBEQ_BUILTIN_PRESETS] = {
    { "flat",   "平直原声 (Flat)",          "Flat" },
    { "harman", "哈曼目标 (Harman IEM)",    "Harman IEM" },
    { "bass",   "低频增强 (Bass Boost)",    "Bass Boost" },
    { "vocal",  "人声清晰 (Vocal / ASMR)",  "Vocal / ASMR" },
    { "retro",  "复古暖声 (Retro Warm)",    "Retro Warm" },
    { "bright", "通透解析 (Bright Detail)", "Bright Detail" },
    { "night",  "深夜轻听 (Late Night)",    "Late Night" }
};

static EqPreset         g_presets[USBEQ_MAX_PRESETS];
static int              g_preset_count = 0;
static UsbAudioSettings g_settings;
static FileStamp        g_settings_stamp;
static FileStamp        g_presets_stamp;

static const BuiltinPresetLabel *find_builtin_label(const char *id) {
    if (!id || !id[0]) return NULL;
    for (int i = 0; i < USBEQ_BUILTIN_PRESETS; i++) {
        if (strcmp(BUILTIN_LABELS[i].id, id) == 0) return &BUILTIN_LABELS[i];
    }
    return NULL;
}

static int find_preset_index_by_id(const char *id) {
    if (!id || !id[0]) return 0;
    if (strcmp(id, "modified") == 0) return -1;
    for (int i = 0; i < g_preset_count; i++) {
        if (strcmp(g_presets[i].id, id) == 0) return i;
    }
    return 0;
}

void usbaudio_eq_init(void) {
    eq_init_builtin_presets(g_presets, &g_preset_count);
    eq_settings_default(&g_settings);
    memset(&g_settings_stamp, 0, sizeof(g_settings_stamp));
    memset(&g_presets_stamp, 0, sizeof(g_presets_stamp));
}

const char *usbaudio_eq_localized_preset_name(int idx) {
    if (idx == -1) {
        return TR("已微调", "Modified");
    }
    if (idx < 0 || idx >= g_preset_count) {
        return TR(BUILTIN_LABELS[0].name_zh, BUILTIN_LABELS[0].name_en);
    }
    const EqPreset *p = &g_presets[idx];
    if (!p->is_custom) {
        const BuiltinPresetLabel *lbl = find_builtin_label(p->id);
        if (lbl) return TR(lbl->name_zh, lbl->name_en);
    } else if (strncmp(p->id, "custom", 6) == 0) {
        int slot = atoi(p->id + 6);
        if (slot >= 1 && slot <= USBEQ_CUSTOM_SLOTS) {
            char def_zh[32], def_en[32];
            snprintf(def_zh, sizeof(def_zh), "自定义 %d", slot);
            snprintf(def_en, sizeof(def_en), "Custom %d", slot);
            if (!p->name[0] || strcmp(p->name, def_zh) == 0 || strcmp(p->name, def_en) == 0) {
                static char s_custom[USBEQ_CUSTOM_SLOTS][32];
                snprintf(s_custom[slot - 1], sizeof(s_custom[0]), "%s %d",
                         (g_ui_lang == LANG_ZH) ? "自定义" : "Custom", slot);
                return s_custom[slot - 1];
            }
        }
    }
    return p->name[0] ? p->name : TR(BUILTIN_LABELS[0].name_zh, BUILTIN_LABELS[0].name_en);
}

static void sync_preset_label_to_state(void) {
    g_usblink_state.eq_enabled = g_settings.eq_enabled ? 1 : 0;
    snprintf(g_usblink_state.active_preset_id, sizeof(g_usblink_state.active_preset_id),
             "%s", g_settings.active_preset_id);
    int idx = find_preset_index_by_id(g_settings.active_preset_id);
    g_usblink_state.active_preset_idx = idx;
    snprintf(g_usblink_state.active_preset_name, sizeof(g_usblink_state.active_preset_name),
             "%s", usbaudio_eq_localized_preset_name(idx));

    g_usblink_state.builtin_eq_enabled = g_settings.builtin_eq.eq_enabled ? 1 : 0;
    snprintf(g_usblink_state.builtin_active_preset_id, sizeof(g_usblink_state.builtin_active_preset_id),
             "%s", g_settings.builtin_eq.active_preset_id);
    int bidx = find_preset_index_by_id(g_settings.builtin_eq.active_preset_id);
    g_usblink_state.builtin_active_preset_idx = bidx;
    snprintf(g_usblink_state.builtin_active_preset_name, sizeof(g_usblink_state.builtin_active_preset_name),
             "%s", usbaudio_eq_localized_preset_name(bidx));

    g_usblink_state.bt_eq_enabled = g_settings.bt_eq.eq_enabled ? 1 : 0;
    snprintf(g_usblink_state.bt_active_preset_id, sizeof(g_usblink_state.bt_active_preset_id),
             "%s", g_settings.bt_eq.active_preset_id);
    int btidx = find_preset_index_by_id(g_settings.bt_eq.active_preset_id);
    g_usblink_state.bt_active_preset_idx = btidx;
    snprintf(g_usblink_state.bt_active_preset_name, sizeof(g_usblink_state.bt_active_preset_name),
             "%s", usbaudio_eq_localized_preset_name(btidx));
}

void usbaudio_eq_load_presets_if_changed(int force) {
    if (!g_usblink_state.appdir[0]) return;
    char path[320];
    snprintf(path, sizeof(path), "%s/eq_presets.json", g_usblink_state.appdir);
    struct stat st;
    if (stat(path, &st) != 0) {
        snprintf(path, sizeof(path), "%s/presets.json", g_usblink_state.appdir);
        if (stat(path, &st) != 0) return;
    }
    if (!force && usblink_stamp_matches(&g_presets_stamp, &st)) return;
    usblink_stamp_set(&g_presets_stamp, &st);
    (void)eq_load_presets_json(path, g_presets, USBEQ_MAX_PRESETS);
}

void usbaudio_eq_load_settings_if_changed(int force) {
    if (!g_usblink_state.appdir[0]) return;
    char path[320];
    snprintf(path, sizeof(path), "%s/settings.json", g_usblink_state.appdir);
    struct stat st;
    if (stat(path, &st) != 0) {
        if (force) sync_preset_label_to_state();
        return;
    }
    if (!force && usblink_stamp_matches(&g_settings_stamp, &st)) return;
    usblink_stamp_set(&g_settings_stamp, &st);

    eq_settings_default(&g_settings);
    (void)eq_load_settings_json(path, &g_settings);
    sync_preset_label_to_state();
}

int usbaudio_link_preset_count(void) {
    return g_preset_count;
}

const char *usbaudio_link_preset_name(int idx) {
    return usbaudio_eq_localized_preset_name(idx);
}

/* Sonata is read-only on settings.json: only DSD auto-bypass notifies usbaudio_daemon via FIFO */
int usbaudio_link_set_eq_enabled_for(int is_builtin, int enabled) {
    if (!g_usblink_state.daemon_alive) return -1;
    char cmd[48];
    snprintf(cmd, sizeof(cmd), "eq_set %s %d", is_builtin ? "builtin" : "usb", enabled ? 1 : 0);
    if (bi_usbaudio_send_cmd(cmd) != 0) return -1;
    if (is_builtin) g_usblink_state.builtin_eq_enabled = enabled ? 1 : 0;
    else            g_usblink_state.eq_enabled = enabled ? 1 : 0;
    return 0;
}
