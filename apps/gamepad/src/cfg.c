#define _POSIX_C_SOURCE 200809L
#include "cfg.h"
#include "bt_hid.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void resolve_cfg_path(const char *path, char *out, size_t cap) {
    if (path && path[0]) {
        snprintf(out, cap, "%s", path);
        return;
    }
    const char *dir = getenv("BRICK_CONFIG_DIR");
    if (dir && dir[0]) {
        snprintf(out, cap, "%s/gamepad.conf", dir);
        return;
    }
    snprintf(out, cap, "%s", "/mnt/SDCARD/System/bricktodap/gamepad.conf");
}

static void sanitize_name(const char *in, char *out, size_t cap) {
    size_t j = 0;
    for (size_t i = 0; in && in[i] && j + 1 < cap; i++) {
        unsigned char c = (unsigned char)in[i];
        if (isalnum(c) || c == '-' || c == '_' || c == ' ') {
            out[j++] = (char)c;
        }
    }
    while (j > 0 && out[j - 1] == ' ') j--;
    out[j] = '\0';
    if (j == 0) snprintf(out, cap, "%s", "BrickGamepad");
}

static const char *mode_to_str(PadMode m) {
    switch (m) {
    case PAD_MODE_MEDIA:    return "media";
    case PAD_MODE_KEYBOARD: return "keyboard";
    default:                return "gamepad";
    }
}

static PadMode str_to_mode(const char *s) {
    if (strcmp(s, "media") == 0)    return PAD_MODE_MEDIA;
    if (strcmp(s, "keyboard") == 0) return PAD_MODE_KEYBOARD;
    return PAD_MODE_GAMEPAD;
}

static const char *layout_to_str(PadLayout l) {
    if (l == PAD_LAYOUT_DINPUT) return "dinput";
    return l == PAD_LAYOUT_NINTENDO ? "nintendo" : "xbox";
}

static PadLayout str_to_layout(const char *s) {
    if (strcmp(s, "dinput") == 0) return PAD_LAYOUT_DINPUT;
    return strcmp(s, "nintendo") == 0 ? PAD_LAYOUT_NINTENDO : PAD_LAYOUT_XBOX;
}

static const char *dpad_to_str(PadDpadMode d) {
    switch (d) {
    case PAD_DPAD_HAT:    return "hat";
    case PAD_DPAD_LSTICK: return "lstick";
    default:              return "fn_switch";
    }
}

static PadDpadMode str_to_dpad(const char *s) {
    if (strcmp(s, "hat") == 0)    return PAD_DPAD_HAT;
    if (strcmp(s, "lstick") == 0) return PAD_DPAD_LSTICK;
    return PAD_DPAD_FN_SWITCH;
}

static const char *fn_to_str(PadFnMode f) {
    switch (f) {
    case PAD_FN_SCREEN_OFF: return "screen_off";
    case PAD_FN_HOLD:       return "hold";
    case PAD_FN_NONE:       return "none";
    default:                return "stick_swap";
    }
}

static PadFnMode str_to_fn(const char *s) {
    if (strcmp(s, "screen_off") == 0) return PAD_FN_SCREEN_OFF;
    if (strcmp(s, "hold") == 0)       return PAD_FN_HOLD;
    if (strcmp(s, "none") == 0)       return PAD_FN_NONE;
    return PAD_FN_STICK_SWAP;
}

int pad_cfg_load(const char *path, PadCfg *cfg) {
    if (!cfg) return -1;
    pad_cfg_default(cfg);

    char p[256];
    resolve_cfg_path(path, p, sizeof(p));
    FILE *f = fopen(p, "r");
    if (!f) return -1;

    char line[160];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#' || line[0] == ';' || line[0] == '[' ||
            line[0] == '\n' || line[0] == '\r') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = line;
        char *v = eq + 1;
        k[strcspn(k, " \t\r\n")] = '\0';
        while (*v == ' ' || *v == '\t') v++;
        v[strcspn(v, "\r\n")] = '\0';

        if (strcmp(k, "mode") == 0) {
            cfg->mode = str_to_mode(v);
        } else if (strcmp(k, "layout") == 0) {
            cfg->layout = str_to_layout(v);
        } else if (strcmp(k, "dpad_mode") == 0) {
            cfg->dpad_mode = str_to_dpad(v);
        } else if (strcmp(k, "fn_mode") == 0) {
            cfg->fn_mode = str_to_fn(v);
        } else if (strcmp(k, "idle_min") == 0) {
            int mins = atoi(v);
            cfg->idle_min = mins < 1 ? 1 : mins > 120 ? 120 : mins;
        } else if (strcmp(k, "bt_name") == 0) {
            sanitize_name(v, cfg->bt_name, sizeof(cfg->bt_name));
        } else if (strcmp(k, "last_mac") == 0) {
            if (bt_mac_is_valid(v)) snprintf(cfg->last_mac, sizeof(cfg->last_mac), "%s", v);
        }
    }
    fclose(f);
    return 0;
}

int pad_cfg_save(const char *path, const PadCfg *cfg) {
    if (!cfg) return -1;
    char p[256], tmp[280];
    resolve_cfg_path(path, p, sizeof(p));
    snprintf(tmp, sizeof(tmp), "%s.tmp", p);

    char safe_name[32];
    sanitize_name(cfg->bt_name, safe_name, sizeof(safe_name));

    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    int rc = fprintf(f,
        "# BrickGamepad Configuration (UTF-8 LF)\n"
        "mode=%s\n"
        "layout=%s\n"
        "dpad_mode=%s\n"
        "fn_mode=%s\n"
        "idle_min=%d\n"
        "bt_name=%s\n"
        "last_mac=%s\n",
        mode_to_str(cfg->mode),
        layout_to_str(cfg->layout),
        dpad_to_str(cfg->dpad_mode),
        fn_to_str(cfg->fn_mode),
        cfg->idle_min < 1 ? 1 : cfg->idle_min > 120 ? 120 : cfg->idle_min,
        safe_name,
        bt_mac_is_valid(cfg->last_mac) ? cfg->last_mac : "");
    if (fflush(f) != 0 || fsync(fileno(f)) != 0 || fclose(f) != 0 || rc < 0) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, p) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}
