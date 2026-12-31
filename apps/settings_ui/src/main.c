#define _POSIX_C_SOURCE 200809L

#include "page.h"
#include "brick_ipc.h"
#include "brick_platform.h"
#include "brick_ui.h"

#include "power_ctrl.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile sig_atomic_t g_sig_quit = 0;

static void on_quit_sig(int sig) {
    (void)sig;
    g_sig_quit = 1;
}

/* Top tabs, then the views of the current tab */
static void draw_nav(int tab, int view, const BuTheme *th) {
    int pad = 28;
    int gap = 8;
    int tab_w = (BU_SCREEN_W - 2 * pad - (SU_TAB_COUNT - 1) * gap) / SU_TAB_COUNT;
    for (int i = 0; i < SU_TAB_COUNT; i++) {
        const SuTab *t = su_nav_tab(i);
        int x = pad + i * (tab_w + gap);
        int act = (i == tab);
        bu_fill_round_rect(x, 72, tab_w, 42, 10, th->colors[act ? BU_COL_CARD_SEL : BU_COL_CARD]);
        bu_draw_round_outline(x, 72, tab_w, 42, 10, act ? 2 : 1,
                              th->colors[act ? BU_COL_ACCENT : BU_COL_CARD_BORDER]);
        bu_draw_text_vcenter(BU_FONT_S, bu_tr(t->zh, t->en), x + 8, 72, 42, tab_w - 16,
                             BU_ALIGN_CENTER, th->colors[act ? BU_COL_TEXT : BU_COL_TEXT_SUB]);
    }

    const SuTab *t = su_nav_tab(tab);
    int sw = (SU_CONTENT_W - (t->n - 1) * gap) / t->n;
    if (sw > 190) sw = 190;
    for (int i = 0; i < t->n; i++) {
        int x = SU_CONTENT_X + i * (sw + gap);
        int act = (i == view);
        bu_fill_round_rect(x, SU_CONTENT_Y, sw, 38, 10, th->colors[act ? BU_COL_CARD_SEL : BU_COL_CARD]);
        bu_draw_round_outline(x, SU_CONTENT_Y, sw, 38, 10, act ? 2 : 1,
                              th->colors[act ? BU_COL_ACCENT : BU_COL_CARD_BORDER]);
        bu_draw_text_vcenter(BU_FONT_XS, bu_tr(t->views[i].zh, t->views[i].en), x + 6, SU_CONTENT_Y, 38,
                             sw - 12, BU_ALIGN_CENTER, th->colors[act ? BU_COL_TEXT : BU_COL_TEXT_SUB]);
    }
}

