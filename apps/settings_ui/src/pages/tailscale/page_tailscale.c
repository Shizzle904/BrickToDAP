#define _POSIX_C_SOURCE 200809L

#include "page.h"
#include "qrcode.h"
#include "ts_ctrl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL.h>

enum {
    TS_SUB_CTRL = 0,
    TS_SUB_PEERS,
    TS_SUB_LOGS,
    TS_SUB_COUNT
};

#define TS_CTRL_ROWS 8
#define TS_LOG_BUF   120
#define TS_LOG_VIS   13

typedef struct {
    int        inited;
    int        sub_tab;
    int        ctrl_sel;
    int        ctrl_scroll;
    int        peer_sel;
    int        peer_scroll;

    char       log_lines[TS_LOG_BUF][160];
    int        log_count;
    int        log_scroll;
    uint32_t   next_log_ms;

    int        qr_open;
    int        wait_qr;
    char       qr_url[512];
    QrCode     qr_code;
    int        qr_valid;

    BuModal    confirm;
    int        confirm_logout;

    TsSnapshot snap;
    TsConfig   cfg;
    uint32_t   last_msg_seq;
} TsPageState;

static TsPageState g_ts;

static void fmt_bytes_short(uint64_t b, char *buf, size_t sz) {
    if (b >= 1024ULL * 1024ULL * 1024ULL) {
        snprintf(buf, sz, "%.2f GB", (double)b / (1024.0 * 1024.0 * 1024.0));
    } else if (b >= 1024ULL * 1024ULL) {
        snprintf(buf, sz, "%.1f MB", (double)b / (1024.0 * 1024.0));
    } else if (b >= 1024ULL) {
        snprintf(buf, sz, "%.1f KB", (double)b / 1024.0);
    } else {
        snprintf(buf, sz, "%llu B", (unsigned long long)b);
    }
}

static void refresh_logs(int stick_bottom) {
    g_ts.log_count = ts_read_log_lines(g_ts.log_lines, TS_LOG_BUF);
    int max_sc = (g_ts.log_count > TS_LOG_VIS) ? (g_ts.log_count - TS_LOG_VIS) : 0;
    if (stick_bottom || g_ts.log_scroll > max_sc) g_ts.log_scroll = max_sc;
    if (g_ts.log_scroll < 0) g_ts.log_scroll = 0;
}

static void open_qr_for_url(const char *url) {
    if (!url || !url[0]) return;
    if (strcmp(g_ts.qr_url, url) != 0 || !g_ts.qr_valid) {
        snprintf(g_ts.qr_url, sizeof(g_ts.qr_url), "%s", url);
        g_ts.qr_valid = (qr_encode_text(g_ts.qr_url, &g_ts.qr_code) == 0);
    }
    g_ts.qr_open = 1;
    g_ts.wait_qr = 0;
}

static void ensure_ctrl_visible(int vis) {
    if (g_ts.ctrl_sel < g_ts.ctrl_scroll) g_ts.ctrl_scroll = g_ts.ctrl_sel;
    if (g_ts.ctrl_sel >= g_ts.ctrl_scroll + vis) g_ts.ctrl_scroll = g_ts.ctrl_sel - (vis - 1);
    if (g_ts.ctrl_scroll < 0) g_ts.ctrl_scroll = 0;
}

static void ensure_peer_visible(int vis) {
    if (g_ts.peer_sel < g_ts.peer_scroll) g_ts.peer_scroll = g_ts.peer_sel;
    if (g_ts.peer_sel >= g_ts.peer_scroll + vis) g_ts.peer_scroll = g_ts.peer_sel - (vis - 1);
    if (g_ts.peer_scroll < 0) g_ts.peer_scroll = 0;
}

static const char *state_label(const TsSnapshot *s) {
    if (s->busy && s->busy_label[0]) return s->busy_label;
    if (!s->daemon_running) return bu_tr("未启动", "Stopped");
    if (strcmp(s->backend_state, "Running") == 0) return bu_tr("已连接", "Connected");
    if (strcmp(s->backend_state, "NeedsLogin") == 0) return bu_tr("需扫码登录", "Needs Login");
    if (strcmp(s->backend_state, "Stopped") == 0) return bu_tr("已断开", "Disconnected");
    if (strcmp(s->backend_state, "Starting") == 0) return bu_tr("启动中", "Starting");
    return s->backend_state[0] ? s->backend_state : bu_tr("未知", "Unknown");
}

