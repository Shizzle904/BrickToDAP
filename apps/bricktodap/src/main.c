#define _GNU_SOURCE

#include "app_registry.h"
#include "home_cards.h"
#include "home_view.h"
#include "brick_ipc.h"
#include "brick_platform.h"
#include "brick_ui.h"
#include "bu_dim.h"

#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int run_mtp_namespace(const char *music_dir) {
    if (!music_dir || !music_dir[0]) return 1;
    mkdir(music_dir, 0755);
    if (unshare(CLONE_NEWNS) != 0) return 1;
    (void)mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL);
    if (mount(music_dir, "/mnt/UDISK", NULL, MS_BIND, NULL) != 0) return 1;
    execl("/usr/sbin/MtpDaemon", "MtpDaemon", "-D", (char *)NULL);
    return 1;
}

static int osd_ready_for_toast(void) {
    return (access("/tmp/brick_osd.pid", F_OK) == 0 ||
            access("/mnt/SDCARD/System/bricktodap/use_stock_osd", F_OK) == 0);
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
    snprintf(out, n, "./scripts/usbmusic.sh");
}

static int start_usbmusic_async(const char *arg, pid_t *out_pid) {
    char sp[256];
    find_usbmusic_script(sp, sizeof(sp));
    if (access(sp, F_OK) != 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        execl("/bin/sh", "sh", sp, arg, (char *)NULL);
        _exit(127);
    }
    if (pid < 0) return -1;
    if (out_pid) *out_pid = pid;
    return 0;
}

static void wait_usbmusic_pid(pid_t *mtp_pid, int *mtp_active) {
    if (!mtp_pid || *mtp_pid <= 0) return;
    int st = 0;
    while (waitpid(*mtp_pid, &st, 0) < 0 && errno == EINTR) {}
    *mtp_pid = -1;
    if (mtp_active) *mtp_active = (access("/tmp/vibe.usb", F_OK) == 0);
}

static int app_registry_rescan_if_changed(BtAppEntry *apps, int max_n, int *app_count, time_t *last_mtime) {
    struct stat st;
    if (stat("/mnt/SDCARD/Apps", &st) != 0) {
        if (*app_count > 0) return 0;
        *app_count = app_registry_scan(apps, max_n);
        return 1;
    }
    if (*app_count > 0 && st.st_mtime == *last_mtime) return 0;
    *last_mtime = st.st_mtime;
    *app_count = app_registry_scan(apps, max_n);
    return 1;
}

static void read_egauge_tte_str(const BpSysStatus *sys, char *out, size_t n) {
    if (!sys) { out[0] = '\0'; return; }
    if (sys->charging) {
        snprintf(out, n, "%s %d%%", bu_tr("充电中", "Charging"), sys->bat_pct);
        return;
    }
    FILE *f = fopen("/sys/devices/platform/soc/7081400.s_twi/i2c-6/6-0034/"
                    "axp2202-bat-power-supply.0/power_supply/axp2202-battery/time_to_empty_now",
                    "r");
    long val = -1;
    if (f) {
        if (fscanf(f, "%ld", &val) != 1) val = -1;
        fclose(f);
    }
    if (val > 0) {
        long mins = (val > 2000) ? (val / 60L) : val;
        snprintf(out, n, "%s %ldh%02ldm", bu_tr("预计续航", "Est"), mins / 60L, mins % 60L);
    } else {
        snprintf(out, n, "%s", bu_tr("纯音 Hi-Fi 桌面", "Pure Hi-Fi DAP"));
    }
}

static void cycle_skin(void) {
    BuSkinMeta skins[BU_MAX_SKINS];
    int sc = bu_theme_list_skins(skins, BU_MAX_SKINS);
    if (sc <= 1) return;
    const char *cur_id = bu_theme_get_active()->meta.id;
    int idx = 0;
    for (int i = 0; i < sc; i++) {
        if (strcmp(skins[i].id, cur_id) == 0) { idx = (i + 1) % sc; break; }
    }
    if (bu_theme_set_active_skin(skins[idx].id) == 0) {
        (void)bu_font_reload(bu_theme_get_active());
        (void)bi_theme_bump_rev();
        char m[112];
        snprintf(m, sizeof(m), "%s%s", bu_tr("主题: ", "Theme: "), bu_skin_display_name(&skins[idx]));
        bu_toast_show(m, BU_TOAST_OK, 1400);
    }
}

static void cycle_palette(void) {
    BuPaletteMeta pals[BU_MAX_PALETTES];
    int pc = bu_palette_list(pals, BU_MAX_PALETTES);
    if (pc <= 1) return;
    const char *cur = bu_palette_active_id();
    int idx = 0;
    for (int i = 0; i < pc; i++) {
        if (cur && strcmp(pals[i].id, cur) == 0) { idx = (i + 1) % pc; break; }
    }
    if (bu_palette_set_active(pals[idx].id) == 0) {
        char m[112];
        snprintf(m, sizeof(m), "%s%s", bu_tr("配色: ", "Palette: "), bu_palette_display_name(&pals[idx]));
        bu_toast_show(m, BU_TOAST_OK, 1400);
    }
}

static void send_active_player(const char *cmd) {
    BiPlayerState ps;
    if (bi_player_get_active(&ps)) {
        (void)bi_player_send_cmd(ps.player, cmd);
    } else {
        bu_toast_show(bu_tr("没有正在播放的曲目", "Nothing playing"), BU_TOAST_INFO, 1200);
    }
}

/* Quick-key results the main loop must finish (they need its state) */
enum { QKR_NONE = 0, QKR_ROUTE, QKR_SCREEN_OFF, QKR_RESUME_PLAYER, QKR_QUICK_MENU, QKR_MTP_TOGGLE };

static const char *qk_short_label(BpQuickKeyAction a) {
    switch (a) {
    case BP_QK_BRIGHTNESS_CYCLE: return bu_tr("亮度", "Bright");
    case BP_QK_ROUTE_CYCLE:      return bu_tr("路由", "Route");
    case BP_QK_DIM_TOGGLE:       return bu_tr("暗屏", "Dim");
    case BP_QK_SKIN_CYCLE:       return bu_tr("主题", "Theme");
    case BP_QK_PALETTE_CYCLE:    return bu_tr("配色", "Palette");
    case BP_QK_PLAY_TOGGLE:      return bu_tr("播放/暂停", "Play");
    case BP_QK_NEXT_TRACK:       return bu_tr("下一曲", "Next");
    case BP_QK_PREV_TRACK:       return bu_tr("上一曲", "Prev");
    case BP_QK_SCREEN_OFF:       return bu_tr("熄屏", "Screen Off");
    case BP_QK_RESUME_PLAYER:    return bu_tr("回到播放", "Resume");
    case BP_QK_QUICK_MENU:       return bu_tr("快捷菜单", "Menu");
    case BP_QK_MTP_TOGGLE:       return bu_tr("USB 传歌", "USB Music");
    default:                     return NULL;
    }
}

