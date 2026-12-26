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
        [BP_BTN_F1] = 0x2c, [BP_BTN_F2] = 0x29,                         /* Space (web play/pause), Esc */
    },
    [REMOTE_KEYBOARD] = {
        [BP_BTN_UP] = 0x52, [BP_BTN_DOWN] = 0x51, [BP_BTN_LEFT] = 0x50, [BP_BTN_RIGHT] = 0x4f,
        [BP_BTN_A] = 0x28, [BP_BTN_B] = 0x29, [BP_BTN_X] = 0x2a, [BP_BTN_Y] = 0x2c,     /* Enter Esc Backspace Space */
        [BP_BTN_L1] = 0x4b, [BP_BTN_R1] = 0x4e, [BP_BTN_L2] = 0x4a, [BP_BTN_R2] = 0x4d, /* PgUp PgDn Home End */
        [BP_BTN_START] = MEDIA | 0xcd, [BP_BTN_SELECT] = 0x2b,
        [BP_BTN_F1] = 0x3e, [BP_BTN_F2] = 0x44,                         /* F5 (refresh), F11 (full screen) */
    },
};

static const RemoteHelp k_help[REMOTE_LAYOUTS][11] = {
    [REMOTE_MEDIA] = {
        { "A", "播放 / 暂停", "Play / pause" }, { "L1 R1", "上一首 / 下一首", "Previous / next" }, { "L2 R2", "快退 / 快进", "Rewind / forward" },
        { "↑ ↓", "电脑音量", "Volume" }, { "← →", "小步快退 / 快进", "Seek (arrow keys)" }, { "X", "电脑静音", "Mute" },
        { "Y", "全屏（F）", "Full screen (F)" }, { "B", "停止", "Stop" }, { "SELECT", "浏览器后退", "Browser back" }, { "START", "浏览器前进", "Browser forward" },
        { "F1 F2", "空格 / Esc", "Space / Esc" },
    },
    [REMOTE_KEYBOARD] = {
        { "↑↓←→", "方向键", "Arrow keys" }, { "A", "回车", "Enter" }, { "B", "Esc", "Esc" }, { "X", "退格", "Backspace" },
        { "Y", "空格", "Space" }, { "L1", "上一页", "Page up" }, { "R1", "下一页", "Page down" },
        { "L2 R2", "行首 / 行尾", "Home / End" }, { "START", "播放 / 暂停", "Play / pause" }, { "SELECT", "Tab", "Tab" },
        { "F1 F2", "刷新 / 全屏", "F5 / F11" },
    },
};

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
    uint16_t u = ev->kind == BP_EV_PRESS || ev->kind == BP_EV_DIR_PRESS ? k_map[l][ev->btn] : 0;
    if (!u) return 0;
    remote_release();
    if (s_held || send_usage(u, 1) != 0) return 1;      /* never press a second key over a stuck one */
    s_held = u;
    if (ev->kind == BP_EV_DIR_PRESS) s_held_btn = (int)ev->btn;
    else remote_tick();
    return 1;
}

const RemoteHelp *remote_help(RemoteLayout l, int *count) {
    *count = 11;
    return k_help[l];
}