static void run_ctrl_item(int idx) {
    int is_running = (strcmp(g_ts.snap.backend_state, "Running") == 0);
    int needs_login = (strcmp(g_ts.snap.backend_state, "NeedsLogin") == 0);

    switch (idx) {
    case 0: /* Connect / Disconnect */
        if (is_running) {
            ts_post_down();
            bu_toast_show(bu_tr("正在断开 Tailscale...", "Disconnecting..."), BU_TOAST_INFO, 1800);
        } else if (needs_login && g_ts.snap.auth_url[0]) {
            open_qr_for_url(g_ts.snap.auth_url);
        } else {
            g_ts.wait_qr = (g_ts.cfg.auth_key[0] == '\0');
            ts_post_start_up();
            bu_toast_show(bu_tr("正在连接 Tailscale...", "Connecting Tailscale..."), BU_TOAST_INFO, 2000);
        }
        break;
    case 1: /* Daemon Start / Stop */
        if (g_ts.snap.daemon_running) {
            g_ts.wait_qr = 0;
            ts_post_stop();
            bu_toast_show(bu_tr("正在停止守护进程...", "Stopping daemon..."), BU_TOAST_INFO, 1800);
        } else {
            ts_post_start_only();
            bu_toast_show(bu_tr("正在启动守护进程...", "Starting daemon..."), BU_TOAST_INFO, 1800);
        }
        break;
    case 2: /* Show Login QR */
        if (g_ts.snap.auth_url[0]) {
            open_qr_for_url(g_ts.snap.auth_url);
        } else if (is_running) {
            bu_toast_show(bu_tr("当前已登录在线", "Already authenticated"), BU_TOAST_OK, 1500);
        } else {
            g_ts.wait_qr = 1;
            ts_post_start_up();
            bu_toast_show(bu_tr("正在获取登录二维码...", "Fetching login QR..."), BU_TOAST_INFO, 2000);
        }
        break;
    case 3: /* DERP Netcheck */
        ts_post_netcheck();
        bu_toast_show(bu_tr("正在测试 DERP 节点延迟...", "Probing DERP relays..."), BU_TOAST_INFO, 2200);
        break;
    case 4: { /* Boot Autostart */
        int nxt = !g_ts.snap.boot_autostart;
        if (ts_set_boot_autostart(nxt) == 0) {
            g_ts.snap.boot_autostart = nxt;
            bu_toast_show(nxt ? bu_tr("已开启开机自启", "Boot autostart enabled")
                              : bu_tr("已关闭开机自启", "Boot autostart disabled"),
                          BU_TOAST_OK, 1500);
        } else {
            bu_toast_show(bu_tr("写入开机脚本失败", "Failed updating boot script"), BU_TOAST_ERR, 1600);
        }
        break;
    }
    case 5: /* Accept Routes */
        g_ts.cfg.accept_routes = !g_ts.cfg.accept_routes;
        ts_save_config(&g_ts.cfg);
        if (is_running) ts_post_start_up();
        bu_toast_show(g_ts.cfg.accept_routes
                          ? bu_tr("接收子网路由: 开", "Accept Routes: ON")
                          : bu_tr("接收子网路由: 关", "Accept Routes: OFF"),
                      BU_TOAST_INFO, 1500);
        break;
    case 6: /* Accept DNS */
        g_ts.cfg.accept_dns = !g_ts.cfg.accept_dns;
        ts_save_config(&g_ts.cfg);
        if (is_running) ts_post_start_up();
        bu_toast_show(g_ts.cfg.accept_dns
                          ? bu_tr("Tailscale DNS: 开", "Tailscale DNS: ON")
                          : bu_tr("Tailscale DNS: 关", "Tailscale DNS: OFF"),
                      BU_TOAST_INFO, 1500);
        break;
    case 7: /* Logout */
        if (!g_ts.snap.daemon_running) {
            bu_toast_show(bu_tr("后台守护未运行", "Daemon not running"), BU_TOAST_WARN, 1500);
        } else {
            g_ts.confirm_logout = 1;
            bu_modal_open(&g_ts.confirm, BU_MODAL_CONFIRM,
                          bu_tr("确认注销 Tailscale 账号？", "Log out Tailscale?"),
                          bu_tr("注销将清除本机登录凭据，下次需重新扫码登录。",
                                "This clears local credentials and requires QR re-login."),
                          bu_tr("注销", "Log Out"), bu_tr("取消", "Cancel"));
        }
        break;
    }
}

static const char *pg_title(void) {
    return "Tailscale";
}

static int pg_init(void) {
    memset(&g_ts, 0, sizeof(g_ts));
    if (ts_init(NULL) != 0) return -1;
    ts_get_config(&g_ts.cfg);
    ts_get_snapshot(&g_ts.snap);
    g_ts.last_msg_seq = g_ts.snap.msg_seq;
    g_ts.inited = 1;
    return 0;
}

static void pg_shutdown(void) {
    if (g_ts.inited) {
        ts_shutdown();
        g_ts.inited = 0;
    }
}

