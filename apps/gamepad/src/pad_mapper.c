#include "pad_mapper.h"

#include <stdio.h>
#include <string.h>

#define PAD_BIT(b) (1u << (unsigned)(b))

void pad_cfg_default(PadCfg *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->mode      = PAD_MODE_GAMEPAD;
    cfg->layout    = PAD_LAYOUT_XBOX;
    cfg->dpad_mode = PAD_DPAD_FN_SWITCH;
    cfg->fn_mode   = PAD_FN_STICK_SWAP;
    cfg->idle_min  = 10;
    snprintf(cfg->bt_name, sizeof(cfg->bt_name), "%s", "BrickGamepad");
}

static void make_neutral_gamepad(PadHidPacket *p) {
    memset(p, 0, sizeof(*p));
    p->data[0] = HID_RPT_ID_GAMEPAD;
    p->data[3] = 8u; /* Hat Switch null state (centered) */
    p->len     = HID_RPT_LEN_GAMEPAD;
}

static void make_neutral_keyboard(PadHidPacket *p) {
    memset(p, 0, sizeof(*p));
    p->data[0] = HID_RPT_ID_KEYBOARD;
    p->len     = HID_RPT_LEN_KEYBOARD;
}

static void make_neutral_consumer(PadHidPacket *p) {
    memset(p, 0, sizeof(*p));
    p->data[0] = HID_RPT_ID_CONSUMER;
    p->len     = HID_RPT_LEN_CONSUMER;
}

void pad_mapper_init(PadMapperState *st) {
    if (!st) return;
    memset(st, 0, sizeof(*st));
    make_neutral_gamepad(&st->last[0]);
    make_neutral_keyboard(&st->last[1]);
    make_neutral_consumer(&st->last[2]);
}

int pad_mapper_is_lstick_active(const PadCfg *cfg, int fn_on) {
    if (!cfg) return 0;
    if (cfg->dpad_mode == PAD_DPAD_LSTICK) return 1;
    if (cfg->dpad_mode == PAD_DPAD_FN_SWITCH && cfg->fn_mode == PAD_FN_STICK_SWAP && fn_on) return 1;
    return 0;
}

static uint8_t dpad_to_hat(int dx, int dy) {
    if (dy < 0) {
        if (dx > 0) return 1u; /* NE */
        if (dx < 0) return 7u; /* NW */
        return 0u;             /* N  */
    }
    if (dy > 0) {
        if (dx > 0) return 3u; /* SE */
        if (dx < 0) return 5u; /* SW */
        return 4u;             /* S  */
    }
    if (dx > 0) return 2u;     /* E  */
    if (dx < 0) return 6u;     /* W  */
    return 8u;                 /* Null / centered */
}

static void encode_gamepad(const PadCfg *cfg, const PadRawState *raw, PadHidPacket *p) {
    make_neutral_gamepad(p);
    uint32_t m = raw->btn_mask;
    uint16_t btns = 0;

    if (cfg->layout == PAD_LAYOUT_XBOX) {
        /* Standard PC/Android HID gamepad bit layout:
         * B0=South(A), B1=East(B), B2=West(X), B3=North(Y) */
        if (m & PAD_BIT(BP_BTN_B)) btns |= (1u << 0);
        if (m & PAD_BIT(BP_BTN_A)) btns |= (1u << 1);
        if (m & PAD_BIT(BP_BTN_Y)) btns |= (1u << 2);
        if (m & PAD_BIT(BP_BTN_X)) btns |= (1u << 3);
    } else if (cfg->layout == PAD_LAYOUT_DINPUT) {
        if (m & PAD_BIT(BP_BTN_Y)) btns |= (1u << 0);
        if (m & PAD_BIT(BP_BTN_B)) btns |= (1u << 1);
        if (m & PAD_BIT(BP_BTN_A)) btns |= (1u << 2);
        if (m & PAD_BIT(BP_BTN_X)) btns |= (1u << 3);
    } else {
        /* Nintendo / Japanese handheld layout:
         * B0=A, B1=B, B2=X, B3=Y */
        if (m & PAD_BIT(BP_BTN_A)) btns |= (1u << 0);
        if (m & PAD_BIT(BP_BTN_B)) btns |= (1u << 1);
        if (m & PAD_BIT(BP_BTN_X)) btns |= (1u << 2);
        if (m & PAD_BIT(BP_BTN_Y)) btns |= (1u << 3);
    }

    if (m & PAD_BIT(BP_BTN_L1))     btns |= (1u << 4);
    if (m & PAD_BIT(BP_BTN_R1))     btns |= (1u << 5);
    if (m & PAD_BIT(BP_BTN_L2))     btns |= (1u << 6);
    if (m & PAD_BIT(BP_BTN_R2))     btns |= (1u << 7);
    if (m & PAD_BIT(BP_BTN_SELECT)) btns |= (1u << 8);
    if (m & PAD_BIT(BP_BTN_START))  btns |= (1u << 9);
    if (m & PAD_BIT(BP_BTN_F1))     btns |= (1u << 10); /* L3 */
    if (m & PAD_BIT(BP_BTN_F2))     btns |= (1u << 11); /* R3 */
    if (m & PAD_BIT(BP_BTN_MENU))   btns |= (1u << 12); /* Home / Guide */

    p->data[1] = (uint8_t)(btns & 0xFFu);
    p->data[2] = (uint8_t)((btns >> 8) & 0xFFu);

    int dx = ((m & PAD_BIT(BP_BTN_RIGHT)) ? 1 : 0) - ((m & PAD_BIT(BP_BTN_LEFT)) ? 1 : 0);
    int dy = ((m & PAD_BIT(BP_BTN_DOWN))  ? 1 : 0) - ((m & PAD_BIT(BP_BTN_UP))   ? 1 : 0);

    if (pad_mapper_is_lstick_active(cfg, raw->fn_on)) {
        p->data[3] = 8u; /* Hat centered */
        p->data[4] = (uint8_t)(int8_t)(dx * 127); /* Left Stick X */
        p->data[5] = (uint8_t)(int8_t)(dy * 127); /* Left Stick Y */
    } else {
        p->data[3] = dpad_to_hat(dx, dy);
        p->data[4] = 0u;
        p->data[5] = 0u;
    }

    /* Right stick neutral */
    p->data[6] = 0u;
    p->data[7] = 0u;

    /* Analog trigger channels Rx (L2) / Ry (R2) for games that read trigger axes */
    p->data[8] = (m & PAD_BIT(BP_BTN_L2)) ? 255u : 0u;
    p->data[9] = (m & PAD_BIT(BP_BTN_R2)) ? 255u : 0u;
}

