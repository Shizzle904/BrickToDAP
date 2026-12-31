#define _POSIX_C_SOURCE 200809L

#include "page.h"
#include "bt_ctrl.h"
#include "bt_scan.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <SDL.h>

enum {
    BT_SUB_CTRL = 0,
    BT_SUB_DEVS,
    BT_SUB_CODEC,
    BT_SUB_DIAG,
    BT_SUB_COUNT
};

#define BT_CTRL_ROWS   8
/* The control rows are split over two screens; the numbers are what step_ctrl_item takes. */
static const int k_status_rows[] = { 0, 2, 3 };          /* radio, codec policy, test tone */
static const int k_service_rows[] = { 1, 4, 5, 6, 7 };   /* HD hook, daemon, boot, restart, HFP bat */
#define BT_CODEC_PARAMS 9
#define BT_CODEC_ROWS  (1 + BT_CODEC_PARAMS)
#define BT_LOG_BUF     80
#define BT_LOG_VIS     7

enum {
    BTPOP_NONE = 0,
    BTPOP_POLICY,
    BTPOP_LIVE_CODEC,
    BTPOP_LDAC_QUAL,
    BTPOP_LDAC_RATE,
    BTPOP_SBC_QUAL,
    BTPOP_CPU_FLOOR
};

#define BT_POP_MAX 10
#define BT_POP_VIS 6

typedef struct {
    int        inited;
    int        sub_tab;
    int        ctrl_sel;
    int        ctrl_scroll;
    const int *rows;      /* k_status_rows or k_service_rows */
    int        row_count;
    int        dev_sel;
    int        dev_scroll;
    int        codec_row;
    int        codec_scroll;
    int        codec_pill;

    int        log_which;
    char       log_lines[BT_LOG_BUF][160];
    int        log_count;
    int        log_scroll;
    int        diag_card_sel;

    uint32_t   next_poll_ms;
    BtSnapshot snap;
    BtScanState scan;

    /* Option popup */
    int        pop_open;
    int        pop_tag;
    char       pop_title[80];
    char       pop_opts[BT_POP_MAX][80];
    int        pop_count;
    int        pop_cur;
    int        pop_sel;
    int        pop_scroll;
    uint32_t   pop_open_ms;

    BuModal    confirm;
    char       confirm_mac[24];
    char       confirm_name[64];
} BtPageState;

static BtPageState g_bt;

static void fmt_khz(int hz, char *out, size_t cap) {
    if (hz <= 0) snprintf(out, cap, "--");
    else if ((hz % 1000) == 0) snprintf(out, cap, "%d kHz", hz / 1000);
    else snprintf(out, cap, "%.1f kHz", (double)hz / 1000.0);
}

static void ensure_vis(int sel, int *scroll, int vis, int total) {
    if (total <= 0) { *scroll = 0; return; }
    if (sel < *scroll) *scroll = sel;
    if (sel >= *scroll + vis) *scroll = sel - vis + 1;
    if (*scroll < 0) *scroll = 0;
}

static void refresh_logs(int stick_bottom) {
    g_bt.log_count = bt_ctrl_read_logs(g_bt.log_lines, BT_LOG_BUF, g_bt.log_which);
    int max_sc = (g_bt.log_count > BT_LOG_VIS) ? (g_bt.log_count - BT_LOG_VIS) : 0;
    if (stick_bottom || g_bt.log_scroll > max_sc) g_bt.log_scroll = max_sc;
    if (g_bt.log_scroll < 0) g_bt.log_scroll = 0;
}

static void pop_sync_scroll(void) {
    if (g_bt.pop_count <= BT_POP_VIS) { g_bt.pop_scroll = 0; return; }
    if (g_bt.pop_sel < g_bt.pop_scroll) g_bt.pop_scroll = g_bt.pop_sel;
    if (g_bt.pop_sel >= g_bt.pop_scroll + BT_POP_VIS) g_bt.pop_scroll = g_bt.pop_sel - BT_POP_VIS + 1;
    int mx = g_bt.pop_count - BT_POP_VIS;
    if (g_bt.pop_scroll < 0) g_bt.pop_scroll = 0;
    if (g_bt.pop_scroll > mx) g_bt.pop_scroll = mx;
}

static void pop_open(int tag, const char *title, const char *const *opts, int count, int cur) {
    if (!opts || count <= 0) return;
    if (count > BT_POP_MAX) count = BT_POP_MAX;
    g_bt.pop_open = 1;
    g_bt.pop_tag = tag;
    snprintf(g_bt.pop_title, sizeof(g_bt.pop_title), "%s", title ? title : "");
    g_bt.pop_count = count;
    for (int i = 0; i < count; i++) {
        snprintf(g_bt.pop_opts[i], sizeof(g_bt.pop_opts[i]), "%s", opts[i] ? opts[i] : "");
    }
    if (cur < 0 || cur >= count) cur = 0;
    g_bt.pop_cur = cur;
    g_bt.pop_sel = cur;
    g_bt.pop_scroll = 0;
    g_bt.pop_open_ms = bp_now_ms();
    pop_sync_scroll();
}

static void toggle_bt_power(void) {
    if (g_bt.snap.bt_rfkill) {
        if (g_bt.snap.preview_playing) (void)bt_ctrl_preview_stop();
        bt_scan_stop_discovery();
        bt_ctrl_set_bt_power_async(0);
        bu_toast_show(bu_tr("正在后台关闭蓝牙...", "Disabling Bluetooth..."), BU_TOAST_INFO, 1500);
    } else {
        bt_ctrl_set_bt_power_async(1);
        bu_toast_show(bu_tr("正在后台开启蓝牙，请稍候...", "Enabling Bluetooth..."), BU_TOAST_INFO, 1800);
    }
}

static void toggle_preview_audio(void) {
    if (g_bt.snap.preview_playing) {
        (void)bt_ctrl_preview_stop();
        bu_toast_show(bu_tr("正在停止蓝牙试听测试音", "Stopping BT test tone"), BU_TOAST_INFO, 1400);
    } else if (!g_bt.snap.daemon_running) {
        bu_toast_show(bu_tr("请先启动 btaudio_daemon", "Start btaudio_daemon first"), BU_TOAST_WARN, 1500);
    } else if (!g_bt.snap.connected) {
        bu_toast_show(bu_tr("请先在「蓝牙耳机」页连接蓝牙耳机", "Connect a BT headset first"), BU_TOAST_WARN, 1600);
    } else {
        (void)bt_ctrl_preview_start();
        bu_toast_show(bu_tr("已下发蓝牙立体声测试音", "Starting BT test tone..."), BU_TOAST_OK, 1500);
    }
}

static const int k_cpu_floors[4] = { 0, 600, 816, 1008 };

static int cpu_floor_idx(int mhz) {
    for (int i = 0; i < 4; i++) {
        if (k_cpu_floors[i] == mhz) return i;
    }
    return 1;
}

static void apply_popup_choice(int tag, int chosen) {
    BtSettings *cfg = bt_ctrl_settings_mut();
    char msg[112];
    if (tag == BTPOP_POLICY && chosen >= 0 && chosen < POLICY_COUNT) {
        cfg->codec_policy = chosen;
        (void)bt_ctrl_save_and_reload();
        snprintf(msg, sizeof(msg), "%s: %s", bu_tr("编码策略", "Policy"), bt_policy_short(chosen));
        bu_toast_show(msg, BU_TOAST_OK, 1500);
    } else if (tag == BTPOP_LIVE_CODEC && chosen >= 0 && chosen < g_bt.snap.avail_codec_count) {
        g_bt.codec_pill = chosen;
        const char *tgt = g_bt.snap.avail_codecs[chosen];
        (void)bt_ctrl_switch_codec(tgt);
        snprintf(msg, sizeof(msg), "%s -> %s", bu_tr("正在切换编码", "Switching codec"), tgt);
        bu_toast_show(msg, BU_TOAST_INFO, 1600);
    } else if (tag == BTPOP_LDAC_QUAL && chosen >= 0 && chosen < LDAC_QUAL_COUNT) {
        cfg->ldac_quality = chosen;
        (void)bt_ctrl_save_and_reload();
        bu_toast_show(bu_tr("已保存 LDAC 档位 (按 START 重启生效)", "LDAC bitrate saved (START restarts)"),
                      BU_TOAST_OK, 1600);
    } else if (tag == BTPOP_LDAC_RATE && chosen >= 0 && chosen < LDAC_RATE_COUNT) {
        cfg->ldac_rate = chosen;
        (void)bt_ctrl_save_and_reload();
        snprintf(msg, sizeof(msg), "LDAC: %s", bt_ldac_rate_short(chosen));
        bu_toast_show(msg, BU_TOAST_OK, 1500);
    } else if (tag == BTPOP_SBC_QUAL && chosen >= 0 && chosen < SBC_QUAL_COUNT) {
        cfg->sbc_quality = chosen;
        (void)bt_ctrl_save_and_reload();
        bu_toast_show(bu_tr("已保存 SBC 质量 (按 START 重启生效)", "SBC quality saved (START restarts)"),
                      BU_TOAST_OK, 1600);
    } else if (tag == BTPOP_CPU_FLOOR && chosen >= 0 && chosen < 4) {
        cfg->cpu_floor_mhz = k_cpu_floors[chosen];
        (void)bt_ctrl_save_and_reload();
        if (cfg->cpu_floor_mhz == 0) {
            bu_toast_show(bu_tr("播放期 CPU 保底: 不干预", "CPU floor: Auto"), BU_TOAST_INFO, 1400);
        } else {
            snprintf(msg, sizeof(msg), "%s: %d MHz", bu_tr("播放期 CPU 保底", "CPU Floor"), cfg->cpu_floor_mhz);
            bu_toast_show(msg, BU_TOAST_OK, 1400);
        }
    }
}