static void pg_on_enter(void) {
    ts_set_active(1);
    ts_get_config(&g_ts.cfg);
    ts_post_refresh();
    if (g_ts.sub_tab == TS_SUB_LOGS) refresh_logs(0);
}

static void pg_on_leave(void) {
    ts_set_active(0);
    g_ts.qr_open = 0;
    g_ts.confirm.open = 0;
    g_ts.confirm_logout = 0;
}

static int pg_handle_input(const BpInputEvent *ev, int *out_want_quit) {
    (void)out_want_quit;
    if (!ev) return 0;

    if (g_ts.confirm.open) {
        BuModalResult mr = bu_modal_handle_input(&g_ts.confirm, ev);
        if (mr == BU_MODAL_RES_PRIMARY && g_ts.confirm_logout) {
            ts_post_logout();
            bu_toast_show(bu_tr("正在注销账号...", "Logging out..."), BU_TOAST_INFO, 1800);
        }
        if (mr != BU_MODAL_RES_PENDING) g_ts.confirm_logout = 0;
        return 1;
    }

    if (g_ts.qr_open) {
        if (ev->kind == BP_EV_PRESS && (ev->btn == BP_BTN_B || ev->btn == BP_BTN_A)) {
            g_ts.qr_open = 0;
            g_ts.wait_qr = 0;
        }
        return 1;
    }

    if (ev->kind == BP_EV_DIR_PRESS) {
        if (g_ts.sub_tab == TS_SUB_CTRL) {
            if (ev->btn == BP_BTN_UP) {
                g_ts.ctrl_sel = (g_ts.ctrl_sel + TS_CTRL_ROWS - 1) % TS_CTRL_ROWS;
                ensure_ctrl_visible(5);
                return 1;
            }
            if (ev->btn == BP_BTN_DOWN) {
                g_ts.ctrl_sel = (g_ts.ctrl_sel + 1) % TS_CTRL_ROWS;
                ensure_ctrl_visible(5);
                return 1;
            }
            if ((ev->btn == BP_BTN_LEFT || ev->btn == BP_BTN_RIGHT) &&
                g_ts.ctrl_sel >= 4 && g_ts.ctrl_sel <= 6) {
                run_ctrl_item(g_ts.ctrl_sel);
                return 1;
            }
        } else if (g_ts.sub_tab == TS_SUB_PEERS && g_ts.snap.peer_count > 0) {
            if (ev->btn == BP_BTN_UP) {
                g_ts.peer_sel = (g_ts.peer_sel + g_ts.snap.peer_count - 1) % g_ts.snap.peer_count;
                ensure_peer_visible(6);
                return 1;
            }
            if (ev->btn == BP_BTN_DOWN) {
                g_ts.peer_sel = (g_ts.peer_sel + 1) % g_ts.snap.peer_count;
                ensure_peer_visible(6);
                return 1;
            }
        } else if (g_ts.sub_tab == TS_SUB_LOGS && g_ts.log_count > TS_LOG_VIS) {
            int max_sc = g_ts.log_count - TS_LOG_VIS;
            if (ev->btn == BP_BTN_UP) {
                g_ts.log_scroll = (g_ts.log_scroll > 0) ? (g_ts.log_scroll - 1) : 0;
                return 1;
            }
            if (ev->btn == BP_BTN_DOWN) {
                g_ts.log_scroll = (g_ts.log_scroll < max_sc) ? (g_ts.log_scroll + 1) : max_sc;
                return 1;
            }
        }
    } else if (ev->kind == BP_EV_PRESS) {
        if (ev->btn == BP_BTN_SELECT) {
            g_ts.sub_tab = (g_ts.sub_tab + 1) % TS_SUB_COUNT;
            if (g_ts.sub_tab == TS_SUB_LOGS) refresh_logs(1);
            return 1;
        }
        if ((ev->btn == BP_BTN_L2 || ev->btn == BP_BTN_R2) &&
            g_ts.sub_tab == TS_SUB_CTRL && g_ts.ctrl_sel >= 4 && g_ts.ctrl_sel <= 6) {
            run_ctrl_item(g_ts.ctrl_sel);
            return 1;
        }
        if (ev->btn == BP_BTN_Y && g_ts.sub_tab == TS_SUB_LOGS) {
            ts_clear_log();
            refresh_logs(0);
            bu_toast_show(bu_tr("已清空日志", "Logs cleared"), BU_TOAST_OK, 1200);
            return 1;
        }
        if (ev->btn == BP_BTN_X) {
            if (g_ts.sub_tab == TS_SUB_LOGS) {
                refresh_logs(1);
            } else {
                ts_post_refresh();
            }
            bu_toast_show(bu_tr("正在刷新状态...", "Refreshing..."), BU_TOAST_INFO, 1200);
            return 1;
        }
        if (ev->btn == BP_BTN_A) {
            if (g_ts.sub_tab == TS_SUB_CTRL) {
                run_ctrl_item(g_ts.ctrl_sel);
                return 1;
            }
            if (g_ts.sub_tab == TS_SUB_PEERS && g_ts.snap.peer_count > 0 &&
                g_ts.peer_sel >= 0 && g_ts.peer_sel < g_ts.snap.peer_count) {
                const TsPeer *p = &g_ts.snap.peers[g_ts.peer_sel];
                if (p->ip[0]) {
                    ts_post_ping(p->ip);
                    bu_toast_show(bu_tr("正在 Ping 节点...", "Pinging peer..."), BU_TOAST_INFO, 1600);
                } else {
                    bu_toast_show(bu_tr("节点无 IPv4 地址", "Peer has no IP"), BU_TOAST_WARN, 1400);
                }
                return 1;
            }
        }
    }
    return 0;
}

