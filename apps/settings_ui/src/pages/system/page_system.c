#define _POSIX_C_SOURCE 200809L

#include "page.h"
#include "power_ctrl.h"
#include "wifi_mgr.h"
#include "brick_ipc.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

enum {
    SYS_SUB_DISP = 0,
    SYS_SUB_NET,
    SYS_SUB_POWER,
    SYS_SUB_KEYS,
    SYS_SUB_COUNT
};

enum {
    ROW_LANG = 100,
    ROW_SKIN,
    ROW_BRIGHTNESS,
    ROW_DIM,
    ROW_REDUCED_MOTION,
    ROW_FN_ACTION,
    ROW_F1_ACTION,
    ROW_F2_ACTION,
    ROW_PALETTE,

    ROW_WIFI_TOGGLE = 200,
    ROW_WIFI_SCAN,
    ROW_USB_MTP,

    ROW_IDLE_TAKEOVER = 300,
    ROW_IDLE_DIM,
    ROW_IDLE_SLEEP,
    ROW_REBOOT,
    ROW_POWEROFF,

    ROW_LED_MODE = 400,
    ROW_LED_BRIGHT,
    ROW_LED_COLOR,
    ROW_LED_STATUS,
    ROW_LED_NIGHT,
    ROW_ZONE_FX = 410,     /* + BpLedZone */
    ROW_ZONE_COLOR = 420
};

#define SYS_POP_MAX 16
#define SYS_POP_VIS 7

typedef struct {
    int  id;
    char label[104];
    char value[112];
    int  is_choice;
    int  choice_count;
    int  choice_idx;
} SysRow;

typedef struct {
    int          inited;
    int          sub_tab;
    int          row_sel[SYS_SUB_COUNT];
    int          row_scroll[SYS_SUB_COUNT];

    int          sub_open;
    int          sub_row_id;
    int          sub_sel;
    int          sub_cur;
    int          sub_scroll;
    uint32_t     sub_open_ms;

    int            ap_picker_open;
    int            ap_sel;
    int            manual_rescan;

    BuKeyboard     kbd;
    char           pending_ssid[64];
    int            pending_saved_id;
    BtWifiSec      pending_sec;
    int            pending_pmf_req;

    BuModal        modal;
    int            modal_action; /* 1=stock, 2=reboot, 3=poweroff, 4=wifi_reenter_psk, 5=wifi_retry, 6=wifi_info */

    BuSkinMeta     skins[BU_MAX_SKINS];
    int            skin_count;
    BuPaletteMeta  palettes[BU_MAX_PALETTES];
    int            palette_count;
    uint32_t       last_theme_rev;
    BtWifiSnapshot wifi_snap;
    uint32_t       last_wifi_state_seq;
    uint32_t       last_wifi_event_seq;
    uint32_t       next_anim_ms;
    int            mtp_active;
    BpInputConfig  icfg;
    uint32_t       next_poll_ms;
    BpIdleConfig   idle;
    BpLedConfig    led;
} SysPageState;

static SysPageState g_sys;

/* minutes; 0 = never */
static const int DIM_MINS[] = { 0, 1, 2, 3, 5, 10, 15, 30 };
static const int SLEEP_MINS[] = { 0, 1, 3, 5, 10, 15, 30, 60 };
#define IDLE_CHOICES 8

static const int LED_BRIGHT[] = { 10, 25, 50, 75, 100 };
#define LED_BRIGHT_CHOICES 5

static int led_bright_idx(void) {
    for (int i = 0; i < LED_BRIGHT_CHOICES; i++) if (LED_BRIGHT[i] == power_ctrl_rgb_get_bright()) return i;
    return 2;
}
static int minutes_idx(const int *table, int minutes) {
    int best = 0;
    for (int i = 1; i < IDLE_CHOICES; i++) {
        if (abs(table[i] - minutes) < abs(table[best] - minutes)) best = i;
    }
    return best;
}

static void find_usbmusic_script(char *out, size_t n) {
    static const char *const CANDIDATES[] = {
        "/mnt/SDCARD/System/bricktodap/scripts/usbmusic.sh",
        "/mnt/SDCARD/Apps/BrickToDAP/scripts/usbmusic.sh",
        "/mnt/SDCARD/Apps/SonataBrick/usbmusic.sh"
    };
    for (size_t i = 0; i < sizeof(CANDIDATES) / sizeof(CANDIDATES[0]); i++) {
        if (access(CANDIDATES[i], F_OK) == 0) {
            snprintf(out, n, "%s", CANDIDATES[i]);
            return;
        }
    }
    snprintf(out, n, "/mnt/SDCARD/System/bricktodap/scripts/usbmusic.sh");
}

static int run_usbmusic(const char *arg) {
    char sp[256];
    find_usbmusic_script(sp, sizeof(sp));
    if (access(sp, F_OK) != 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        execl("/bin/sh", "sh", sp, arg, (char *)NULL);
        _exit(127);
    }
    if (pid < 0) return -1;
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
}

/* Option order is shared with the Power page (power_ctrl.c) */
static int fn_to_idx(BpFnAction a) { return power_ctrl_fn_index(a); }
static BpFnAction idx_to_fn(int i) { return power_ctrl_fn_at(i); }
static int qk_to_idx(BpQuickKeyAction a) { return power_ctrl_qk_index(a); }
static BpQuickKeyAction idx_to_qk(int i) { return power_ctrl_qk_at(i); }

static const char *choice_label_for_row(int row_id, int idx) {
    int is_zh = (bu_lang_get() == BU_LANG_ZH);
    if (row_id == ROW_LANG) {
        return (idx == 1) ? "English" : "简体中文";
    }
    if (row_id == ROW_SKIN && idx >= 0 && idx < g_sys.skin_count) {
        return bu_skin_display_name(&g_sys.skins[idx]);
    }
    if (row_id == ROW_PALETTE && idx >= 0 && idx < g_sys.palette_count) {
        return bu_palette_display_name(&g_sys.palettes[idx]);
    }
    if (row_id == ROW_BRIGHTNESS && idx >= 0 && idx < BP_BL_LEVELS) {
        static char bbuf[BP_BL_LEVELS][16];
        snprintf(bbuf[idx], sizeof(bbuf[idx]), "%d / %d", idx + 1, BP_BL_LEVELS);
        return bbuf[idx];
    }
    if ((row_id == ROW_IDLE_DIM || row_id == ROW_IDLE_SLEEP) && idx >= 0 && idx < IDLE_CHOICES) {
        static char mbuf[2][IDLE_CHOICES][24];
        int k = (row_id == ROW_IDLE_SLEEP);
        int m = k ? SLEEP_MINS[idx] : DIM_MINS[idx];
        if (m == 0) return k ? bu_tr("永不休眠", "Never sleep") : bu_tr("永不", "Never");
        snprintf(mbuf[k][idx], sizeof(mbuf[k][idx]), "%d %s", m, bu_tr("分钟", "min"));
        return mbuf[k][idx];
    }
    if (row_id == ROW_LED_MODE) return power_ctrl_rgb_mode_label(idx, is_zh);
    if (row_id == ROW_LED_COLOR || (row_id >= ROW_ZONE_COLOR && row_id < ROW_ZONE_COLOR + BP_ZONE_COUNT)) {
        return bp_led_color_label(idx, is_zh);
    }
    if (row_id == ROW_LED_BRIGHT && idx >= 0 && idx < LED_BRIGHT_CHOICES) {
        static const char *const pct[LED_BRIGHT_CHOICES] = { "10%", "25%", "50%", "75%", "100%" };
        return pct[idx];
    }
    if (row_id >= ROW_ZONE_FX && row_id < ROW_ZONE_FX + BP_ZONE_COUNT) {
        static const char *const zh[BP_ZFX_COUNT] = { "跟随整体", "关闭", "常亮", "呼吸", "流动", "电量条" };
        static const char *const en[BP_ZFX_COUNT] = { "Follow", "Off", "Static", "Breathe", "Run", "Battery" };
        static const char *const dzh[BP_ZFX_COUNT] = { "", "本区不亮", "单独配色", "单独配色明暗", "单独配色流水", "颗数表示电量" };
        static const char *const den[BP_ZFX_COUNT] = { "", "zone dark", "own color", "own color pulse", "own color flow", "count = level" };
        static char zbuf[BP_ZONE_COUNT][BP_ZFX_COUNT][112];
        if (idx < 0 || idx >= BP_ZFX_COUNT) return "";
        int z = row_id - ROW_ZONE_FX;
        const char *what = idx == BP_ZFX_FOLLOW ? power_ctrl_rgb_mode_name(is_zh) : (is_zh ? dzh[idx] : den[idx]);
        /* With status colors on, playback puts the audio quality color on the top bar. */
        const char *note = (z == BP_ZONE_TOP && g_sys.led.status)
                         ? (is_zh ? "，播放时显示音质" : ", quality color in playback") : "";
        snprintf(zbuf[z][idx], sizeof(zbuf[z][idx]), is_zh ? "%s（%s%s）" : "%s (%s%s)",
                 is_zh ? zh[idx] : en[idx], what, note);
        return zbuf[z][idx];
    }
    if (row_id == ROW_LED_STATUS) {
        return idx ? bu_tr("开启（播放时顶部显示音质色）", "ON (quality color on top)")
                   : bu_tr("关闭（只按所选灯效）", "OFF (effects only)");
    }
    if (row_id == ROW_LED_NIGHT) {
        return idx ? bu_tr("开启", "ON") : bu_tr("关闭", "OFF");
    }
    if (row_id == ROW_DIM || row_id == ROW_REDUCED_MOTION || row_id == ROW_IDLE_TAKEOVER ||
        row_id == ROW_WIFI_TOGGLE || row_id == ROW_USB_MTP) {
        return idx ? bu_tr("开启", "ON") : bu_tr("关闭", "OFF");
    }
    if (row_id == ROW_FN_ACTION) {
        return power_ctrl_fn_label(idx_to_fn(idx), is_zh);
    }
    if (row_id == ROW_F1_ACTION || row_id == ROW_F2_ACTION) {
        return power_ctrl_qk_label(idx_to_qk(idx), is_zh);
    }
    return "";
}