static void step_ctrl_item(int idx, int dir, int is_a) {
    BtSettings *cfg = bt_ctrl_settings_mut();
    switch (idx) {
    case 0:
        if (is_a || dir != 0) toggle_bt_power();
        break;
    case 1:
        if (!is_a && dir == 0) break;
        if (g_bt.snap.preview_playing) (void)bt_ctrl_preview_stop();
        if (g_bt.snap.hook_active) {
            bt_ctrl_uninstall_hook_async();
            bu_toast_show(bu_tr("正在卸载抢占并恢复原厂 SBC...", "Restoring Stock SBC..."), BU_TOAST_INFO, 1600);
        } else {
            bt_ctrl_install_hook_async();
            bu_toast_show(bu_tr("正在激活 HD 抢占并重连耳机...", "Activating HD BlueALSA..."), BU_TOAST_INFO, 1600);
        }
        break;
    case 2:
        if (is_a) {
            const char *opts[POLICY_COUNT];
            for (int i = 0; i < POLICY_COUNT; i++) opts[i] = bt_policy_label(i);
            pop_open(BTPOP_POLICY, bu_tr("选择默认编码协商策略", "Select Codec Policy"),
                     opts, POLICY_COUNT, cfg->codec_policy);
        } else if (dir != 0) {
            cfg->codec_policy = (cfg->codec_policy + dir + POLICY_COUNT) % POLICY_COUNT;
            (void)bt_ctrl_save_and_reload();
            char m[96];
            snprintf(m, sizeof(m), "%s: %s", bu_tr("编码策略", "Policy"), bt_policy_short(cfg->codec_policy));
            bu_toast_show(m, BU_TOAST_OK, 1400);
        }
        break;
    case 3:
        if (is_a) toggle_preview_audio();
        break;
    case 4:
        if (!is_a && dir == 0) break;
        if (g_bt.snap.daemon_running) {
            bt_ctrl_stop_daemon_async();
            bu_toast_show(bu_tr("正在停止蓝牙守护...", "Stopping btaudio_daemon..."), BU_TOAST_INFO, 1500);
        } else {
            bt_ctrl_start_daemon_async();
            bu_toast_show(bu_tr("正在启动蓝牙守护...", "Starting btaudio_daemon..."), BU_TOAST_OK, 1500);
        }
        break;
    case 5:
        if (is_a || dir != 0) {
            int nxt = !bt_ctrl_boot_enabled();
            (void)bt_ctrl_set_boot_enabled(nxt);
            bu_toast_show(nxt ? bu_tr("已开启开机自动抢占", "Boot Autostart ON")
                              : bu_tr("已关闭开机自启", "Boot Autostart OFF"),
                          BU_TOAST_OK, 1400);
        }
        break;
    case 6:
        if (is_a) {
            (void)bt_ctrl_save_and_reload();
            bt_ctrl_restart_bluealsa_async();
            bu_toast_show(bu_tr("正在重启 BlueALSA 并自动重连...", "Restarting BlueALSA..."),
                          BU_TOAST_INFO, 1800);
        }
        break;
    case 7:
        if (is_a || dir != 0) {
            cfg->hfp_battery = !cfg->hfp_battery;
            (void)bt_ctrl_save_and_reload();
            bu_toast_show(cfg->hfp_battery
                              ? bu_tr("已开启 HFP 电量上报 (需重启 BlueALSA)", "HFP Battery ON (Restart BlueALSA)")
                              : bu_tr("已关闭 HFP 电量上报 (仅用 GATT 电量)", "HFP Battery OFF (GATT only)"),
                          BU_TOAST_INFO, 1700);
        }
        break;
    }
}

static void step_codec_item(int row, int dir, int is_a) {
    BtSettings *cfg = bt_ctrl_settings_mut();
    if (row == 0) {
        if (!g_bt.snap.connected || g_bt.snap.avail_codec_count <= 0) {
            if (is_a) bu_toast_show(bu_tr("尚未连接蓝牙耳机", "No BT Headset Connected"), BU_TOAST_WARN, 1400);
            return;
        }
        if (is_a) {
            const char *opts[BT_MAX_AVAIL_CODECS];
            int cur = 0;
            for (int i = 0; i < g_bt.snap.avail_codec_count; i++) {
                opts[i] = g_bt.snap.avail_codecs[i];
                if (strcasecmp(opts[i], g_bt.snap.active_codec) == 0) cur = i;
            }
            pop_open(BTPOP_LIVE_CODEC, bu_tr("实时切换蓝牙音频编码", "Switch Active BT Codec"),
                     opts, g_bt.snap.avail_codec_count, cur);
        } else if (dir != 0) {
            g_bt.codec_pill = (g_bt.codec_pill + dir + g_bt.snap.avail_codec_count) % g_bt.snap.avail_codec_count;
            const char *tgt = g_bt.snap.avail_codecs[g_bt.codec_pill];
            (void)bt_ctrl_switch_codec(tgt);
            char m[80];
            snprintf(m, sizeof(m), "%s -> %s", bu_tr("切换编码", "Switching"), tgt);
            bu_toast_show(m, BU_TOAST_INFO, 1400);
        }
        return;
    }

    int p = row - 1;
    switch (p) {
    case 0:
        if (is_a) {
            const char *opts[LDAC_QUAL_COUNT];
            for (int i = 0; i < LDAC_QUAL_COUNT; i++) opts[i] = bt_ldac_qual_label(i);
            pop_open(BTPOP_LDAC_QUAL, bu_tr("LDAC 码率档位", "LDAC Bitrate Quality"),
                     opts, LDAC_QUAL_COUNT, cfg->ldac_quality);
        } else {
            apply_popup_choice(BTPOP_LDAC_QUAL, (cfg->ldac_quality + dir + LDAC_QUAL_COUNT) % LDAC_QUAL_COUNT);
        }
        break;
    case 1:
        if (is_a) {
            const char *opts[LDAC_RATE_COUNT];
            for (int i = 0; i < LDAC_RATE_COUNT; i++) opts[i] = bt_ldac_rate_label(i);
            pop_open(BTPOP_LDAC_RATE, bu_tr("LDAC 目标采样率", "LDAC Target Sample Rate"),
                     opts, LDAC_RATE_COUNT, cfg->ldac_rate);
        } else {
            apply_popup_choice(BTPOP_LDAC_RATE, (cfg->ldac_rate + dir + LDAC_RATE_COUNT) % LDAC_RATE_COUNT);
        }
        break;
    case 2:
        cfg->ldac_abr = !cfg->ldac_abr;
        (void)bt_ctrl_save_and_reload();
        bu_toast_show(cfg->ldac_abr ? "LDAC ABR: ON" : "LDAC ABR: OFF", BU_TOAST_INFO, 1300);
        break;
    case 3:
        if (is_a) {
            const char *opts[SBC_QUAL_COUNT];
            for (int i = 0; i < SBC_QUAL_COUNT; i++) opts[i] = bt_sbc_qual_label(i);
            pop_open(BTPOP_SBC_QUAL, bu_tr("SBC 编码质量", "SBC Quality"),
                     opts, SBC_QUAL_COUNT, cfg->sbc_quality);
        } else {
            apply_popup_choice(BTPOP_SBC_QUAL, (cfg->sbc_quality + dir + SBC_QUAL_COUNT) % SBC_QUAL_COUNT);
        }
        break;
    case 4:
        cfg->aac_afterburner = !cfg->aac_afterburner;
        (void)bt_ctrl_save_and_reload();
        bu_toast_show(cfg->aac_afterburner ? "AAC Afterburner: ON" : "AAC Afterburner: OFF", BU_TOAST_INFO, 1300);
        break;
    case 5:
        cfg->a2dp_volume = !cfg->a2dp_volume;
        (void)bt_ctrl_save_and_reload();
        bu_toast_show(cfg->a2dp_volume ? bu_tr("AVRCP 硬件绝对音量 (推荐)", "AVRCP HW Volume (Rec)")
                                       : bu_tr("SoftVol 软件音量 (兼容)", "SoftVol SW Volume"),
                      BU_TOAST_INFO, 1500);
        break;
    case 6:
        if (is_a) {
            if (bt_ctrl_avrcp_max() == 0) {
                bu_toast_show(g_bt.snap.soft_volume
                                  ? bu_tr("已下发拉满耳机功放余量", "AVRCP Max Amp Sent")
                                  : bu_tr("硬件直控中 (直接按 VOL+)", "AVRCP HW Mode (use VOL+)"),
                              BU_TOAST_INFO, 1500);
            }
        }
        break;
    case 7:
        cfg->silence_printk = !cfg->silence_printk;
        (void)bt_ctrl_save_and_reload();
        bu_toast_show(cfg->silence_printk ? bu_tr("串口 Printk 静音: 开", "Printk Silence: ON")
                                          : bu_tr("串口 Printk 静音: 关", "Printk Silence: OFF"),
                      BU_TOAST_INFO, 1300);
        break;
    case 8:
        if (is_a) {
            const char *opts[4] = {
                bu_tr("不干预 (跟随系统)", "Auto (No Floor)"),
                "600 MHz",
                "816 MHz",
                "1008 MHz"
            };
            pop_open(BTPOP_CPU_FLOOR, bu_tr("播放期 CPU 保底频率", "BT Playback CPU Floor"),
                     opts, 4, cpu_floor_idx(cfg->cpu_floor_mhz));
        } else {
            apply_popup_choice(BTPOP_CPU_FLOOR, (cpu_floor_idx(cfg->cpu_floor_mhz) + dir + 4) % 4);
        }
        break;
    }
}