static int pg_update(uint32_t now_ms) {
    TsSnapshot cur;
    ts_get_snapshot(&cur);
    int changed = (memcmp(&cur, &g_ts.snap, sizeof(cur)) != 0);
    g_ts.snap = cur;

    if (g_ts.snap.msg_seq != g_ts.last_msg_seq) {
        g_ts.last_msg_seq = g_ts.snap.msg_seq;
        if (g_ts.snap.last_msg[0]) bu_toast_show(g_ts.snap.last_msg, BU_TOAST_INFO, 2000);
        changed = 1;
    }
    if (g_ts.peer_sel >= g_ts.snap.peer_count) {
        g_ts.peer_sel = g_ts.snap.peer_count > 0 ? g_ts.snap.peer_count - 1 : 0;
    }
    if (g_ts.wait_qr && g_ts.snap.auth_url[0] &&
        strcmp(g_ts.snap.backend_state, "NeedsLogin") == 0) {
        open_qr_for_url(g_ts.snap.auth_url);
        changed = 1;
    }
    if (g_ts.qr_open && strcmp(g_ts.snap.backend_state, "Running") == 0) {
        g_ts.qr_open = 0;
        g_ts.wait_qr = 0;
        bu_toast_show(bu_tr("Tailscale 登录成功，已在线！", "Tailscale Connected!"), BU_TOAST_OK, 2000);
        changed = 1;
    }
    if (g_ts.sub_tab == TS_SUB_LOGS && now_ms >= g_ts.next_log_ms) {
        g_ts.next_log_ms = now_ms + 1500u;
        refresh_logs(0);
        changed = 1;
    }
    return changed;
}

static void draw_scrollbar(int x, int y, int h, int offset, int vis, int total) {
    if (total <= vis || h < 24) return;
    const BuTheme *th = bu_theme_get_active();
    bu_fill_round_rect(x, y, 6, h, 3, th->colors[BU_COL_CARD]);
    int th_h = (h * vis) / total;
    if (th_h < 22) th_h = 22;
    int max_off = total - vis;
    int th_y = y + ((h - th_h) * offset) / (max_off > 0 ? max_off : 1);
    bu_fill_round_rect(x, th_y, 6, th_h, 3, th->colors[BU_COL_ACCENT]);
}

static void render_subtabs(const BuTheme *th) {
    const char *names[TS_SUB_COUNT] = {
        bu_tr("状态与控制", "Status & Ctrl"),
        bu_tr("节点列表", "Peers"),
        bu_tr("配置与日志", "Config & Logs")
    };
    int tw = 220;
    int gap = 12;
    for (int i = 0; i < TS_SUB_COUNT; i++) {
        int x = SU_CONTENT_X + i * (tw + gap);
        int act = (i == g_ts.sub_tab);
        bu_fill_round_rect(x, SU_CONTENT_Y, tw, 38, 10,
                           act ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
        bu_draw_round_outline(x, SU_CONTENT_Y, tw, 38, 10, act ? 2 : 1,
                              act ? th->colors[BU_COL_ACCENT] : th->colors[BU_COL_CARD_BORDER]);
        bu_draw_text_vcenter(BU_FONT_XS, names[i], x + 10, SU_CONTENT_Y, 38, tw - 20,
                             BU_ALIGN_CENTER,
                             act ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]);
    }
    char meta[128];
    snprintf(meta, sizeof(meta), "%s: %d/%d  |  %s",
             bu_tr("在线", "Online"), g_ts.snap.online_peers, g_ts.snap.peer_count,
             bu_tr("SELECT 切子页", "SELECT Subtab"));
    bu_draw_text_vcenter(BU_FONT_XS, meta, SU_CONTENT_X + SU_CONTENT_W - 280, SU_CONTENT_Y, 38,
                         280, BU_ALIGN_RIGHT, th->colors[BU_COL_TEXT_MUTED]);
}

