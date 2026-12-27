#define _GNU_SOURCE
#include "remote.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#ifndef REMOTE_DEV
#define REMOTE_DEV "/dev/brick_keys"
#endif

/* HID usages: keyboard page, or consumer page with MEDIA added */
#define MEDIA 0x1000
static const uint16_t k_map[REMOTE_LAYOUTS][BP_BTN_COUNT] = {
    [REMOTE_MEDIA] = {
        [BP_BTN_UP] = MEDIA | 0xe9, [BP_BTN_DOWN] = MEDIA | 0xea,       /* volume */
        [BP_BTN_LEFT] = 0x50, [BP_BTN_RIGHT] = 0x4f,                    /* arrows: seek in most players */
        [BP_BTN_A] = MEDIA | 0xcd, [BP_BTN_X] = MEDIA | 0xe2,           /* play/pause, mute */
        [BP_BTN_Y] = 0x09, [BP_BTN_B] = MEDIA | 0xb7,                   /* F: full screen, stop */
        [BP_BTN_L1] = MEDIA | 0xb6, [BP_BTN_R1] = MEDIA | 0xb5,         /* previous / next track */
        [BP_BTN_L2] = MEDIA | 0xb4, [BP_BTN_R2] = MEDIA | 0xb3,         /* rewind, fast forward */
        [BP_BTN_SELECT] = MEDIA | 0x224, [BP_BTN_START] = MEDIA | 0x225,    /* browser back, forward */
    },
    [REMOTE_KEYBOARD] = {
        [BP_BTN_UP] = 0x52, [BP_BTN_DOWN] = 0x51, [BP_BTN_LEFT] = 0x50, [BP_BTN_RIGHT] = 0x4f,
        [BP_BTN_A] = 0x28, [BP_BTN_B] = 0x29, [BP_BTN_X] = 0x2a, [BP_BTN_Y] = 0x2c,     /* Enter Esc Backspace Space */
        [BP_BTN_L1] = 0x4b, [BP_BTN_R1] = 0x4e, [BP_BTN_L2] = 0x4a, [BP_BTN_R2] = 0x4d, /* PgUp PgDn Home End */
        [BP_BTN_START] = MEDIA | 0xcd, [BP_BTN_SELECT] = 0x2b,
    },
};

static const uint16_t k_fn_usage[REMOTE_FN_COUNT] = {
    [REMOTE_FN_GLOBAL] = 0,
    [REMOTE_FN_SPACE]  = 0x2c,
    [REMOTE_FN_ESC]    = 0x29,
    [REMOTE_FN_ENTER]  = 0x28,
    [REMOTE_FN_TAB]    = 0x2b,
    [REMOTE_FN_F5]     = 0x3e,
    [REMOTE_FN_F11]    = 0x44,
    [REMOTE_FN_PLAY]   = MEDIA | 0xcd,
    [REMOTE_FN_MUTE]   = MEDIA | 0xe2,
    [REMOTE_FN_PREV]   = MEDIA | 0xb6,
    [REMOTE_FN_NEXT]   = MEDIA | 0xb5,
    [REMOTE_FN_F]      = 0x09,
};

static const struct { const char *zh, *en, *szh, *sen; } k_fn_info[REMOTE_FN_COUNT] = {
    [REMOTE_FN_GLOBAL] = { "跟随全局", "Follow global", "全局", "Global" },
    [REMOTE_FN_SPACE]  = { "空格", "Space", "空格", "Space" },
    [REMOTE_FN_ESC]    = { "Esc", "Esc", "Esc", "Esc" },
    [REMOTE_FN_ENTER]  = { "回车", "Enter", "回车", "Enter" },
    [REMOTE_FN_TAB]    = { "Tab", "Tab", "Tab", "Tab" },
    [REMOTE_FN_F5]     = { "刷新 (F5)", "Refresh (F5)", "F5", "F5" },
    [REMOTE_FN_F11]    = { "全屏 (F11)", "Full screen (F11)", "F11", "F11" },
    [REMOTE_FN_PLAY]   = { "播放 / 暂停", "Play / pause", "播/停", "Play" },
    [REMOTE_FN_MUTE]   = { "电脑静音", "Mute", "静音", "Mute" },
    [REMOTE_FN_PREV]   = { "上一首", "Previous", "上首", "Prev" },
    [REMOTE_FN_NEXT]   = { "下一首", "Next", "下首", "Next" },
    [REMOTE_FN_F]      = { "网页全屏 (F)", "Web full screen (F)", "F", "F" },
};

