/* Automated UI test for System Settings Wi-Fi states & popups:
 * drives the real page_system.c with key events against a controllable mock wifi_mgr
 * and asserts rendered labels, modals, progress overlay, and toasts via ui_record.h. */
#include "../apps/settings_ui/src/pages/system/page_system.c"
#include "ui_record.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint32_t       now = 1000;
static char           last_toast[192];
static BuToastTone    last_tone = BU_TOAST_INFO;
static int            toast_count;
static BtWifiSnapshot mock_snap;

static int  g_scan_calls;
static int  g_conn_calls;
static char g_conn_ssid[64];
static char g_conn_psk[128];
static int  g_conn_saved_id;
static int  g_forget_calls;
static int  g_forget_id;
static int  g_cancel_calls;
static int  g_enable_calls;
static int  g_last_enable_val;

int bp_pid_is_alive(int pid, const char *name) { (void)pid; (void)name; return 0; }
uint32_t bp_now_ms(void) { return now; }
void bp_input_get_config(BpInputConfig *c) { memset(c, 0, sizeof(*c)); }
void bp_idle_config_load(BpIdleConfig *c) { memset(c, 0, sizeof(*c)); }
int  bp_disp_get_brightness(void) { return 100; }
int  bp_bl_level_index(int raw) { (void)raw; return 7; }
int  bp_dim_is_active(void) { return 0; }
int  bu_theme_list_skins(BuSkinMeta *l, int n) { (void)l; (void)n; return 0; }
int  bu_palette_list(BuPaletteMeta *l, int n) { (void)l; (void)n; return 0; }
void bu_toast_show(const char *m, BuToastTone t, uint32_t ms) {
    (void)ms;
    snprintf(last_toast, sizeof(last_toast), "%s", m ? m : "");
    last_tone = t;
    toast_count++;
}

void bu_draw_pill(int x, int y, int w, int h, BuColor bg, BuColor border,
                  BuFontSlot font, const char *text, BuColor text_col) {
    (void)border;
    bu_fill_round_rect(x, y, w, h, h / 2, bg);
    if (text && text[0]) bu_draw_text_vcenter(font, text, x + 8, y, h, w - 16, BU_ALIGN_CENTER, text_col);
}

int bu_text_width(BuFontSlot slot, const char *utf8) {
    (void)slot;
    return utf8 ? (int)strlen(utf8) * 10 : 0;
}

void bu_modal_open(BuModal *m,BuModalKind kind, const char *title, const char *body,
                   const char *primary_label, const char *secondary_label) {
    memset(m, 0, sizeof(*m));
    m->open = 1;
    m->kind = kind;
    snprintf(m->title, sizeof(m->title), "%s", title ? title : "");
    snprintf(m->body, sizeof(m->body), "%s", body ? body : "");
    snprintf(m->primary_label, sizeof(m->primary_label), "%s", primary_label ? primary_label : "");
    snprintf(m->secondary_label, sizeof(m->secondary_label), "%s", secondary_label ? secondary_label : "");
    m->button_count = (secondary_label && secondary_label[0]) ? 2 : 1;
    m->selected_idx = 0;
}

BuModalResult bu_modal_handle_input(BuModal *m, const BpInputEvent *ev) {
    if (!m || !m->open || !ev || ev->kind != BP_EV_PRESS) return BU_MODAL_RES_PENDING;
    if (ev->btn == BP_BTN_B || ev->btn == BP_BTN_MENU) {
        m->open = 0;
        return BU_MODAL_RES_CANCELLED;
    }
    if (ev->btn == BP_BTN_A) {
        m->open = 0;
        if (m->button_count == 1) return BU_MODAL_RES_PRIMARY;
        return (m->selected_idx == 0) ? BU_MODAL_RES_PRIMARY : BU_MODAL_RES_SECONDARY;
    }
    return BU_MODAL_RES_PENDING;
}

void bu_modal_render(const BuModal *m, uint32_t now_ms) {
    (void)now_ms;
    if (!m || !m->open) return;
    bu_draw_text(BU_FONT_L, m->title, 200, 200, 624, BU_ALIGN_CENTER, ui_theme.colors[BU_COL_TEXT]);
    bu_draw_text_wrap(BU_FONT_S, m->body, 200, 260, 624, 120, BU_ALIGN_CENTER, ui_theme.colors[BU_COL_TEXT_SUB]);
    bu_draw_text(BU_FONT_M, m->primary_label, 200, 420, 240, BU_ALIGN_CENTER, ui_theme.colors[BU_COL_TEXT]);
    if (m->button_count > 1) {
        bu_draw_text(BU_FONT_M, m->secondary_label, 500, 420, 240, BU_ALIGN_CENTER, ui_theme.colors[BU_COL_TEXT]);
    }
}