static void kbd_add_key(PadHidPacket *kbd, uint8_t keycode) {
    if (!keycode) return;
    for (int i = 3; i < 9; i++) {
        if (kbd->data[i] == keycode) return;
        if (kbd->data[i] == 0) {
            kbd->data[i] = keycode;
            return;
        }
    }
}

/* Media layout mirrors BrickToDAP apps/dac/src/remote.c REMOTE_MEDIA (plus F1/F2 Space/Esc). */
static void encode_media(const PadRawState *raw, PadHidPacket *kbd, PadHidPacket *cons) {
    make_neutral_keyboard(kbd);
    make_neutral_consumer(cons);
    uint32_t m = raw->btn_mask;

    /* Keyboard usages in media mode */
    if (m & PAD_BIT(BP_BTN_LEFT))  kbd_add_key(kbd, 0x50u); /* Left Arrow (seek back) */
    if (m & PAD_BIT(BP_BTN_RIGHT)) kbd_add_key(kbd, 0x4Fu); /* Right Arrow (seek forward) */
    if (m & PAD_BIT(BP_BTN_Y))     kbd_add_key(kbd, 0x09u); /* F (fullscreen) */
    if (m & PAD_BIT(BP_BTN_F1))    kbd_add_key(kbd, 0x2Cu); /* Space */
    if (m & PAD_BIT(BP_BTN_F2))    kbd_add_key(kbd, 0x29u); /* Esc */

    /* Consumer Control usage (single active usage, prioritized for responsiveness) */
    uint16_t usage = 0;
    if (m & PAD_BIT(BP_BTN_UP))          usage = 0x00E9u; /* Volume Increment */
    else if (m & PAD_BIT(BP_BTN_DOWN))   usage = 0x00EAu; /* Volume Decrement */
    else if (m & PAD_BIT(BP_BTN_A))      usage = 0x00CDu; /* Play / Pause */
    else if (m & PAD_BIT(BP_BTN_B))      usage = 0x00B7u; /* Stop */
    else if (m & PAD_BIT(BP_BTN_X))      usage = 0x00E2u; /* Mute */
    else if (m & PAD_BIT(BP_BTN_L1))     usage = 0x00B6u; /* Scan Previous Track */
    else if (m & PAD_BIT(BP_BTN_R1))     usage = 0x00B5u; /* Scan Next Track */
    else if (m & PAD_BIT(BP_BTN_L2))     usage = 0x00B4u; /* Rewind */
    else if (m & PAD_BIT(BP_BTN_R2))     usage = 0x00B3u; /* Fast Forward */
    else if (m & PAD_BIT(BP_BTN_SELECT)) usage = 0x0224u; /* AC Back (browser back) */
    else if (m & PAD_BIT(BP_BTN_START))  usage = 0x0225u; /* AC Forward (browser forward) */

    cons->data[1] = (uint8_t)(usage & 0xFFu);
    cons->data[2] = (uint8_t)((usage >> 8) & 0xFFu);
}

