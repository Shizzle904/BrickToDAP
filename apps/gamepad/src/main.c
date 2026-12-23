#define _GNU_SOURCE
/*
 * BrickGamepad — Standalone Classic Bluetooth HID Gamepad, Media Remote & 6KRO Keyboard
 * for TrimUI Brick (TG3040 / Allwinner A133P).
 *
 * Design invariants:
 * - Zero kernel modules: pure userspace Classic BT HIDP (BlueZ ProfileManager1 + L2CAP PSM 17/19).
 * - Direct /dev/input/js0 raw bitmask capture for true multi-button concurrency & zero-latency release.
 * - Safe /dev/disp screen-off (short Power press) lets the handheld act as a zero-FPS wireless pad.
 * - Cleanly restores prior Bluetooth state & BrickToDAP btaudio hook on normal or crash exit.
 */
#include "bt_hid.h"
#include "cfg.h"
#include "pad_input.h"
#include "pad_mapper.h"
#include "ui_view.h"

#include "brick_ipc.h"
#include "brick_platform.h"
#include "brick_ui.h"

#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t g_quit;
static void on_quit(int s) { (void)s; g_quit = 1; }

static PadCfg         s_cfg;
static PadMapperState s_mapper;
static PadInputFsm    s_fsm;
static BtHidStatus    s_bt;
static BuMenu         s_menu;
static int            s_host_sel;

enum {
    M_MODE = 1,
    M_LAYOUT,
    M_DPAD,
    M_FN,
    M_PAIR,
    M_DISCONNECT,
    M_SCREEN_OFF,
    M_EXIT
};

static void send_release_all(void) {
    PadHidPacket pkts[3];
    int n = pad_mapper_release_all(&s_mapper, pkts);
    for (int i = 0; i < n; i++) bt_hid_send_report(&pkts[i]);
}

static void menu_open(void) {
    const char *modes[]   = { bu_tr("蓝牙手柄", "Gamepad"), bu_tr("媒体遥控", "Media Remote"), bu_tr("无线键盘", "Keyboard") };
    const char *layouts[] = { bu_tr("Xbox / PC", "Xbox / PC"), bu_tr("任天堂 / 原生", "Nintendo") };
    const char *dpads[]   = { bu_tr("十字键", "D-Pad"), bu_tr("模拟左摇杆", "Left Stick"), bu_tr("FN 拨杆切换", "FN Switch") };
    const char *fns[]     = { bu_tr("切左摇杆", "L-Stick Swap"), bu_tr("息屏继续操控", "Screen Off"), bu_tr("锁定防误触", "Hold Lock"), bu_tr("禁用", "Disabled") };

    bu_menu_init(&s_menu, bu_tr("蓝牙手柄设置", "Bluetooth Gamepad"));
    bu_menu_add_choice(&s_menu, M_MODE,   0, bu_tr("操控模式", "Mode"),     modes,   PAD_MODE_COUNT,      s_cfg.mode);
    bu_menu_add_choice(&s_menu, M_LAYOUT, 0, bu_tr("手柄键位", "Layout"),   layouts, PAD_LAYOUT_COUNT,    s_cfg.layout);
    bu_menu_add_choice(&s_menu, M_DPAD,   0, bu_tr("十字键",   "D-Pad"),    dpads,   PAD_DPAD_MODE_COUNT, s_cfg.dpad_mode);
    bu_menu_add_choice(&s_menu, M_FN,     0, bu_tr("FN 拨杆",  "FN Switch"), fns,    PAD_FN_MODE_COUNT,   s_cfg.fn_mode);

    bu_menu_add_item(&s_menu, M_PAIR,       1,
                     s_bt.discoverable ? bu_tr("停止配对广播", "Stop Pairing") : bu_tr("开启配对广播", "Start Pairing"),
                     s_bt.discoverable ? bu_tr("广播中", "On") : "180s");
    bu_menu_add_item(&s_menu, M_DISCONNECT, 1, bu_tr("断开当前主机", "Disconnect Host"),
                     s_bt.state == BT_HID_CONNECTED ? bu_tr("已连接", "Linked") : bu_tr("未连接", "Idle"));
    bu_menu_add_item(&s_menu, M_SCREEN_OFF, 1, bu_tr("息屏继续操控", "Screen Off & Play"), bu_tr("电源键唤醒", "Power wakes"));
    bu_menu_add_item(&s_menu, M_EXIT,       1, bu_tr("退出蓝牙手柄", "Exit Gamepad"), "");

    s_menu.open = 1;
    s_menu.open_ms = bp_now_ms();
}