static int trigger_quick_key(BpQuickKeyAction act) {
    if (act == BP_QK_SKIN_CYCLE) {
        cycle_skin();
    } else if (act == BP_QK_PALETTE_CYCLE) {
        cycle_palette();
    } else if (act == BP_QK_PLAY_TOGGLE) {
        send_active_player("toggle");
    } else if (act == BP_QK_NEXT_TRACK) {
        send_active_player("next");
    } else if (act == BP_QK_PREV_TRACK) {
        send_active_player("prev");
    } else if (act == BP_QK_SCREEN_OFF) {
        return QKR_SCREEN_OFF;
    } else if (act == BP_QK_RESUME_PLAYER) {
        return QKR_RESUME_PLAYER;
    } else if (act == BP_QK_QUICK_MENU) {
        return QKR_QUICK_MENU;
    } else if (act == BP_QK_MTP_TOGGLE) {
        return QKR_MTP_TOGGLE;
    } else if (act == BP_QK_DIM_TOGGLE) {
        bp_dim_set(!bp_dim_is_active(), 2, 165);
        bu_toast_show(bp_dim_is_active() ? bu_tr("夜间遮罩已开启", "Dim Mode ON")
                                         : bu_tr("夜间遮罩已关闭", "Dim Mode OFF"),
                      BU_TOAST_INFO, 1200);
    } else if (act == BP_QK_ROUTE_CYCLE) {
        BiAudioRouteState ar = {0};
        (void)bi_audio_route_read(&ar, NULL);
        BiUsbAudioState ust = {0};
        BiBtState bt = {0};
        int usb_avail = (bi_usbaudio_state_read(&ust, NULL) == 0 && ust.daemon_running &&
                         (ust.connected || ust.usbdsd_locked));
        int bt_avail = (bi_bt_state_read(&bt, NULL) == 0 && bt.daemon_running && bt.connected);

        int nxt_ov = 0;
        BiAudioRoute nxt_route = BI_ROUTE_BUILTIN;
        if (!ar.manual_override) {
            nxt_ov = 1;
            if (usb_avail)     nxt_route = BI_ROUTE_USB;
            else if (bt_avail) nxt_route = BI_ROUTE_BT;
            else               nxt_route = BI_ROUTE_BUILTIN;
        } else if (ar.manual_route == BI_ROUTE_USB) {
            nxt_ov = 1;
            nxt_route = bt_avail ? BI_ROUTE_BT : BI_ROUTE_BUILTIN;
        } else if (ar.manual_route == BI_ROUTE_BT) {
            nxt_ov = 1;
            nxt_route = BI_ROUTE_BUILTIN;
        } else {
            nxt_ov = 0;
            nxt_route = BI_ROUTE_BUILTIN;
        }

        if (bi_common_route_set(nxt_ov, nxt_route) == 0) {
            if (!nxt_ov) {
                BiAudioRoute auto_r = usb_avail ? BI_ROUTE_USB
                                    : (bt_avail ? BI_ROUTE_BT : BI_ROUTE_BUILTIN);
                const char *al = (auto_r == BI_ROUTE_USB) ? "USB DAC"
                               : ((auto_r == BI_ROUTE_BT) ? bu_tr("蓝牙", "BT")
                                                          : bu_tr("内置", "Built-in"));
                char m[96];
                snprintf(m, sizeof(m), "%s (%s)", bu_tr("音频路由: 自动", "Route: Auto"), al);
                bu_toast_show(m, BU_TOAST_INFO, 1400);
            } else if (nxt_route == BI_ROUTE_USB) {
                bu_toast_show(bu_tr("音频路由: USB DAC", "Route: USB DAC"), BU_TOAST_INFO, 1400);
            } else if (nxt_route == BI_ROUTE_BT) {
                bu_toast_show(bu_tr("音频路由: 蓝牙音频", "Route: Bluetooth"), BU_TOAST_INFO, 1400);
            } else {
                bu_toast_show(bu_tr("音频路由: 内置声卡", "Route: Built-in"), BU_TOAST_INFO, 1400);
            }
        }
        return QKR_ROUTE;
    }
    return QKR_NONE;
}

enum {
    QACT_SETTINGS = 1,
    QACT_MTP,
    QACT_ALL_APPS,
    QACT_STOCK,
    QACT_POWEROFF,
    QACT_THEME,
    QACT_PALETTE,
    QACT_DIM,
    QACT_BRIGHT,
    QACT_SCREEN_OFF
};

/* Choice labels must outlive the menu */
static BuSkinMeta    g_qm_skins[BU_MAX_SKINS];
static BuPaletteMeta g_qm_pals[BU_MAX_PALETTES];
static const char   *g_qm_skin_names[BU_MAX_MENU_CHOICES];
static const char   *g_qm_pal_names[BU_MAX_MENU_CHOICES];
static int           g_qm_skin_n, g_qm_pal_n;

static void quick_menu_bright_value(BuMenu *menu) {
    char b[16];
    snprintf(b, sizeof(b), "%d / %d", bp_bl_level_index(bp_disp_get_brightness()) + 1, BP_BL_LEVELS);
    bu_menu_set_item_value(menu, QACT_BRIGHT, b);
}

/* Left: system & apps; right: look & display (wide popups show both columns) */
static void open_quick_menu(BuMenu *menu, int mtp_on) {
    bu_menu_init(menu, bu_tr("BrickToDAP 快捷菜单", "BrickToDAP Quick Menu"));
    bu_menu_add_item(menu, QACT_SETTINGS, 0, bu_tr("系统设置", "System Settings"), bu_tr("打开", "Open"));
    bu_menu_add_item(menu, QACT_ALL_APPS, 0, bu_tr("全部应用", "All Installed Apps"), bu_tr("打开", "Open"));
    bu_menu_add_item(menu, QACT_MTP,      0, bu_tr("USB 传歌", "USB Music MTP"), mtp_on ? "ON" : "OFF");
    bu_menu_add_item(menu, QACT_STOCK,    0, bu_tr("切回原厂桌面", "Stock MainUI"), bu_tr("临时", "Session"));
    bu_menu_add_item(menu, QACT_POWEROFF, 0, bu_tr("安全关机", "Power Off"), bu_tr("关机", "Shutdown"));

    const BuTheme *th = bu_theme_get_active();
    g_qm_skin_n = bu_theme_list_skins(g_qm_skins, BU_MAX_SKINS);
    if (g_qm_skin_n > BU_MAX_MENU_CHOICES) g_qm_skin_n = BU_MAX_MENU_CHOICES;
    int sk = 0;
    for (int i = 0; i < g_qm_skin_n; i++) {
        g_qm_skin_names[i] = bu_skin_display_name(&g_qm_skins[i]);
        if (th && strcmp(g_qm_skins[i].id, th->meta.id) == 0) sk = i;
    }
    if (g_qm_skin_n > 0) {
        bu_menu_add_choice(menu, QACT_THEME, 1, bu_tr("主题", "Theme"), g_qm_skin_names, g_qm_skin_n, sk);
    }
    g_qm_pal_n = bu_palette_list(g_qm_pals, BU_MAX_PALETTES);
    if (g_qm_pal_n > BU_MAX_MENU_CHOICES) g_qm_pal_n = BU_MAX_MENU_CHOICES;
    const char *cur_pal = bu_palette_active_id();
    int pi = 0;
    for (int i = 0; i < g_qm_pal_n; i++) {
        g_qm_pal_names[i] = bu_palette_display_name(&g_qm_pals[i]);
        if (cur_pal && strcmp(g_qm_pals[i].id, cur_pal) == 0) pi = i;
    }
    if (g_qm_pal_n > 0) {
        bu_menu_add_choice(menu, QACT_PALETTE, 1, bu_tr("全局配色", "Palette"), g_qm_pal_names, g_qm_pal_n, pi);
    }
    static const char *onoff[2];
    onoff[0] = bu_tr("关闭", "OFF");
    onoff[1] = bu_tr("开启", "ON");
    bu_menu_add_choice(menu, QACT_DIM, 1, bu_tr("暗屏模式", "Dim Mode"), onoff, 2, bp_dim_is_active() ? 1 : 0);
    bu_menu_add_item(menu, QACT_BRIGHT, 1, bu_tr("屏幕亮度 (A 切换)", "Brightness (A)"), "");
    quick_menu_bright_value(menu);
    bu_menu_add_item(menu, QACT_SCREEN_OFF, 1, bu_tr("熄屏 (音乐继续)", "Screen Off"), bu_tr("关屏", "Off"));
    menu->open = 1;
}

static void toggle_mtp_async(int *mtp_active, pid_t *mtp_pid, int *mtp_want_on) {
    if (*mtp_pid > 0) {
        bu_toast_show(bu_tr("USB 传歌切换中…", "USB MTP switching..."), BU_TOAST_INFO, 1200);
        return;
    }
    int want_on = !(*mtp_active);
    if (start_usbmusic_async(want_on ? "start" : "stop", mtp_pid) == 0) {
        if (mtp_want_on) *mtp_want_on = want_on;
        bu_toast_show(want_on ? bu_tr("正在开启 USB 传歌...", "Starting USB MTP...")
                              : bu_tr("正在关闭 USB 传歌...", "Stopping USB MTP..."),
                      BU_TOAST_INFO, 1500);
    } else {
        bu_toast_show(bu_tr("USB 传歌脚本不可用", "USB MTP script unavailable"), BU_TOAST_ERR, 1500);
    }
}

/* Apply the FN switch position (event or start-up sync) */
static void apply_fn_switch(int on, int announce) {
    BpInputConfig icfg;
    bp_input_get_config(&icfg);
    BpFnAction a = icfg.fn_action;
    bp_input_set_hold(bp_fn_action_holds(a) ? on : 0);
    if (!announce) return; /* Start-up: dim/blank/pause states already persist on their own */
    if (bp_fn_action_dims(a)) bp_dim_set(on ? 1 : 0, 2, 165);
    if (bp_fn_action_pauses(a)) (void)bi_fn_pause_apply(on);
    if (bp_fn_action_blanks(a)) {
        if (on) bu_screen_off();
        else if (bp_is_screen_off()) bp_screen_wake();
        return;
    }
    if (bp_is_screen_off()) return;
    const char *msg = NULL;
    if (a == BP_FN_BOTH)            msg = on ? bu_tr("暗屏 + 锁键已开启 (FN)", "Dim + Hold ON (FN)")
                                             : bu_tr("暗屏 + 锁键已关闭 (FN)", "Dim + Hold OFF (FN)");
    else if (a == BP_FN_SCREEN_OFF) msg = on ? bu_tr("暗屏模式已开启 (FN)", "Dim Mode ON (FN)")
                                             : bu_tr("暗屏模式已关闭 (FN)", "Dim Mode OFF (FN)");
    else if (a == BP_FN_HOLD)       msg = on ? bu_tr("已锁定按键 (FN ON)", "Hold Locked (FN ON)")
                                             : bu_tr("已解锁按键 (FN OFF)", "Hold Unlocked");
    else if (a == BP_FN_PAUSE)      msg = on ? bu_tr("已暂停播放 (FN)", "Paused (FN)")
                                             : bu_tr("FN 已关闭", "FN OFF");
    if (msg) bu_toast_show(msg, BU_TOAST_INFO, 1200);
}