static const char *pg_title(void) {
    return bu_tr("蓝牙音频", "Bluetooth");
}

static int pg_init(void) {
    memset(&g_bt, 0, sizeof(g_bt));
    bt_ctrl_init(NULL);
    bt_scan_init();
    bt_ctrl_poll_snapshot(&g_bt.snap);
    g_bt.inited = 1;
    return 0;
}

static void pg_shutdown(void) {
    if (g_bt.inited) {
        if (g_bt.snap.preview_playing) (void)bt_ctrl_preview_stop();
        bt_scan_shutdown();
        g_bt.inited = 0;
    }
}

static void pg_on_enter(void) {
    bt_ctrl_ensure_started_async();
    bt_ctrl_poll_snapshot(&g_bt.snap);
    bt_scan_refresh_async();
    if (g_bt.sub_tab == BT_SUB_DIAG) refresh_logs(0);
}

static void pg_on_leave(void) {
    bt_scan_stop_discovery();
    if (g_bt.snap.preview_playing) (void)bt_ctrl_preview_stop();
    g_bt.pop_open = 0;
    g_bt.confirm.open = 0;
    g_bt.confirm_mac[0] = '\0';
}

static int pg_handle_input(const BpInputEvent *ev, int *out_want_quit) {
    (void)out_want_quit;
    if (!ev) return 0;

    if (g_bt.confirm.open) {
        BuModalResult mr = bu_modal_handle_input(&g_bt.confirm, ev);
        if (mr == BU_MODAL_RES_PRIMARY && g_bt.confirm_mac[0]) {
            bt_scan_remove_async(g_bt.confirm_mac, g_bt.confirm_name);
            bu_toast_show(bu_tr("正在移除蓝牙设备...", "Removing BT device..."), BU_TOAST_INFO, 1500);
        }
        if (mr != BU_MODAL_RES_PENDING) {
            g_bt.confirm_mac[0] = '\0';
        }
        return 1;
    }

    if (g_bt.pop_open) {
        if (ev->kind == BP_EV_DIR_PRESS) {
            if (ev->btn == BP_BTN_UP || ev->btn == BP_BTN_LEFT) {
                g_bt.pop_sel = (g_bt.pop_sel + g_bt.pop_count - 1) % g_bt.pop_count;
                pop_sync_scroll();
                return 1;
            }
            if (ev->btn == BP_BTN_DOWN || ev->btn == BP_BTN_RIGHT) {
                g_bt.pop_sel = (g_bt.pop_sel + 1) % g_bt.pop_count;
                pop_sync_scroll();
                return 1;
            }
        } else if (ev->kind == BP_EV_PRESS) {
            if (ev->btn == BP_BTN_L2) {
                g_bt.pop_sel = (g_bt.pop_sel + g_bt.pop_count - 1) % g_bt.pop_count;
                pop_sync_scroll();
                return 1;
            }
            if (ev->btn == BP_BTN_R2) {
                g_bt.pop_sel = (g_bt.pop_sel + 1) % g_bt.pop_count;
                pop_sync_scroll();
                return 1;
            }
            if (ev->btn == BP_BTN_B) {
                g_bt.pop_open = 0;
                return 1;
            }
            if (ev->btn == BP_BTN_A) {
                int tag = g_bt.pop_tag;
                int ch = g_bt.pop_sel;
                g_bt.pop_open = 0;
                apply_popup_choice(tag, ch);
                return 1;
            }
        }
        return 1;
    }


    if (ev->kind == BP_EV_DIR_PRESS) {
        if (g_bt.sub_tab == BT_SUB_CTRL) {
            if (ev->btn == BP_BTN_UP)    { g_bt.ctrl_sel = (g_bt.ctrl_sel + g_bt.row_count - 1) % g_bt.row_count; ensure_vis(g_bt.ctrl_sel, &g_bt.ctrl_scroll, 5, g_bt.row_count); return 1; }
            if (ev->btn == BP_BTN_DOWN)  { g_bt.ctrl_sel = (g_bt.ctrl_sel + 1) % g_bt.row_count; ensure_vis(g_bt.ctrl_sel, &g_bt.ctrl_scroll, 5, g_bt.row_count); return 1; }
            if (ev->btn == BP_BTN_LEFT)  { step_ctrl_item(g_bt.rows[g_bt.ctrl_sel], -1, 0); return 1; }
            if (ev->btn == BP_BTN_RIGHT) { step_ctrl_item(g_bt.rows[g_bt.ctrl_sel], +1, 0); return 1; }
        } else if (g_bt.sub_tab == BT_SUB_DEVS) {
            if (g_bt.scan.count > 0) {
                if (ev->btn == BP_BTN_UP)   { g_bt.dev_sel = (g_bt.dev_sel + g_bt.scan.count - 1) % g_bt.scan.count; ensure_vis(g_bt.dev_sel, &g_bt.dev_scroll, 5, g_bt.scan.count); return 1; }
                if (ev->btn == BP_BTN_DOWN) { g_bt.dev_sel = (g_bt.dev_sel + 1) % g_bt.scan.count; ensure_vis(g_bt.dev_sel, &g_bt.dev_scroll, 5, g_bt.scan.count); return 1; }
            }
        } else if (g_bt.sub_tab == BT_SUB_CODEC) {
            if (ev->btn == BP_BTN_UP)    { g_bt.codec_row = (g_bt.codec_row + BT_CODEC_ROWS - 1) % BT_CODEC_ROWS; ensure_vis(g_bt.codec_row > 0 ? g_bt.codec_row - 1 : 0, &g_bt.codec_scroll, 5, BT_CODEC_PARAMS); return 1; }
            if (ev->btn == BP_BTN_DOWN)  { g_bt.codec_row = (g_bt.codec_row + 1) % BT_CODEC_ROWS; ensure_vis(g_bt.codec_row > 0 ? g_bt.codec_row - 1 : 0, &g_bt.codec_scroll, 5, BT_CODEC_PARAMS); return 1; }
            if (ev->btn == BP_BTN_LEFT)  { step_codec_item(g_bt.codec_row, -1, 0); return 1; }
            if (ev->btn == BP_BTN_RIGHT) { step_codec_item(g_bt.codec_row, +1, 0); return 1; }
        } else if (g_bt.sub_tab == BT_SUB_DIAG) {
            int max_sc = (g_bt.log_count > BT_LOG_VIS) ? (g_bt.log_count - BT_LOG_VIS) : 0;
            if (ev->btn == BP_BTN_UP && g_bt.log_scroll > 0)      { g_bt.log_scroll--; return 1; }
            if (ev->btn == BP_BTN_DOWN && g_bt.log_scroll < max_sc) { g_bt.log_scroll++; return 1; }
            if (ev->btn == BP_BTN_LEFT || ev->btn == BP_BTN_RIGHT) {
                g_bt.log_which = 1 - g_bt.log_which;
                refresh_logs(1);
                return 1;
            }
        }
    } else if (ev->kind == BP_EV_PRESS) {
        if (g_bt.sub_tab == BT_SUB_CTRL) {
            if (ev->btn == BP_BTN_A)  { step_ctrl_item(g_bt.rows[g_bt.ctrl_sel], 0, 1); return 1; }
            if (ev->btn == BP_BTN_L2) { step_ctrl_item(g_bt.rows[g_bt.ctrl_sel], -1, 0); return 1; }
            if (ev->btn == BP_BTN_R2) { step_ctrl_item(g_bt.rows[g_bt.ctrl_sel], +1, 0); return 1; }
            if (ev->btn == BP_BTN_Y)  { toggle_preview_audio(); return 1; }
            if (ev->btn == BP_BTN_X)  { bt_ctrl_poll_snapshot(&g_bt.snap); bu_toast_show(bu_tr("已刷新蓝牙状态", "BT Status Refreshed"), BU_TOAST_INFO, 1100); return 1; }
        } else if (g_bt.sub_tab == BT_SUB_DEVS) {
            if (ev->btn == BP_BTN_START) { toggle_bt_power(); return 1; }
            if (ev->btn == BP_BTN_X) {
                if (!g_bt.snap.bt_rfkill) {
                    bu_toast_show(bu_tr("请先开启蓝牙 (按 START)", "Enable Bluetooth first (START)"), BU_TOAST_WARN, 1400);
                } else if (g_bt.scan.scanning) {
                    bt_scan_stop_discovery();
                } else {
                    bt_scan_start_discovery();
                }
                return 1;
            }
            if (g_bt.scan.count > 0 && g_bt.dev_sel >= 0 && g_bt.dev_sel < g_bt.scan.count) {
                const BtDevItem *d = &g_bt.scan.items[g_bt.dev_sel];
                if (ev->btn == BP_BTN_A) {
                    if (d->connected) {
                        if (g_bt.snap.daemon_running) {
                            (void)bt_ctrl_disconnect_device();
                            bu_toast_show(bu_tr("正在断开蓝牙耳机...", "Disconnecting headset..."), BU_TOAST_INFO, 1400);
                        } else {
                            bt_scan_disconnect_async(d->mac, d->name);
                        }
                    } else if (d->has_link_key && g_bt.snap.daemon_running && g_bt.snap.connected &&
                               strcasecmp(g_bt.snap.dev_mac, d->mac) != 0) {
                        if (bt_ctrl_switch_device(d->mac) == 0) {
                            char msg[112];
                            snprintf(msg, sizeof(msg), "%s %.36s...", bu_tr("正在快切至", "Switching to"),
                                     d->name[0] ? d->name : d->mac);
                            bu_toast_show(msg, BU_TOAST_INFO, 1800);
                        } else {
                            bt_scan_connect_async(d->mac, d->name);
                        }
                    } else {
                        bt_scan_connect_async(d->mac, d->name);
                    }
                    return 1;
                }
                if (ev->btn == BP_BTN_Y) {
                    snprintf(g_bt.confirm_mac, sizeof(g_bt.confirm_mac), "%s", d->mac);
                    snprintf(g_bt.confirm_name, sizeof(g_bt.confirm_name), "%s", d->name[0] ? d->name : d->mac);
                    bu_modal_open(&g_bt.confirm, BU_MODAL_CONFIRM,
                                  bu_tr("移除蓝牙设备？", "Remove BT Device?"),
                                  g_bt.confirm_name,
                                  bu_tr("移除", "Remove"), bu_tr("取消", "Cancel"));
                    return 1;
                }
            }
        } else if (g_bt.sub_tab == BT_SUB_CODEC) {
            if (ev->btn == BP_BTN_A)     { step_codec_item(g_bt.codec_row, 0, 1); return 1; }
            if (ev->btn == BP_BTN_L2)    { step_codec_item(g_bt.codec_row, -1, 0); return 1; }
            if (ev->btn == BP_BTN_R2)    { step_codec_item(g_bt.codec_row, +1, 0); return 1; }
            if (ev->btn == BP_BTN_Y)     { toggle_preview_audio(); return 1; }
            if (ev->btn == BP_BTN_START) {
                (void)bt_ctrl_save_and_reload();
                bt_ctrl_restart_bluealsa_async();
                bu_toast_show(bu_tr("正在重启 BlueALSA 并自动重连...", "Restarting BlueALSA..."), BU_TOAST_INFO, 1800);
                return 1;
            }
            if (ev->btn == BP_BTN_X) {
                bt_ctrl_poll_snapshot(&g_bt.snap);
                bu_toast_show(bu_tr("已刷新编码状态", "Codec Status Refreshed"), BU_TOAST_INFO, 1100);
                return 1;
            }
        } else if (g_bt.sub_tab == BT_SUB_DIAG) {
            if (ev->btn == BP_BTN_L2 || ev->btn == BP_BTN_R2) {
                g_bt.log_which = 1 - g_bt.log_which;
                refresh_logs(1);
                return 1;
            }
            if (ev->btn == BP_BTN_X) {
                bt_ctrl_poll_snapshot(&g_bt.snap);
                refresh_logs(1);
                bu_toast_show(bu_tr("已刷新诊断与日志", "Refreshed Diag & Logs"), BU_TOAST_INFO, 1100);
                return 1;
            }
            if (ev->btn == BP_BTN_Y) {
                bt_ctrl_clear_logs();
                refresh_logs(0);
                bu_toast_show(bu_tr("已清空蓝牙日志", "BT Logs Cleared"), BU_TOAST_OK, 1200);
                return 1;
            }
        }
    }
    return 0;
}