/* Returns 1 if the user requested to exit the application. */
static int menu_handle(const BpInputEvent *ev, int *out_blank_now) {
    int id = -1;
    bu_menu_handle_input(&s_menu, ev, &id);
    if (id == M_PAIR) {
        bt_hid_set_discoverable(!s_bt.discoverable, 180);
        s_menu.open = 0;
    } else if (id == M_DISCONNECT) {
        send_release_all();
        bt_hid_disconnect();
        s_menu.open = 0;
    } else if (id == M_SCREEN_OFF) {
        s_menu.open = 0;
        if (out_blank_now) *out_blank_now = 1;
    } else if (id == M_EXIT) {
        s_menu.open = 0;
        return 1;
    }

    if (!s_menu.open) {
        PadCfg next = s_cfg;
        next.mode      = (PadMode)bu_menu_get_item_choice(&s_menu, M_MODE);
        next.layout    = (PadLayout)bu_menu_get_item_choice(&s_menu, M_LAYOUT);
        next.dpad_mode = (PadDpadMode)bu_menu_get_item_choice(&s_menu, M_DPAD);
        next.fn_mode   = (PadFnMode)bu_menu_get_item_choice(&s_menu, M_FN);
        if (memcmp(&next, &s_cfg, sizeof(next)) != 0) {
            int mode_changed = (next.mode != s_cfg.mode);
            s_cfg = next;
            pad_cfg_save(NULL, &s_cfg);
            if (mode_changed) send_release_all();
        }
    }
    return 0;
}

static void farewell(const char *msg) {
    bu_gfx_clear(bu_theme_color(BU_COL_BG));
    bu_draw_text_vcenter(BU_FONT_L, msg, 0, 0, BU_SCREEN_H, BU_SCREEN_W,
                         BU_ALIGN_CENTER, bu_theme_color(BU_COL_TEXT_SUB));
    bu_gfx_present();
}