static void render_ctrl_sub(const BuTheme *th) {
    int hy = SU_CONTENT_Y + 48;
    int hh = 112;
    bu_fill_round_rect(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius, 1,
                          th->colors[BU_COL_CARD_BORDER]);

    int is_run = (strcmp(g_ts.snap.backend_state, "Running") == 0);
    int needs_log = (strcmp(g_ts.snap.backend_state, "NeedsLogin") == 0);
    BuColor st_col = is_run ? th->colors[BU_COL_OK]
                   : (needs_log ? th->colors[BU_COL_WARN] : th->colors[BU_COL_TEXT_MUTED]);
    bu_draw_pill(SU_CONTENT_X + 18, hy + 14, 150, 32, th->colors[BU_COL_PILL_BG], st_col,
                 BU_FONT_XS, state_label(&g_ts.snap), st_col);

    char ip_line[240];
    snprintf(ip_line, sizeof(ip_line), "IP: %s    |    %s (%s)",
             g_ts.snap.self_ip[0] ? g_ts.snap.self_ip : "--",
             g_ts.snap.self_host[0] ? g_ts.snap.self_host : g_ts.cfg.hostname,
             g_ts.snap.tun_mode[0] ? g_ts.snap.tun_mode : g_ts.cfg.tun_mode);
    bu_draw_text_vcenter(BU_FONT_M, ip_line, SU_CONTENT_X + 184, hy + 14, 32,
                         SU_CONTENT_W - 204, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT]);

    char sub1[160], sub2[260];
    if (g_ts.snap.daemon_running) {
        snprintf(sub1, sizeof(sub1), "PID %d  |  RSS %.1f MB (GOMEMLIMIT=48MiB)",
                 g_ts.snap.daemon_pid, (double)g_ts.snap.rss_kb / 1024.0);
    } else {
        snprintf(sub1, sizeof(sub1), "%s", bu_tr("tailscaled 未运行", "tailscaled stopped"));
    }
    bu_draw_text(BU_FONT_XS, sub1, SU_CONTENT_X + 18, hy + 56, SU_CONTENT_W - 36,
                 BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);

    if (g_ts.snap.netcheck_summary[0]) {
        snprintf(sub2, sizeof(sub2), "DERP: %.220s", g_ts.snap.netcheck_summary);
    } else if (g_ts.snap.derp_preferred[0]) {
        snprintf(sub2, sizeof(sub2), "Nearest DERP: %s", g_ts.snap.derp_preferred);
    } else {
        snprintf(sub2, sizeof(sub2), "%s",
                 bu_tr("提示: 选择「DERP 节点测速」可检测当前最佳中继服务器延迟",
                       "Tip: Run 'DERP Relay Check' to measure nearest relay latency"));
    }
    bu_draw_text(BU_FONT_XS, sub2, SU_CONTENT_X + 18, hy + 82, SU_CONTENT_W - 36,
                 BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_MUTED]);

    const char *labels[TS_CTRL_ROWS] = {
        is_run ? bu_tr("断开 Tailscale 组网", "Disconnect Tailscale")
               : (needs_log ? bu_tr("扫码完成账号登录", "Complete QR Login")
                            : bu_tr("启动并连接 Tailscale", "Connect Tailscale")),
        g_ts.snap.daemon_running ? bu_tr("停止后台守护 (tailscaled)", "Stop Daemon")
                                 : bu_tr("仅启动后台守护", "Start Daemon Only"),
        bu_tr("显示登录二维码", "Show Login QR Code"),
        bu_tr("DERP 节点测速 (netcheck)", "DERP Relay Check (netcheck)"),
        bu_tr("开机自动启动 Tailscale", "Start on Boot"),
        bu_tr("接收子网路由 (--accept-routes)", "Accept Subnet Routes"),
        bu_tr("使用 Tailscale DNS (--accept-dns)", "Accept Tailscale DNS"),
        bu_tr("注销本机账号", "Log Out Node")
    };
    const char *vals[TS_CTRL_ROWS] = {
        is_run ? bu_tr("在线", "Online") : bu_tr("就绪", "Ready"),
        g_ts.snap.daemon_running ? bu_tr("运行中", "Running") : bu_tr("已停止", "Stopped"),
        g_ts.snap.auth_url[0] ? bu_tr("可用", "Ready") : bu_tr("按 A 生成", "Press A"),
        g_ts.snap.derp_preferred[0] ? g_ts.snap.derp_preferred : bu_tr("按 A 测速", "Press A"),
        g_ts.snap.boot_autostart ? bu_tr("开", "ON") : bu_tr("关", "OFF"),
        g_ts.cfg.accept_routes ? bu_tr("开", "ON") : bu_tr("关", "OFF"),
        g_ts.cfg.accept_dns ? bu_tr("开", "ON") : bu_tr("关", "OFF"),
        bu_tr("需二次确认", "Confirm")
    };

    int ly = hy + hh + 14;
    int lh = SU_CONTENT_H - (ly - SU_CONTENT_Y);
    bu_fill_round_rect(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, 1,
                          th->colors[BU_COL_CARD_BORDER]);

    const int vis = 5;
    int row_h = (lh - 24 - (vis - 1) * 8) / vis;
    if (row_h > 64) row_h = 64;
    for (int k = 0; k < vis; k++) {
        int i = g_ts.ctrl_scroll + k;
        if (i >= TS_CTRL_ROWS) break;
        int ry = ly + 12 + k * (row_h + 8);
        int rx = SU_CONTENT_X + 14;
        int rw = SU_CONTENT_W - 40;
        int is_sel = (i == g_ts.ctrl_sel);

        bu_fill_round_rect(rx, ry, rw, row_h, 10,
                           is_sel ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
        if (is_sel) {
            bu_draw_round_outline(rx, ry, rw, row_h, 10, 2, th->colors[BU_COL_FOCUS_RING]);
        }
        bu_draw_text_vcenter(BU_FONT_M, labels[i], rx + 18, ry, row_h, rw - 240,
                             BU_ALIGN_LEFT,
                             (i == 7) ? th->colors[BU_COL_DANGER]
                                      : (is_sel ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]));
        if (i >= 4 && i <= 6) {
            char vdisp[64];
            snprintf(vdisp, sizeof(vdisp), "< %s >", vals[i]);
            bu_draw_text_vcenter(BU_FONT_S, vdisp, rx + rw - 216, ry, row_h, 200,
                                 BU_ALIGN_RIGHT, th->colors[BU_COL_ACCENT]);
        } else {
            bu_draw_text_vcenter(BU_FONT_S, vals[i], rx + rw - 216, ry, row_h, 200,
                                 BU_ALIGN_RIGHT,
                                 (i == 7) ? th->colors[BU_COL_DANGER] : th->colors[BU_COL_ACCENT]);
        }
    }
    draw_scrollbar(SU_CONTENT_X + SU_CONTENT_W - 18, ly + 12, lh - 24, g_ts.ctrl_scroll, vis, TS_CTRL_ROWS);
}