static int wifi_phase_is_busy(BtWifiPhase p) {
    return (p == BT_WIFI_ENABLING || p == BT_WIFI_DISABLING ||
            p == BT_WIFI_CONNECTING || p == BT_WIFI_AUTHENTICATING ||
            p == BT_WIFI_OBTAINING_IP);
}

static const char *wifi_phase_label(BtWifiPhase p) {
    switch (p) {
    case BT_WIFI_ENABLING:       return bu_tr("正在开启 Wi-Fi", "Enabling Wi-Fi");
    case BT_WIFI_DISABLING:      return bu_tr("正在关闭 Wi-Fi", "Disabling Wi-Fi");
    case BT_WIFI_SCANNING:       return bu_tr("正在扫描网络", "Scanning");
    case BT_WIFI_CONNECTING:     return bu_tr("正在关联路由器", "Associating");
    case BT_WIFI_AUTHENTICATING: return bu_tr("正在验证密码", "Authenticating");
    case BT_WIFI_OBTAINING_IP:   return bu_tr("正在获取 IP 地址", "Obtaining IP");
    case BT_WIFI_CONNECTED:      return bu_tr("已连接", "Connected");
    case BT_WIFI_FAILED:         return bu_tr("连接失败", "Failed");
    default:                     return bu_tr("未连接", "Disconnected");
    }
}

static const char *wifi_sec_badge(const BtWifiAp *ap) {
    if (!ap) return "";
    if (ap->sec == BT_WIFI_SEC_WPA3_ONLY) return bu_tr("WPA3(不支持)", "WPA3(N/A)");
    if (ap->sec == BT_WIFI_SEC_EAP)       return bu_tr("EAP(不支持)", "EAP(N/A)");
    if (ap->pmf_required && ap->sec != BT_WIFI_SEC_OPEN) return bu_tr("PMF(不支持)", "PMF(N/A)");
    if (ap->sec == BT_WIFI_SEC_WPA2_WPA3) return "WPA2/3";
    if (ap->sec == BT_WIFI_SEC_WPA2)      return "WPA2";
    if (ap->sec == BT_WIFI_SEC_WEP)       return "WEP";
    return bu_tr("开放", "OPEN");
}

static void wifi_open_err_modal(BtWifiErr err, const char *ssid) {
    char title[96], body[256];
    const char *s = (ssid && ssid[0]) ? ssid : "Wi-Fi";
    if (err == BT_WIFI_ERR_UNSUPPORTED_WPA3) {
        g_sys.modal_action = 6;
        snprintf(title, sizeof(title), "%s", bu_tr("不支持纯 WPA3 / Wi-Fi 7", "WPA3 / Wi-Fi 7 Not Supported"));
        snprintf(body, sizeof(body), "%s",
                 bu_tr("本机无线芯片仅支持 2.4GHz WPA2。请在路由器 2.4G 设置开启 WPA2/WPA3 混合模式，并关闭强制 PMF。",
                       "This radio only supports 2.4GHz WPA2. Enable WPA2/WPA3 mixed mode on 2.4GHz and disable required PMF."));
        bu_modal_open(&g_sys.modal, BU_MODAL_INFO, title, body, bu_tr("知道了", "OK"), "");
    } else if (err == BT_WIFI_ERR_PMF_REQUIRED) {
        g_sys.modal_action = 6;
        snprintf(title, sizeof(title), "%s", bu_tr("路由器强制要求 PMF", "PMF Required by Router"));
        snprintf(body, sizeof(body), "%s",
                 bu_tr("当前网络强制启用 802.11w (PMF)，本机不支持。请在路由器设置中将 PMF 改为「可选」或「关闭」。",
                       "This AP requires 802.11w (PMF), which is unsupported. Set PMF to Optional or Disabled."));
        bu_modal_open(&g_sys.modal, BU_MODAL_INFO, title, body, bu_tr("知道了", "OK"), "");
    } else if (err == BT_WIFI_ERR_UNSUPPORTED_EAP) {
        g_sys.modal_action = 6;
        snprintf(title, sizeof(title), "%s", bu_tr("不支持企业认证 (802.1X)", "802.1X EAP Not Supported"));
        snprintf(body, sizeof(body), "%s",
                 bu_tr("暂不支持 WPA-EAP 企业级网络，请改用 WPA2-PSK 个人热点。",
                       "Enterprise 802.1X networks are unsupported. Use a WPA2-PSK network."));
        bu_modal_open(&g_sys.modal, BU_MODAL_INFO, title, body, bu_tr("知道了", "OK"), "");
    } else if (err == BT_WIFI_ERR_WRONG_PASSWORD) {
        g_sys.modal_action = 4;
        snprintf(title, sizeof(title), "%s", bu_tr("Wi-Fi 密码错误", "Wrong Wi-Fi Password"));
        snprintf(body, sizeof(body), bu_tr("连接「%.32s」时认证被拒，请确认密码是否正确。",
                                           "Authentication failed for \"%.32s\". Please re-enter the password."), s);
        bu_modal_open(&g_sys.modal, BU_MODAL_CONFIRM, title, body,
                      bu_tr("重输密码", "Re-enter"), bu_tr("取消", "Cancel"));
    } else if (err == BT_WIFI_ERR_ASSOC_REJECTED) {
        g_sys.modal_action = 5;
        snprintf(title, sizeof(title), "%s", bu_tr("路由器拒绝关联", "Association Rejected"));
        snprintf(body, sizeof(body), "%s",
                 bu_tr("无法与路由器建立连接，常见于 Wi-Fi 7 兼容性、强制 PMF 或 MAC 过滤限制。",
                       "Router rejected association. Check Wi-Fi 7 compatibility, PMF mode, or MAC filter."));
        bu_modal_open(&g_sys.modal, BU_MODAL_CONFIRM, title, body,
                      bu_tr("重试", "Retry"), bu_tr("关闭", "Close"));
    } else if (err == BT_WIFI_ERR_DHCP_TIMEOUT) {
        g_sys.modal_action = 5;
        snprintf(title, sizeof(title), "%s", bu_tr("获取 IP 地址超时", "DHCP Timeout"));
        snprintf(body, sizeof(body), "%s",
                 bu_tr("已关联到路由器，但未收到 DHCP 分配的 IP 地址。请检查路由器 DHCP 服务。",
                       "Associated with AP, but DHCP did not assign an IPv4 address."));
        bu_modal_open(&g_sys.modal, BU_MODAL_CONFIRM, title, body,
                      bu_tr("重试", "Retry"), bu_tr("关闭", "Close"));
    } else if (err == BT_WIFI_ERR_NOT_FOUND) {
        g_sys.modal_action = 5;
        snprintf(title, sizeof(title), "%s", bu_tr("未找到目标网络", "Network Not Found"));
        snprintf(body, sizeof(body), bu_tr("未能搜索到 2.4GHz 信号「%.32s」，请确认路由器已开启 2.4G。",
                                           "Could not find 2.4GHz network \"%.32s\"."), s);
        bu_modal_open(&g_sys.modal, BU_MODAL_CONFIRM, title, body,
                      bu_tr("重试", "Retry"), bu_tr("关闭", "Close"));
    } else if (err == BT_WIFI_ERR_DAEMON) {
        g_sys.modal_action = 5;
        snprintf(title, sizeof(title), "%s", bu_tr("Wi-Fi 服务异常", "Wi-Fi Service Error"));
        snprintf(body, sizeof(body), "%s",
                 bu_tr("无法启动或连接 wpa_supplicant 控制服务，请重试或重启设备。",
                       "Could not reach wpa_supplicant control socket."));
        bu_modal_open(&g_sys.modal, BU_MODAL_CONFIRM, title, body,
                      bu_tr("重试", "Retry"), bu_tr("关闭", "Close"));
    } else {
        g_sys.modal_action = 5;
        snprintf(title, sizeof(title), "%s", bu_tr("Wi-Fi 连接超时", "Wi-Fi Connect Timeout"));
        snprintf(body, sizeof(body), bu_tr("连接「%.32s」超时，请靠近路由器或检查 2.4GHz WPA2 设置。",
                                           "Timed out connecting to \"%.32s\"."), s);
        bu_modal_open(&g_sys.modal, BU_MODAL_CONFIRM, title, body,
                      bu_tr("重试", "Retry"), bu_tr("关闭", "Close"));
    }
}