static const RemoteHelp k_help[REMOTE_LAYOUTS][10] = {
    [REMOTE_MEDIA] = {
        { "A", "播放 / 暂停", "Play / pause" }, { "L1 R1", "上一首 / 下一首", "Previous / next" }, { "L2 R2", "快退 / 快进", "Rewind / forward" },
        { "↑ ↓", "电脑音量", "Volume" }, { "← →", "小步快退 / 快进", "Seek (arrow keys)" }, { "X", "电脑静音", "Mute" },
        { "Y", "全屏（F）", "Full screen (F)" }, { "B", "停止", "Stop" }, { "SELECT", "浏览器后退", "Browser back" }, { "START", "浏览器前进", "Browser forward" },
    },
    [REMOTE_KEYBOARD] = {
        { "↑↓←→", "方向键", "Arrow keys" }, { "A", "回车", "Enter" }, { "B", "Esc", "Esc" }, { "X", "退格", "Backspace" },
        { "Y", "空格", "Space" }, { "L1", "上一页", "Page up" }, { "R1", "下一页", "Page down" },
        { "L2 R2", "行首 / 行尾", "Home / End" }, { "START", "播放 / 暂停", "Play / pause" }, { "SELECT", "Tab", "Tab" },
    },
};

static RemoteFnKey s_fn[2] = { REMOTE_FN_GLOBAL, REMOTE_FN_GLOBAL };

void remote_set_fn(RemoteFnKey f1, RemoteFnKey f2) {
    s_fn[0] = (f1 >= 0 && f1 < REMOTE_FN_COUNT) ? f1 : REMOTE_FN_GLOBAL;
    s_fn[1] = (f2 >= 0 && f2 < REMOTE_FN_COUNT) ? f2 : REMOTE_FN_GLOBAL;
}

const char *remote_fn_name(RemoteFnKey k, int zh) {
    if (k < 0 || k >= REMOTE_FN_COUNT) k = REMOTE_FN_GLOBAL;
    return zh ? k_fn_info[k].zh : k_fn_info[k].en;
}

const char *remote_fn_short(RemoteFnKey k, int zh) {
    if (k < 0 || k >= REMOTE_FN_COUNT) k = REMOTE_FN_GLOBAL;
    return zh ? k_fn_info[k].szh : k_fn_info[k].sen;
}

static uint16_t s_held;        /* usage the computer believes is down */
static int      s_held_btn = -1;

/* The device is opened for each report: an open one would keep the module from being unloaded. */
static int send_usage(uint16_t usage, int down) {
    uint8_t r[8] = { 1, 0, (uint8_t)usage };
    size_t n = 8;
    if (usage & MEDIA) { r[0] = 2; r[1] = (uint8_t)usage; r[2] = (usage & ~MEDIA) >> 8; n = 3; }
    if (!down) memset(r + 1, 0, 7);
    int fd = open(REMOTE_DEV, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return ENODEV;
    int e = write(fd, r, n) == (ssize_t)n ? 0 : errno;
    close(fd);
    return e;
}

void remote_tick(void) {
    if (s_held && s_held_btn < 0 && send_usage(s_held, 0) != EAGAIN) s_held = 0;
}

void remote_release(void) {
    s_held_btn = -1;
    remote_tick();
}

int remote_input(RemoteLayout l, const BpInputEvent *ev) {
    if (ev->btn < 0 || ev->btn >= BP_BTN_COUNT) return 0;
    if (ev->kind == BP_EV_DIR_RELEASE) {
        if (s_held_btn == (int)ev->btn) remote_release();
        return 1;
    }
    uint16_t u = 0;
    if (ev->kind == BP_EV_PRESS || ev->kind == BP_EV_DIR_PRESS) {
        if (ev->btn == BP_BTN_F1) u = k_fn_usage[s_fn[0]];
        else if (ev->btn == BP_BTN_F2) u = k_fn_usage[s_fn[1]];
        else u = k_map[l][ev->btn];
    }
    if (!u) return 0;
    remote_release();
    if (s_held || send_usage(u, 1) != 0) return 1;      /* never press a second key over a stuck one */
    s_held = u;
    if (ev->kind == BP_EV_DIR_PRESS) s_held_btn = (int)ev->btn;
    else remote_tick();
    return 1;
}

const RemoteHelp *remote_help(RemoteLayout l, int *count) {
    *count = 10;
    return k_help[l];
}