static int pg_update(uint32_t now_ms) {
    if (now_ms >= g_bt.next_poll_ms) {
        g_bt.next_poll_ms = now_ms + 700u;
        BtSnapshot prev_s = g_bt.snap;
        BtScanState prev_sc = g_bt.scan;
        bt_ctrl_poll_snapshot(&g_bt.snap);
        bt_scan_get_state(&g_bt.scan);
        if (g_bt.scan.count > 0 && g_bt.dev_sel >= g_bt.scan.count) {
            g_bt.dev_sel = g_bt.scan.count - 1;
        }
        if (g_bt.sub_tab == BT_SUB_DIAG) refresh_logs(0);
        return (memcmp(&prev_s, &g_bt.snap, sizeof(prev_s)) != 0 ||
                memcmp(&prev_sc, &g_bt.scan, sizeof(prev_sc)) != 0);
    }
    return 0;
}

static void draw_scrollbar(int x, int y, int h, int offset, int vis, int total) {
    if (total <= vis || h < 24) return;
    const BuTheme *th = bu_theme_get_active();
    bu_fill_round_rect(x, y, 6, h, 3, th->colors[BU_COL_CARD]);
    int th_h = (h * vis) / total;
    if (th_h < 20) th_h = 20;
    int max_off = total - vis;
    int th_y = y + ((h - th_h) * offset) / (max_off > 0 ? max_off : 1);
    bu_fill_round_rect(x, th_y, 6, th_h, 3, th->colors[BU_COL_ACCENT]);
}