void bu_kbd_init(BuKeyboard *kbd, const char *title, const char *initial,
                 int max_len, int mask_input) {
    memset(kbd, 0, sizeof(*kbd));
    kbd->open = 1;
    snprintf(kbd->title, sizeof(kbd->title), "%s", title ? title : "");
    if (initial && initial[0]) snprintf(kbd->buf, sizeof(kbd->buf), "%s", initial);
    kbd->len = (int)strlen(kbd->buf);
    kbd->cursor_pos = kbd->len;
    kbd->max_len = max_len;
    kbd->mask_input = mask_input;
}

void bu_kbd_render(const BuKeyboard *kbd) { (void)kbd; }
BuKbdResult bu_kbd_handle_input(BuKeyboard *kbd, const BpInputEvent *ev) { (void)kbd; (void)ev; return BU_KBD_RES_EDITING; }

void wifi_mgr_init(void) {}
void wifi_mgr_shutdown(void) {}
void wifi_mgr_get_snapshot(BtWifiSnapshot *o) { *o = mock_snap; }
void wifi_mgr_refresh_async(void) {}
void wifi_mgr_set_enabled_async(int en) { g_enable_calls++; g_last_enable_val = en; }
void wifi_mgr_scan_async(void) { g_scan_calls++; }
void wifi_mgr_connect_async(const char *ssid, const char *psk, int saved_id,
                            BtWifiSec sec, int pmf_required) {
    (void)sec; (void)pmf_required;
    g_conn_calls++;
    snprintf(g_conn_ssid, sizeof(g_conn_ssid), "%s", ssid ? ssid : "");
    snprintf(g_conn_psk, sizeof(g_conn_psk), "%s", psk ? psk : "");
    g_conn_saved_id = saved_id;
}
void wifi_mgr_forget_async(int saved_id, const char *ssid) {
    (void)ssid;
    g_forget_calls++;
    g_forget_id = saved_id;
}
void wifi_mgr_cancel_async(void) { g_cancel_calls++; }
void wifi_get_status(BtWifiStatus *o) { *o = mock_snap.status; }

static void press(BpButton btn, BpInputEventKind kind) {
    BpInputEvent ev = { .kind = kind, .btn = btn, .value = 1 };
    int quit = 0;
    (void)pg_handle_input(&ev, &quit);
    assert(quit == 0);
}
static void dir(BpButton b) { press(b, BP_EV_DIR_PRESS); }
static void key(BpButton b) { press(b, BP_EV_PRESS); }

static void draw(const char *name) {
    ui_frame();
    pg_render(now);
    ui_dump(name);
}

static void emit_ev(BtWifiEventKind kind, BtWifiErr err, const char *ssid, const char *ip) {
    mock_snap.event_kind = kind;
    mock_snap.event_err = err;
    snprintf(mock_snap.event_ssid, sizeof(mock_snap.event_ssid), "%s", ssid ? ssid : "");
    snprintf(mock_snap.event_ip, sizeof(mock_snap.event_ip), "%s", ip ? ip : "");
    mock_snap.event_seq++;
    mock_snap.state_seq++;
    now += 100;
    assert(pg_update(now) == 1);
}

static void reset_calls(void) {
    g_scan_calls = g_conn_calls = g_forget_calls = g_cancel_calls = g_enable_calls = 0;
    g_conn_ssid[0] = g_conn_psk[0] = '\0';
    g_conn_saved_id = -99;
    g_forget_id = -99;
}

int bp_led_config_load(const char *path, BpLedConfig *c) { (void)path; memset(c, 0, sizeof(*c)); return 0; }