static void render_peers_sub(const BuTheme *th) {
    int py = SU_CONTENT_Y + 48;
    int ph = SU_CONTENT_H - 48;
    bu_fill_round_rect(SU_CONTENT_X, py, SU_CONTENT_W, ph, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, py, SU_CONTENT_W, ph, th->layout.card_radius, 1,
                          th->colors[BU_COL_CARD_BORDER]);

    if (g_ts.snap.peer_count <= 0) {
        bu_draw_text_vcenter(BU_FONT_L, bu_tr("暂无节点信息", "No Peers Yet"),
                             SU_CONTENT_X, py + ph / 2 - 32, 40, SU_CONTENT_W,
                             BU_ALIGN_CENTER, th->colors[BU_COL_TEXT_SUB]);
        bu_draw_text_vcenter(BU_FONT_S, bu_tr("请先在「状态与控制」中连接 Tailscale",
                                              "Connect Tailscale in Status & Ctrl first"),
                             SU_CONTENT_X, py + ph / 2 + 12, 32, SU_CONTENT_W,
                             BU_ALIGN_CENTER, th->colors[BU_COL_TEXT_MUTED]);
        return;
    }

    const int vis = 6;
    int row_h = (ph - 24 - (vis - 1) * 8) / vis;
    for (int k = 0; k < vis; k++) {
        int i = g_ts.peer_scroll + k;
        if (i >= g_ts.snap.peer_count) break;
        const TsPeer *p = &g_ts.snap.peers[i];
        int ry = py + 12 + k * (row_h + 8);
        int rx = SU_CONTENT_X + 14;
        int rw = SU_CONTENT_W - 40;
        int is_sel = (i == g_ts.peer_sel);

        bu_fill_round_rect(rx, ry, rw, row_h, 10,
                           is_sel ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
        if (is_sel) bu_draw_round_outline(rx, ry, rw, row_h, 10, 2, th->colors[BU_COL_FOCUS_RING]);

        BuColor dot_c = p->online ? th->colors[BU_COL_OK] : th->colors[BU_COL_TEXT_MUTED];
        bu_fill_round_rect(rx + 14, ry + 16, 12, 12, 6, dot_c);
        bu_draw_text(BU_FONT_M, p->hostname, rx + 36, ry + 8, rw - 240, BU_ALIGN_LEFT,
                     p->online ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]);

        const char *badge = p->ping_result[0]
            ? p->ping_result
            : (p->online ? (p->cur_addr[0] ? bu_tr("直连", "Direct") : bu_tr("中继", "DERP"))
                         : bu_tr("离线", "Offline"));
        BuColor b_col = p->ping_result[0] ? th->colors[BU_COL_ACCENT_2] : dot_c;
        bu_draw_pill(rx + rw - 178, ry + 8, 162, 30, th->colors[BU_COL_PILL_BG], b_col,
                     BU_FONT_XS, badge, b_col);

        char rx_s[24], tx_s[24], meta[256];
        fmt_bytes_short(p->rx_bytes, rx_s, sizeof(rx_s));
        fmt_bytes_short(p->tx_bytes, tx_s, sizeof(tx_s));
        snprintf(meta, sizeof(meta), "%s  |  %s  |  RX %s / TX %s%s%s",
                 p->ip[0] ? p->ip : "-",
                 p->os[0] ? p->os : "-",
                 rx_s, tx_s,
                 p->relay[0] ? "  |  DERP:" : "",
                 p->relay[0] ? p->relay : "");
        bu_draw_text(BU_FONT_XS, meta, rx + 36, ry + row_h - 28, rw - 52, BU_ALIGN_LEFT,
                     th->colors[BU_COL_TEXT_MUTED]);
    }
    draw_scrollbar(SU_CONTENT_X + SU_CONTENT_W - 18, py + 12, ph - 24,
                   g_ts.peer_scroll, vis, g_ts.snap.peer_count);
}