static void render_ctrl_sub(const BuTheme *th) {
    const BtSettings *cfg = bt_ctrl_settings();
    int hy = SU_CONTENT_Y + 48;
    int hh = 132;
    bu_fill_round_rect(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius, 1,
                          g_bt.snap.connected ? th->colors[BU_COL_OK] : th->colors[BU_COL_CARD_BORDER]);

    const char *st_lbl = g_bt.snap.connected ? bu_tr("已连接", "Connected")
                        : (g_bt.snap.bt_rfkill ? bu_tr("蓝牙已开", "BT Ready") : bu_tr("蓝牙关闭", "BT Off"));
    BuColor st_col = g_bt.snap.connected ? th->colors[BU_COL_OK]
                   : (g_bt.snap.bt_rfkill ? th->colors[BU_COL_ACCENT_2] : th->colors[BU_COL_TEXT_MUTED]);
    bu_draw_pill(SU_CONTENT_X + 16, hy + 12, 130, 30, th->colors[BU_COL_PILL_BG], st_col,
                 BU_FONT_XS, st_lbl, st_col);

    const char *hk_lbl = g_bt.snap.hook_active ? "BlueALSA HD" : bu_tr("原厂 SBC", "Stock SBC");
    BuColor hk_col = g_bt.snap.hook_active ? th->colors[BU_COL_ACCENT] : th->colors[BU_COL_WARN];
    bu_draw_pill(SU_CONTENT_X + 154, hy + 12, 136, 30, th->colors[BU_COL_PILL_BG], hk_col,
                 BU_FONT_XS, hk_lbl, hk_col);

    char h_right[96];
    if (g_bt.snap.daemon_running) {
        snprintf(h_right, sizeof(h_right), "PID %d · %.1f MB",
                 g_bt.snap.daemon_pid, (double)g_bt.snap.daemon_rss_kb / 1024.0);
    } else {
        snprintf(h_right, sizeof(h_right), "%s", bu_tr("btaudio_daemon 未运行", "Daemon Stopped"));
    }
    bu_draw_text_vcenter(BU_FONT_XS, h_right, SU_CONTENT_X + SU_CONTENT_W - 260, hy + 12, 30, 244,
                         BU_ALIGN_RIGHT, g_bt.snap.daemon_running ? th->colors[BU_COL_TEXT_SUB] : th->colors[BU_COL_DANGER]);

    char headline[180];
    if (g_bt.snap.connected) {
        char sr_s[24];
        fmt_khz(g_bt.snap.sample_rate, sr_s, sizeof(sr_s));
        if (g_bt.snap.bat_pct >= 0) {
            snprintf(headline, sizeof(headline), "%.36s  ·  %s %s  ·  %d%%",
                     g_bt.snap.dev_name[0] ? g_bt.snap.dev_name : g_bt.snap.dev_mac,
                     g_bt.snap.active_codec[0] ? g_bt.snap.active_codec : "A2DP", sr_s,
                     g_bt.snap.bat_pct);
        } else {
            snprintf(headline, sizeof(headline), "%.40s  ·  %s %s",
                     g_bt.snap.dev_name[0] ? g_bt.snap.dev_name : g_bt.snap.dev_mac,
                     g_bt.snap.active_codec[0] ? g_bt.snap.active_codec : "A2DP", sr_s);
        }
    } else if (g_bt.snap.bt_rfkill) {
        snprintf(headline, sizeof(headline), "%s",
                 g_bt.rows == k_service_rows
                     ? bu_tr("等待连接蓝牙耳机 (音频与蓝牙 → 蓝牙耳机)",
                             "Waiting for headset (Audio & BT -> Headsets)")
                     : bu_tr("等待连接蓝牙耳机 (按 SELECT 去「蓝牙耳机」)",
                             "Waiting for headset (SELECT -> Headsets)"));
    } else {
        snprintf(headline, sizeof(headline), "%s", bu_tr("蓝牙无线开关已关闭", "Bluetooth Radio Disabled"));
    }
    bu_draw_text(BU_FONT_M, headline, SU_CONTENT_X + 16, hy + 54, SU_CONTENT_W - 32, BU_ALIGN_LEFT,
                 g_bt.snap.connected ? th->colors[BU_COL_ACCENT] : th->colors[BU_COL_TEXT]);

    char sub[190];
    if (g_bt.snap.connected) {
        int vol_pct = (g_bt.snap.vol_l * 100 + 63) / 127;
        if (vol_pct > 100) vol_pct = 100;
        snprintf(sub, sizeof(sub), "%s %s · %s %d%% (%s) · %s",
                 bu_tr("格式", "Fmt"), g_bt.snap.format[0] ? g_bt.snap.format : "S16_LE",
                 bu_tr("音量", "Vol"), vol_pct,
                 g_bt.snap.soft_volume ? bu_tr("软件", "SW") : bu_tr("硬件AVRCP", "HW"),
                 g_bt.snap.last_action);
    } else {
        snprintf(sub, sizeof(sub), "%s: %s · %s: %s",
                 bu_tr("策略", "Policy"), bt_policy_short(cfg->codec_policy),
                 bu_tr("状态", "Note"), g_bt.snap.last_action[0] ? g_bt.snap.last_action : "XR829 1.5M UART");
    }
    bu_draw_text(BU_FONT_XS, sub, SU_CONTENT_X + 16, hy + 92, SU_CONTENT_W - 32, BU_ALIGN_LEFT,
                 th->colors[BU_COL_TEXT_MUTED]);

    const char *labels[BT_CTRL_ROWS] = {
        bu_tr("系统蓝牙电源开关", "Bluetooth Radio Power"),
        bu_tr("HD 蓝牙协议抢占 (BlueALSA v4.1.1)", "HD BlueALSA Hook"),
        bu_tr("默认编码协商策略", "Default Codec Policy"),
        bu_tr("实时蓝牙试听测试音", "BT Preview Test Tone"),
        bu_tr("后台蓝牙守护进程", "btaudio_daemon Service"),
        bu_tr("开机自动启动与抢占", "Start on Boot"),
        bu_tr("重启 BlueALSA 并重连", "Restart BlueALSA"),
        bu_tr("HFP 耳机电量上报 (实验性)", "HFP Headset Battery (Exp)")
    };
    char vals[BT_CTRL_ROWS][64];
    snprintf(vals[0], 64, "%s", g_bt.snap.bt_rfkill ? bu_tr("已开启", "ON") : bu_tr("已关闭", "OFF"));
    snprintf(vals[1], 64, "%s", g_bt.snap.hook_active ? bu_tr("已激活 HD", "HD Active") : bu_tr("原厂 SBC", "Stock SBC"));
    snprintf(vals[2], 64, "%s", bt_policy_short(cfg->codec_policy));
    snprintf(vals[3], 64, "%s", g_bt.snap.preview_playing ? bu_tr("播放中 (A/Y 停止)", "Playing (A/Y Stop)") : bu_tr("按 A / Y 试听", "Press A / Y"));
    snprintf(vals[4], 64, "%s", g_bt.snap.daemon_running ? bu_tr("运行中", "Running") : bu_tr("已停止", "Stopped"));
    snprintf(vals[5], 64, "%s", bt_ctrl_boot_enabled() ? bu_tr("开", "ON") : bu_tr("关", "OFF"));
    snprintf(vals[6], 64, "%s", bu_tr("按 A 重启", "Press A"));
    snprintf(vals[7], 64, "%s", cfg->hfp_battery ? bu_tr("开", "ON") : bu_tr("关", "OFF"));

    static const int IS_CH[BT_CTRL_ROWS] = { 1, 1, 1, 0, 1, 1, 0, 1 };

    int ly = hy + hh + 12;
    int lh = SU_CONTENT_H - (ly - SU_CONTENT_Y);
    bu_fill_round_rect(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, 1, th->colors[BU_COL_CARD_BORDER]);

    const int vis = 5;
    int row_h = (lh - 24 - (vis - 1) * 8) / vis;
    if (row_h > 62) row_h = 62;
    for (int k = 0; k < vis; k++) {
        int pos = g_bt.ctrl_scroll + k;
        if (pos >= g_bt.row_count) break;
        int i = g_bt.rows[pos];
        int ry = ly + 12 + k * (row_h + 8);
        int rx = SU_CONTENT_X + 14;
        int rw = SU_CONTENT_W - 40;
        int is_sel = (pos == g_bt.ctrl_sel);

        bu_fill_round_rect(rx, ry, rw, row_h, 10,
                           is_sel ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
        if (is_sel) bu_draw_round_outline(rx, ry, rw, row_h, 10, 2, th->colors[BU_COL_FOCUS_RING]);
        bu_draw_text_vcenter(BU_FONT_M, labels[i], rx + 16, ry, row_h, rw - 270, BU_ALIGN_LEFT,
                             is_sel ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]);
        if (IS_CH[i]) {
            char d[80];
            snprintf(d, sizeof(d), "< %s >", vals[i]);
            bu_draw_text_vcenter(BU_FONT_S, d, rx + rw - 250, ry, row_h, 234, BU_ALIGN_RIGHT,
                                 th->colors[BU_COL_ACCENT]);
        } else {
            bu_draw_text_vcenter(BU_FONT_S, vals[i], rx + rw - 250, ry, row_h, 234, BU_ALIGN_RIGHT,
                                 g_bt.snap.preview_playing && i == 3 ? th->colors[BU_COL_OK] : th->colors[BU_COL_ACCENT]);
        }
    }
    draw_scrollbar(SU_CONTENT_X + SU_CONTENT_W - 18, ly + 12, lh - 24, g_bt.ctrl_scroll, vis, g_bt.row_count);
}