/* Leaves the page on screen and enters the one behind (tab, view) */
static const SuPage *show_view(const SuPage *const *pages, const SuPage *from, int tab, int view) {
    const SuView *v = &su_nav_tab(tab)->views[view];
    const SuPage *to = pages[v->page];
    if (from && from != to && from->on_leave) from->on_leave();
    if (to->set_view) to->set_view(v->view);
    if (from != to && to->on_enter && to->id != SU_PAGE_MAINT) to->on_enter();
    return to;
}
int main(int argc, char **argv) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_quit_sig;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    if (bp_init(BP_INIT_ALL_UI | BP_INIT_PMIC | BP_INIT_LED) != 0) return 1;
    bi_powertuner_adapt_boost(1608000, 1500);
    if (bu_gfx_init("BrickToDAP Settings") != 0) {
        bp_shutdown();
        return 1;
    }
    bu_gfx_set_frosted_modals(1);

    const SuPage *pages[SU_PAGE_COUNT] = {
        su_page_system(),
        su_page_tailscale(),
        su_page_equalizer(),
        su_page_bluetooth(),
        su_page_power(),
        su_page_maint()
    };

    for (int i = 0; i < SU_PAGE_COUNT; i++) {
        (void)pages[i]->init();
    }

    const char *want_page = NULL;
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "--page=", 7) == 0) want_page = argv[i] + 7;
    }
    int cur_tab = 0, cur_view = 0;
    su_nav_find(want_page, &cur_tab, &cur_view);
    int view_of_tab[SU_TAB_COUNT] = {0}; /* L1/R1 returns to where each tab was left */
    view_of_tab[cur_tab] = cur_view;
    const SuPage *page = show_view(pages, NULL, cur_tab, cur_view);

    BpSysStatus sys_st;
    bp_poll_sys_status(&sys_st);
    BiAudioRouteState route_st = {0};
    BiFileCache route_cache = {0};
    BiBtState bt_st = {0};
    BiFileCache bt_cache = {0};
    BiTailscaleState ts_st = {0};
    BiFileCache ts_cache = {0};

    BuModal pwr_modal = {0};
    int held_dir = -1;
    uint32_t next_repeat_ms = 0;
    uint32_t last_ipc_ms = 0;
    uint32_t last_sys_ms = bp_now_ms();
    int running = 1;
    int prev_toast = 0;
    int quit_sys_action = 0; /* 2 = reboot, 3 = poweroff */
    int dirty = 1;

    while (running && !g_sig_quit) {
        BpInputEvent evs[16];
        uint32_t loop_now = bp_now_ms();
        /* Fast cadence only while actively moving: held D-pad, power previews, or active modal/progress */
        int busy = held_dir >= 0 || page->id == SU_PAGE_POWER ||
                   (page->id == SU_PAGE_SYSTEM && su_nav_tab(cur_tab)->views[cur_view].view == SYS_VIEW_KEYS) ||
                   (page->is_modal_active && page->is_modal_active());
        /* A popup animation still in flight needs the next frame now; vsync paces it */
        int timeout = bp_is_screen_off() ? 500 : (dirty ? 1 : (busy ? 50 : 100));
        if (held_dir >= 0 && !bp_is_screen_off() && !pwr_modal.open) {
            int32_t due = (int32_t)(next_repeat_ms - loop_now);
            if (due < 1) due = 1;
            if (due > 25) due = 25;
            if (timeout > due) timeout = due;
        }
        int n = bu_loop_wait(timeout, evs, 16, &dirty);
        if (g_sig_quit) break;
        uint32_t now = bp_now_ms();
        /* Adaptive clock: light page work; the stability stress test runs on the normal clocks */
        int stressing = power_ctrl_stress_get_threads() > 0;
        bi_powertuner_adapt(stressing ? 0 : 408000, 2, 1);
        if (n > 0 && !stressing) bi_powertuner_adapt_boost(1416000, 2000);

        int toast_now = bu_toast_is_active(now);
        if (prev_toast && !toast_now) dirty = 1; /* Erase an expired toast promptly */
        prev_toast = toast_now;

        BpPowerKeyEvent pk = bp_powerkey_poll(now);
        if (pk == BP_PWRKEY_SHORT_PRESS) {
            if (bp_is_screen_off()) {
                bp_screen_wake();
            } else {
                power_ctrl_stress_set_threads(0);
                bu_screen_off();
            }
            dirty = 1;
        } else if (pk == BP_PWRKEY_LONG_PRESS) {
            if (bp_is_screen_off()) bp_screen_wake();
            bu_modal_open_poweroff(&pwr_modal);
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
                if (bp_fn_action_dims(icfg.fn_action)) {
                    bp_dim_set(ev->value ? 1 : 0, 2, 165);
                }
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
                next_repeat_ms = now + 260u;
            } else if (ev->kind == BP_EV_DIR_RELEASE && held_dir == (int)ev->btn) {
                held_dir = -1;
            }

            if (pwr_modal.open) {
                BuModalResult mr = bu_modal_handle_input(&pwr_modal, ev);
                if (mr == BU_MODAL_RES_PRIMARY) {
                    for (int p = 0; p < SU_PAGE_COUNT; p++) pages[p]->shutdown();
                    bu_gfx_shutdown();
                    bp_shutdown();
                    bp_system_poweroff();
                    return 0;
                } else if (mr == BU_MODAL_RES_TERTIARY) {
                    power_ctrl_stress_set_threads(0);
                    bi_player_preempt_others(BI_PLAYER_NONE);
                    bu_screen_off();
                    (void)bp_system_deep_sleep();
                    bu_toast_show(bu_tr("已从深度休眠唤醒", "Woke from Deep Sleep"), BU_TOAST_OK, 1800);
                }
                dirty = 1;
                continue;
            }

            if (ev->kind == BP_EV_PRESS &&
                (ev->btn == BP_BTN_L1 || ev->btn == BP_BTN_R1 || ev->btn == BP_BTN_SELECT) &&
                !(page->is_modal_active && page->is_modal_active())) {
                if (ev->btn == BP_BTN_SELECT) {
                    cur_view = (cur_view + 1) % su_nav_tab(cur_tab)->n;
                    view_of_tab[cur_tab] = cur_view;
                } else {
                    cur_tab = (cur_tab + (ev->btn == BP_BTN_L1 ? SU_TAB_COUNT - 1 : 1)) % SU_TAB_COUNT;
                    cur_view = view_of_tab[cur_tab];
                }
                page = show_view(pages, page, cur_tab, cur_view);
                held_dir = -1;
                dirty = 1;
                continue;
            }

            int want_quit = 0;
            int handled = page->handle_input(ev, &want_quit);
            if (want_quit) {
                if (want_quit == 2 || want_quit == 3) quit_sys_action = want_quit;
                running = 0;
                break;
            }
            if (!handled && ev->kind == BP_EV_PRESS && ev->btn == BP_BTN_B) {
                running = 0;
                break;
            }
            if (handled) dirty = 1;
        }

        if (!running) break;

        if (held_dir >= 0 && !bp_is_screen_off() && !pwr_modal.open &&
            (int32_t)(now - next_repeat_ms) >= 0) {
            BpInputEvent rep = { .kind = BP_EV_DIR_PRESS, .btn = (BpButton)held_dir, .value = 1 };
            int wq = 0;
            if (page->handle_input(&rep, &wq)) dirty = 1;
            if (wq) {
                if (wq == 2 || wq == 3) quit_sys_action = wq;
                running = 0;
            }
            if (!stressing) bi_powertuner_adapt_boost(1416000, 2000);
            next_repeat_ms = now + 65u;
        }

        if (bp_is_screen_off()) {
            (void)bp_led_screen_follow("settings_ui", 35, 1);
            continue;
        }
        (void)bp_led_screen_follow("settings_ui", 35, 1);
        if (page->update(now)) {
            dirty = 1;
            if (page->id == SU_PAGE_SYSTEM) {
                sys_st.wifi_up = bp_wifi_is_connected();
            }
        }
        if (!dirty) continue;
        dirty = 0;

        const BuTheme *th = bu_theme_get_active();
        bu_gfx_clear(th->colors[BU_COL_BG]);

        const char *route_lbl = bu_tr("扬声器", "SPK");
        if (route_st.effective == BI_ROUTE_USB) route_lbl = "USB";
        else if (route_st.effective == BI_ROUTE_BT) route_lbl = bu_tr("蓝牙", "BT");

        BuTopbarModel tb = {
            .title = bu_tr("系统设置", "System Settings"),
            .subtitle = bu_tr(su_nav_tab(cur_tab)->views[cur_view].zh, su_nav_tab(cur_tab)->views[cur_view].en),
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
        draw_nav(cur_tab, cur_view, th);

        /* Bottom bar first: page popups draw their backdrop over the whole frame, hints included */
        BuHintItem hints[6];
        int nh = page->get_hints(hints, 6);
        bu_draw_bottombar(hints, nh);

        (void)bu_anim_take_pending();
        page->render(now);

        if (pwr_modal.open) bu_modal_render(&pwr_modal, now);
        bu_toast_render(now);
        bu_gfx_present();
        if (bu_anim_take_pending()) dirty = 1; /* Keep drawing until open/slide animations settle */
    }

    if (!quit_sys_action) bi_splash_cover(NULL, NULL, BI_SPLASH_HOLD_RETURN);
    if (page->on_leave) page->on_leave();
    for (int i = 0; i < SU_PAGE_COUNT; i++) pages[i]->shutdown();
    bu_gfx_shutdown();
    bp_shutdown();
    if (quit_sys_action == 2) bp_system_reboot();
    else if (quit_sys_action == 3) bp_system_poweroff();
    return 0;
}