static void wifi_consume_events(void) {
    wifi_mgr_get_snapshot(&g_sys.wifi_snap);
    if (g_sys.wifi_snap.event_seq == g_sys.last_wifi_event_seq) return;
    g_sys.last_wifi_event_seq = g_sys.wifi_snap.event_seq;

    BtWifiEventKind ek = g_sys.wifi_snap.event_kind;
    const char *ssid = g_sys.wifi_snap.event_ssid;
    const char *ip   = g_sys.wifi_snap.event_ip;

    if (ek == BT_WIFI_EV_CONNECTED) {
        char msg[160];
        if (ssid[0] && ip[0]) {
            snprintf(msg, sizeof(msg), "%s · %s (%s)", bu_tr("Wi-Fi 已连接", "Wi-Fi Connected"), ssid, ip);
        } else if (ssid[0]) {
            snprintf(msg, sizeof(msg), "%s · %s", bu_tr("Wi-Fi 已连接", "Wi-Fi Connected"), ssid);
        } else {
            snprintf(msg, sizeof(msg), "%s", bu_tr("Wi-Fi 已连接", "Wi-Fi Connected"));
        }
        if (access("/tmp/brick_osd.pid", F_OK) == 0) {
            (void)bi_osd_wifi_toast_send("connected", msg, 2400);
        } else {
            bu_toast_show(msg, BU_TOAST_OK, 2400);
        }
        g_sys.ap_picker_open = 0;
    } else if (ek == BT_WIFI_EV_DISCONNECTED) {
        char msg[128];
        if (ssid[0]) snprintf(msg, sizeof(msg), "%s · %s", bu_tr("Wi-Fi 已断开", "Wi-Fi Disconnected"), ssid);
        else         snprintf(msg, sizeof(msg), "%s", bu_tr("Wi-Fi 已断开", "Wi-Fi Disconnected"));
        if (access("/tmp/brick_osd.pid", F_OK) == 0) {
            (void)bi_osd_wifi_toast_send("disconnected", msg, 2200);
        } else {
            bu_toast_show(msg, BU_TOAST_WARN, 2200);
        }
    } else if (ek == BT_WIFI_EV_ENABLED) {
        bu_toast_show(bu_tr("Wi-Fi 已开启", "Wi-Fi Enabled"), BU_TOAST_OK, 1400);
    } else if (ek == BT_WIFI_EV_DISABLED) {
        bu_toast_show(bu_tr("Wi-Fi 已关闭", "Wi-Fi Disabled"), BU_TOAST_INFO, 1200);
    } else if (ek == BT_WIFI_EV_FORGOT) {
        char msg[128];
        snprintf(msg, sizeof(msg), "%s · %s", bu_tr("已忘记网络", "Forgot network"), ssid);
        bu_toast_show(msg, BU_TOAST_INFO, 1600);
    } else if (ek == BT_WIFI_EV_SCAN_DONE) {
        if (g_sys.ap_sel >= g_sys.wifi_snap.ap_count) {
            g_sys.ap_sel = g_sys.wifi_snap.ap_count > 0 ? g_sys.wifi_snap.ap_count - 1 : 0;
        }
        int was_manual = g_sys.manual_rescan;
        g_sys.manual_rescan = 0;
        if (g_sys.ap_picker_open && g_sys.wifi_snap.ap_count == 0) {
            bu_toast_show(bu_tr("未扫描到 2.4GHz Wi-Fi", "No 2.4GHz networks found"), BU_TOAST_WARN, 1600);
        } else if (was_manual && g_sys.ap_picker_open) {
            char msg[96];
            snprintf(msg, sizeof(msg), bu_tr("扫描完成 · 发现 %d 个网络", "Scan done · %d networks"),
                     g_sys.wifi_snap.ap_count);
            bu_toast_show(msg, BU_TOAST_OK, 1500);
        }
    } else if (ek == BT_WIFI_EV_FAILED) {
        if (ssid[0]) snprintf(g_sys.pending_ssid, sizeof(g_sys.pending_ssid), "%s", ssid);
        wifi_open_err_modal(g_sys.wifi_snap.event_err, ssid);
    }
}

static int build_sub_rows(int sub, SysRow *rows, int max_rows) {
    int n = 0;
    if (sub == SYS_SUB_DISP) {
        const BuTheme *th = bu_theme_get_active();
        if (n < max_rows) {
            int li = (bu_lang_get() == BU_LANG_EN) ? 1 : 0;
            SysRow *r = &rows[n++];
            r->id = ROW_LANG;
            snprintf(r->label, sizeof(r->label), "%s", bu_tr("界面语言 (Language)", "Language"));
            snprintf(r->value, sizeof(r->value), "%s", choice_label_for_row(ROW_LANG, li));
            r->is_choice = 1;
            r->choice_count = 2;
            r->choice_idx = li;
        }
        int sk_idx = 0;
        for (int i = 0; i < g_sys.skin_count; i++) {
            if (th && strcmp(g_sys.skins[i].id, th->meta.id) == 0) { sk_idx = i; break; }
        }
        if (n < max_rows) {
            SysRow *r = &rows[n++];
            r->id = ROW_SKIN;
            snprintf(r->label, sizeof(r->label), "%s", bu_tr("主题（布局与动效）", "Theme (Layout & Motion)"));
            snprintf(r->value, sizeof(r->value), "%s",
                     g_sys.skin_count > 0 ? bu_skin_display_name(&g_sys.skins[sk_idx])
                                          : (th ? th->meta.id : "turntable"));
            r->is_choice = (g_sys.skin_count > 1);
            r->choice_count = (g_sys.skin_count > 0) ? g_sys.skin_count : 1;
            r->choice_idx = sk_idx;
        }
        if (n < max_rows && g_sys.palette_count > 0) {
            const char *cur_pal = bu_palette_active_id();
            int pi = 0;
            for (int i = 0; i < g_sys.palette_count; i++) {
                if (cur_pal && strcmp(g_sys.palettes[i].id, cur_pal) == 0) { pi = i; break; }
            }
            SysRow *r = &rows[n++];
            r->id = ROW_PALETTE;
            snprintf(r->label, sizeof(r->label), "%s", bu_tr("全局配色", "Colour Palette"));
            snprintf(r->value, sizeof(r->value), "%s", bu_palette_display_name(&g_sys.palettes[pi]));
            r->is_choice = (g_sys.palette_count > 1);
            r->choice_count = g_sys.palette_count;
            r->choice_idx = pi;
        }
        if (n < max_rows) {
            int bl = bp_disp_get_brightness();
            SysRow *r = &rows[n++];
            r->id = ROW_BRIGHTNESS;
            snprintf(r->label, sizeof(r->label), "%s", bu_tr("屏幕亮度", "Display Brightness"));
            snprintf(r->value, sizeof(r->value), "%d / %d", bp_bl_level_index(bl) + 1, BP_BL_LEVELS);
            r->is_choice = 1;
            r->choice_count = BP_BL_LEVELS;
            r->choice_idx = bp_bl_level_index(bl);
        }
        if (n < max_rows) {
            int dim = bp_dim_is_active() ? 1 : 0;
            SysRow *r = &rows[n++];
            r->id = ROW_DIM;
            snprintf(r->label, sizeof(r->label), "%s", bu_tr("暗室夜间遮罩", "Dim Night Mode"));
            snprintf(r->value, sizeof(r->value), "%s", choice_label_for_row(ROW_DIM, dim));
            r->is_choice = 1;
            r->choice_count = 2;
            r->choice_idx = dim;
        }
        if (n < max_rows) {
            int rm = (th && th->reduced_motion) ? 1 : 0;
            SysRow *r = &rows[n++];
            r->id = ROW_REDUCED_MOTION;
            snprintf(r->label, sizeof(r->label), "%s", bu_tr("减弱动画效果", "Reduced Motion"));
            snprintf(r->value, sizeof(r->value), "%s", choice_label_for_row(ROW_REDUCED_MOTION, rm));
            r->is_choice = 1;
            r->choice_count = 2;
            r->choice_idx = rm;
        }
    } else if (sub == SYS_SUB_KEYS) {
        if (n < max_rows) {
            int fi = fn_to_idx(g_sys.icfg.fn_action);
            SysRow *r = &rows[n++];
            r->id = ROW_FN_ACTION;
            snprintf(r->label, sizeof(r->label), "%s", bu_tr("FN 物理拨杆动作", "FN Switch Action"));
            snprintf(r->value, sizeof(r->value), "%s", choice_label_for_row(ROW_FN_ACTION, fi));
            r->is_choice = 1;
            r->choice_count = power_ctrl_fn_count();
            r->choice_idx = fi;
        }
        if (n < max_rows) {
            int f1i = qk_to_idx(g_sys.icfg.f1_action);
            SysRow *r = &rows[n++];
            r->id = ROW_F1_ACTION;
            snprintf(r->label, sizeof(r->label), "%s", bu_tr("F1 快捷键动作", "F1 Quick Key"));
            snprintf(r->value, sizeof(r->value), "%s", choice_label_for_row(ROW_F1_ACTION, f1i));
            r->is_choice = 1;
            r->choice_count = power_ctrl_qk_count();
            r->choice_idx = f1i;
        }
        if (n < max_rows) {
            int f2i = qk_to_idx(g_sys.icfg.f2_action);
            SysRow *r = &rows[n++];
            r->id = ROW_F2_ACTION;
            snprintf(r->label, sizeof(r->label), "%s", bu_tr("F2 快捷键动作", "F2 Quick Key"));
            snprintf(r->value, sizeof(r->value), "%s", choice_label_for_row(ROW_F2_ACTION, f2i));
            r->is_choice = 1;
            r->choice_count = power_ctrl_qk_count();
            r->choice_idx = f2i;
        }

#define LED_ROW(rid, text, count, cur) do { \
            if (n < max_rows) { \
                SysRow *r = &rows[n++]; \
                r->id = (rid); \
                snprintf(r->label, sizeof(r->label), "%s", (text)); \
                snprintf(r->value, sizeof(r->value), "%s", choice_label_for_row(r->id, (cur))); \
                r->is_choice = 1; \
                r->choice_count = (count); \
                r->choice_idx = (cur); \
            } \
        } while (0)
        const char *zone_name[BP_ZONE_COUNT] = {
            bu_tr("顶部灯条", "Top Bar LEDs"), bu_tr("肩键灯", "Shoulder LEDs"), bu_tr("F1/F2 灯", "F1/F2 LEDs")
        };
        LED_ROW(ROW_LED_MODE, bu_tr("灯效 (整体)", "LED Effect"), power_ctrl_rgb_mode_count(), power_ctrl_rgb_get_mode());
        LED_ROW(ROW_LED_BRIGHT, bu_tr("灯光亮度", "LED Brightness"), LED_BRIGHT_CHOICES, led_bright_idx());
        LED_ROW(ROW_LED_COLOR, bu_tr("灯光配色", "LED Color"), BP_LED_COLOR_COUNT, power_ctrl_rgb_get_color_idx());
        for (int z = 0; z < BP_ZONE_COUNT; z++) {
            BpZoneFx fx = g_sys.led.zone[z].fx;
            LED_ROW(ROW_ZONE_FX + z, zone_name[z], BP_ZFX_COUNT, (int)fx);
            if (fx == BP_ZFX_STATIC || fx == BP_ZFX_BREATHE || fx == BP_ZFX_RUN) {
                char cl[104];
                snprintf(cl, sizeof(cl), "  %s %s", zone_name[z], bu_tr("颜色", "color"));
                LED_ROW(ROW_ZONE_COLOR + z, cl, BP_LED_COLOR_COUNT, g_sys.led.zone[z].color_idx);
            }
        }
        LED_ROW(ROW_LED_STATUS, bu_tr("状态灯语 (音质/睡眠/低电)", "Status Colors"), 2, g_sys.led.status ? 1 : 0);
        LED_ROW(ROW_LED_NIGHT, bu_tr("熄屏时灯全灭", "Dark While Screen Off"), 2, g_sys.led.night_off ? 1 : 0);
#undef LED_ROW
    } else if (sub == SYS_SUB_NET) {
        if (n < max_rows) {
            int w_on = g_sys.wifi_snap.status.enabled ? 1 : 0;
            SysRow *r = &rows[n++];
            r->id = ROW_WIFI_TOGGLE;
            snprintf(r->label, sizeof(r->label), "%s", bu_tr("Wi-Fi 无线开关", "Wi-Fi Radio"));
            snprintf(r->value, sizeof(r->value), "%s", choice_label_for_row(ROW_WIFI_TOGGLE, w_on));
            r->is_choice = 1;
            r->choice_count = 2;
            r->choice_idx = w_on;
        }
        if (n < max_rows) {
            SysRow *r = &rows[n++];
            r->id = ROW_WIFI_SCAN;
            snprintf(r->label, sizeof(r->label), "%s", bu_tr("扫描并连接 Wi-Fi", "Scan & Connect Wi-Fi"));
            if (g_sys.wifi_snap.status.connected && g_sys.wifi_snap.status.ssid[0]) {
                snprintf(r->value, sizeof(r->value), "%s (%s)",
                         g_sys.wifi_snap.status.ssid,
                         g_sys.wifi_snap.status.ip[0] ? g_sys.wifi_snap.status.ip : "OK");
            } else if (wifi_phase_is_busy(g_sys.wifi_snap.phase)) {
                snprintf(r->value, sizeof(r->value), "%s...", wifi_phase_label(g_sys.wifi_snap.phase));
            } else {
                snprintf(r->value, sizeof(r->value), "%s", bu_tr("扫描  \xE2\x80\xBA", "Scan  \xE2\x80\xBA"));
            }
            r->is_choice = 0;
            r->choice_count = 0;
            r->choice_idx = 0;
        }
        if (n < max_rows) {
            int m_on = g_sys.mtp_active ? 1 : 0;
            SysRow *r = &rows[n++];
            r->id = ROW_USB_MTP;
            snprintf(r->label, sizeof(r->label), "%s", bu_tr("USB 音乐 MTP 传歌", "USB Music MTP Transfer"));
            snprintf(r->value, sizeof(r->value), "%s", choice_label_for_row(ROW_USB_MTP, m_on));
            r->is_choice = 1;
            r->choice_count = 2;
            r->choice_idx = m_on;
        }
    } else {
        const struct { int id; const char *label; int count; int idx; } idle_rows[] = {
            { ROW_IDLE_TAKEOVER, bu_tr("接管原厂休眠", "Override Stock Sleep"), 2, g_sys.idle.takeover },
            { ROW_IDLE_DIM, bu_tr("无操作后暗屏", "Dim When Idle"), IDLE_CHOICES,
              minutes_idx(DIM_MINS, g_sys.idle.dim_min) },
            { ROW_IDLE_SLEEP, bu_tr("暗屏后深度休眠", "Then Deep Sleep After"), IDLE_CHOICES,
              minutes_idx(SLEEP_MINS, g_sys.idle.sleep_min) },
        };
        for (int i = 0; i < 3 && n < max_rows; i++) {
            SysRow *r = &rows[n++];
            int stock = (i > 0 && !g_sys.idle.takeover);
            r->id = idle_rows[i].id;
            snprintf(r->label, sizeof(r->label), "%s", idle_rows[i].label);
            snprintf(r->value, sizeof(r->value), "%s",
                     stock ? bu_tr("由原厂控制", "Stock") : choice_label_for_row(r->id, idle_rows[i].idx));
            r->is_choice = !stock;
            r->choice_count = stock ? 0 : idle_rows[i].count;
            r->choice_idx = idle_rows[i].idx;
        }
        if (n < max_rows) {
            SysRow *r = &rows[n++];
            r->id = ROW_REBOOT;
            snprintf(r->label, sizeof(r->label), "%s", bu_tr("重启掌机", "Reboot System"));
            snprintf(r->value, sizeof(r->value), "%s", bu_tr("重启  \xE2\x80\xBA", "Reboot  \xE2\x80\xBA"));
            r->is_choice = 0;
            r->choice_count = 0;
            r->choice_idx = 0;
        }
        if (n < max_rows) {
            SysRow *r = &rows[n++];
            r->id = ROW_POWEROFF;
            snprintf(r->label, sizeof(r->label), "%s", bu_tr("安全关机", "Power Off"));
            snprintf(r->value, sizeof(r->value), "%s", bu_tr("关机  \xE2\x80\xBA", "Shutdown  \xE2\x80\xBA"));
            r->is_choice = 0;
            r->choice_count = 0;
            r->choice_idx = 0;
        }
    }
    return n;
}