static void render_devs_sub(const BuTheme *th) {
    int sy = SU_CONTENT_Y + 48;
    int sh = 64;
    bu_fill_round_rect(SU_CONTENT_X, sy, SU_CONTENT_W, sh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, sy, SU_CONTENT_W, sh, th->layout.card_radius, 1,
                          g_bt.scan.scanning ? th->colors[BU_COL_ACCENT_2] : th->colors[BU_COL_CARD_BORDER]);

    const char *badge = !g_bt.snap.bt_rfkill ? bu_tr("蓝牙关闭", "BT Off")
                      : (g_bt.scan.scanning ? bu_tr("扫描中", "Scanning")
                      : (g_bt.scan.busy ? bu_tr("处理中", "Busy") : bu_tr("就绪", "Ready")));
    BuColor bcol = !g_bt.snap.bt_rfkill ? th->colors[BU_COL_TEXT_MUTED]
                 : (g_bt.scan.scanning ? th->colors[BU_COL_ACCENT_2]
                 : (g_bt.scan.busy ? th->colors[BU_COL_WARN] : th->colors[BU_COL_OK]));
    bu_draw_pill(SU_CONTENT_X + 16, sy + 16, 120, 32, th->colors[BU_COL_PILL_BG], bcol, BU_FONT_XS, badge, bcol);

    const char *smsg = !g_bt.snap.bt_rfkill
        ? bu_tr("按 START 开启蓝牙后可扫描并连接耳机", "Press START to turn Bluetooth ON")
        : (g_bt.scan.status_msg[0] ? g_bt.scan.status_msg : bu_tr("按 X 扫描附近蓝牙设备", "Press X to scan nearby BT"));
    bu_draw_text_vcenter(BU_FONT_S, smsg, SU_CONTENT_X + 150, sy + 10, 44, SU_CONTENT_W - 320,
                         BU_ALIGN_LEFT, th->colors[BU_COL_TEXT]);
    bu_draw_text_vcenter(BU_FONT_XS, g_bt.scan.scanning ? bu_tr("X 停扫", "X Stop") : bu_tr("X 扫描", "X Scan"),
                         SU_CONTENT_X + SU_CONTENT_W - 150, sy + 10, 44, 134,
                         BU_ALIGN_RIGHT, th->colors[BU_COL_ACCENT]);

    int ly = sy + sh + 12;
    int lh = SU_CONTENT_H - (ly - SU_CONTENT_Y);
    bu_fill_round_rect(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, 1, th->colors[BU_COL_CARD_BORDER]);

    if (!g_bt.snap.bt_rfkill || g_bt.scan.count <= 0) {
        bu_draw_text_vcenter(BU_FONT_M,
                             !g_bt.snap.bt_rfkill ? bu_tr("蓝牙当前已关闭", "Bluetooth Disabled")
                                                  : (g_bt.scan.scanning ? bu_tr("正在扫描附近设备...", "Scanning...")
                                                                        : bu_tr("暂无已发现或已保存设备", "No Bluetooth Devices")),
                             SU_CONTENT_X, ly + lh / 2 - 20, 40, SU_CONTENT_W, BU_ALIGN_CENTER,
                             th->colors[BU_COL_TEXT_SUB]);
        return;
    }

    const int vis = 5;
    int row_h = (lh - 24 - (vis - 1) * 8) / vis;
    if (row_h > 76) row_h = 76;
    ensure_vis(g_bt.dev_sel, &g_bt.dev_scroll, vis, g_bt.scan.count);
    for (int k = 0; k < vis; k++) {
        int i = g_bt.dev_scroll + k;
        if (i >= g_bt.scan.count) break;
        const BtDevItem *d = &g_bt.scan.items[i];
        int ry = ly + 12 + k * (row_h + 8);
        int rx = SU_CONTENT_X + 14;
        int rw = SU_CONTENT_W - 40;
        int is_sel = (i == g_bt.dev_sel);

        bu_fill_round_rect(rx, ry, rw, row_h, 10,
                           is_sel ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
        if (is_sel) {
            bu_draw_round_outline(rx, ry, rw, row_h, 10, 2, th->colors[BU_COL_FOCUS_RING]);
        } else if (d->connected) {
            bu_draw_round_outline(rx, ry, rw, row_h, 10, 1, th->colors[BU_COL_OK]);
        }

        bu_draw_text(BU_FONT_M, d->name[0] ? d->name : d->mac, rx + 16, ry + 8, rw - 290, BU_ALIGN_LEFT,
                     d->connected ? th->colors[BU_COL_OK] : (is_sel ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]));
        char meta[112];
        if (d->connected && g_bt.snap.bat_pct >= 0 && strcasecmp(g_bt.snap.dev_mac, d->mac) == 0) {
            snprintf(meta, sizeof(meta), "%s  ·  %s  ·  %s %d%%", d->mac,
                     d->is_audio ? bu_tr("蓝牙音频", "BT Audio") : bu_tr("蓝牙设备", "BT Device"),
                     bu_tr("电量", "Bat"), g_bt.snap.bat_pct);
        } else {
            snprintf(meta, sizeof(meta), "%s  ·  %s", d->mac,
                     d->is_audio ? bu_tr("蓝牙音频", "BT Audio") : bu_tr("蓝牙设备", "BT Device"));
        }
        bu_draw_text(BU_FONT_XS, meta, rx + 16, ry + row_h - 28, rw - 290, BU_ALIGN_LEFT,
                     th->colors[BU_COL_TEXT_MUTED]);

        int can_switch = (!d->connected && d->has_link_key && g_bt.snap.connected &&
                          strcasecmp(g_bt.snap.dev_mac, d->mac) != 0);
        const char *st_t = d->connected ? bu_tr("已连接 (A断开)", "Connected (A Disc)")
                         : (can_switch ? bu_tr("已配对 (A快切)", "Bonded (A Switch)")
                         : (d->has_link_key ? bu_tr("已绑密钥 (A秒连)", "Bonded (A Conn)")
                         : ((d->paired || d->trusted) ? bu_tr("缺密钥 (A重配)", "No Key (A Pair)")
                                                      : bu_tr("附近 (A配对)", "Nearby (A Pair)"))));
        BuColor sc = d->connected ? th->colors[BU_COL_OK]
                   : (d->has_link_key ? th->colors[BU_COL_ACCENT]
                   : ((d->paired || d->trusted) ? th->colors[BU_COL_WARN] : th->colors[BU_COL_TEXT_SUB]));
        bu_draw_text_vcenter(BU_FONT_S, st_t, rx + rw - 266, ry, row_h, 250, BU_ALIGN_RIGHT, sc);
    }
    draw_scrollbar(SU_CONTENT_X + SU_CONTENT_W - 18, ly + 12, lh - 24, g_bt.dev_scroll, vis, g_bt.scan.count);
}