static void render_logs_sub(const BuTheme *th) {
    int cy = SU_CONTENT_Y + 48;
    int ch = 104;
    bu_fill_round_rect(SU_CONTENT_X, cy, SU_CONTENT_W, ch, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, cy, SU_CONTENT_W, ch, th->layout.card_radius, 1,
                          th->colors[BU_COL_CARD_BORDER]);

    char l1[256], l2[300];
    snprintf(l1, sizeof(l1), "%s: %s  |  TUN: %s  |  Routes: %s  |  DNS: %s",
             bu_tr("节点名", "Host"), g_ts.cfg.hostname, g_ts.cfg.tun_mode,
             g_ts.cfg.accept_routes ? "ON" : "OFF",
             g_ts.cfg.accept_dns ? "ON" : "OFF");
    snprintf(l2, sizeof(l2), "%s: %.160s  |  AuthKey: %s",
             bu_tr("控制服务器", "Server"),
             g_ts.cfg.login_server[0] ? g_ts.cfg.login_server : bu_tr("官方默认", "Official"),
             g_ts.cfg.auth_key[0] ? bu_tr("已配置", "Set") : bu_tr("扫码登录", "QR Login"));
    bu_draw_text(BU_FONT_XS, l1, SU_CONTENT_X + 18, cy + 16, SU_CONTENT_W - 36,
                 BU_ALIGN_LEFT, th->colors[BU_COL_TEXT]);
    bu_draw_text(BU_FONT_XS, l2, SU_CONTENT_X + 18, cy + 54, SU_CONTENT_W - 36,
                 BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);

    int ly = cy + ch + 12;
    int lh = SU_CONTENT_H - (ly - SU_CONTENT_Y);
    bu_fill_round_rect(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, 1,
                          th->colors[BU_COL_CARD_BORDER]);

    bu_draw_text(BU_FONT_XS, bu_tr("运行日志 (/tmp/tailscaled.log)", "Daemon Log (/tmp/tailscaled.log)"),
                 SU_CONTENT_X + 18, ly + 10, SU_CONTENT_W - 40, BU_ALIGN_LEFT, th->colors[BU_COL_ACCENT]);

    if (g_ts.log_count <= 0) {
        bu_draw_text_vcenter(BU_FONT_S, bu_tr("暂无日志记录", "No Log Entries"),
                             SU_CONTENT_X, ly + 36, lh - 40, SU_CONTENT_W,
                             BU_ALIGN_CENTER, th->colors[BU_COL_TEXT_MUTED]);
    } else {
        for (int r = 0; r < TS_LOG_VIS; r++) {
            int i = g_ts.log_scroll + r;
            if (i >= g_ts.log_count) break;
            bu_draw_text(BU_FONT_XS, g_ts.log_lines[i], SU_CONTENT_X + 18, ly + 40 + r * 28,
                         SU_CONTENT_W - 44, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);
        }
        draw_scrollbar(SU_CONTENT_X + SU_CONTENT_W - 18, ly + 36, lh - 48,
                       g_ts.log_scroll, TS_LOG_VIS, g_ts.log_count);
    }
}