static void apply_row_choice(int row_id, int idx) {
    if (row_id == ROW_LANG) {
        (void)bu_lang_set(idx == 1 ? BU_LANG_EN : BU_LANG_ZH);
        bu_toast_show(bu_tr("语言已切换为简体中文", "Language switched to English"), BU_TOAST_OK, 1500);
    } else if (row_id == ROW_SKIN && idx >= 0 && idx < g_sys.skin_count) {
        if (bu_theme_set_active_skin(g_sys.skins[idx].id) == 0) {
            (void)bu_font_reload(bu_theme_get_active());
            (void)bi_theme_bump_rev();
            char msg[112];
            snprintf(msg, sizeof(msg), "%s%s", bu_tr("主题已切换: ", "Theme: "),
                     bu_skin_display_name(&g_sys.skins[idx]));
            bu_toast_show(msg, BU_TOAST_OK, 1400);
        }
    } else if (row_id == ROW_PALETTE && idx >= 0 && idx < g_sys.palette_count) {
        if (bu_palette_set_active(g_sys.palettes[idx].id) == 0) {
            char msg[112];
            snprintf(msg, sizeof(msg), "%s%s", bu_tr("配色已切换: ", "Palette: "),
                     bu_palette_display_name(&g_sys.palettes[idx]));
            bu_toast_show(msg, BU_TOAST_OK, 1400);
        }
    } else if (row_id == ROW_BRIGHTNESS && idx >= 0 && idx < BP_BL_LEVELS) {
        bp_disp_set_user_brightness(bp_bl_level_value(idx));
    } else if (row_id == ROW_DIM) {
        bp_dim_set(idx != 0, 2, 165);
    } else if (row_id == ROW_REDUCED_MOTION) {
        bu_theme_set_reduced_motion(idx != 0);
    } else if (row_id == ROW_FN_ACTION) {
        g_sys.icfg.fn_action = idx_to_fn(idx);
        (void)power_ctrl_save_input_conf(&g_sys.icfg);
        bp_input_set_hold(bp_input_fn_state() && bp_fn_action_holds(g_sys.icfg.fn_action));
    } else if (row_id == ROW_F1_ACTION) {
        g_sys.icfg.f1_action = idx_to_qk(idx);
        (void)power_ctrl_save_input_conf(&g_sys.icfg);
    } else if (row_id == ROW_F2_ACTION) {
        g_sys.icfg.f2_action = idx_to_qk(idx);
        (void)power_ctrl_save_input_conf(&g_sys.icfg);
    } else if (row_id == ROW_WIFI_TOGGLE) {
        wifi_mgr_set_enabled_async(idx != 0);
        bu_toast_show(idx ? bu_tr("正在开启 Wi-Fi...", "Enabling Wi-Fi...")
                          : bu_tr("正在关闭 Wi-Fi...", "Disabling Wi-Fi..."),
                      BU_TOAST_INFO, 1400);
    } else if (row_id == ROW_IDLE_TAKEOVER || row_id == ROW_IDLE_DIM || row_id == ROW_IDLE_SLEEP) {
        if (row_id == ROW_IDLE_TAKEOVER) g_sys.idle.takeover = (idx != 0);
        else if (idx >= 0 && idx < IDLE_CHOICES && row_id == ROW_IDLE_DIM) g_sys.idle.dim_min = DIM_MINS[idx];
        else if (idx >= 0 && idx < IDLE_CHOICES) g_sys.idle.sleep_min = SLEEP_MINS[idx];
        if (bp_idle_config_save(&g_sys.idle) != 0) {
            bu_toast_show(bu_tr("休眠设置保存失败", "Could not save sleep settings"), BU_TOAST_ERR, 1500);
        }
    } else if (row_id == ROW_LED_MODE) {
        power_ctrl_rgb_set_mode(idx);
    } else if (row_id == ROW_LED_BRIGHT) {
        power_ctrl_rgb_step_bright(idx - led_bright_idx());
    } else if (row_id == ROW_LED_COLOR) {
        power_ctrl_rgb_step_color(idx - power_ctrl_rgb_get_color_idx());
    } else if (row_id >= ROW_LED_STATUS && row_id < ROW_ZONE_COLOR + BP_ZONE_COUNT) {
        (void)bp_led_config_load(NULL, &g_sys.led);
        if (row_id == ROW_LED_STATUS) g_sys.led.status = (idx != 0);
        else if (row_id == ROW_LED_NIGHT) g_sys.led.night_off = (idx != 0);
        else if (row_id >= ROW_ZONE_COLOR) g_sys.led.zone[row_id - ROW_ZONE_COLOR].color_idx = idx;
        else g_sys.led.zone[row_id - ROW_ZONE_FX].fx = (BpZoneFx)idx;
        if (bp_led_config_save(NULL, &g_sys.led) != 0) {
            bu_toast_show(bu_tr("灯效设置保存失败", "Could not save LED settings"), BU_TOAST_ERR, 1500);
        }    } else if (row_id == ROW_USB_MTP) {
        int want = (idx != 0);
        if (want != g_sys.mtp_active) {
            if (run_usbmusic(want ? "start" : "stop") == 0) {
                g_sys.mtp_active = (access("/tmp/vibe.usb", F_OK) == 0);
                bu_toast_show(g_sys.mtp_active ? bu_tr("USB 音乐传歌已开启", "USB Music MTP ON")
                                               : bu_tr("USB 音乐传歌已关闭", "USB Music MTP OFF"),
                              BU_TOAST_OK, 1500);
            } else {
                bu_toast_show(bu_tr("USB 传歌脚本不可用", "USB MTP script unavailable"),
                              BU_TOAST_ERR, 1500);
            }
        }
    }
}