static void render_codec_sub(const BuTheme *th) {
    const BtSettings *cfg = bt_ctrl_settings();
    int hy = SU_CONTENT_Y + 48;
    int hh = 96;
    int sel0 = (g_bt.codec_row == 0);
    bu_fill_round_rect(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius,
                       sel0 ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius, sel0 ? 2 : 1,
                          sel0 ? th->colors[BU_COL_FOCUS_RING] : th->colors[BU_COL_CARD_BORDER]);

    bu_draw_text(BU_FONT_S, bu_tr("已连接耳机实时编码热切换", "Live Connected Headset Codec"),
                 SU_CONTENT_X + 16, hy + 10, 480, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT]);
    bu_draw_text(BU_FONT_XS, bu_tr("A 菜单 · L2/R2 快切", "A Menu · L2/R2 Step"),
                 SU_CONTENT_X + SU_CONTENT_W - 260, hy + 12, 244, BU_ALIGN_RIGHT, th->colors[BU_COL_ACCENT]);

    if (g_bt.snap.connected && g_bt.snap.avail_codec_count > 0) {
        if (g_bt.codec_pill >= g_bt.snap.avail_codec_count) g_bt.codec_pill = 0;
        int px = SU_CONTENT_X + 16;
        for (int i = 0; i < g_bt.snap.avail_codec_count; i++) {
            const char *cn = g_bt.snap.avail_codecs[i];
            int is_cur = (strcasecmp(cn, g_bt.snap.active_codec) == 0);
            int is_foc = (sel0 && i == g_bt.codec_pill);
            char lbl[40];
            snprintf(lbl, sizeof(lbl), "%s%s", is_cur ? "* " : "", cn);
            int pw = bu_text_width(BU_FONT_XS, lbl) + 28;
            if (pw < 86) pw = 86;
            if (px + pw > SU_CONTENT_X + SU_CONTENT_W - 16) break;
            BuColor fg = is_cur ? th->colors[BU_COL_OK]
                       : (is_foc ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]);
            BuColor bd = is_foc ? th->colors[BU_COL_FOCUS_RING]
                       : (is_cur ? th->colors[BU_COL_OK] : th->colors[BU_COL_CARD_BORDER]);
            bu_draw_pill(px, hy + 48, pw, 34, th->colors[BU_COL_CARD], bd, BU_FONT_XS, lbl, fg);
            px += pw + 10;
        }
    } else {
        bu_draw_text(BU_FONT_XS,
                     g_bt.snap.connected ? bu_tr("未获取到编码列表 (X 刷新)", "No codec list (X refresh)")
                                         : bu_tr("尚未连接蓝牙耳机 · 请先连接耳机", "No headset connected"),
                     SU_CONTENT_X + 16, hy + 52, SU_CONTENT_W - 32, BU_ALIGN_LEFT,
                     th->colors[BU_COL_TEXT_MUTED]);
    }

    const char *plabels[BT_CODEC_PARAMS] = {
        bu_tr("LDAC 码率档位", "LDAC Bitrate Quality"),
        bu_tr("LDAC 目标采样率", "LDAC Target Sample Rate"),
        bu_tr("LDAC 自适应码率 (ABR)", "LDAC Adaptive Bitrate"),
        bu_tr("SBC 编码质量", "SBC Quality"),
        "AAC Afterburner",
        bu_tr("音量模式 (AVRCP/SoftVol)", "Volume Mode"),
        bu_tr("耳机硬件音量余量", "AVRCP Amp Boost"),
        bu_tr("串口 Printk 防卡顿", "UART Printk Silence"),
        bu_tr("播放期 CPU 保底频率", "BT CPU Floor Freq")
    };
    static const char *const LDAC_S[LDAC_QUAL_COUNT] = { "standard 660k", "high 990k", "mobile 330k" };
    static const char *const SBC_S[SBC_QUAL_COUNT]   = { "xq+ 551k", "xq 452k", "high 328k" };
    char pvals[BT_CODEC_PARAMS][64];
    snprintf(pvals[0], 64, "%s", LDAC_S[cfg->ldac_quality % LDAC_QUAL_COUNT]);
    snprintf(pvals[1], 64, "%s", bt_ldac_rate_short(cfg->ldac_rate));
    snprintf(pvals[2], 64, "%s", cfg->ldac_abr ? bu_tr("开", "ON") : bu_tr("关", "OFF"));
    snprintf(pvals[3], 64, "%s", SBC_S[cfg->sbc_quality % SBC_QUAL_COUNT]);
    snprintf(pvals[4], 64, "%s", cfg->aac_afterburner ? bu_tr("开", "ON") : bu_tr("关", "OFF"));
    snprintf(pvals[5], 64, "%s", cfg->a2dp_volume ? bu_tr("AVRCP 硬件", "AVRCP HW") : bu_tr("SoftVol 软件", "SoftVol SW"));
    snprintf(pvals[6], 64, "%s", !g_bt.snap.connected ? "--"
                               : (!g_bt.snap.soft_volume ? bu_tr("硬件直控", "HW Direct") : bu_tr("按 A 拉满", "Press A")));
    snprintf(pvals[7], 64, "%s", cfg->silence_printk ? bu_tr("开", "ON") : bu_tr("关", "OFF"));
    if (cfg->cpu_floor_mhz == 0) snprintf(pvals[8], 64, "%s", bu_tr("不干预", "Auto"));
    else snprintf(pvals[8], 64, "%d MHz", cfg->cpu_floor_mhz);

    int ly = hy + hh + 12;
    int lh = SU_CONTENT_H - (ly - SU_CONTENT_Y);
    bu_fill_round_rect(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, 1, th->colors[BU_COL_CARD_BORDER]);

    const int vis = 5;
    int row_h = (lh - 24 - (vis - 1) * 8) / vis;
    if (row_h > 64) row_h = 64;
    for (int k = 0; k < vis; k++) {
        int i = g_bt.codec_scroll + k;
        if (i >= BT_CODEC_PARAMS) break;
        int ry = ly + 12 + k * (row_h + 8);
        int rx = SU_CONTENT_X + 14;
        int rw = SU_CONTENT_W - 40;
        int is_sel = (g_bt.codec_row == i + 1);
        bu_fill_round_rect(rx, ry, rw, row_h, 10,
                           is_sel ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
        if (is_sel) bu_draw_round_outline(rx, ry, rw, row_h, 10, 2, th->colors[BU_COL_FOCUS_RING]);
        bu_draw_text_vcenter(BU_FONT_M, plabels[i], rx + 16, ry, row_h, rw - 270, BU_ALIGN_LEFT,
                             is_sel ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]);
        if (i != 6) {
            char d[80];
            snprintf(d, sizeof(d), "< %s >", pvals[i]);
            bu_draw_text_vcenter(BU_FONT_S, d, rx + rw - 250, ry, row_h, 234, BU_ALIGN_RIGHT,
                                 th->colors[BU_COL_ACCENT]);
        } else {
            bu_draw_text_vcenter(BU_FONT_S, pvals[i], rx + rw - 250, ry, row_h, 234, BU_ALIGN_RIGHT,
                                 th->colors[BU_COL_ACCENT]);
        }
    }
    draw_scrollbar(SU_CONTENT_X + SU_CONTENT_W - 18, ly + 12, lh - 24, g_bt.codec_scroll, vis, BT_CODEC_PARAMS);
}

static void render_diag_sub(const BuTheme *th) {
    int hy = SU_CONTENT_Y + 48;
    int hh = 152;
    bu_fill_round_rect(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius, 1,
                          g_bt.snap.connected ? th->colors[BU_COL_OK] : th->colors[BU_COL_CARD_BORDER]);

    char l1[180], l2[180], l3[180], l4[180];
    snprintf(l1, sizeof(l1), "%s: %s (BT %s · MTU %s)",
             bu_tr("蓝牙芯片", "Chip"), g_bt.snap.bt_chip, g_bt.snap.bt_lmp, g_bt.snap.acl_mtu);
    snprintf(l2, sizeof(l2), "UART1 ttyS1: %d bps (apb2 %d MHz)  |  BlueALSA: %s",
             g_bt.snap.uart_baud, g_bt.snap.uart_clk_mhz,
             g_bt.snap.bluealsa_version[0] ? g_bt.snap.bluealsa_version : bu_tr("未运行", "Stopped"));
    if (g_bt.snap.connected) {
        snprintf(l3, sizeof(l3), "%s: %s · %s · %dHz · %dch · Delay %.1fms",
                 bu_tr("音频流", "Stream"),
                 g_bt.snap.active_codec[0] ? g_bt.snap.active_codec : "--",
                 g_bt.snap.format[0] ? g_bt.snap.format : "S16_LE",
                 g_bt.snap.sample_rate, g_bt.snap.channels > 0 ? g_bt.snap.channels : 2,
                 g_bt.snap.delay_tenth_ms / 10.0);
    } else {
        snprintf(l3, sizeof(l3), "%s: %s",
                 bu_tr("支持编码", "Codecs"),
                 g_bt.snap.bluealsa_codecs[0] ? g_bt.snap.bluealsa_codecs : "SBC");
    }
    snprintf(l4, sizeof(l4), "Wi-Fi: %s  |  CPU: %d MHz  |  Printk Silence: %s",
             g_bt.snap.wifi_up ? "ON" : "OFF",
             g_bt.snap.cpu_mhz,
             g_bt.snap.printk_silenced ? "ON" : "OFF");

    bu_draw_text(BU_FONT_S,  l1, SU_CONTENT_X + 16, hy + 12,  SU_CONTENT_W - 32, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT]);
    bu_draw_text(BU_FONT_XS, l2, SU_CONTENT_X + 16, hy + 48,  SU_CONTENT_W - 32, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);
    bu_draw_text(BU_FONT_XS, l3, SU_CONTENT_X + 16, hy + 80,  SU_CONTENT_W - 32, BU_ALIGN_LEFT, th->colors[BU_COL_ACCENT_2]);
    bu_draw_text(BU_FONT_XS, l4, SU_CONTENT_X + 16, hy + 112, SU_CONTENT_W - 32, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_MUTED]);

    int ly = hy + hh + 12;
    int lh = SU_CONTENT_H - (ly - SU_CONTENT_Y);
    bu_fill_round_rect(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, 1, th->colors[BU_COL_CARD_BORDER]);

    char hdr[160];
    snprintf(hdr, sizeof(hdr), "%s (%d)  |  %s",
             g_bt.log_which == 0 ? "/tmp/btaudio_daemon.log" : "/tmp/btaudio_bluealsa.log",
             g_bt.log_count,
             bu_tr("L2/R2 切换日志", "L2/R2 Switch Log"));
    bu_draw_text(BU_FONT_XS, hdr, SU_CONTENT_X + 16, ly + 10, SU_CONTENT_W - 32, BU_ALIGN_LEFT, th->colors[BU_COL_ACCENT]);

    if (g_bt.log_count <= 0) {
        bu_draw_text_vcenter(BU_FONT_S, bu_tr("暂无日志记录", "No Log Entries"),
                             SU_CONTENT_X, ly + 34, lh - 40, SU_CONTENT_W, BU_ALIGN_CENTER,
                             th->colors[BU_COL_TEXT_MUTED]);
    } else {
        for (int r = 0; r < BT_LOG_VIS; r++) {
            int i = g_bt.log_scroll + r;
            if (i >= g_bt.log_count) break;
            bu_draw_text(BU_FONT_XS, g_bt.log_lines[i], SU_CONTENT_X + 16, ly + 38 + r * 30,
                         SU_CONTENT_W - 44, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);
        }
        draw_scrollbar(SU_CONTENT_X + SU_CONTENT_W - 18, ly + 34, lh - 44,
                       g_bt.log_scroll, BT_LOG_VIS, g_bt.log_count);
    }
}