static void wait_inputs(int timeout_ms) {
    struct pollfd fds[2];
    int nfds = 0;
    int jfd = pad_hw_fd();
    int pfd = bp_powerkey_get_fd();
    if (jfd >= 0) fds[nfds++] = (struct pollfd){ .fd = jfd, .events = POLLIN };
    if (pfd >= 0) fds[nfds++] = (struct pollfd){ .fd = pfd, .events = POLLIN };
    if (nfds > 0) {
        (void)poll(fds, (nfds_t)nfds, timeout_ms);
    } else {
        bp_sleep_ms(timeout_ms);
    }
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_quit;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    /* Deliberately omit BP_INIT_INPUT so pad_input owns /dev/input/js0 exclusively. */
    if (bp_init(BP_INIT_POWERKEY | BP_INIT_DISPLAY | BP_INIT_SIGNALS) != 0) return 1;
    if (bu_gfx_init("BrickGamepad") != 0) {
        bp_shutdown();
        return 1;
    }
    bu_gfx_set_frosted_modals(1);

    pad_cfg_load(NULL, &s_cfg);
    pad_mapper_init(&s_mapper);
    pad_fsm_init(&s_fsm);
    (void)pad_hw_open();

    bp_keep_awake_acquire("gamepad");
    bt_hid_start(s_cfg.bt_name);

    BpSysStatus sys;
    bp_poll_sys_status(&sys);
    BuModal power = { 0 }, leave = { 0 };
    uint32_t last_sys = bp_now_ms(), last_active = bp_now_ms();
    int held_awake = 1, running = 1, poweroff = 0, dirty = 1, had_toast = 0;
    int was_connected = 0;

    while (running && !g_quit) {
        uint32_t now = bp_now_ms();

        /* 1. Poll BT HID service snapshot */
        BtHidStatus bt;
        bt_hid_status(&bt);
        if (memcmp(&bt, &s_bt, sizeof(bt)) != 0) {
            if (bt.state == BT_HID_CONNECTED && !was_connected) {
                if (bt.host_mac[0] && strcmp(s_cfg.last_mac, bt.host_mac) != 0) {
                    snprintf(s_cfg.last_mac, sizeof(s_cfg.last_mac), "%s", bt.host_mac);
                    pad_cfg_save(NULL, &s_cfg);
                }
                bu_toast_show(bu_tr("蓝牙主机已连接", "Host connected"), BU_TOAST_OK, 1800);
            } else if (bt.state != BT_HID_CONNECTED && was_connected) {
                bu_toast_show(bu_tr("蓝牙连接已断开", "Host disconnected"), BU_TOAST_WARN, 1800);
            }
            was_connected = (bt.state == BT_HID_CONNECTED);
            if (s_host_sel >= bt.paired_count) s_host_sel = bt.paired_count > 0 ? bt.paired_count - 1 : 0;
            s_bt = bt;
            dirty = 1;
        }

        int popup = s_menu.open || power.open || leave.open;
        int passthrough = (s_bt.state == BT_HID_CONNECTED) && !popup;
        pad_fsm_set_passthrough(&s_fsm, passthrough, now);

        /* 2. Power key handling (short press: safe /dev/disp blank while wireless pad stays live) */
        BpPowerKeyEvent pk = bp_powerkey_poll(now);
        if (pk == BP_PWRKEY_SHORT_PRESS) {
            if (bp_is_screen_off()) bp_screen_wake();
            else bu_screen_off();
            dirty = 1;
        } else if (pk == BP_PWRKEY_LONG_PRESS) {
            if (bp_is_screen_off()) bp_screen_wake();
            send_release_all();
            bu_modal_open_poweroff(&power);
            dirty = 1;
        }

        /* 3. Raw /dev/input/js0 + FN poll */
        uint32_t raw_mask = 0;
        int fn_on = 0;
        pad_hw_poll(&raw_mask, &fn_on);

        int hid_dirty = 0, fn_changed = 0, ui_n = 0;
        BpInputEvent ui_evs[16];
        int fn_is_hold = (s_cfg.fn_mode == PAD_FN_HOLD);
        PadSpecialAction act = pad_fsm_step(&s_fsm, raw_mask, fn_on, fn_is_hold, now,
                                            &hid_dirty, &fn_changed, ui_evs, 16, &ui_n);

        if (raw_mask != 0 || ui_n > 0 || fn_changed) last_active = now;

        if (fn_changed) {
            if (s_cfg.fn_mode == PAD_FN_SCREEN_OFF) {
                if (fn_on) bu_screen_off();
                else if (bp_is_screen_off()) bp_screen_wake();
            }
            dirty = 1;
        }

        if (act == PAD_ACT_OPEN_MENU) {
            send_release_all();
            if (bp_is_screen_off()) bp_screen_wake();
            menu_open();
            dirty = 1;
        } else if (passthrough && hid_dirty) {
            PadHidPacket pkts[3];
            int np = pad_mapper_encode(&s_mapper, &s_cfg, &s_fsm.effective, pkts);
            for (int i = 0; i < np; i++) bt_hid_send_report(&pkts[i]);
            if (!bp_is_screen_off()) dirty = 1;
        }

        /* 4. Handle UI navigation events (when not in passthrough) */
        for (int i = 0; i < ui_n && running; i++) {
            BpInputEvent *ev = &ui_evs[i];
            if (bp_is_screen_off()) continue;
            dirty = 1;
            if (power.open) {
                BuModalResult r = bu_modal_handle_input(&power, ev);
                if (r == BU_MODAL_RES_PRIMARY) {
                    poweroff = 1;
                    running = 0;
                } else if (r == BU_MODAL_RES_TERTIARY) {
                    send_release_all();
                    bt_hid_stop();
                    bp_keep_awake_release("gamepad");
                    bu_screen_off();
                    (void)bp_system_deep_sleep();
                    bp_keep_awake_acquire("gamepad");
                    held_awake = 1;
                    last_active = bp_now_ms();
                    bt_hid_start(s_cfg.bt_name);
                }
            } else if (leave.open) {
                if (bu_modal_handle_input(&leave, ev) == BU_MODAL_RES_PRIMARY) running = 0;
            } else if (s_menu.open) {
                int blank_now = 0;
                if (menu_handle(ev, &blank_now)) running = 0;
                else if (blank_now) bu_screen_off();
            } else if (ev->kind == BP_EV_DIR_PRESS && s_bt.paired_count > 0) {
                if (ev->btn == BP_BTN_UP)   s_host_sel = (s_host_sel + s_bt.paired_count - 1) % s_bt.paired_count;
                if (ev->btn == BP_BTN_DOWN) s_host_sel = (s_host_sel + 1) % s_bt.paired_count;
            } else if (ev->kind == BP_EV_PRESS) {
                if (ev->btn == BP_BTN_MENU) {
                    menu_open();
                } else if (ev->btn == BP_BTN_B) {
                    running = 0;
                } else if (ev->btn == BP_BTN_X) {
                    bt_hid_set_discoverable(!s_bt.discoverable, 180);
                } else if (ev->btn == BP_BTN_A) {
                    if (s_bt.state == BT_HID_FAILED) {
                        bt_hid_stop();
                        bt_hid_start(s_cfg.bt_name);
                    } else if (s_bt.paired_count > 0 && s_host_sel < s_bt.paired_count) {
                        bt_hid_connect(s_bt.paired[s_host_sel].mac);
                    } else if (!s_bt.discoverable) {
                        bt_hid_set_discoverable(1, 180);
                    }
                } else if (ev->btn == BP_BTN_Y && s_bt.paired_count > 0 && s_host_sel < s_bt.paired_count) {
                    bt_hid_forget(s_bt.paired[s_host_sel].mac);
                }
            }
        }
        if (!running) break;

        /* 5. Power efficiency: adaptive low clock & idle wake release */
        if (s_bt.state == BT_HID_CONNECTED) last_active = now;
        int awake = (uint32_t)(now - last_active) < (uint32_t)s_cfg.idle_min * 60000u;
        if (awake != held_awake) {
            if (awake) bp_keep_awake_acquire("gamepad");
            else       bp_keep_awake_release("gamepad");
            held_awake = awake;
        }
        bi_powertuner_adapt(600000, 2, !bp_is_screen_off());

        if ((uint32_t)(now - last_sys) >= 4000u) {
            last_sys = now;
            bp_poll_sys_status(&sys);
            if (!bp_is_screen_off()) dirty = 1;
        }
        int toast = bu_toast_is_active(now);
        if (toast != had_toast) dirty = 1;
        had_toast = toast;

        /* 6. Render (zero FPS when screen is off) */
        if (!bp_is_screen_off() && dirty) {
            dirty = 0;
            bu_tex_flush_deferred();
            bu_gfx_clear(bu_theme_color(BU_COL_BG));

            BuTopbarModel tb = {
                .title        = bu_tr("蓝牙手柄", "Bluetooth Gamepad"),
                .bat_pct      = sys.bat_pct,
                .charging     = sys.charging,
                .wifi_up      = sys.wifi_up,
                .bt_connected = (s_bt.state == BT_HID_CONNECTED),
                .clock_str    = sys.clock_str,
                .hold_active  = (fn_is_hold && fn_on),
                .route_label  = "HID",
            };
            bu_draw_topbar(&tb);

            BuHintItem hints[6];
            int nh = 0;
            if (s_bt.state == BT_HID_CONNECTED) {
                hints[nh++] = (BuHintItem){ "长按MENU", bu_tr("菜单 / 切换模式", "Menu / Mode") };
                hints[nh++] = (BuHintItem){ "电源键",   bu_tr("息屏继续操控", "Blank & Play") };
            } else {
                if (s_bt.state == BT_HID_FAILED) {
                    hints[nh++] = (BuHintItem){ "A", bu_tr("重试", "Retry") };
                } else if (s_bt.paired_count > 0) {
                    hints[nh++] = (BuHintItem){ "A", bu_tr("回连", "Connect") };
                    hints[nh++] = (BuHintItem){ "Y", bu_tr("遗忘", "Forget") };
                }
                hints[nh++] = (BuHintItem){ "X", s_bt.discoverable ? bu_tr("停广播", "Stop Pair") : bu_tr("配对", "Pair") };
                hints[nh++] = (BuHintItem){ "MENU", bu_tr("设置", "Menu") };
                hints[nh++] = (BuHintItem){ "B", bu_tr("退出", "Exit") };
            }
            bu_draw_bottombar(hints, nh);
            (void)bu_anim_take_pending();

            if (s_bt.state == BT_HID_CONNECTED) {
                pad_ui_draw_connected(&s_bt, &s_cfg, &s_fsm.effective, fn_is_hold && fn_on);
            } else {
                pad_ui_draw_waiting(&s_bt, &s_cfg, s_host_sel);
            }

            if (s_menu.open)  bu_menu_render(&s_menu, now);
            if (leave.open)   bu_modal_render(&leave, now);
            if (power.open)   bu_modal_render(&power, now);
            bu_toast_render(now);
            bu_gfx_present();
            if (bu_anim_take_pending()) dirty = 1;
        }

        /* 7. Low-latency event wait (<= 16ms when connected, <= 80ms otherwise for fast wake) */
        int wait_ms = dirty ? 1 : (s_bt.state == BT_HID_CONNECTED) ? 16 : 60;
        wait_inputs(wait_ms);
    }

    if (!poweroff && !bp_is_screen_off()) bi_splash_cover(NULL, NULL, BI_SPLASH_HOLD_RETURN);
    if (!bp_is_screen_off()) farewell(bu_tr("正在恢复系统蓝牙…", "Restoring Bluetooth..."));

    send_release_all();
    bi_powertuner_adapt(0, 0, 0);
    bt_hid_stop();
    pad_hw_close();
    bp_keep_awake_release("gamepad");
    bu_gfx_shutdown();
    bp_shutdown();
    if (poweroff) bp_system_poweroff();
    return 0;
}