static void pop_sync_scroll(int cnt) {
    if (cnt <= SYS_POP_VIS) { g_sys.sub_scroll = 0; return; }
    if (g_sys.sub_sel < g_sys.sub_scroll) g_sys.sub_scroll = g_sys.sub_sel;
    if (g_sys.sub_sel >= g_sys.sub_scroll + SYS_POP_VIS) {
        g_sys.sub_scroll = g_sys.sub_sel - SYS_POP_VIS + 1;
    }
    int mx = cnt - SYS_POP_VIS;
    if (g_sys.sub_scroll < 0) g_sys.sub_scroll = 0;
    if (g_sys.sub_scroll > mx) g_sys.sub_scroll = mx;
}

static void ensure_row_visible(int sub, int total, int vis) {
    if (total <= vis) { g_sys.row_scroll[sub] = 0; return; }
    if (g_sys.row_sel[sub] < g_sys.row_scroll[sub]) {
        g_sys.row_scroll[sub] = g_sys.row_sel[sub];
    }
    if (g_sys.row_sel[sub] >= g_sys.row_scroll[sub] + vis) {
        g_sys.row_scroll[sub] = g_sys.row_sel[sub] - vis + 1;
    }
    if (g_sys.row_scroll[sub] < 0) g_sys.row_scroll[sub] = 0;
}

/* Views without a status card above the list fit one more row */
static int sys_vis_rows(void) {
    return (g_sys.sub_tab == SYS_SUB_DISP || g_sys.sub_tab == SYS_SUB_KEYS) ? 6 : 5;
}

static const char *pg_title(void) {
    return bu_tr("常规设置", "System");
}

static int pg_init(void) {
    memset(&g_sys, 0, sizeof(g_sys));
    g_sys.pending_saved_id = -1;
    g_sys.skin_count = bu_theme_list_skins(g_sys.skins, BU_MAX_SKINS);
    g_sys.palette_count = bu_palette_list(g_sys.palettes, BU_MAX_PALETTES);
    g_sys.last_theme_rev = bi_theme_read_rev();
    bp_input_get_config(&g_sys.icfg);
    g_sys.mtp_active = (access("/tmp/vibe.usb", F_OK) == 0);
    bp_idle_config_load(&g_sys.idle);
    (void)bp_led_config_load(NULL, &g_sys.led);
    wifi_mgr_init();
    wifi_mgr_get_snapshot(&g_sys.wifi_snap);
    g_sys.last_wifi_state_seq = g_sys.wifi_snap.state_seq;
    g_sys.last_wifi_event_seq = g_sys.wifi_snap.event_seq;
    g_sys.inited = 1;
    return 0;
}

static void pg_shutdown(void) {
    wifi_mgr_shutdown();
    g_sys.inited = 0;
}

static void pg_on_enter(void) {
    uint32_t rev = bi_theme_read_rev();
    if (g_sys.skin_count == 0 || rev != g_sys.last_theme_rev) {
        g_sys.skin_count = bu_theme_list_skins(g_sys.skins, BU_MAX_SKINS);
    }
    if (g_sys.palette_count == 0 || rev != g_sys.last_theme_rev) {
        g_sys.palette_count = bu_palette_list(g_sys.palettes, BU_MAX_PALETTES);
    }
    g_sys.last_theme_rev = rev;
    bp_input_get_config(&g_sys.icfg);
    bp_idle_config_load(&g_sys.idle);
    wifi_mgr_refresh_async();
    wifi_mgr_get_snapshot(&g_sys.wifi_snap);
    g_sys.last_wifi_state_seq = g_sys.wifi_snap.state_seq;
    g_sys.last_wifi_event_seq = g_sys.wifi_snap.event_seq;
    g_sys.mtp_active = (access("/tmp/vibe.usb", F_OK) == 0);
    (void)bp_led_config_load(NULL, &g_sys.led);
    power_ctrl_led_preview(g_sys.sub_tab == SYS_SUB_KEYS);
    g_sys.next_poll_ms = bp_now_ms() + 1000u;
}

static void pg_on_leave(void) {
    power_ctrl_led_preview(0);
    g_sys.sub_open = 0;
    g_sys.ap_picker_open = 0;
    g_sys.kbd.open = 0;
    g_sys.modal.open = 0;
}

static int pg_is_modal_active(void) {
    return (g_sys.sub_open || g_sys.ap_picker_open || g_sys.kbd.open ||
            g_sys.modal.open || wifi_phase_is_busy(g_sys.wifi_snap.phase)) ? 1 : 0;
}