int main(void) {
    ui_theme_init();
    memset(&mock_snap, 0, sizeof(mock_snap));
    mock_snap.status.enabled = 1;
    mock_snap.status.connected = 1;
    mock_snap.status.rssi = -35;
    mock_snap.status.freq = 2462;
    snprintf(mock_snap.status.ssid, sizeof(mock_snap.status.ssid), "HomeAP");
    snprintf(mock_snap.status.ip, sizeof(mock_snap.status.ip), "192.0.2.42");
    snprintf(mock_snap.status.state, sizeof(mock_snap.status.state), "COMPLETED");
    mock_snap.phase = BT_WIFI_CONNECTED;
    mock_snap.ap_count = 5;

    /* 0: connected */
    snprintf(mock_snap.aps[0].ssid, 64, "HomeAP");
    mock_snap.aps[0].rssi = -35; mock_snap.aps[0].sec = BT_WIFI_SEC_WPA2;
    mock_snap.aps[0].saved = 1; mock_snap.aps[0].saved_id = 0; mock_snap.aps[0].connected = 1;
    /* 1: saved non-connected */
    snprintf(mock_snap.aps[1].ssid, 64, "Office2G");
    mock_snap.aps[1].rssi = -48; mock_snap.aps[1].sec = BT_WIFI_SEC_WPA2;
    mock_snap.aps[1].saved = 1; mock_snap.aps[1].saved_id = 2; mock_snap.aps[1].connected = 0;
    /* 2: mixed WPA2/3 */
    snprintf(mock_snap.aps[2].ssid, 64, "MixedRouter");
    mock_snap.aps[2].rssi = -52; mock_snap.aps[2].sec = BT_WIFI_SEC_WPA2_WPA3;
    mock_snap.aps[2].saved_id = -1;
    /* 3: pure WPA3 / Wi-Fi 7 */
    snprintf(mock_snap.aps[3].ssid, 64, "WiFi7Pure");
    mock_snap.aps[3].rssi = -40; mock_snap.aps[3].sec = BT_WIFI_SEC_WPA3_ONLY;
    mock_snap.aps[3].pmf_required = 1; mock_snap.aps[3].saved_id = -1;
    /* 4: PMF required WPA2 */
    snprintf(mock_snap.aps[4].ssid, 64, "PmfLocked");
    mock_snap.aps[4].rssi = -58; mock_snap.aps[4].sec = BT_WIFI_SEC_WPA2;
    mock_snap.aps[4].pmf_required = 1; mock_snap.aps[4].saved_id = -1;
    mock_snap.state_seq = 1;

    pg_init();
    pg_on_enter();
    pg_set_view(SYS_VIEW_WIFI);
    assert(g_sys.sub_tab == SYS_SUB_NET);

    /* 1. Status card shows SSID, IP and dBm */
    draw("wifi_status_card");
    assert(ui_has("HomeAP") && ui_has("192.0.2.42") && ui_has("-35dBm"));

    /* 2. Open AP picker triggers async scan and renders all badges */
    reset_calls();
    dir(BP_BTN_DOWN); /* ROW_WIFI_SCAN */
    key(BP_BTN_A);
    assert(g_sys.ap_picker_open && g_scan_calls == 1);
    draw("wifi_ap_picker");
    assert(ui_has("[已连接]") && ui_has("[已保存]") &&
           ui_has("WPA2/3") && ui_has("WPA3(不支持)") && ui_has("PMF(不支持)"));

    /* 2b. Pressing Y triggers manual rescan with immediate scanning state and completion toast */
    key(BP_BTN_Y);
    assert(g_scan_calls == 2 && g_sys.wifi_snap.scanning == 1 && g_sys.manual_rescan == 1);
    mock_snap.scanning = 0;
    emit_ev(BT_WIFI_EV_SCAN_DONE, BT_WIFI_ERR_NONE, "", "");
    assert(last_tone == BU_TOAST_OK && strstr(last_toast, "扫描完成") && strstr(last_toast, "5"));

    /* 3. Pure WPA3 / Wi-Fi 7 opens single-button info modal and does NOT connect */
    reset_calls();
    g_sys.ap_sel = 3;
    key(BP_BTN_A);
    assert(!g_sys.ap_picker_open && g_sys.modal.open && g_sys.modal.button_count == 1);
    assert(g_conn_calls == 0);
    draw("wifi_modal_wpa3");
    assert(ui_has("不支持纯 WPA3 / Wi-Fi 7") && ui_has("WPA2/WPA3"));
    key(BP_BTN_A);
    assert(!g_sys.modal.open);

    /* 4. PMF-required opens info modal and does NOT connect */
    reset_calls();
    g_sys.ap_picker_open = 1;
    g_sys.ap_sel = 4;
    key(BP_BTN_A);
    assert(g_sys.modal.open && g_sys.modal.button_count == 1 && g_conn_calls == 0);
    draw("wifi_modal_pmf");
    assert(ui_has("路由器强制要求 PMF"));
    key(BP_BTN_B);
    assert(!g_sys.modal.open);

    /* 5. Saved network connects directly without keyboard */
    reset_calls();
    g_sys.ap_picker_open = 1;
    g_sys.ap_sel = 1;
    key(BP_BTN_A);
    assert(!g_sys.kbd.open && g_conn_calls == 1);
    assert(strcmp(g_conn_ssid, "Office2G") == 0 && g_conn_saved_id == 2 && g_conn_psk[0] == '\0');

    /* 6. X key forgets saved network */
    reset_calls();
    g_sys.ap_picker_open = 1;
    g_sys.ap_sel = 1;
    key(BP_BTN_X);
    assert(g_forget_calls == 1 && g_forget_id == 2);
    g_sys.ap_picker_open = 0;

    /* 7. Progress overlay for connecting / authenticating / obtaining IP + B cancel */
    reset_calls();
    snprintf(mock_snap.target_ssid, 64, "Office2G");
    mock_snap.phase = BT_WIFI_CONNECTING; mock_snap.state_seq++;
    assert(pg_update(now) == 1);
    assert(pg_is_modal_active() == 1);
    draw("wifi_prog_link");
    assert(ui_has("1 关联") && ui_has("2 认证") && ui_has("3 获取IP") && ui_has("B: 取消连接"));

    mock_snap.phase = BT_WIFI_AUTHENTICATING; mock_snap.state_seq++;
    assert(pg_update(now) == 1);
    draw("wifi_prog_auth");
    assert(ui_has("正在验证密码"));

    mock_snap.phase = BT_WIFI_OBTAINING_IP; mock_snap.state_seq++;
    assert(pg_update(now) == 1);
    draw("wifi_prog_dhcp");
    assert(ui_has("正在获取 IP 地址"));

    key(BP_BTN_B);
    assert(g_cancel_calls == 1);
    mock_snap.phase = BT_WIFI_IDLE; mock_snap.state_seq++;
    pg_update(now);

    /* 8. Wrong password modal -> A opens virtual keyboard */
    emit_ev(BT_WIFI_EV_FAILED, BT_WIFI_ERR_WRONG_PASSWORD, "MixedRouter", "");
    assert(g_sys.modal.open && g_sys.modal.button_count == 2);
    draw("wifi_modal_wrong_psk");
    assert(ui_has("Wi-Fi 密码错误") && ui_has("重输密码"));
    key(BP_BTN_A);
    assert(!g_sys.modal.open && g_sys.kbd.open);
    g_sys.kbd.open = 0;

    /* 9. Assoc rejected & DHCP timeout modals */
    emit_ev(BT_WIFI_EV_FAILED, BT_WIFI_ERR_ASSOC_REJECTED, "MixedRouter", "");
    assert(g_sys.modal.open);
    draw("wifi_modal_assoc_reject");
    assert(ui_has("路由器拒绝关联") && ui_has("重试"));
    key(BP_BTN_B);

    emit_ev(BT_WIFI_EV_FAILED, BT_WIFI_ERR_DHCP_TIMEOUT, "MixedRouter", "");
    assert(g_sys.modal.open);
    draw("wifi_modal_dhcp_timeout");
    assert(ui_has("获取 IP 地址超时") && ui_has("重试"));
    key(BP_BTN_B);

    /* 10. Connected / disconnected toasts */
    emit_ev(BT_WIFI_EV_CONNECTED, BT_WIFI_ERR_NONE, "Office2G", "192.0.2.88");
    assert(last_tone == BU_TOAST_OK && strstr(last_toast, "Office2G") && strstr(last_toast, "192.0.2.88"));

    emit_ev(BT_WIFI_EV_DISCONNECTED, BT_WIFI_ERR_NONE, "Office2G", "");
    assert(last_tone == BU_TOAST_WARN && strstr(last_toast, "已断开") && strstr(last_toast, "Office2G"));

    pg_shutdown();
    puts("test_settings_wifi: OK");
    return 0;
}