/* Keyboard layout mirrors BrickToDAP apps/dac/src/remote.c REMOTE_KEYBOARD with true 6KRO + Ctrl/Alt. */
static void encode_keyboard(const PadRawState *raw, PadHidPacket *kbd, PadHidPacket *cons) {
    make_neutral_keyboard(kbd);
    make_neutral_consumer(cons);
    uint32_t m = raw->btn_mask;

    /* Modifiers on F1/F2 for shortcuts (Ctrl+..., Alt+Tab, etc.) */
    uint8_t mods = 0;
    if (m & PAD_BIT(BP_BTN_F1)) mods |= 0x01u; /* Left Ctrl */
    if (m & PAD_BIT(BP_BTN_F2)) mods |= 0x04u; /* Left Alt */
    kbd->data[1] = mods;

    if (m & PAD_BIT(BP_BTN_UP))     kbd_add_key(kbd, 0x52u); /* Up */
    if (m & PAD_BIT(BP_BTN_DOWN))   kbd_add_key(kbd, 0x51u); /* Down */
    if (m & PAD_BIT(BP_BTN_LEFT))   kbd_add_key(kbd, 0x50u); /* Left */
    if (m & PAD_BIT(BP_BTN_RIGHT))  kbd_add_key(kbd, 0x4Fu); /* Right */
    if (m & PAD_BIT(BP_BTN_A))      kbd_add_key(kbd, 0x28u); /* Enter */
    if (m & PAD_BIT(BP_BTN_B))      kbd_add_key(kbd, 0x29u); /* Escape */
    if (m & PAD_BIT(BP_BTN_X))      kbd_add_key(kbd, 0x2Au); /* Backspace */
    if (m & PAD_BIT(BP_BTN_Y))      kbd_add_key(kbd, 0x2Cu); /* Space */
    if (m & PAD_BIT(BP_BTN_L1))     kbd_add_key(kbd, 0x4Bu); /* Page Up */
    if (m & PAD_BIT(BP_BTN_R1))     kbd_add_key(kbd, 0x4Eu); /* Page Down */
    if (m & PAD_BIT(BP_BTN_L2))     kbd_add_key(kbd, 0x4Au); /* Home */
    if (m & PAD_BIT(BP_BTN_R2))     kbd_add_key(kbd, 0x4Du); /* End */
    if (m & PAD_BIT(BP_BTN_SELECT)) kbd_add_key(kbd, 0x2Bu); /* Tab */

    if (m & PAD_BIT(BP_BTN_START)) {
        cons->data[1] = 0xCDu; /* Play / Pause */
        cons->data[2] = 0x00u;
    }
}

static int emit_if_changed(PadMapperState *st, int slot, const PadHidPacket *pkt,
                           PadHidPacket *out, int *cnt) {
    if (!st->has_last[slot] ||
        st->last[slot].len != pkt->len ||
        memcmp(st->last[slot].data, pkt->data, pkt->len) != 0) {
        st->last[slot] = *pkt;
        st->has_last[slot] = 1;
        if (out && *cnt < 3) {
            out[(*cnt)++] = *pkt;
        }
        return 1;
    }
    return 0;
}

int pad_mapper_encode(PadMapperState *st, const PadCfg *cfg, const PadRawState *raw,
                      PadHidPacket out[3]) {
    if (!st || !cfg || !raw) return 0;
    PadHidPacket next[3];
    make_neutral_gamepad(&next[0]);
    make_neutral_keyboard(&next[1]);
    make_neutral_consumer(&next[2]);

    switch (cfg->mode) {
    case PAD_MODE_GAMEPAD:
        encode_gamepad(cfg, raw, &next[0]);
        break;
    case PAD_MODE_MEDIA:
        encode_media(raw, &next[1], &next[2]);
        break;
    case PAD_MODE_KEYBOARD:
        encode_keyboard(raw, &next[1], &next[2]);
        break;
    default:
        break;
    }

    int cnt = 0;
    /* Only emit slots that actually changed vs. last sent (avoids flooding unused report IDs). */
    for (int i = 0; i < 3; i++) {
        /* If never sent before and neutral, skip emitting until needed unless it is the active mode's primary report */
        if (!st->has_last[i]) {
            PadHidPacket z;
            if (i == 0) make_neutral_gamepad(&z);
            else if (i == 1) make_neutral_keyboard(&z);
            else make_neutral_consumer(&z);
            if (memcmp(next[i].data, z.data, z.len) == 0) {
                st->last[i] = z;
                st->has_last[i] = 1;
                continue;
            }
        }
        emit_if_changed(st, i, &next[i], out, &cnt);
    }
    return cnt;
}