static int pg_handle_input(const BpInputEvent *ev, int *out_want_quit) {
    if (!ev) return 0;

    if (g_sys.modal.open) {
        BuModalResult mr = bu_modal_handle_input(&g_sys.modal, ev);
        if (mr == BU_MODAL_RES_PRIMARY) {
            int ma = g_sys.modal_action;
            g_sys.modal_action = 0;
            if (ma == 2) {
                if (out_want_quit) *out_want_quit = 2; /* Reboot */
            } else if (ma == 3) {
                if (out_want_quit) *out_want_quit = 3; /* Poweroff */            } else if (ma == 4 && g_sys.pending_ssid[0]) {
                char title[112];
                snprintf(title, sizeof(title), "%s: %s",
                         bu_tr("输入 Wi-Fi 密码", "Wi-Fi Password"), g_sys.pending_ssid);
                g_sys.pending_saved_id = -1;
                bu_kbd_init(&g_sys.kbd, title, "", 64, 0);
            } else if (ma == 5 && g_sys.pending_ssid[0]) {
                wifi_mgr_connect_async(g_sys.pending_ssid, "",
                                       g_sys.pending_saved_id, g_sys.pending_sec,
                                       g_sys.pending_pmf_req);
            }
        } else if (mr == BU_MODAL_RES_TERTIARY && g_sys.modal_action == 3) {
            power_ctrl_stress_set_threads(0);
            bi_player_preempt_others(BI_PLAYER_NONE);
            bu_screen_off();
            (void)bp_system_deep_sleep();
            bu_toast_show(bu_tr("已从深度休眠唤醒", "Woke from Deep Sleep"), BU_TOAST_OK, 1800);
            g_sys.modal_action = 0;
        } else if (mr != BU_MODAL_RES_PENDING) {
            g_sys.modal_action = 0;
        }
        return 1;
    }

    if (wifi_phase_is_busy(g_sys.wifi_snap.phase)) {
        if (ev->kind == BP_EV_PRESS && (ev->btn == BP_BTN_B || ev->btn == BP_BTN_MENU)) {
            wifi_mgr_cancel_async();
            bu_toast_show(bu_tr("正在取消 Wi-Fi 操作...", "Cancelling Wi-Fi..."), BU_TOAST_INFO, 1200);
        }
        return 1;
    }

    if (g_sys.kbd.open) {
        BuKbdResult kr = bu_kbd_handle_input(&g_sys.kbd, ev);
        if (kr == BU_KBD_RES_SUBMITTED) {
            wifi_mgr_connect_async(g_sys.pending_ssid, g_sys.kbd.buf,
                                   -1, g_sys.pending_sec, g_sys.pending_pmf_req);
        }
        return 1;
    }

    if (g_sys.ap_picker_open) {
        int cnt = g_sys.wifi_snap.ap_count;
        if (ev->kind == BP_EV_DIR_PRESS && cnt > 0) {
            if (ev->btn == BP_BTN_UP)   g_sys.ap_sel = (g_sys.ap_sel - 1 + cnt) % cnt;
            if (ev->btn == BP_BTN_DOWN) g_sys.ap_sel = (g_sys.ap_sel + 1) % cnt;
        } else if (ev->kind == BP_EV_PRESS) {
            if (ev->btn == BP_BTN_B || ev->btn == BP_BTN_MENU) {
                g_sys.ap_picker_open = 0;
            } else if (ev->btn == BP_BTN_Y) {
                g_sys.wifi_snap.scanning = 1;
                g_sys.manual_rescan = 1;
                wifi_mgr_scan_async();
                bu_toast_show(bu_tr("正在重新扫描 Wi-Fi...", "Rescanning Wi-Fi..."), BU_TOAST_INFO, 1200);
            } else if (ev->btn == BP_BTN_X && cnt > 0 && g_sys.ap_sel < cnt) {
                const BtWifiAp *ap = &g_sys.wifi_snap.aps[g_sys.ap_sel];
                if (ap->saved) {
                    wifi_mgr_forget_async(ap->saved_id, ap->ssid);
                } else {
                    bu_toast_show(bu_tr("此网络未保存密码", "Network not saved"), BU_TOAST_INFO, 1200);
                }
            } else if (ev->btn == BP_BTN_A && cnt > 0 && g_sys.ap_sel < cnt) {
                const BtWifiAp *ap = &g_sys.wifi_snap.aps[g_sys.ap_sel];
                snprintf(g_sys.pending_ssid, sizeof(g_sys.pending_ssid), "%s", ap->ssid);
                g_sys.pending_saved_id = ap->saved ? ap->saved_id : -1;
                g_sys.pending_sec = ap->sec;
                g_sys.pending_pmf_req = ap->pmf_required;

                if (ap->sec == BT_WIFI_SEC_WPA3_ONLY) {
                    g_sys.ap_picker_open = 0;
                    wifi_open_err_modal(BT_WIFI_ERR_UNSUPPORTED_WPA3, ap->ssid);
                } else if (ap->pmf_required && ap->sec != BT_WIFI_SEC_OPEN) {
                    g_sys.ap_picker_open = 0;
                    wifi_open_err_modal(BT_WIFI_ERR_PMF_REQUIRED, ap->ssid);
                } else if (ap->sec == BT_WIFI_SEC_EAP) {
                    g_sys.ap_picker_open = 0;
                    wifi_open_err_modal(BT_WIFI_ERR_UNSUPPORTED_EAP, ap->ssid);
                } else if (ap->saved || ap->sec == BT_WIFI_SEC_OPEN) {
                    g_sys.ap_picker_open = 0;
                    wifi_mgr_connect_async(ap->ssid, "",
                                           ap->saved ? ap->saved_id : -1,
                                           ap->sec, ap->pmf_required);
                } else {
                    g_sys.ap_picker_open = 0;
                    char title[112];
                    snprintf(title, sizeof(title), "%s: %s",
                             bu_tr("输入 Wi-Fi 密码", "Wi-Fi Password"), ap->ssid);
                    bu_kbd_init(&g_sys.kbd, title, "", 64, 0);
                }
            }
        }
        return 1;
    }

    SysRow rows[16];
    int n = build_sub_rows(g_sys.sub_tab, rows, 16);
    if (ev->kind == BP_EV_PRESS || ev->kind == BP_EV_DIR_PRESS) power_ctrl_led_notify_key(bp_now_ms());
    if (n > 0 && g_sys.row_sel[g_sys.sub_tab] >= n) g_sys.row_sel[g_sys.sub_tab] = n - 1;

    if (g_sys.sub_open) {
        const SysRow *target = NULL;
        for (int i = 0; i < n; i++) {
            if (rows[i].id == g_sys.sub_row_id) { target = &rows[i]; break; }
        }
        if (!target || !target->is_choice || target->choice_count <= 1) {
            g_sys.sub_open = 0;
            return 1;
        }
        int cn = target->choice_count;
        if (ev->kind == BP_EV_DIR_PRESS) {
            if (ev->btn == BP_BTN_UP || ev->btn == BP_BTN_LEFT) {
                g_sys.sub_sel = (g_sys.sub_sel - 1 + cn) % cn;
                pop_sync_scroll(cn);
            } else if (ev->btn == BP_BTN_DOWN || ev->btn == BP_BTN_RIGHT) {
                g_sys.sub_sel = (g_sys.sub_sel + 1) % cn;
                pop_sync_scroll(cn);
            }
        } else if (ev->kind == BP_EV_PRESS) {
            if (ev->btn == BP_BTN_L2) {
                g_sys.sub_sel = (g_sys.sub_sel - 1 + cn) % cn;
                pop_sync_scroll(cn);
            } else if (ev->btn == BP_BTN_R2) {
                g_sys.sub_sel = (g_sys.sub_sel + 1) % cn;
                pop_sync_scroll(cn);
            } else if (ev->btn == BP_BTN_B || ev->btn == BP_BTN_MENU) {
                g_sys.sub_open = 0;
            } else if (ev->btn == BP_BTN_A) {
                apply_row_choice(target->id, g_sys.sub_sel);
                g_sys.sub_open = 0;
            }
        }
        return 1;
    }

    const int vis_rows = sys_vis_rows();

    if (ev->kind == BP_EV_DIR_PRESS && n > 0) {
        int sel = g_sys.row_sel[g_sys.sub_tab];
        if (ev->btn == BP_BTN_UP) {
            g_sys.row_sel[g_sys.sub_tab] = (sel - 1 + n) % n;
            ensure_row_visible(g_sys.sub_tab, n, vis_rows);
            return 1;
        }
        if (ev->btn == BP_BTN_DOWN) {
            g_sys.row_sel[g_sys.sub_tab] = (sel + 1) % n;
            ensure_row_visible(g_sys.sub_tab, n, vis_rows);
            return 1;
        }
        if ((ev->btn == BP_BTN_LEFT || ev->btn == BP_BTN_RIGHT) && rows[sel].is_choice) {
            int cn = rows[sel].choice_count;
            int delta = (ev->btn == BP_BTN_RIGHT) ? 1 : -1;
            int nidx = (rows[sel].choice_idx + delta + cn) % cn;
            apply_row_choice(rows[sel].id, nidx);
            return 1;
        }
    } else if (ev->kind == BP_EV_PRESS) {
        if ((ev->btn == BP_BTN_L2 || ev->btn == BP_BTN_R2) && n > 0) {
            int sel = g_sys.row_sel[g_sys.sub_tab];
            if (rows[sel].is_choice) {
                int cn = rows[sel].choice_count;
                int delta = (ev->btn == BP_BTN_R2) ? 1 : -1;
                int nidx = (rows[sel].choice_idx + delta + cn) % cn;
                apply_row_choice(rows[sel].id, nidx);
            }
            return 1;
        }
        if (ev->btn == BP_BTN_B) {
            return 0; /* Hand back to settings_ui main to exit cleanly */
        }
        if (ev->btn == BP_BTN_A && n > 0) {
            int sel = g_sys.row_sel[g_sys.sub_tab];
            const SysRow *r = &rows[sel];
            if (r->is_choice && r->choice_count > 1) {
                g_sys.sub_open = 1;
                g_sys.sub_row_id = r->id;
                g_sys.sub_cur = r->choice_idx;
                g_sys.sub_sel = r->choice_idx;
                g_sys.sub_scroll = 0;
                pop_sync_scroll(r->choice_count);
                g_sys.sub_open_ms = bp_now_ms();
                return 1;
            }
            if (r->id == ROW_WIFI_SCAN) {
                g_sys.ap_picker_open = 1;
                g_sys.ap_sel = 0;
                wifi_mgr_scan_async();
                return 1;
            } else if (r->id == ROW_REBOOT) {
                g_sys.modal_action = 2;
                bu_modal_open(&g_sys.modal, BU_MODAL_CONFIRM,
                              bu_tr("确认重启掌机？", "Reboot Device?"),
                              bu_tr("重启前将安全停止音频播放与后台服务。",
                                    "BrickToDAP will stop audio/services cleanly before rebooting."),
                              bu_tr("重启", "Reboot"), bu_tr("取消", "Cancel"));
            } else if (r->id == ROW_POWEROFF) {
                g_sys.modal_action = 3;
                bu_modal_open_poweroff(&g_sys.modal);
            }
            return 1;
        }
    }
    return 0;
}