/* All-apps sheet: two-column grid unless the theme uses a narrow side drawer */
static int all_apps_cols(void) {
    const BuTheme *th = bu_theme_get_active();
    return (th && (th->popup.placement == BU_POPUP_RIGHT_DRAWER ||
                   th->popup.placement == BU_POPUP_LEFT_DRAWER || th->popup.columns == 1)) ? 1 : 2;
}

static void write_stock_mode_flag(void) {
    (void)bi_write_file_atomic("/tmp/bricktodap_stock_mode", "1\n", 2);
}

/* "All apps" panel */
#define AA_X 140
#define AA_Y 72
#define AA_W 744
#define AA_H 624
#define AA_ROWS 8
#define AA_CELL_H 52

static int all_apps_first_row(int sel) {
    int row = sel / all_apps_cols();
    return (row >= AA_ROWS) ? (row - AA_ROWS + 1) : 0;
}

static SDL_Rect all_apps_cell(int i, int first_row) {
    int cols = all_apps_cols();
    int w = (AA_W - 40 - (cols - 1) * 12) / cols;
    SDL_Rect r = { AA_X + 20 + (i % cols) * (w + 12), AA_Y + 72 + (i / cols - first_row) * 60, w, AA_CELL_H };
    return r;
}

/* What the desktop shows right now, for the launch transition: the card grows out of whatever the
 * user pressed, and shrinks back to wherever that is once the desktop returns. */
static struct {
    const HvCard     *cards;
    const BtAppEntry *apps;
    const int        *app_count, *list_open, *list_sel;
    int               back;       /* an app just handed the screen back */
    char              back_id[64];
} g_desk;

/* Returns 0 when nothing on screen stands for this app */
static int desk_origin(const char *id, BiSplashFrom *out) {
    if (*g_desk.list_open) {
        int i = *g_desk.list_sel;
        if (i >= *g_desk.app_count || strcmp(g_desk.apps[i].id, id) != 0) return 0;
        SDL_Rect r = all_apps_cell(i, all_apps_first_row(i));
        *out = (BiSplashFrom){ r.x, r.y, r.w, r.h, 10, r.x + 8, r.y + 8, 36 };
        return 1;
    }
    for (int i = 0; i < HV_ITEM_COUNT; i++) {
        const HvCard *c = &g_desk.cards[i];
        int hit = (c->kind == HV_K_SETTINGS) ? strcmp(id, "SettingsUI") == 0
                : (c->kind != HV_K_MTP && c->kind != HV_K_ALL_APPS && strcmp(c->app_id, id) == 0);
        if (!hit) continue;
        home_view_card_frame(bp_now_ms(), i, out);
        return 1;
    }
    return 0;
}

static int desk_launch(const BtAppEntry *app, const char *arg1, const HvCard *look, int from_card) {
    char glyph[8];
    BiSplashFrom from;
    home_view_card_glyph(look, glyph);
    int has = from_card && desk_origin(app->id, &from);
    snprintf(g_desk.back_id, sizeof(g_desk.back_id), "%s", app->id);
    bi_powertuner_adapt_boost(1608000, 1500);
    bi_powertuner_adapt(0, 0, 0); /* the app being started speaks for itself */
    int rc = app_launch_handoff(app, arg1, has ? &from : NULL, glyph);
    g_desk.back = 1;
    return rc;
}

/* The list keeps its place across a launch, even if the scan afterwards moved the app */
static void desk_reselect(int *sel, int n) {
    int i = app_registry_find_by_id(g_desk.apps, n, g_desk.back_id);
    if (i >= 0) *sel = i;
    else if (*sel >= n) *sel = n > 0 ? n - 1 : 0;
}

static void desk_present(void) {
    if (g_desk.back) {
        BiSplashFrom to;
        g_desk.back = 0;
        bi_splash_arm_close(desk_origin(g_desk.back_id, &to) ? &to : NULL);
    }
    bu_gfx_present();
}

static int perform_launch_app(const BtAppEntry *app, int *dirty, BpLedConfig *led_cfg, uint32_t *last_led_ms) {
    HvCard look = { .kind = HV_K_APP };
    snprintf(look.title, sizeof(look.title), "%s", app->label);
    int rc = desk_launch(app, NULL, &look, 1);
    if (dirty) *dirty = 1;
    if (led_cfg) (void)bp_led_config_load(NULL, led_cfg);
    if (last_led_ms) *last_led_ms = 0;
    if (rc != 0) {
        char m[128];
        snprintf(m, sizeof(m), "%s exited (rc=%d)", app->label, rc);
        bu_toast_show(m, BU_TOAST_WARN, 1800);
    }
    return rc;
}

static int perform_launch_settings_ui(const char *page, int from_card, int *dirty,
                                      BpLedConfig *led_cfg, uint32_t *last_led_ms,
                                      int *mtp_active) {
    char sh_path[BI_MAX_PATH] = "";
    if (bi_settings_ui_launch_path(sh_path, sizeof(sh_path)) != 0 || !sh_path[0]) {
        bu_toast_show(bu_tr("未安装系统设置 (SettingsUI)", "SettingsUI not installed"),
                      BU_TOAST_ERR, 1600);
        return -1;
    }
    BtAppEntry sui;
    memset(&sui, 0, sizeof(sui));
    snprintf(sui.id, sizeof(sui.id), "SettingsUI");
    sui.splash = 1;
    snprintf(sui.label, sizeof(sui.label), "%s", bu_tr("系统设置", "System Settings"));
    snprintf(sui.launch_path, sizeof(sui.launch_path), "%s", sh_path);
    snprintf(sui.dir, sizeof(sui.dir), "%s", sh_path);
    char *slash = strrchr(sui.dir, '/');
    if (slash && slash > sui.dir) *slash = '\0';
    else snprintf(sui.dir, sizeof(sui.dir), "/mnt/SDCARD/Apps/SettingsUI");

    char arg[48];
    snprintf(arg, sizeof(arg), "--page=%s", (page && page[0]) ? page : "system");
    HvCard look = { .kind = HV_K_SETTINGS };
    int rc = desk_launch(&sui, arg, &look, from_card);
    if (dirty) *dirty = 1;
    if (led_cfg) (void)bp_led_config_load(NULL, led_cfg);
    if (last_led_ms) *last_led_ms = 0;
    if (mtp_active) *mtp_active = (access("/tmp/vibe.usb", F_OK) == 0);
    if (rc != 0) {
        char m[128];
        snprintf(m, sizeof(m), "%s exited (rc=%d)", sui.label, rc);
        bu_toast_show(m, BU_TOAST_WARN, 1800);
    }
    return rc;
}

/* Dim page: the shared static theme silhouette, with whatever the background player is doing */
static uint32_t g_dim_hint_until = 0;

static void dim_model(BuDimModel *m, uint32_t now, const BpSysStatus *sys,
                      const BiPlayerState *play, int has_player) {
    memset(m, 0, sizeof(*m));
    const BuTheme *th = bu_theme_get_active();
    m->layout = (int)th->layout.home_layout;
    m->accent = th->colors[BU_COL_ACCENT];
    int hh = 0, mm = 0;
    if (sscanf(sys->clock_str, "%d:%d", &hh, &mm) == 2) { m->hour = hh; m->minute = mm; }
    m->bat_pct = sys->bat_pct;
    m->charging = sys->charging;
    if (has_player) {
        m->title = play->title;
        m->artist = play->artist;
        m->elapsed = (double)play->position_ms / 1000.0;
        m->duration = (double)play->duration_ms / 1000.0;
        m->paused = (play->status == BI_PLAY_PAUSED);
    }
    if ((int32_t)(g_dim_hint_until - now) > 0)
        m->hint = bu_tr("SELECT / B 退出暗屏", "SELECT / B Exit");
}