int pad_mapper_release_all(PadMapperState *st, PadHidPacket out[3]) {
    if (!st) return 0;
    PadHidPacket z[3];
    make_neutral_gamepad(&z[0]);
    make_neutral_keyboard(&z[1]);
    make_neutral_consumer(&z[2]);
    int cnt = 0;
    for (int i = 0; i < 3; i++) {
        st->last[i] = z[i];
        st->has_last[i] = 1;
        if (out) out[cnt++] = z[i];
    }
    return cnt;
}

static const PadHelpItem k_help_media[10] = {
    { "A",      "播放 / 暂停",   "Play / Pause" },
    { "L1 R1",  "上一首 / 下一首", "Prev / Next" },
    { "L2 R2",  "快退 / 快进",   "Rewind / FF" },
    { "↑ ↓",    "主机音量",      "Volume" },
    { "← →",    "小步快退 / 快进", "Seek (Arrows)" },
    { "X",      "主机静音",      "Mute" },
    { "Y",      "全屏 (F)",     "Fullscreen (F)" },
    { "B",      "停止",          "Stop" },
    { "SELECT", "浏览器后退",    "Browser Back" },
    { "START",  "浏览器前进",    "Browser Forward" },
};

static const PadHelpItem k_help_keyboard[10] = {
    { "↑↓←→",   "方向键",        "Arrow Keys" },
    { "A",      "回车 (Enter)",  "Enter" },
    { "B",      "返回 (Esc)",    "Esc" },
    { "X",      "退格",          "Backspace" },
    { "Y",      "空格",          "Space" },
    { "L1 R1",  "上 / 下一页",   "Page Up / Down" },
    { "L2 R2",  "行首 / 行尾",   "Home / End" },
    { "SELECT", "Tab",          "Tab" },
    { "START",  "播放 / 暂停",   "Play / Pause" },
    { "F1 F2",  "Ctrl / Alt",   "Ctrl / Alt" },
};

static const PadHelpItem k_help_xbox[10] = {
    { "↑↓←→",   "十字键 / 左摇杆", "D-Pad / L-Stick" },
    { "B / A",  "A / B (Xbox)",  "A / B (Xbox)" },
    { "Y / X",  "X / Y (Xbox)",  "X / Y (Xbox)" },
    { "L1 R1",  "LB / RB",       "LB / RB" },
    { "L2 R2",  "LT / RT 扳机",  "LT / RT Trigger" },
    { "SELECT", "View / Back",   "View / Back" },
    { "START",  "Menu / Start",  "Menu / Start" },
    { "F1 F2",  "L3 / R3",       "L3 / R3" },
    { "MENU",   "短按 Home",     "Tap: Home" },
    { "长按MENU","本机菜单",      "Hold: App Menu" },
};

static const PadHelpItem k_help_nintendo[10] = {
    { "↑↓←→",   "十字键 / 左摇杆", "D-Pad / L-Stick" },
    { "A / B",  "A / B (日系)",  "A / B (Nintendo)" },
    { "X / Y",  "X / Y (日系)",  "X / Y (Nintendo)" },
    { "L1 R1",  "L / R",         "L / R" },
    { "L2 R2",  "ZL / ZR 扳机",  "ZL / ZR Trigger" },
    { "SELECT", "Select / -",    "Select / -" },
    { "START",  "Start / +",     "Start / +" },
    { "F1 F2",  "L3 / R3",       "L3 / R3" },
    { "MENU",   "短按 Home",     "Tap: Home" },
    { "长按MENU","本机菜单",      "Hold: App Menu" },
};

static const PadHelpItem k_help_dinput[10] = {
    { "↑↓←→",   "十字键 / 左摇杆", "D-Pad / L-Stick" },
    { "Y / B",  "按钮 1 / 2",    "Button 1 / 2" },
    { "A / X",  "按钮 3 / 4",    "Button 3 / 4" },
    { "L1 R1",  "按钮 5 / 6",    "Button 5 / 6" },
    { "L2 R2",  "按钮 7 / 8",    "Button 7 / 8" },
    { "SELECT", "按钮 9",        "Button 9" },
    { "START",  "按钮 10",       "Button 10" },
    { "F1 F2",  "按钮 11 / 12",  "Button 11 / 12" },
    { "MENU",   "短按 按钮 13",  "Tap: Button 13" },
    { "长按MENU","本机菜单",      "Hold: App Menu" },
};

const PadHelpItem *pad_mapper_help(PadMode mode, PadLayout layout, int *out_count) {
    if (out_count) *out_count = 10;
    if (mode == PAD_MODE_MEDIA)    return k_help_media;
    if (mode == PAD_MODE_KEYBOARD) return k_help_keyboard;
    if (layout == PAD_LAYOUT_DINPUT) return k_help_dinput;
    return layout == PAD_LAYOUT_NINTENDO ? k_help_nintendo : k_help_xbox;
}