static void render_qr_modal(const BuTheme *th) {
    bu_draw_modal_backdrop(1.0f);
    int mw = 580, mh = 570;
    int mx = (BU_SCREEN_W - mw) / 2, my = (BU_SCREEN_H - mh) / 2;
    bu_fill_round_rect(mx, my, mw, mh, 16, th->colors[BU_COL_MODAL_BG]);
    bu_draw_round_outline(mx, my, mw, mh, 16, 2, th->colors[BU_COL_FOCUS_RING]);

    bu_draw_text(BU_FONT_L, bu_tr("手机扫码登录 Tailscale", "Scan QR to Log In"),
                 mx + 20, my + 16, mw - 40, BU_ALIGN_CENTER, th->colors[BU_COL_TEXT]);

    int box_sz = 340;
    int bx = (BU_SCREEN_W - box_sz) / 2;
    int by = my + 68;
    BuColor white = { 255, 255, 255, 255 };
    BuColor dark  = { 12, 14, 20, 255 };
    bu_fill_round_rect(bx, by, box_sz, box_sz, 12, white);

    if (g_ts.qr_valid && g_ts.qr_code.size > 0) {
        int mod_px = 300 / g_ts.qr_code.size;
        if (mod_px < 4) mod_px = 4;
        int qr_px = mod_px * g_ts.qr_code.size;
        int ox = bx + (box_sz - qr_px) / 2;
        int oy = by + (box_sz - qr_px) / 2;
        for (int y = 0; y < g_ts.qr_code.size; y++) {
            for (int x = 0; x < g_ts.qr_code.size; x++) {
                if (qr_get_module(&g_ts.qr_code, x, y)) {
                    bu_fill_rect(ox + x * mod_px, oy + y * mod_px, mod_px, mod_px, dark);
                }
            }
        }
    } else {
        bu_draw_text_vcenter(BU_FONT_M, bu_tr("二维码生成失败", "QR Encode Failed"),
                             bx, by, box_sz, box_sz, BU_ALIGN_CENTER, th->colors[BU_COL_DANGER]);
    }

    bu_draw_text_wrap(BU_FONT_XS, g_ts.qr_url, mx + 26, by + box_sz + 14, mw - 52, 72,
                      BU_ALIGN_CENTER, th->colors[BU_COL_ACCENT_2]);
    bu_draw_text(BU_FONT_XS, bu_tr("扫码授权后自动连接 · 按 A / B 关闭",
                                   "Auto-connects after approval · A / B to close"),
                 mx + 20, my + mh - 38, mw - 40, BU_ALIGN_CENTER, th->colors[BU_COL_TEXT_MUTED]);
}

static void pg_render(uint32_t now_ms) {
    const BuTheme *th = bu_theme_get_active();
    render_subtabs(th);
    if (g_ts.sub_tab == TS_SUB_CTRL) render_ctrl_sub(th);
    else if (g_ts.sub_tab == TS_SUB_PEERS) render_peers_sub(th);
    else render_logs_sub(th);

    if (g_ts.confirm.open) bu_modal_render(&g_ts.confirm, now_ms);
    if (g_ts.qr_open) render_qr_modal(th);
}

static int pg_get_hints(BuHintItem *out, int max_n) {
    if (!out || max_n < 4) return 0;
    out[0].key_label = "L1/R1";
    out[0].action_label = bu_tr("切换模块", "Switch Tab");
    out[1].key_label = "SELECT";
    out[1].action_label = bu_tr("子视图", "Subview");
    if (g_ts.sub_tab == TS_SUB_PEERS) {
        out[2].key_label = "A";
        out[2].action_label = bu_tr("Ping 测速", "Ping");
    } else if (g_ts.sub_tab == TS_SUB_LOGS) {
        out[2].key_label = "X/Y";
        out[2].action_label = bu_tr("刷新/清日志", "Refresh/Clear");
    } else {
        out[2].key_label = "L2/R2 · A";
        out[2].action_label = bu_tr("快切/执行", "Quick/Apply");
    }
    out[3].key_label = "B";
    out[3].action_label = bu_tr("返回桌面", "Desktop");
    return 4;
}

static const SuPage k_tailscale_page = {
    .id = SU_PAGE_TAILSCALE,
    .title = pg_title,
    .init = pg_init,
    .shutdown = pg_shutdown,
    .on_enter = pg_on_enter,
    .on_leave = pg_on_leave,
    .handle_input = pg_handle_input,
    .update = pg_update,
    .render = pg_render,
    .get_hints = pg_get_hints
};

const SuPage *su_page_tailscale(void) {
    return &k_tailscale_page;
}