int main(int argc, char **argv) {
    if (argc >= 3 && strcmp(argv[1], "--mtp-ns") == 0) {
        return run_mtp_namespace(argv[2]);
    }

    if (bp_init(BP_INIT_ALL_UI | BP_INIT_LED) != 0) return 1;
    bi_powertuner_adapt_boost(1608000, 1500);
    if (bu_gfx_init("BrickToDAP") != 0) {
        bp_shutdown();
        return 1;
    }

    (void)bi_shell_write_pid((int)getpid());
    (void)bp_led_claim_owner("bricktodap", 20);
    /* The switch may already be ON at boot / restart: no FN edge will arrive for it */
    apply_fn_switch(bp_input_fn_state(), 0);

    BtAppEntry apps[32];
    HvCard home_cards[HV_ITEM_COUNT];
    HcEditor card_ed = {0};
    hc_load();
    int app_count = 0;
    time_t apps_dir_mtime = 0;
    (void)app_registry_rescan_if_changed(apps, 32, &app_count, &apps_dir_mtime);
    hc_build(home_cards, apps, app_count);

    BpSysStatus sys_st;
    bp_poll_sys_status(&sys_st);
    char tte_str[48] = "";
    read_egauge_tte_str(&sys_st, tte_str, sizeof(tte_str));

    BiAudioRouteState route_st = {0};
    BiFileCache route_cache = {0};
    BiBtState bt_st = {0};
    BiFileCache bt_cache = {0};
    BiTailscaleState ts_st = {0};
    BiFileCache ts_cache = {0};
    BiPlayerState play_st = {0};
    int has_player = 0;
    BiAudioRouteState prev_route_st = {0};
    BiBtState prev_bt_st = {0};
    BiTailscaleState prev_ts_st = {0};
    BiPlayerState prev_play_st = {0};
    int prev_has_player = -1;
    int mtp_active = (access("/tmp/vibe.usb", F_OK) == 0);
    pid_t mtp_pid = -1;
    int mtp_want_on = 0;

    BuMenu quick_menu = {0};
    BuModal confirm_modal = {0};
    int modal_kind = 0; /* 1=poweroff, 2=stock */

    int all_apps_open = 0;
    int all_apps_sel = 0;
    g_desk.cards = home_cards;
    g_desk.apps = apps;
    g_desk.app_count = &app_count;
    g_desk.list_open = &all_apps_open;
    g_desk.list_sel = &all_apps_sel;

    int home_sel = 0; /* Card slot 0..5 (5 = All Apps); what each slot opens comes from home_cards */

    uint32_t last_sys_ms = bp_now_ms();
    uint32_t last_ipc_ms = 0;
    uint32_t last_led_ms = 0;
    uint32_t last_key_ms = 0;
    uint32_t last_anim_ms = 0;
    uint32_t last_scr_chk_ms = 0;
    BpLedConfig led_cfg;
    (void)bp_led_config_load(NULL, &led_cfg);
    BpLedConfig prev_led_cfg = led_cfg;
    time_t led_conf_mtime = 0;
    off_t  led_conf_size = -1;
    {
        struct stat lst;
        if (stat("/mnt/SDCARD/System/bricktodap/led.conf", &lst) == 0) {
            led_conf_mtime = lst.st_mtime;
            led_conf_size  = lst.st_size;
        }
    }
    int prev_wifi_up = sys_st.wifi_up;
    int pending_wifi_toast = 0; /* 1=connected, 2=disconnected */
    uint32_t pending_wifi_toast_ms = 0;
    int led_screen_off_zeroed = 0;
    int led_low_bat_off = 0;
    int scr_off_cached = bp_is_screen_off();
    int prev_toast_active = 0;
    int held_dir = -1;
    uint32_t next_repeat_ms = 0;
    uint32_t dim_drawn_sig = 0;
    int running = 1;
    int dirty = 1;

    while (running) {
        BpInputEvent evs[16];
        uint32_t loop_now = bp_now_ms();
        int toast_active = bu_toast_is_active(loop_now);
        if (prev_toast_active && !toast_active) {
            dirty = 1;
        }
        prev_toast_active = toast_active;

        int anim_pending = (quick_menu.open && (uint32_t)(loop_now - quick_menu.open_ms) < 350u) ||
                           (quick_menu.open && quick_menu.sub_open && (uint32_t)(loop_now - quick_menu.sub_open_ms) < 350u) ||
                           (confirm_modal.open && (uint32_t)(loop_now - confirm_modal.open_ms) < 350u);
        int home_frame_ms = (scr_off_cached || bp_dim_is_active()) ? 0 : home_view_frame_ms(loop_now);
        int low_bat_now = (!sys_st.charging && sys_st.bat_pct > 0 && sys_st.bat_pct <= 10);
        int led_anim_now = (!scr_off_cached && !low_bat_now &&
                            (led_cfg.mode == BP_RGB_VU ||
                             led_cfg.mode == BP_RGB_MARQUEE ||
                             led_cfg.mode == BP_RGB_CHASER ||
                             (led_cfg.mode == BP_RGB_KEY_REACTIVE && last_key_ms != 0 &&
                              (uint32_t)(loop_now - last_key_ms) < 1600u)));
        int timeout = scr_off_cached ? 1000
                    : ((!anim_pending && !led_anim_now && !toast_active) ? 500 : 32);
        if (!scr_off_cached && !low_bat_now) {
            BpLedStatus zst = {
                .sleep_rem_ms = 0,
                .charge_hold = access("/tmp/brick_charge_hold", F_OK) == 0,
                .bat_pct = sys_st.bat_pct,
                .charging = sys_st.charging
            };
            uint32_t ziv = bp_led_zones_interval(&led_cfg, &zst);
            if (ziv > 0 && (int)ziv < timeout) timeout = (int)ziv;
        }
        if (home_frame_ms > 0 && home_frame_ms < timeout) timeout = home_frame_ms;
        if (mtp_pid > 0 && timeout > 100) timeout = 100;
        if (held_dir >= 0 && !scr_off_cached && !bp_dim_is_active()) {
            int32_t due = (int32_t)(next_repeat_ms - loop_now);
            if (due < 1) due = 1;
            if (due > 25) due = 25;
            if (timeout > due) timeout = due;
        }
        int n = bu_loop_wait(timeout, evs, 16, &dirty);
        uint32_t now = bp_now_ms();
        if (mtp_pid > 0) {
            int mst = 0;
            pid_t wr = waitpid(mtp_pid, &mst, WNOHANG);
            if (wr == mtp_pid || (wr < 0 && errno != EINTR)) {
                mtp_pid = -1;
                mtp_active = (access("/tmp/vibe.usb", F_OK) == 0);
                if (quick_menu.open) {
                    bu_menu_set_item_value(&quick_menu, QACT_MTP, mtp_active ? "ON" : "OFF");
                }
                if (wr == mtp_pid && WIFEXITED(mst) && WEXITSTATUS(mst) == 0) {
                    bu_toast_show(mtp_active ? bu_tr("USB 传歌已开启", "USB Music MTP ON")
                                             : bu_tr("USB 传歌已关闭", "USB Music MTP OFF"),
                                  BU_TOAST_OK, 1500);
                } else {
                    bu_toast_show(mtp_want_on ? bu_tr("开启 USB 传歌失败", "Failed to start USB MTP")
                                              : bu_tr("关闭 USB 传歌失败", "Failed to stop USB MTP"),
                                  BU_TOAST_ERR, 1600);
                }
                dirty = 1;
            }
        }
        /* Adaptive clock: the desktop needs little, and a burst while keys are pressed */
        bi_powertuner_adapt(408000, 2, 1);
        if (n > 0) bi_powertuner_adapt_boost(1200000, 1500);

        if ((now - last_scr_chk_ms) >= 250u) {
            int cur_scr = bp_is_screen_off();
            if (cur_scr != scr_off_cached) {
                scr_off_cached = cur_scr;
                if (!scr_off_cached) {
                    last_led_ms = 0;
                    last_ipc_ms = now - 500u;
                    last_sys_ms = now - 4000u;
                    dirty = 1;
                }
            }
            last_scr_chk_ms = now;
        }

        BpPowerKeyEvent pk = bp_powerkey_poll(now);
        if (pk == BP_PWRKEY_SHORT_PRESS) {
            if (bp_is_screen_off()) {
                bp_screen_wake();
                scr_off_cached = 0;
                last_led_ms = 0;
                last_ipc_ms = now - 500u; /* Refresh what we skipped while dark before drawing */
                last_sys_ms = now - 4000u;
            } else {
                bu_screen_off();
                scr_off_cached = 1;
            }
            last_scr_chk_ms = now;
            dirty = 1;
        } else if (pk == BP_PWRKEY_LONG_PRESS) {
            if (bp_is_screen_off()) {
                bp_screen_wake();
                scr_off_cached = 0;
                last_led_ms = 0;
                last_ipc_ms = now - 500u;
                last_sys_ms = now - 4000u;
                last_scr_chk_ms = now;
            }
            modal_kind = 1;
            bu_modal_open_poweroff(&confirm_modal);
            dirty = 1;
        }

        /* Nothing is visible while the panel is off: skip the five state files entirely */
        if (!scr_off_cached && (now - last_ipc_ms) >= 500u) {
            last_ipc_ms = now;
            if (bi_audio_route_read(&route_st, &route_cache) < 0) {
                memset(&route_st, 0, sizeof(route_st));
            }
            if (bi_bt_state_read(&bt_st, &bt_cache) < 0) {
                memset(&bt_st, 0, sizeof(bt_st));
            }
            if (bi_tailscale_state_read(&ts_st, &ts_cache) < 0) {
                memset(&ts_st, 0, sizeof(ts_st));
            }
            has_player = bi_player_get_active(&play_st);
            int cur_mtp = (access("/tmp/vibe.usb", F_OK) == 0);
            if (cur_mtp != mtp_active) {
                mtp_active = cur_mtp;
                dirty = 1;
            }
            if (pending_wifi_toast && !scr_off_cached) {
                if (osd_ready_for_toast()) {
                    (void)bi_osd_wifi_toast_send(pending_wifi_toast == 1 ? "connected" : "disconnected",
                                                 pending_wifi_toast == 1 ? bu_tr("Wi-Fi 已连接", "Wi-Fi Connected")
                                                                         : bu_tr("Wi-Fi 已断开", "Wi-Fi Disconnected"),
                                                 2000);
                    pending_wifi_toast = 0;
                } else if ((uint32_t)(now - pending_wifi_toast_ms) >= 15000u) {
                    pending_wifi_toast = 0;
                }
            }
            if (has_player != prev_has_player ||
                route_st.effective != prev_route_st.effective ||
                bt_st.connected != prev_bt_st.connected ||
                bt_st.bat_pct != prev_bt_st.bat_pct ||
                strcmp(bt_st.active_codec, prev_bt_st.active_codec) != 0 ||
                ts_st.daemon_running != prev_ts_st.daemon_running ||
                strcmp(ts_st.backend_state, prev_ts_st.backend_state) != 0 ||
                (has_player && (play_st.player != prev_play_st.player ||
                                play_st.status != prev_play_st.status ||
                                play_st.position_ms / 1000u != prev_play_st.position_ms / 1000u ||
                                play_st.duration_ms != prev_play_st.duration_ms ||
                                play_st.cover_rev != prev_play_st.cover_rev ||
                                strcmp(play_st.title, prev_play_st.title) != 0 ||
                                strcmp(play_st.artist, prev_play_st.artist) != 0 ||
                                strcmp(play_st.format, prev_play_st.format) != 0))) {
                dirty = 1;
                prev_route_st = route_st;
                prev_bt_st = bt_st;
                prev_ts_st = ts_st;
                prev_play_st = play_st;
                prev_has_player = has_player;
            }
        }

        if ((now - last_sys_ms) >= (scr_off_cached ? 30000u : 4000u)) {
            last_sys_ms = now;
            BpSysStatus prev_sys = sys_st;
            char prev_tte[48];
            snprintf(prev_tte, sizeof(prev_tte), "%s", tte_str);
            bp_poll_sys_status(&sys_st);
            read_egauge_tte_str(&sys_st, tte_str, sizeof(tte_str));
            {
                struct stat lst;
                if (stat("/mnt/SDCARD/System/bricktodap/led.conf", &lst) == 0 &&
                    (lst.st_mtime != led_conf_mtime || lst.st_size != led_conf_size)) {
                    led_conf_mtime = lst.st_mtime;
                    led_conf_size  = lst.st_size;
                    (void)bp_led_config_load(NULL, &led_cfg);
                }
            }
            if (!scr_off_cached && sys_st.wifi_up != prev_wifi_up) {
                if (osd_ready_for_toast()) {
                    (void)bi_osd_wifi_toast_send(sys_st.wifi_up ? "connected" : "disconnected",
                                                 sys_st.wifi_up ? bu_tr("Wi-Fi 已连接", "Wi-Fi Connected")
                                                                : bu_tr("Wi-Fi 已断开", "Wi-Fi Disconnected"),
                                                 2000);
                    pending_wifi_toast = 0;
                } else {
                    pending_wifi_toast = sys_st.wifi_up ? 1 : 2;
                    pending_wifi_toast_ms = now;
                }
                prev_wifi_up = sys_st.wifi_up;
            } else if (scr_off_cached) {
                prev_wifi_up = sys_st.wifi_up;
                pending_wifi_toast = 0;
            }
            if (memcmp(&led_cfg, &prev_led_cfg, sizeof(led_cfg)) != 0 ||
                sys_st.bat_pct != prev_sys.bat_pct) {
                prev_led_cfg = led_cfg;
                last_led_ms = 0;
            }
            if (sys_st.bat_pct != prev_sys.bat_pct ||
                sys_st.charging != prev_sys.charging ||
                sys_st.wifi_up != prev_sys.wifi_up ||
                sys_st.bt_up != prev_sys.bt_up ||
                strcmp(sys_st.clock_str, prev_sys.clock_str) != 0 ||
                strcmp(tte_str, prev_tte) != 0) {
                dirty = 1;
            }
        }

        for (int i = 0; i < n; i++) {
            const BpInputEvent *ev = &evs[i];
            if (ev->kind == BP_EV_QUIT) {
                running = 0;
                break;
            }
            if (ev->kind == BP_EV_FN_CHANGED) {
                int was_off = bp_is_screen_off();
                apply_fn_switch(ev->value, 1);
                int is_off = bp_is_screen_off();
                if (is_off != was_off) {
                    scr_off_cached = is_off;
                    last_scr_chk_ms = now;
                    if (!is_off) {
                        last_led_ms = 0;
                        last_ipc_ms = now - 500u;
                        last_sys_ms = now - 4000u;
                    }
                }
                dirty = 1;
                continue;
            }
            if (bp_is_screen_off()) { held_dir = -1; continue; }

            if (ev->kind == BP_EV_DIR_PRESS) {
                held_dir = (int)ev->btn;
                next_repeat_ms = now + BP_REPEAT_DELAY_MS;
            } else if (ev->kind == BP_EV_DIR_RELEASE && held_dir == (int)ev->btn) {
                held_dir = -1;
            }

            if (ev->kind == BP_EV_PRESS || ev->kind == BP_EV_DIR_PRESS) {
                last_key_ms = now;
            }

            if (confirm_modal.open) {
                BuModalResult mr = bu_modal_handle_input(&confirm_modal, ev);
                if (mr == BU_MODAL_RES_PRIMARY) {
                    if (modal_kind == 1) {
                        wait_usbmusic_pid(&mtp_pid, &mtp_active);
                        bp_led_release_owner("bricktodap");
                        bi_shell_clear_pid();
                        home_view_shutdown();
                        bu_gfx_shutdown();
                        bp_shutdown();
                        bp_system_poweroff();
                        return 0;
                    } else if (modal_kind == 2) {
                        write_stock_mode_flag();
                        running = 0;
                    }
                } else if (mr == BU_MODAL_RES_TERTIARY && modal_kind == 1) {
                    wait_usbmusic_pid(&mtp_pid, &mtp_active);
                    bi_player_preempt_others(BI_PLAYER_NONE);
                    bu_screen_off();
                    (void)bp_system_deep_sleep();
                    last_ipc_ms = 0;
                    last_sys_ms = 0;
                    last_led_ms = 0;
                    bu_toast_show(bu_tr("已从深度休眠唤醒", "Woke from Deep Sleep"), BU_TOAST_OK, 1800);
                }
                dirty = 1;
                continue;
            }

            if (ev->kind == BP_EV_PRESS && (ev->btn == BP_BTN_F1 || ev->btn == BP_BTN_F2) &&
                (quick_menu.open || card_ed.open || all_apps_open)) {
                BpInputConfig icfg;
                bp_input_get_config(&icfg);
                BpQuickKeyAction act = (ev->btn == BP_BTN_F1) ? icfg.f1_action : icfg.f2_action;
                if (act == BP_QK_PLAY_TOGGLE || act == BP_QK_NEXT_TRACK || act == BP_QK_PREV_TRACK) {
                    (void)trigger_quick_key(act);
                    dirty = 1;
                    continue;
                }
            }

            if (quick_menu.open) {
                int act = -1;
                if (bu_menu_handle_input(&quick_menu, ev, &act)) {
                    if (act == QACT_MTP) {
                        toggle_mtp_async(&mtp_active, &mtp_pid, &mtp_want_on);
                        if (mtp_pid > 0) bu_menu_set_item_value(&quick_menu, QACT_MTP, "...");
                    } else if (act == QACT_SETTINGS) {
                        quick_menu.open = 0;
                        held_dir = -1;
                        wait_usbmusic_pid(&mtp_pid, &mtp_active);
                        int lrc = perform_launch_settings_ui("system", 0, &dirty, &led_cfg, &last_led_ms, &mtp_active);
                        if (lrc == -2 || access("/tmp/bricktodap_stock_mode", F_OK) == 0) {
                            running = 0;
                            break;
                        }
                        if (app_registry_rescan_if_changed(apps, 32, &app_count, &apps_dir_mtime))
                            hc_build(home_cards, apps, app_count);
                        dirty = 1;
                        break; /* discard stale events queued before app handoff */
                    } else if (act == QACT_ALL_APPS) {
                        quick_menu.open = 0;
                        all_apps_open = 1;
                        all_apps_sel = 0;
                    } else if (act == QACT_STOCK) {
                        quick_menu.open = 0;
                        modal_kind = 2;
                        bu_modal_open(&confirm_modal, BU_MODAL_CONFIRM,
                                      bu_tr("临时切回原厂 MainUI？", "Switch to Stock MainUI?"),
                                      bu_tr("仅本次会话有效，重启将自动恢复 BrickToDAP。",
                                            "Temporary session bypass. Reboot returns to BrickToDAP."),
                                      bu_tr("切换", "Switch"), bu_tr("取消", "Cancel"));
                    } else if (act == QACT_POWEROFF) {
                        quick_menu.open = 0;
                        modal_kind = 1;
                        bu_modal_open_poweroff(&confirm_modal);
                    } else if (act == QACT_THEME) {
                        int ci = bu_menu_get_item_choice(&quick_menu, QACT_THEME);
                        if (ci >= 0 && ci < g_qm_skin_n &&
                            bu_theme_set_active_skin(g_qm_skins[ci].id) == 0) {
                            (void)bu_font_reload(bu_theme_get_active());
                            (void)bi_theme_bump_rev();
                            quick_menu.open_ms = now - 1000u; /* Popup style changed: no re-open anim */
                        }
                    } else if (act == QACT_PALETTE) {
                        int ci = bu_menu_get_item_choice(&quick_menu, QACT_PALETTE);
                        if (ci >= 0 && ci < g_qm_pal_n) (void)bu_palette_set_active(g_qm_pals[ci].id);
                    } else if (act == QACT_DIM) {
                        bp_dim_set(bu_menu_get_item_choice(&quick_menu, QACT_DIM) == 1, 2, 165);
                    } else if (act == QACT_BRIGHT) {
                        (void)bp_disp_cycle_brightness();
                        quick_menu_bright_value(&quick_menu);
                    } else if (act == QACT_SCREEN_OFF) {
                        quick_menu.open = 0;
                        bu_screen_off();
                        scr_off_cached = 1;
                        last_scr_chk_ms = now;
                    }
                    dirty = 1;
                }
                continue;
            }

            if (card_ed.open) {
                if (hc_editor_input(&card_ed, ev, apps, app_count)) {
                    hc_build(home_cards, apps, app_count);
                }
                dirty = 1;
                continue;
            }

            if (all_apps_open) {
                const int all_n = app_count + 1; /* installed apps, then the built-in USB Music */
                if (ev->kind == BP_EV_PRESS && ev->btn == BP_BTN_Y) {
                    hc_editor_open(&card_ed);
                    dirty = 1;
                    continue;
                }
                if (ev->kind == BP_EV_DIR_PRESS) {
                    int cols = all_apps_cols();
                    if (cols == 1) {
                        if (ev->btn == BP_BTN_UP)   all_apps_sel = (all_apps_sel - 1 + all_n) % all_n;
                        if (ev->btn == BP_BTN_DOWN) all_apps_sel = (all_apps_sel + 1) % all_n;
                    } else {
                        /* Grid, row-major: up/down move a row, left/right a column */
                        if (ev->btn == BP_BTN_UP && all_apps_sel - 2 >= 0) all_apps_sel -= 2;
                        else if (ev->btn == BP_BTN_DOWN && all_apps_sel + 2 < all_n) all_apps_sel += 2;
                        else if (ev->btn == BP_BTN_DOWN && (all_apps_sel % 2) == 0 && all_apps_sel + 1 < all_n &&
                                 all_apps_sel + 2 >= all_n) all_apps_sel += 1;
                        else if (ev->btn == BP_BTN_LEFT && (all_apps_sel % 2) == 1) all_apps_sel -= 1;
                        else if (ev->btn == BP_BTN_RIGHT && (all_apps_sel % 2) == 0 && all_apps_sel + 1 < all_n)
                            all_apps_sel += 1;
                    }
                    dirty = 1;
                } else if (ev->kind == BP_EV_PRESS) {
                    if (ev->btn == BP_BTN_B || ev->btn == BP_BTN_MENU) {
                        all_apps_open = 0;
                    } else if (ev->btn == BP_BTN_A && all_apps_sel >= app_count) {
                        toggle_mtp_async(&mtp_active, &mtp_pid, &mtp_want_on);
                    } else if (ev->btn == BP_BTN_A) {
                        held_dir = -1;
                        wait_usbmusic_pid(&mtp_pid, &mtp_active);
                        int lrc = perform_launch_app(&apps[all_apps_sel], &dirty, &led_cfg, &last_led_ms);
                        if (lrc == -2 || access("/tmp/bricktodap_stock_mode", F_OK) == 0) {
                            running = 0;
                            break;
                        }
                        if (app_registry_rescan_if_changed(apps, 32, &app_count, &apps_dir_mtime))
                            hc_build(home_cards, apps, app_count);
                        desk_reselect(&all_apps_sel, app_count);
                        dirty = 1;
                        break; /* discard stale events queued before app handoff */
                    }
                    dirty = 1;
                }
                continue;
            }

            /* Dim page: the home screen is hidden, so nothing may be opened blind */
            if (bp_dim_is_active() && (ev->kind == BP_EV_PRESS || ev->kind == BP_EV_DIR_PRESS)) {
                g_dim_hint_until = now + BU_DIM_HINT_MS;
                dirty = 1;
                if (ev->kind == BP_EV_DIR_PRESS) continue;
                if (ev->btn == BP_BTN_B) { bp_dim_set(0, 2, 165); continue; }
                if (ev->btn == BP_BTN_A || ev->btn == BP_BTN_X || ev->btn == BP_BTN_MENU) continue;
            }

            /* Home screen navigation & shortcuts */
            if (ev->kind == BP_EV_DIR_PRESS) {
                home_sel = home_view_nav(home_sel, ev->btn);
                dirty = 1;
            } else if (ev->kind == BP_EV_PRESS) {
                BpButton btn = ev->btn;
                if (btn == BP_BTN_F1 || btn == BP_BTN_F2) {
                    BpInputConfig icfg;
                    bp_input_get_config(&icfg);
                    int qr = trigger_quick_key((btn == BP_BTN_F1) ? icfg.f1_action : icfg.f2_action);
                    btn = BP_BTN_COUNT; /* Handled */
                    if (qr == QKR_ROUTE) {
                        if (bi_audio_route_read(&route_st, &route_cache) < 0) {
                            memset(&route_st, 0, sizeof(route_st));
                        }
                    } else if (qr == QKR_SCREEN_OFF) {
                        bu_screen_off();
                        scr_off_cached = 1;
                        last_scr_chk_ms = now;
                    } else if (qr == QKR_MTP_TOGGLE) {
                        toggle_mtp_async(&mtp_active, &mtp_pid, &mtp_want_on);
                    } else if (qr == QKR_RESUME_PLAYER) {
                        if (has_player) btn = BP_BTN_START; /* Same path as START */
                        else bu_toast_show(bu_tr("没有正在播放的应用", "No player running"), BU_TOAST_INFO, 1200);
                    } else if (qr == QKR_QUICK_MENU) {
                        btn = BP_BTN_MENU;
                    }
                }
                if (bp_dim_is_active()) g_dim_hint_until = now + BU_DIM_HINT_MS;
                if (btn == BP_BTN_COUNT) {
                    /* Quick key fully handled */
                } else if (btn == BP_BTN_SELECT) {
                    int on = !bp_dim_is_active();
                    bp_dim_set(on, 2, 165);
                    if (on) g_dim_hint_until = now + BU_DIM_HINT_MS;
                    else bu_toast_show(bu_tr("已关闭暗屏模式", "Dim Mode OFF"), BU_TOAST_INFO, 1200);
                } else if (btn == BP_BTN_MENU) {
                    open_quick_menu(&quick_menu, mtp_active);
                } else if (btn == BP_BTN_X) {
                    held_dir = -1;
                    wait_usbmusic_pid(&mtp_pid, &mtp_active);
                    int lrc = perform_launch_settings_ui("system", 1, &dirty, &led_cfg, &last_led_ms, &mtp_active);
                    if (lrc == -2 || access("/tmp/bricktodap_stock_mode", F_OK) == 0) {
                        running = 0;
                        break;
                    }
                    if (app_registry_rescan_if_changed(apps, 32, &app_count, &apps_dir_mtime))
                        hc_build(home_cards, apps, app_count);
                    dirty = 1;
                    break; /* discard stale events queued before app handoff */
                } else if (btn == BP_BTN_Y && has_player) {
                    (void)bi_player_send_cmd(play_st.player, "toggle");
                } else if (btn == BP_BTN_L1 && has_player) {
                    (void)bi_player_send_cmd(play_st.player, "prev");
                } else if (btn == BP_BTN_R1 && has_player) {
                    (void)bi_player_send_cmd(play_st.player, "next");
                } else if (btn == BP_BTN_START && has_player) {
                    const char *pid_name = (play_st.player == BI_PLAYER_SONATA) ? "SonataBrick" : "Kikoeru";
                    int idx = app_registry_find_by_id(apps, app_count, pid_name);
                    if (idx >= 0) {
                        held_dir = -1;
                        wait_usbmusic_pid(&mtp_pid, &mtp_active);
                        int lrc = perform_launch_app(&apps[idx], &dirty, &led_cfg, &last_led_ms);
                        if (lrc == -2 || access("/tmp/bricktodap_stock_mode", F_OK) == 0) {
                            running = 0;
                            break;
                        }
                        if (app_registry_rescan_if_changed(apps, 32, &app_count, &apps_dir_mtime))
                            hc_build(home_cards, apps, app_count);
                        dirty = 1;
                        break; /* discard stale events queued before app handoff */
                    }
                } else if (btn == BP_BTN_A && home_sel >= 0 && home_sel < HV_ITEM_COUNT) {
                    const HvCard *card = &home_cards[home_sel];
                    if (card->kind == HV_K_SETTINGS) {
                        held_dir = -1;
                        wait_usbmusic_pid(&mtp_pid, &mtp_active);
                        int lrc = perform_launch_settings_ui("system", 1, &dirty, &led_cfg, &last_led_ms, &mtp_active);
                        if (lrc == -2 || access("/tmp/bricktodap_stock_mode", F_OK) == 0) {
                            running = 0;
                            break;
                        }
                        if (app_registry_rescan_if_changed(apps, 32, &app_count, &apps_dir_mtime))
                            hc_build(home_cards, apps, app_count);
                        dirty = 1;
                        break; /* discard stale events queued before app handoff */
                    } else if (card->kind == HV_K_MTP) {
                        toggle_mtp_async(&mtp_active, &mtp_pid, &mtp_want_on);
                    } else if (card->kind == HV_K_ALL_APPS) {
                        all_apps_open = 1;
                        all_apps_sel = 0;
                    } else {
                        int idx = app_registry_find_by_id(apps, app_count, card->app_id);
                        if (idx >= 0) {
                            held_dir = -1;
                            wait_usbmusic_pid(&mtp_pid, &mtp_active);
                            int lrc = perform_launch_app(&apps[idx], &dirty, &led_cfg, &last_led_ms);
                            if (lrc == -2 || access("/tmp/bricktodap_stock_mode", F_OK) == 0) {
                                running = 0;
                                break;
                            }
                            if (app_registry_rescan_if_changed(apps, 32, &app_count, &apps_dir_mtime))
                                hc_build(home_cards, apps, app_count);
                            dirty = 1;
                            break; /* discard stale events queued before app handoff */
                        } else {
                            char m[160];
                            snprintf(m, sizeof(m), "%s %s", home_view_card_title(card),
                                     bu_tr("未安装于 /Apps", "not installed in /Apps"));
                            bu_toast_show(m, BU_TOAST_WARN, 1500);
                        }
                    }
                }
                dirty = 1;
            }
        }

        if (held_dir >= 0 && !scr_off_cached && !bp_is_screen_off() && !bp_dim_is_active() &&
            (int32_t)(now - next_repeat_ms) >= 0) {
            BpInputEvent rep = { .kind = BP_EV_DIR_PRESS, .btn = (BpButton)held_dir, .value = 1 };
            if (confirm_modal.open) {
                (void)bu_modal_handle_input(&confirm_modal, &rep);
            } else if (quick_menu.open) {
                int act = -1;
                (void)bu_menu_handle_input(&quick_menu, &rep, &act);
            } else if (card_ed.open) {
                if (hc_editor_input(&card_ed, &rep, apps, app_count)) {
                    hc_build(home_cards, apps, app_count);
                }
            } else if (all_apps_open) {
                const int all_n = app_count + 1;
                int cols = all_apps_cols();
                if (cols == 1) {
                    if (rep.btn == BP_BTN_UP)   all_apps_sel = (all_apps_sel - 1 + all_n) % all_n;
                    if (rep.btn == BP_BTN_DOWN) all_apps_sel = (all_apps_sel + 1) % all_n;
                } else {
                    if (rep.btn == BP_BTN_UP && all_apps_sel - 2 >= 0) all_apps_sel -= 2;
                    else if (rep.btn == BP_BTN_DOWN && all_apps_sel + 2 < all_n) all_apps_sel += 2;
                    else if (rep.btn == BP_BTN_DOWN && (all_apps_sel % 2) == 0 && all_apps_sel + 1 < all_n &&
                             all_apps_sel + 2 >= all_n) all_apps_sel += 1;
                    else if (rep.btn == BP_BTN_LEFT && (all_apps_sel % 2) == 1) all_apps_sel -= 1;
                    else if (rep.btn == BP_BTN_RIGHT && (all_apps_sel % 2) == 0 && all_apps_sel + 1 < all_n)
                        all_apps_sel += 1;
                }
            } else {
                home_sel = home_view_nav(home_sel, rep.btn);
            }
            last_key_ms = now;
            bi_powertuner_adapt_boost(1200000, 1500);
            next_repeat_ms = now + BP_REPEAT_STEP_MS;
            dirty = 1;
        }

        /* Drive physical 14-LEDs strictly from SettingsUI led.conf (30Hz for animations, 0.5Hz for static) */
        int low_bat = (!sys_st.charging && sys_st.bat_pct > 0 && sys_st.bat_pct <= 10);
        int scr_off = scr_off_cached;
        const BpLedStatus led_st = {
            .format = has_player ? play_st.format : NULL,
            .output = has_player ? play_st.output : NULL,
            .sample_rate = has_player ? play_st.sample_rate : 0,
            .playing = has_player && play_st.status == BI_PLAY_PLAYING,
            .charge_hold = access("/tmp/brick_charge_hold", F_OK) == 0,
            .bat_pct = sys_st.bat_pct,
            .charging = sys_st.charging
        };
        uint32_t zone_iv = (!scr_off && !low_bat) ? bp_led_zones_interval(&led_cfg, &led_st) : 0;
        int led_needs_anim = (!scr_off && !low_bat &&
                              (led_cfg.mode == BP_RGB_VU ||
                               led_cfg.mode == BP_RGB_MARQUEE ||
                               led_cfg.mode == BP_RGB_CHASER ||
                               (led_cfg.mode == BP_RGB_KEY_REACTIVE && last_key_ms != 0 &&
                                (uint32_t)(now - last_key_ms) < 1600u)));
        uint32_t led_iv = led_needs_anim ? 33u : zone_iv ? zone_iv : 2000u;
        if (low_bat) {
            if (!led_low_bat_off) {
                bp_led_shutdown();
                led_low_bat_off = 1;
                led_screen_off_zeroed = 0;
            }
        } else {
            led_low_bat_off = 0;
            if (scr_off) {
                if (!led_screen_off_zeroed) {
                    char led_owner[48] = "";
                    int owner_prio = bp_led_current_owner(led_owner, sizeof(led_owner));
                    if (owner_prio <= 20 || strcmp(led_owner, "bricktodap") == 0) {
                        uint8_t zr[BP_RGB_LED_COUNT] = {0};
                        bp_led_write_frame_14(zr, zr, zr);
                    }
                    led_screen_off_zeroed = 1;
                }
            } else {
                led_screen_off_zeroed = 0;
                if (last_led_ms == 0 || (now - last_led_ms) >= led_iv) {
                    last_led_ms = now;
                    char led_owner[48] = "";
                    int owner_prio = bp_led_current_owner(led_owner, sizeof(led_owner));
                    if (owner_prio <= 20 || strcmp(led_owner, "bricktodap") == 0) {
                        if (strcmp(led_owner, "bricktodap") != 0) {
                            (void)bp_led_claim_owner("bricktodap", 20);
                        }
                        const BuTheme *th_led = bu_theme_get_active();
                        uint8_t tr = th_led ? th_led->colors[BU_COL_ACCENT].r : 90;
                        uint8_t tg = th_led ? th_led->colors[BU_COL_ACCENT].g : 200;
                        uint8_t tb = th_led ? th_led->colors[BU_COL_ACCENT].b : 250;
                        uint8_t r[BP_RGB_LED_COUNT], g[BP_RGB_LED_COUNT], b[BP_RGB_LED_COUNT];
                        bp_led_eval_effect(&led_cfg, now, last_key_ms, sys_st.bat_pct, tr, tg, tb, r, g, b);
                        bp_led_apply_zones(&led_cfg, now, sys_st.bat_pct, tr, tg, tb, r, g, b);
                        bp_led_apply_status(&led_cfg, &led_st, now, r, g, b);
                        bp_led_write_frame_14(r, g, b);
                    }
                }
            }
        }

        if (scr_off) continue;

        HvModel hv = {
            .play = &play_st,
            .has_player = has_player,
            .mtp_active = mtp_active,
            .focus_visible = !all_apps_open && !quick_menu.open && !confirm_modal.open
        };
        memcpy(hv.cards, home_cards, sizeof(hv.cards));

        int anim_active = (quick_menu.open && (uint32_t)(now - quick_menu.open_ms) < 350u) ||
                          (quick_menu.open && quick_menu.sub_open && (uint32_t)(now - quick_menu.sub_open_ms) < 350u) ||
                          (confirm_modal.open && (uint32_t)(now - confirm_modal.open_ms) < 350u);
        if (!dirty && anim_active && (now - last_anim_ms) >= 50u) {
            dirty = 1;
        }
        /* Home motion (platter / reels / petals / transitions) pauses entirely in dim mode */
        int hv_iv = home_view_frame_ms(now);
        if (!dirty && hv_iv > 0 && (uint32_t)(now - last_anim_ms) >= (uint32_t)hv_iv - 4u) {
            dirty = 1;
        }

        /* Dim page: repaint only when something on it (or a toast over it) changes */
        int dim_page = bp_dim_is_active() && !all_apps_open && !quick_menu.open && !confirm_modal.open;
        BuDimModel dm;
        if (dim_page) {
            dim_model(&dm, now, &sys_st, &play_st, has_player);
            static int shown_toast;
            int toast = bu_toast_is_active(now);
            dirty = (dirty && toast) || toast != shown_toast || bu_dim_signature(&dm) != dim_drawn_sig;
            shown_toast = toast;
        } else {
            dim_drawn_sig = 0;
        }
        if (!dirty) continue;
        dirty = 0;
        last_anim_ms = now;

        home_view_update(now, &hv, home_sel, !bp_dim_is_active());

        if (dim_page) {
            dim_drawn_sig = bu_dim_signature(&dm);
            bu_gfx_clear(bu_theme_get_active()->colors[BU_COL_BG]);
            bu_dim_draw_gfx(&dm);
            bu_toast_render(now);
            desk_present();
            continue;
        }

        const BuTheme *th = bu_theme_get_active();
        bu_gfx_clear(th->colors[BU_COL_BG]);

        if (th->layout.home_show_wallpaper) {
            SDL_Texture *wp = bu_theme_asset_texture(BU_ASSET_WALLPAPER);
            if (wp) {
                bu_draw_nine_slice(wp, 0, 0, BU_SCREEN_W, BU_SCREEN_H, NULL, 255);
                BuColor dimc = { 0, 0, 0, (uint8_t)th->layout.home_wallpaper_dim_alpha };
                bu_fill_rect(0, 0, BU_SCREEN_W, BU_SCREEN_H, dimc);
            }
        }

        home_view_render(now, &hv, home_sel);

        const char *route_lbl = bu_tr("扬声器", "SPK");
        if (route_st.effective == BI_ROUTE_USB) route_lbl = "USB";
        else if (route_st.effective == BI_ROUTE_BT) route_lbl = bu_tr("蓝牙", "BT");

        char bt_lbl[48];
        if (bt_st.connected && bt_st.bat_pct >= 0) {
            snprintf(bt_lbl, sizeof(bt_lbl), "%s %d%%",
                     bt_st.active_codec[0] ? bt_st.active_codec : "BT", bt_st.bat_pct);
        } else {
            snprintf(bt_lbl, sizeof(bt_lbl), "%s",
                     bt_st.active_codec[0] ? bt_st.active_codec : "BT");
        }
        BuTopbarModel tb = {
            .title = "BrickToDAP",
            .subtitle = tte_str,
            .bat_pct = sys_st.bat_pct,
            .charging = sys_st.charging,
            .wifi_up = sys_st.wifi_up,
            .bt_connected = bt_st.connected || sys_st.bt_up,
            .bt_codec = bt_lbl,
            .route_label = route_lbl,
            .tailscale_up = (ts_st.daemon_running && strcmp(ts_st.backend_state, "Running") == 0),
            .clock_str = sys_st.clock_str,
            .hold_active = bp_input_is_hold_active(),
            .now_state = !has_player ? 0 : (play_st.status == BI_PLAY_PLAYING ? 1 : 2),
            .now_title = has_player ? play_st.title : NULL
        };
        bu_draw_topbar(&tb);

        {
            BpInputConfig hk_cfg;
            bp_input_get_config(&hk_cfg);
            const char *f1_lbl = qk_short_label(hk_cfg.f1_action);
            const BuHintItem hhints_idle[4] = {
                { "A", bu_tr("打开", "Open") },
                { "X", bu_tr("系统设置", "Settings") },
                { "MENU", bu_tr("快捷菜单", "Quick Menu") },
                { "F1", f1_lbl ? f1_lbl : "" }
            };
            const BuHintItem hhints_play[5] = {
                { "A", bu_tr("打开", "Open") },
                { "Y", bu_tr("播放/暂停", "Play/Pause") },
                { "L1/R1", bu_tr("上/下一曲", "Prev/Next") },
                { "START", bu_tr("回到播放器", "Resume App") },
                { "MENU", bu_tr("菜单", "Menu") }
            };
            bu_draw_bottombar(has_player ? hhints_play : hhints_idle, has_player ? 5 : (f1_lbl ? 4 : 3));
        }

        if (all_apps_open) {
            bu_fill_rect(0, 0, BU_SCREEN_W, BU_SCREEN_H, th->colors[BU_COL_MODAL_SCRIM]);
            const int px = AA_X, py = AA_Y, pw = AA_W, ph = AA_H;
            bu_fill_round_rect(px, py, pw, ph, th->popup.panel_radius, th->colors[BU_COL_MODAL_BG]);
            bu_draw_round_outline(px, py, pw, ph, th->popup.panel_radius, 2, th->colors[BU_COL_FOCUS_RING]);
            bu_draw_text(BU_FONT_L, bu_tr("全部已安装应用与工具", "All Installed Apps & Tools"),
                         px + 24, py + 18, pw - 48,
                         BU_ALIGN_LEFT, th->colors[BU_COL_TEXT]);

            int cols = all_apps_cols();
            int first_row = all_apps_first_row(all_apps_sel);
            for (int i = first_row * cols; i <= app_count && (i / cols - first_row) < AA_ROWS; i++) {
                SDL_Rect cell = all_apps_cell(i, first_row);
                int ax = cell.x, ay = cell.y, cell_w = cell.w;
                int sel = (i == all_apps_sel);
                bu_fill_round_rect(ax, ay, cell_w, 52, 10,
                                   sel ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
                if (sel) bu_draw_round_outline(ax, ay, cell_w, 52, 10, 2, th->colors[BU_COL_FOCUS_RING]);
                const int usb = (i == app_count);
                bu_draw_text_vcenter(BU_FONT_M, usb ? bu_tr("USB 传歌", "USB Music") : apps[i].label,
                                     ax + 16, ay, 52, cell_w - 100,
                                     BU_ALIGN_LEFT, th->colors[BU_COL_TEXT]);
                bu_draw_text_vcenter(BU_FONT_XS,
                                     usb ? (mtp_active ? "ON" : bu_tr("工具", "TOOL"))
                                         : apps[i].cat == BT_CAT_MEDIA ? bu_tr("媒体", "MEDIA") : bu_tr("工具", "TOOL"),
                                     ax + cell_w - 84, ay, 52, 70, BU_ALIGN_RIGHT,
                                     th->colors[BU_COL_ACCENT_2]);
            }
            bu_draw_text(BU_FONT_XS, bu_tr("A: 启动应用   Y: 编辑桌面卡片   B: 关闭",
                                           "A: Launch App   Y: Edit Home Cards   B: Close"),
                         px + 20, py + ph - 30,
                         pw - 40, BU_ALIGN_CENTER, th->colors[BU_COL_TEXT_MUTED]);
            hc_editor_render(&card_ed, apps, app_count);
        }

        if (quick_menu.open)    bu_menu_render(&quick_menu, now);
        if (confirm_modal.open) bu_modal_render(&confirm_modal, now);
        bu_toast_render(now);

        desk_present();
        dirty = 0;
    }

    wait_usbmusic_pid(&mtp_pid, &mtp_active);
    bp_led_release_owner("bricktodap");
    bi_shell_clear_pid();
    bi_splash_arm_ready();      /* leaving without another frame: do not stay covered */
    bi_splash_frame_done();
    home_view_shutdown();
    bu_gfx_shutdown();
    bp_shutdown();
    return 0;
}
