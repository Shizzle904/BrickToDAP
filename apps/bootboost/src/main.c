#define _POSIX_C_SOURCE 200809L

#include "bootboost_ctl.h"
#include "brick_ipc.h"
#include "brick_platform.h"
#include "brick_ui.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>

static volatile sig_atomic_t g_sig_quit = 0;

static void on_quit_sig(int sig) {
    (void)sig;
    g_sig_quit = 1;
}

enum {
    MODAL_NONE = 0,
    MODAL_APPLY_REC,
    MODAL_RESTORE_ALL,
    MODAL_REBOOT,
    MODAL_POWER
};

static int count_recommended(void) {
    int n = 0;
    for (int i = 0; i < BB_ITEM_COUNT; i++) {
        const BbItemMeta *m = bb_item_meta(i);
        if (m && m->recommended) n++;
    }
    return n;
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_quit_sig;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    if (bp_init(BP_INIT_ALL_UI | BP_INIT_PMIC | BP_INIT_LED) != 0) return 1;
    bi_powertuner_adapt_boost(1608000, 1500);
    if (bu_gfx_init("BrickBootBoost") != 0) {
        bp_shutdown();
        return 1;
    }
    bu_gfx_set_frosted_modals(1);

    BbStatus st;
    int st_ok = (bb_read_status(&st) == 0);
    BpSysStatus sys_st;
    bp_poll_sys_status(&sys_st);
    BiAudioRouteState route_st = {0};
    BiFileCache route_cache = {0};
    BiBtState bt_st = {0};
    BiFileCache bt_cache = {0};
    BiTailscaleState ts_st = {0};
    BiFileCache ts_cache = {0};

    BuModal modal = {0};
    int modal_act = MODAL_NONE;
    int sel = 0;
    int held_dir = -1;
    uint32_t next_repeat_ms = 0;
    uint32_t last_ipc_ms = 0;
    uint32_t last_sys_ms = bp_now_ms();
    int prev_toast = 0;
    int want_reboot = 0;
    int running = 1;
    int dirty = 1;

    while (running && !g_sig_quit) {
        BpInputEvent evs[16];
        uint32_t loop_now = bp_now_ms();
        int timeout = bp_is_screen_off() ? 500 : (dirty ? 1 : (held_dir >= 0 ? 25 : 100));
        if (held_dir >= 0 && !bp_is_screen_off() && !modal.open) {
            int32_t due = (int32_t)(next_repeat_ms - loop_now);
            if (due < 1) due = 1;
            if (due > 25) due = 25;
            if (timeout > due) timeout = due;
        }
        int n = bu_loop_wait(timeout, evs, 16, &dirty);
        if (g_sig_quit) break;
        uint32_t now = bp_now_ms();
        bi_powertuner_adapt(408000, 2, 1);
        if (n > 0) bi_powertuner_adapt_boost(1416000, 1500);

        int toast_now = bu_toast_is_active(now);
        if (prev_toast && !toast_now) dirty = 1;
        prev_toast = toast_now;

        BpPowerKeyEvent pk = bp_powerkey_poll(now);
        if (pk == BP_PWRKEY_SHORT_PRESS) {
            if (bp_is_screen_off()) bp_screen_wake();
            else bu_screen_off();
            dirty = 1;
        } else if (pk == BP_PWRKEY_LONG_PRESS) {
            if (bp_is_screen_off()) bp_screen_wake();
            modal_act = MODAL_POWER;
            bu_modal_open_poweroff(&modal);
            dirty = 1;
        }

        if ((now - last_ipc_ms) >= 500u) {
            last_ipc_ms = now;
            if (bi_audio_route_read(&route_st, &route_cache) < 0) memset(&route_st, 0, sizeof(route_st));
            if (bi_bt_state_read(&bt_st, &bt_cache) < 0) memset(&bt_st, 0, sizeof(bt_st));
            if (bi_tailscale_state_read(&ts_st, &ts_cache) < 0) memset(&ts_st, 0, sizeof(ts_st));
        }
        if ((now - last_sys_ms) >= 4000u) {
            last_sys_ms = now;
            bp_poll_sys_status(&sys_st);
            dirty = 1;
        }

        for (int i = 0; i < n; i++) {
            const BpInputEvent *ev = &evs[i];
            if (ev->kind == BP_EV_QUIT) {
                running = 0;
                break;
            }
            if (ev->kind == BP_EV_FN_CHANGED) {
                BpInputConfig icfg;
                bp_input_get_config(&icfg);
                bp_input_set_hold(bp_fn_action_holds(icfg.fn_action) ? ev->value : 0);
                if (bp_fn_action_dims(icfg.fn_action)) bp_dim_set(ev->value ? 1 : 0, 2, 165);
                if (bp_fn_action_blanks(icfg.fn_action)) {
                    if (ev->value) bu_screen_off();
                    else if (bp_is_screen_off()) bp_screen_wake();
                }
                if (bp_fn_action_pauses(icfg.fn_action)) (void)bi_fn_pause_apply(ev->value);
                dirty = 1;
                continue;
            }
            if (bp_is_screen_off()) continue;

            if (ev->kind == BP_EV_DIR_PRESS) {
                held_dir = (int)ev->btn;
                next_repeat_ms = now + BP_REPEAT_DELAY_MS;
            } else if (ev->kind == BP_EV_DIR_RELEASE && held_dir == (int)ev->btn) {
                held_dir = -1;
            }

            if (modal.open) {
                BuModalResult mr = bu_modal_handle_input(&modal, ev);
                if (mr == BU_MODAL_RES_PRIMARY) {
                    int act = modal_act;
                    modal_act = MODAL_NONE;
                    if (act == MODAL_APPLY_REC) {
                        if (bb_apply_recommended() == 0) {
                            st_ok = (bb_read_status(&st) == 0);
                            bu_toast_show(bu_tr("已开启全部推荐加速，重启后生效",
                                                "Recommended boost enabled; reboot to apply"),
                                          BU_TOAST_OK, 2000);
                        } else {
                            bu_toast_show(bu_tr("开启加速失败，请检查日志", "Failed to apply boost"),
                                          BU_TOAST_ERR, 2000);
                        }
                    } else if (act == MODAL_RESTORE_ALL) {
                        if (bb_restore_all() == 0) {
                            st_ok = (bb_read_status(&st) == 0);
                            bu_toast_show(bu_tr("已恢复全部原厂启动项，重启后生效",
                                                "All stock services restored; reboot to apply"),
                                          BU_TOAST_OK, 2000);
                        } else {
                            bu_toast_show(bu_tr("复原失败，请检查原厂备份", "Restore failed"),
                                          BU_TOAST_ERR, 2000);
                        }
                    } else if (act == MODAL_REBOOT) {
                        want_reboot = 1;
                        running = 0;
                        break;
                    } else if (act == MODAL_POWER) {
                        bu_gfx_shutdown();
                        bp_shutdown();
                        bp_system_poweroff();
                        return 0;
                    }
                } else if (mr == BU_MODAL_RES_TERTIARY && modal_act == MODAL_POWER) {
                    modal_act = MODAL_NONE;
                    bi_player_preempt_others(BI_PLAYER_NONE);
                    bu_screen_off();
                    (void)bp_system_deep_sleep();
                    bu_toast_show(bu_tr("已从深度休眠唤醒", "Woke from Deep Sleep"), BU_TOAST_OK, 1800);
                } else if (mr != BU_MODAL_RES_PENDING) {
                    modal_act = MODAL_NONE;
                }
                dirty = 1;
                continue;
            }

            if (ev->kind == BP_EV_DIR_PRESS) {
                if (ev->btn == BP_BTN_UP) {
                    sel = (sel - 1 + BB_ITEM_COUNT) % BB_ITEM_COUNT;
                    dirty = 1;
                } else if (ev->btn == BP_BTN_DOWN) {
                    sel = (sel + 1) % BB_ITEM_COUNT;
                    dirty = 1;
                } else if (ev->btn == BP_BTN_LEFT || ev->btn == BP_BTN_RIGHT) {
                    const BbItemMeta *m = bb_item_meta(sel);
                    if (m) {
                        int want = !st.active[sel];
                        if (bb_set_item(m->key, want) == 0) {
                            st_ok = (bb_read_status(&st) == 0);
                            bu_toast_show(want ? bu_tr("已开启加速 · 重启后生效", "Enabled · reboot to apply")
                                               : bu_tr("已恢复原厂 · 重启后生效", "Restored · reboot to apply"),
                                          want ? BU_TOAST_OK : BU_TOAST_INFO, 1400);
                        } else {
                            bu_toast_show(bu_tr("操作失败", "Operation failed"), BU_TOAST_ERR, 1600);
                        }
                        dirty = 1;
                    }
                }
            } else if (ev->kind == BP_EV_PRESS) {
                if (ev->btn == BP_BTN_B) {
                    running = 0;
                    break;
                } else if (ev->btn == BP_BTN_A) {
                    const BbItemMeta *m = bb_item_meta(sel);
                    if (m) {
                        int want = !st.active[sel];
                        if (bb_set_item(m->key, want) == 0) {
                            st_ok = (bb_read_status(&st) == 0);
                            bu_toast_show(want ? bu_tr("已开启加速 · 重启后生效", "Enabled · reboot to apply")
                                               : bu_tr("已恢复原厂 · 重启后生效", "Restored · reboot to apply"),
                                          want ? BU_TOAST_OK : BU_TOAST_INFO, 1400);
                        } else {
                            bu_toast_show(bu_tr("操作失败", "Operation failed"), BU_TOAST_ERR, 1600);
                        }
                        dirty = 1;
                    }
                } else if (ev->btn == BP_BTN_Y) {
                    modal_act = MODAL_APPLY_REC;
                    bu_modal_open(&modal, BU_MODAL_CONFIRM,
                                  bu_tr("一键推荐加速", "Apply Recommended Boost"),
                                  bu_tr("将关闭全部 6 项不影响 BrickToDAP 的冗余原厂开机服务，并修复 Wi-Fi 空等 bug。修改可随时复原。",
                                        "Disables 6 unused stock boot services and fixes the Wi-Fi boot wait bug. Fully reversible."),
                                  bu_tr("开启加速", "Enable"), bu_tr("取消", "Cancel"));
                    dirty = 1;
                } else if (ev->btn == BP_BTN_X) {
                    modal_act = MODAL_RESTORE_ALL;
                    bu_modal_open(&modal, BU_MODAL_CONFIRM,
                                  bu_tr("一键复原原厂", "Restore All Stock"),
                                  bu_tr("将校验原厂 SHA256 备份并恢复全部 7 项启动脚本与系统服务到出厂默认状态。",
                                        "Verifies SHA256 backups and restores all 7 stock boot items to defaults."),
                                  bu_tr("全部复原", "Restore"), bu_tr("取消", "Cancel"));
                    dirty = 1;
                } else if (ev->btn == BP_BTN_START) {
                    modal_act = MODAL_REBOOT;
                    bu_modal_open(&modal, BU_MODAL_CONFIRM,
                                  bu_tr("立即重启掌机", "Reboot Now"),
                                  bu_tr("开机加速修改需要重启后才会生效，确认立即重启吗？",
                                        "Boot boost changes take effect after reboot. Reboot now?"),
                                  bu_tr("立即重启", "Reboot"), bu_tr("取消", "Cancel"));
                    modal.selected_idx = 1; /* Safe default: Cancel */
                    dirty = 1;
                }
            }
        }

        if (!running) break;

        if (held_dir >= 0 && !bp_is_screen_off() && !modal.open &&
            (int32_t)(now - next_repeat_ms) >= 0) {
            if (held_dir == (int)BP_BTN_UP) {
                sel = (sel - 1 + BB_ITEM_COUNT) % BB_ITEM_COUNT;
                dirty = 1;
            } else if (held_dir == (int)BP_BTN_DOWN) {
                sel = (sel + 1) % BB_ITEM_COUNT;
                dirty = 1;
            }
            next_repeat_ms = now + BP_REPEAT_STEP_MS;
        }

        if (bp_is_screen_off() || !dirty) continue;
        dirty = 0;

        const BuTheme *th = bu_theme_get_active();
        bu_gfx_clear(th->colors[BU_COL_BG]);

        const char *route_lbl = bu_tr("扬声器", "SPK");
        if (route_st.effective == BI_ROUTE_USB) route_lbl = "USB";
        else if (route_st.effective == BI_ROUTE_BT) route_lbl = bu_tr("蓝牙", "BT");

        BuTopbarModel tb = {
            .title = bu_tr("开机加速", "Boot Boost"),
            .subtitle = bu_tr("独立系统优化工具", "Reversible Optimizer"),
            .bat_pct = sys_st.bat_pct,
            .charging = sys_st.charging,
            .wifi_up = sys_st.wifi_up,
            .bt_connected = bt_st.connected || sys_st.bt_up,
            .bt_codec = bt_st.active_codec[0] ? bt_st.active_codec : "BT",
            .route_label = route_lbl,
            .tailscale_up = (ts_st.daemon_running && strcmp(ts_st.backend_state, "Running") == 0),
            .clock_str = sys_st.clock_str,
            .hold_active = bp_input_is_hold_active()
        };
        bu_draw_topbar(&tb);

        const int pad = 28;
        const int cw = BU_SCREEN_W - 2 * pad;

        /* Summary card */
        int sy = 76, sh = 74;
        bu_fill_round_rect(pad, sy, cw, sh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
        bu_draw_round_outline(pad, sy, cw, sh, th->layout.card_radius, 1, th->colors[BU_COL_CARD_BORDER]);
        char sum_line[160];
        if (!st_ok) {
            snprintf(sum_line, sizeof(sum_line), "%s",
                     bu_tr("无法读取启动加速状态（请检查 bootboost.sh）", "Failed to read boot boost status"));
        } else {
            snprintf(sum_line, sizeof(sum_line),
                     bu_tr("已开启 %d / %d 项加速（推荐 %d / %d） · %s",
                           "Active: %d / %d boosts (recommended %d / %d) · %s"),
                     st.total_active, BB_ITEM_COUNT,
                     st.recommended_active, count_recommended(),
                     st.backup_ok ? bu_tr("原厂备份完好", "Backup OK")
                                  : bu_tr("备份校验异常", "Backup WARN"));
        }
        bu_draw_text(BU_FONT_S, sum_line, pad + 20, sy + 14, cw - 40, BU_ALIGN_LEFT,
                     st.backup_ok ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_WARN]);
        bu_draw_text(BU_FONT_XS,
                     bu_tr("修改写入 /usr/trimui/bootboost_orig 备份，重启后生效；恢复原厂桌面时会自动联动复原。",
                           "Backups stored in /usr/trimui/bootboost_orig; reboot to apply. Auto-restored with Stock UI."),
                     pad + 20, sy + 44, cw - 40, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);

        /* Items list */
        int ly = sy + sh + 12;
        int lh = 468;
        bu_fill_round_rect(pad, ly, cw, lh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
        bu_draw_round_outline(pad, ly, cw, lh, th->layout.card_radius, 1, th->colors[BU_COL_CARD_BORDER]);

        int row_h = 56, gap = 8;
        for (int i = 0; i < BB_ITEM_COUNT; i++) {
            const BbItemMeta *m = bb_item_meta(i);
            if (!m) continue;
            int ry = ly + 12 + i * (row_h + gap);
            int rx = pad + 14;
            int rw = cw - 28;
            int is_sel = (i == sel);
            int on = st.active[i];

            bu_fill_round_rect(rx, ry, rw, row_h, 10,
                               is_sel ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
            if (is_sel) {
                bu_draw_round_outline(rx, ry, rw, row_h, 10, 2, th->colors[BU_COL_FOCUS_RING]);
            }

            char lbl[160];
            snprintf(lbl, sizeof(lbl), "[%s] %s",
                     m->recommended ? bu_tr("推荐", "REC") : bu_tr("高级", "ADV"),
                     bu_tr(m->title_zh, m->title_en));
            bu_draw_text_vcenter(BU_FONT_S, lbl, rx + 16, ry, row_h, rw - 320,
                                 BU_ALIGN_LEFT,
                                 is_sel ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]);

            const char *gain = bu_tr(m->gain_zh, m->gain_en);
            bu_draw_text_vcenter(BU_FONT_XS, gain, rx + rw - 310, ry, row_h, 145,
                                 BU_ALIGN_RIGHT, th->colors[BU_COL_TEXT_MUTED]);

            char val[64];
            snprintf(val, sizeof(val), "< %s >",
                     on ? bu_tr("已加速", "BOOST") : bu_tr("原厂", "STOCK"));
            bu_draw_text_vcenter(BU_FONT_S, val, rx + rw - 156, ry, row_h, 140,
                                 BU_ALIGN_RIGHT,
                                 on ? th->colors[BU_COL_OK] : th->colors[BU_COL_TEXT_MUTED]);
        }

        /* Selected item description strip */
        const BbItemMeta *cur = bb_item_meta(sel);
        int dy = ly + lh + 10;
        int dh = 62;
        bu_fill_round_rect(pad, dy, cw, dh, th->layout.card_radius, th->colors[BU_COL_CARD]);
        bu_draw_round_outline(pad, dy, cw, dh, th->layout.card_radius, 1, th->colors[BU_COL_CARD_BORDER]);
        if (cur) {
            bu_draw_text_wrap(BU_FONT_XS, bu_tr(cur->desc_zh, cur->desc_en),
                              pad + 18, dy + 10, cw - 36, dh - 16,
                              BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);
        }

        BuHintItem hints[5] = {
            { "A / ◄►", bu_tr("切换", "Toggle") },
            { "Y", bu_tr("推荐加速", "Boost All") },
            { "X", bu_tr("全部复原", "Restore") },
            { "START", bu_tr("重启生效", "Reboot") },
            { "B", bu_tr("返回", "Back") }
        };
        bu_draw_bottombar(hints, 5);

        if (modal.open) bu_modal_render(&modal, now);
        bu_toast_render(now);
        bu_gfx_present();
        if (bu_anim_take_pending()) dirty = 1;
    }

    if (!want_reboot) bi_splash_cover(NULL, NULL, BI_SPLASH_HOLD_RETURN);
    bu_gfx_shutdown();
    bp_shutdown();
    if (want_reboot) bp_system_reboot();
    return 0;
}