static int pg_update(uint32_t now_ms) {
    int dirty = 0;
    wifi_mgr_get_snapshot(&g_sys.wifi_snap);
    if (g_sys.wifi_snap.event_seq != g_sys.last_wifi_event_seq) {
        wifi_consume_events();
        dirty = 1;
    }
    if (g_sys.wifi_snap.state_seq != g_sys.last_wifi_state_seq) {
        g_sys.last_wifi_state_seq = g_sys.wifi_snap.state_seq;
        dirty = 1;
    }
    if ((g_sys.wifi_snap.scanning || wifi_phase_is_busy(g_sys.wifi_snap.phase)) &&
        now_ms >= g_sys.next_anim_ms) {
        g_sys.next_anim_ms = now_ms + 250u;
        dirty = 1;
    }
    if (g_sys.sub_tab == SYS_SUB_KEYS) power_ctrl_led_tick(now_ms, NULL);
    if (g_sys.sub_tab == SYS_SUB_NET && now_ms >= g_sys.next_poll_ms) {
        g_sys.next_poll_ms = now_ms + 3000u;
        int prev_mtp = g_sys.mtp_active;
        g_sys.mtp_active = (access("/tmp/vibe.usb", F_OK) == 0);
        if (prev_mtp != g_sys.mtp_active) dirty = 1;
    }
    return dirty;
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

static void pg_render(uint32_t now_ms) {
    const BuTheme *th = bu_theme_get_active();
    int ly = SU_CONTENT_Y + 48;
    int lh = SU_CONTENT_H - 48;

    if (g_sys.sub_tab == SYS_SUB_NET) {
        int hy = ly, hh = 96;
        bu_fill_round_rect(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
        bu_draw_round_outline(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius, 1, th->colors[BU_COL_CARD_BORDER]);
        char l1[192], l2[192];
        const BtWifiStatus *ws = &g_sys.wifi_snap.status;
        if (wifi_phase_is_busy(g_sys.wifi_snap.phase)) {
            snprintf(l1, sizeof(l1), "%s: %s...",
                     bu_tr("Wi-Fi 状态", "Wi-Fi Status"),
                     wifi_phase_label(g_sys.wifi_snap.phase));
        } else if (ws->connected) {
            if (ws->rssi < 0) {
                snprintf(l1, sizeof(l1), "%s: %s  |  IP: %s  |  %ddBm",
                         bu_tr("Wi-Fi 已连接", "Wi-Fi Connected"),
                         ws->ssid[0] ? ws->ssid : "--",
                         ws->ip[0] ? ws->ip : "--",
                         ws->rssi);
            } else {
                snprintf(l1, sizeof(l1), "%s: %s  |  IP: %s",
                         bu_tr("Wi-Fi 已连接", "Wi-Fi Connected"),
                         ws->ssid[0] ? ws->ssid : "--",
                         ws->ip[0] ? ws->ip : "--");
            }
        } else {
            snprintf(l1, sizeof(l1), "%s: %s",
                     bu_tr("Wi-Fi 状态", "Wi-Fi Status"),
                     ws->enabled ? bu_tr("已开启 (未连接)", "ON (Disconnected)")
                                 : bu_tr("已关闭", "OFF"));
        }
        snprintf(l2, sizeof(l2), "%s: %s",
                 bu_tr("USB 音乐 MTP 挂载 (/mnt/SDCARD/Music)", "USB Music MTP Mount (/mnt/SDCARD/Music)"),
                 g_sys.mtp_active ? bu_tr("已开启", "ACTIVE") : bu_tr("关闭", "OFF"));
        bu_draw_text(BU_FONT_S, l1, SU_CONTENT_X + 18, hy + 16, SU_CONTENT_W - 36, BU_ALIGN_LEFT,
                     ws->connected ? th->colors[BU_COL_OK]
                                   : (wifi_phase_is_busy(g_sys.wifi_snap.phase) ? th->colors[BU_COL_ACCENT]
                                                                                : th->colors[BU_COL_TEXT]));
        bu_draw_text(BU_FONT_XS, l2, SU_CONTENT_X + 18, hy + 56, SU_CONTENT_W - 36, BU_ALIGN_LEFT,
                     g_sys.mtp_active ? th->colors[BU_COL_ACCENT] : th->colors[BU_COL_TEXT_SUB]);
        ly = hy + hh + 12;
        lh = SU_CONTENT_H - (ly - SU_CONTENT_Y);
    } else if (g_sys.sub_tab == SYS_SUB_POWER) {
        int hy = ly, hh = 86;
        bu_fill_round_rect(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
        bu_draw_round_outline(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius, 1, th->colors[BU_COL_CARD_BORDER]);
        bu_draw_text(BU_FONT_S, bu_tr("休眠与电源", "Sleep & Power"),
                     SU_CONTENT_X + 18, hy + 14, SU_CONTENT_W - 36, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT]);
        bu_draw_text(BU_FONT_XS, bu_tr("重启和关机前会先停止音频与后台服务。",
                                       "Reboot and power off stop audio and services first."),
                     SU_CONTENT_X + 18, hy + 48, SU_CONTENT_W - 36, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);        ly = hy + hh + 12;
        lh = SU_CONTENT_H - (ly - SU_CONTENT_Y);
    }

    bu_fill_round_rect(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, 1, th->colors[BU_COL_CARD_BORDER]);

    SysRow rows[16];
    int n = build_sub_rows(g_sys.sub_tab, rows, 16);
    int vis = sys_vis_rows();
    int first = g_sys.row_scroll[g_sys.sub_tab];
    if (first > n - vis) first = (n > vis) ? (n - vis) : 0;
    if (first < 0) first = 0;

    int row_h = (lh - 24 - (vis - 1) * 8) / vis;
    if (row_h > 68) row_h = 68;
    int sel = g_sys.row_sel[g_sys.sub_tab];
    if (sel >= n) sel = (n > 0) ? (n - 1) : 0;

    for (int k = 0; k < vis; k++) {
        int i = first + k;
        if (i >= n) break;
        int ry = ly + 12 + k * (row_h + 8);
        int rx = SU_CONTENT_X + 14;
        int rw = SU_CONTENT_W - (n > vis ? 40 : 28);
        int is_sel = (i == sel);

        bu_fill_round_rect(rx, ry, rw, row_h, 10,
                           is_sel ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
        if (is_sel) {
            bu_draw_round_outline(rx, ry, rw, row_h, 10, 2, th->colors[BU_COL_FOCUS_RING]);
        }
        int vw = rows[i].is_choice ? 290 : 300;
        if (vw > rw / 2) vw = rw / 2;
        /* A long value may use whatever its label leaves free. */
        char shown[128];
        snprintf(shown, sizeof(shown), "< %s >", rows[i].value);
        int need = bu_text_width(BU_FONT_S, rows[i].is_choice ? shown : rows[i].value) + 4;
        int room = rw - 36 - bu_text_width(BU_FONT_M, rows[i].label) - 16;
        if (need > vw && room > vw) vw = need < room ? need : room;
        bu_draw_text_vcenter(BU_FONT_M, rows[i].label, rx + 18, ry, row_h, rw - vw - 36,
                             BU_ALIGN_LEFT,
                             is_sel ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]);
        if (rows[i].is_choice) {
            char disp[128];
            snprintf(disp, sizeof(disp), "< %s >", rows[i].value);
            bu_draw_text_vcenter(BU_FONT_S, disp, rx + rw - vw - 14, ry, row_h, vw,
                                 BU_ALIGN_RIGHT,
                                 is_sel ? th->colors[BU_COL_ACCENT] : th->colors[BU_COL_ACCENT_2]);
        } else {
            bu_draw_text_vcenter(BU_FONT_S, rows[i].value, rx + rw - vw - 14, ry, row_h, vw,
                                 BU_ALIGN_RIGHT, th->colors[BU_COL_ACCENT]);
        }
    }
    draw_scrollbar(SU_CONTENT_X + SU_CONTENT_W - 18, ly + 12, lh - 24, first, vis, n);

    if (g_sys.sub_open) {
        const SysRow *target = NULL;
        for (int i = 0; i < n; i++) {
            if (rows[i].id == g_sys.sub_row_id) { target = &rows[i]; break; }
        }
        if (target && target->is_choice && target->choice_count > 1) {
            const BuPopupStyle *ps = &th->popup;
            BuAnimEval sev;
            bu_anim_eval(&ps->open_anim, now_ms - g_sys.sub_open_ms, th->reduced_motion, &sev);

            bu_draw_modal_backdrop(sev.alpha_mul);

            int cn = target->choice_count;
            int pv = cn < SYS_POP_VIS ? cn : SYS_POP_VIS;
            int srow_h = 50;
            int mw = 540;
            for (int c = 0; c < cn; c++) {
                int w = bu_text_width(BU_FONT_S, choice_label_for_row(target->id, c)) + 140;
                if (w > mw) mw = w;
            }
            if (mw > BU_SCREEN_W - 64) mw = BU_SCREEN_W - 64;
            int mh = 78 + pv * (srow_h + 6) + 40;
            int mx = (BU_SCREEN_W - mw) / 2;
            int my = (BU_SCREEN_H - mh) / 2;
            int ax, ay, aw, ah;
            bu_anim_apply_rect(&sev, mx, my, mw, mh, &ax, &ay, &aw, &ah);

            BuColor pbg = th->colors[BU_COL_MODAL_BG];
            pbg.a = (uint8_t)((float)pbg.a * sev.alpha_mul);
            bu_fill_round_rect(ax, ay, aw, ah, ps->panel_radius, pbg);
            bu_draw_round_outline(ax, ay, aw, ah, ps->panel_radius, 2, th->colors[BU_COL_FOCUS_RING]);
            bu_draw_text(BU_FONT_M, target->label, ax + 22, ay + 18, aw - 44,
                         BU_ALIGN_LEFT, th->colors[BU_COL_TEXT]);

            for (int k = 0; k < pv; k++) {
                int c = g_sys.sub_scroll + k;
                if (c >= cn) break;
                int cy = ay + 66 + k * (srow_h + 6);
                int foc = (c == g_sys.sub_sel);
                int act = (c == target->choice_idx);
                bu_fill_round_rect(ax + 20, cy, aw - 40, srow_h, 9,
                                   foc ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
                if (foc) bu_draw_round_outline(ax + 20, cy, aw - 40, srow_h, 9, 2, th->colors[BU_COL_FOCUS_RING]);
                bu_draw_text_vcenter(BU_FONT_S, choice_label_for_row(target->id, c),
                                     ax + 34, cy, srow_h, aw - 130, BU_ALIGN_LEFT,
                                     foc ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]);
                if (act) {
                    bu_draw_text_vcenter(BU_FONT_XS, bu_tr("[当前]", "[ON]"), ax + aw - 96, cy, srow_h, 62,
                                         BU_ALIGN_RIGHT, th->colors[BU_COL_ACCENT]);
                }
            }
            bu_draw_text(BU_FONT_XS, bu_tr("A: 确认   B: 取消", "A: Confirm   B: Cancel"),
                         ax + 20, ay + ah - 28, aw - 40, BU_ALIGN_CENTER, th->colors[BU_COL_TEXT_MUTED]);
        }
    }

    if (g_sys.ap_picker_open) {
        bu_draw_modal_backdrop(1.0f);
        int px = 120, py = 84, pw = 784, ph = 600;
        bu_fill_round_rect(px, py, pw, ph, th->popup.panel_radius, th->colors[BU_COL_MODAL_BG]);
        bu_draw_round_outline(px, py, pw, ph, th->popup.panel_radius, 2, th->colors[BU_COL_FOCUS_RING]);

        int dots = (int)((now_ms / 250u) % 4u);
        const char *dot_str = (dots == 0) ? "" : (dots == 1) ? "." : (dots == 2) ? ".." : "...";
        char hdr[96];
        if (g_sys.wifi_snap.scanning) {
            snprintf(hdr, sizeof(hdr), "%s%s", bu_tr("正在扫描 2.4GHz Wi-Fi", "Scanning 2.4GHz Wi-Fi"), dot_str);
        } else {
            snprintf(hdr, sizeof(hdr), "%s (%d)", bu_tr("选择 Wi-Fi 网络", "Select Wi-Fi Network"),
                     g_sys.wifi_snap.ap_count);
        }
        bu_draw_text(BU_FONT_L, hdr, px + 24, py + 18, pw - 48, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT]);

        int cnt = g_sys.wifi_snap.ap_count;
        if (cnt == 0) {
            const char *empty_msg = g_sys.wifi_snap.scanning
                ? bu_tr("正在搜索附近 2.4GHz 热点...", "Searching for 2.4GHz access points...")
                : bu_tr("暂未发现 2.4GHz Wi-Fi，按 Y 重新扫描", "No 2.4GHz Wi-Fi found. Press Y to rescan.");
            bu_draw_text_vcenter(BU_FONT_M, empty_msg, px + 32, py + 180, 180, pw - 64,
                                 BU_ALIGN_CENTER, th->colors[BU_COL_TEXT_SUB]);
        } else {
            int pv = 8;
            int first_ap = (g_sys.ap_sel >= pv) ? (g_sys.ap_sel - pv + 1) : 0;
            for (int i = first_ap; i < cnt && (i - first_ap) < pv; i++) {
                const BtWifiAp *ap = &g_sys.wifi_snap.aps[i];
                int ay = py + 72 + (i - first_ap) * 58;
                int foc = (i == g_sys.ap_sel);
                int bad = (ap->sec == BT_WIFI_SEC_WPA3_ONLY || ap->sec == BT_WIFI_SEC_EAP ||
                           (ap->pmf_required && ap->sec != BT_WIFI_SEC_OPEN));
                bu_fill_round_rect(px + 20, ay, pw - 40, 50, 9,
                                   foc ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
                if (foc) bu_draw_round_outline(px + 20, ay, pw - 40, 50, 9, 2, th->colors[BU_COL_FOCUS_RING]);

                char tag[96];
                BuColor tag_col = bad ? th->colors[BU_COL_WARN] : th->colors[BU_COL_ACCENT_2];
                if (ap->connected) {
                    snprintf(tag, sizeof(tag), "%s  %ddBm", bu_tr("[已连接]", "[Connected]"), ap->rssi);
                    tag_col = th->colors[BU_COL_OK];
                } else if (ap->saved) {
                    snprintf(tag, sizeof(tag), "%s  %ddBm", bu_tr("[已保存]", "[Saved]"), ap->rssi);
                    tag_col = th->colors[BU_COL_ACCENT];
                } else {
                    snprintf(tag, sizeof(tag), "%s  %ddBm", wifi_sec_badge(ap), ap->rssi);
                }

                bu_draw_text_vcenter(BU_FONT_S, ap->ssid, px + 34, ay, 50, pw - 290,
                                     BU_ALIGN_LEFT, bad ? th->colors[BU_COL_TEXT_SUB] : th->colors[BU_COL_TEXT]);
                bu_draw_text_vcenter(BU_FONT_XS, tag, px + pw - 260, ay, 50, 224,
                                     BU_ALIGN_RIGHT, tag_col);
            }
        }
        bu_draw_text(BU_FONT_XS,
                     bu_tr("A: 连接   Y: 刷新扫描   X: 忘记密码   B: 返回",
                           "A: Connect   Y: Rescan   X: Forget   B: Back"),
                     px + 20, py + ph - 32, pw - 40, BU_ALIGN_CENTER, th->colors[BU_COL_TEXT_MUTED]);
    }

    if (wifi_phase_is_busy(g_sys.wifi_snap.phase)) {
        bu_draw_modal_backdrop(1.0f);
        int mw = 600, mh = 248;
        int mx = (BU_SCREEN_W - mw) / 2;
        int my = (BU_SCREEN_H - mh) / 2;
        bu_fill_round_rect(mx, my, mw, mh, th->popup.panel_radius, th->colors[BU_COL_MODAL_BG]);
        bu_draw_round_outline(mx, my, mw, mh, th->popup.panel_radius, 2, th->colors[BU_COL_ACCENT]);

        BtWifiPhase ph = g_sys.wifi_snap.phase;
        int dots = (int)((now_ms / 250u) % 4u);
        const char *dot_str = (dots == 0) ? "" : (dots == 1) ? "." : (dots == 2) ? ".." : "...";

        char title[112];
        if (ph == BT_WIFI_ENABLING)       snprintf(title, sizeof(title), "%s%s", bu_tr("正在开启 Wi-Fi", "Enabling Wi-Fi"), dot_str);
        else if (ph == BT_WIFI_DISABLING) snprintf(title, sizeof(title), "%s%s", bu_tr("正在关闭 Wi-Fi", "Disabling Wi-Fi"), dot_str);
        else                              snprintf(title, sizeof(title), "%s: %s", bu_tr("正在连接", "Connecting"),
                                                   g_sys.wifi_snap.target_ssid[0] ? g_sys.wifi_snap.target_ssid : "Wi-Fi");
        bu_draw_text(BU_FONT_L, title, mx + 28, my + 24, mw - 56, BU_ALIGN_CENTER, th->colors[BU_COL_TEXT]);

        if (ph == BT_WIFI_CONNECTING || ph == BT_WIFI_AUTHENTICATING || ph == BT_WIFI_OBTAINING_IP) {
            int step = (ph == BT_WIFI_CONNECTING) ? 0 : (ph == BT_WIFI_AUTHENTICATING) ? 1 : 2;
            const char *st_lbl[3] = {
                bu_tr("1 关联", "1 Link"),
                bu_tr("2 认证", "2 Auth"),
                bu_tr("3 获取IP", "3 DHCP")
            };
            int pw_pill = 150, pg = 18;
            int sx = mx + (mw - (3 * pw_pill + 2 * pg)) / 2;
            int sy = my + 90;
            for (int i = 0; i < 3; i++) {
                BuColor bg = (i < step)  ? th->colors[BU_COL_OK]
                           : (i == step) ? th->colors[BU_COL_ACCENT]
                                         : th->colors[BU_COL_CARD];
                BuColor fg = (i <= step) ? th->colors[BU_COL_BG] : th->colors[BU_COL_TEXT_MUTED];
                bu_draw_pill(sx + i * (pw_pill + pg), sy, pw_pill, 40, bg, bg, BU_FONT_S, st_lbl[i], fg);
            }
            char sub[96];
            snprintf(sub, sizeof(sub), "%s%s", wifi_phase_label(ph), dot_str);
            bu_draw_text(BU_FONT_S, sub, mx + 28, my + 148, mw - 56, BU_ALIGN_CENTER, th->colors[BU_COL_TEXT_SUB]);
            bu_draw_text(BU_FONT_XS, bu_tr("B: 取消连接", "B: Cancel"),
                         mx + 28, my + mh - 34, mw - 56, BU_ALIGN_CENTER, th->colors[BU_COL_TEXT_MUTED]);
        } else {
            char sub[96];
            snprintf(sub, sizeof(sub), "%s%s", bu_tr("请稍候", "Please wait"), dot_str);
            bu_draw_text(BU_FONT_M, sub, mx + 28, my + 118, mw - 56, BU_ALIGN_CENTER, th->colors[BU_COL_TEXT_SUB]);
        }
    }

    if (g_sys.kbd.open)   bu_kbd_render(&g_sys.kbd);
    if (g_sys.modal.open) bu_modal_render(&g_sys.modal, now_ms);
}

static int pg_get_hints(BuHintItem *out, int max_n) {
    if (!out || max_n < 4) return 0;
    out[0].key_label = "L1/R1";
    out[0].action_label = bu_tr("切换模块", "Page");
    out[1].key_label = "SELECT";
    out[1].action_label = bu_tr("子视图", "Subtab");
    out[2].key_label = "L2/R2 · A";
    out[2].action_label = bu_tr("快切/选择", "Step/Pick");
    out[3].key_label = "B";
    out[3].action_label = bu_tr("返回桌面", "Desktop");
    return 4;
}

static void pg_set_view(int view) {
    g_sys.sub_tab = (view == SYS_VIEW_KEYS) ? SYS_SUB_KEYS : (view == SYS_VIEW_SLEEP) ? SYS_SUB_POWER
                  : (view == SYS_VIEW_WIFI) ? SYS_SUB_NET : SYS_SUB_DISP;
    g_sys.sub_open = 0;
    power_ctrl_led_preview(g_sys.sub_tab == SYS_SUB_KEYS);
    if (g_sys.sub_tab == SYS_SUB_NET) {
        wifi_mgr_refresh_async();
        g_sys.mtp_active = (access("/tmp/vibe.usb", F_OK) == 0);
    }
}

static const SuPage k_system_page = {
    .id = SU_PAGE_SYSTEM,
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

const SuPage *su_page_system(void) {
    return &k_system_page;
}