static void render_popup(const BuTheme *th, uint32_t now_ms) {
    const BuPopupStyle *ps = &th->popup;
    BuAnimEval sev;
    bu_anim_eval(&ps->open_anim, now_ms - g_bt.pop_open_ms, th->reduced_motion, &sev);

    bu_draw_modal_backdrop(sev.alpha_mul);

    int vis = g_bt.pop_count < BT_POP_VIS ? g_bt.pop_count : BT_POP_VIS;
    int srow_h = 50;
    int mw = 580;
    int mh = 78 + vis * (srow_h + 6) + 40;
    int mx = (BU_SCREEN_W - mw) / 2;
    int my = (BU_SCREEN_H - mh) / 2;
    int ax, ay, aw, ah;
    bu_anim_apply_rect(&sev, mx, my, mw, mh, &ax, &ay, &aw, &ah);

    BuColor pbg = th->colors[BU_COL_MODAL_BG];
    pbg.a = (uint8_t)((float)pbg.a * sev.alpha_mul);
    bu_fill_round_rect(ax, ay, aw, ah, ps->panel_radius, pbg);
    bu_draw_round_outline(ax, ay, aw, ah, ps->panel_radius, 2, th->colors[BU_COL_FOCUS_RING]);
    bu_draw_text(BU_FONT_M, g_bt.pop_title, ax + 22, ay + 18, aw - 44, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT]);

    for (int k = 0; k < vis; k++) {
        int i = g_bt.pop_scroll + k;
        if (i >= g_bt.pop_count) break;
        int cy = ay + 66 + k * (srow_h + 6);
        int foc = (i == g_bt.pop_sel);
        int act = (i == g_bt.pop_cur);
        bu_fill_round_rect(ax + 20, cy, aw - 40, srow_h, 9,
                           foc ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
        if (foc) bu_draw_round_outline(ax + 20, cy, aw - 40, srow_h, 9, 2, th->colors[BU_COL_FOCUS_RING]);
        bu_draw_text_vcenter(BU_FONT_S, g_bt.pop_opts[i], ax + 34, cy, srow_h, aw - 130, BU_ALIGN_LEFT,
                             foc ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]);
        if (act) {
            bu_draw_text_vcenter(BU_FONT_XS, bu_tr("[当前]", "[ON]"), ax + aw - 96, cy, srow_h, 62,
                                 BU_ALIGN_RIGHT, th->colors[BU_COL_ACCENT]);
        }
    }
    bu_draw_text(BU_FONT_XS, bu_tr("A: 确认   B: 取消", "A: Confirm   B: Cancel"),
                 ax + 20, ay + ah - 28, aw - 40, BU_ALIGN_CENTER, th->colors[BU_COL_TEXT_MUTED]);
}

static void pg_render(uint32_t now_ms) {
    const BuTheme *th = bu_theme_get_active();
    if (g_bt.sub_tab == BT_SUB_CTRL)       render_ctrl_sub(th);
    else if (g_bt.sub_tab == BT_SUB_DEVS)  render_devs_sub(th);
    else if (g_bt.sub_tab == BT_SUB_CODEC) render_codec_sub(th);
    else                                   render_diag_sub(th);

    if (g_bt.pop_open)     render_popup(th, now_ms);
    if (g_bt.confirm.open) bu_modal_render(&g_bt.confirm, now_ms);
}

static int pg_get_hints(BuHintItem *out, int max_n) {
    if (!out || max_n < 4) return 0;
    out[0].key_label = "L1/R1";
    out[0].action_label = bu_tr("切换模块", "Page");
    out[1].key_label = "SELECT";
    out[1].action_label = bu_tr("子视图", "Subtab");
    if (g_bt.sub_tab == BT_SUB_DEVS) {
        out[2].key_label = "A / X / Y";
        out[2].action_label = bu_tr("连断/扫/删", "Conn/Scan/Del");
    } else if (g_bt.sub_tab == BT_SUB_DIAG) {
        out[2].key_label = "L2/R2 · X/Y";
        out[2].action_label = bu_tr("切源/刷/清", "Log/Ref/Clr");
    } else {
        out[2].key_label = "L2/R2 · A · Y";
        out[2].action_label = bu_tr("快切/菜单/试听", "Step/Menu/Test");
    }
    out[3].key_label = "B";
    out[3].action_label = bu_tr("返回桌面", "Desktop");
    return 4;
}

static int pg_is_modal_active(void) { return g_bt.pop_open || g_bt.confirm.open; }

static void pg_set_view(int view) {
    if (g_bt.sub_tab == BT_SUB_DEVS && view != BT_VIEW_DEVS) bt_scan_stop_discovery();
    g_bt.pop_open = 0;
    g_bt.confirm.open = 0;
    g_bt.confirm_mac[0] = '\0';
    const int *rows = (view == BT_VIEW_SERVICE) ? k_service_rows : k_status_rows;
    if (rows != g_bt.rows) {
        g_bt.rows = rows;
        g_bt.row_count = (int)((view == BT_VIEW_SERVICE ? sizeof(k_service_rows) : sizeof(k_status_rows)) / sizeof(int));
        g_bt.ctrl_sel = 0;
        g_bt.ctrl_scroll = 0;
    }
    g_bt.sub_tab = (view == BT_VIEW_DEVS) ? BT_SUB_DEVS : (view == BT_VIEW_CODEC) ? BT_SUB_CODEC
                 : (view == BT_VIEW_DIAG) ? BT_SUB_DIAG : BT_SUB_CTRL;
    if (g_bt.sub_tab == BT_SUB_DEVS && g_bt.snap.bt_rfkill) bt_scan_refresh_async();
    else if (g_bt.sub_tab == BT_SUB_DIAG) refresh_logs(1);
}

static const SuPage k_bluetooth_page = {
    .id = SU_PAGE_BLUETOOTH,
    .title = pg_title,
    .init = pg_init,
    .shutdown = pg_shutdown,
    .on_enter = pg_on_enter,
    .on_leave = pg_on_leave,
    .handle_input = pg_handle_input,
    .update = pg_update,
    .render = pg_render,
    .get_hints = pg_get_hints,
    .is_modal_active = pg_is_modal_active,
    .set_view = pg_set_view
};

const SuPage *su_page_bluetooth(void) {
    return &k_bluetooth_page;
}
