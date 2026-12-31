/* Full-app simulation test for BrickGamepad: drives apps/gamepad/src/main.c with scripted
 * raw button masks and a mock BT HID backend, verifying UI screens, passthrough reports,
 * long-press MENU guard, mode switch release-all, and clean shutdown. */
#define main gamepad_main
#include "../apps/gamepad/src/main.c"
#undef main
#include "ui_record.h"

#include <assert.h>

#define BIT(b) (1u << (unsigned)(b))

static BtHidStatus   m_bt;
static int           m_start_calls, m_stop_calls, m_discov_calls, m_connect_calls;
static int           m_tx_count;
static PadHidPacket  m_tx_log[64];
static uint32_t      m_now = 1000;
static uint32_t      m_raw_mask;
static int           m_fn_on;
static int           m_screen_off;
static char          m_menu_dump[512];

/* ---- Mock BT HID backend ---- */
int  bt_hid_start(const char *name) { (void)name; m_start_calls++; m_bt.state = BT_HID_READY; return 0; }
void bt_hid_stop(void) { m_stop_calls++; m_bt.state = BT_HID_STOPPED; }
void bt_hid_set_notify_fd(int fd) { (void)fd; }
void bt_hid_status(BtHidStatus *out) { *out = m_bt; }
void bt_hid_send_report(const PadHidPacket *pkt) {
    if (m_tx_count < 64) m_tx_log[m_tx_count] = *pkt;
    m_tx_count++;
    m_bt.tx_reports++;
}
void bt_hid_set_discoverable(int on, int win) {
    m_discov_calls++;
    m_bt.discoverable = on;
    m_bt.discoverable_left_s = on ? win : 0;
    if (m_bt.state == BT_HID_READY && on) m_bt.state = BT_HID_PAIRING;
    else if (m_bt.state == BT_HID_PAIRING && !on) m_bt.state = BT_HID_READY;
}
void bt_hid_connect(const char *mac) { m_connect_calls++; snprintf(m_bt.host_mac, sizeof(m_bt.host_mac), "%s", mac); }
void bt_hid_disconnect(void) { m_bt.state = BT_HID_READY; m_bt.host_mac[0] = m_bt.host_name[0] = 0; }
void bt_hid_forget(const char *mac) { (void)mac; }
void bt_hid_refresh_paired(void) {}

/* ---- Mock hardware input & platform ---- */
static struct { uint32_t mask; int fn; uint32_t dt_ms; void (*hook)(void); } *m_script;
static int m_script_n, m_step;

int  pad_hw_open(void) { return 0; }
void pad_hw_close(void) {}
int  pad_hw_fd(void) { return -1; }
int pad_hw_poll(uint32_t *out_mask, int *out_fn_on) {
    if (m_step >= m_script_n) { g_quit = 1; *out_mask = 0; *out_fn_on = 0; return 0; }
    if (m_script[m_step].hook) m_script[m_step].hook();
    m_raw_mask = m_script[m_step].mask;
    m_fn_on    = m_script[m_step].fn;
    m_now     += m_script[m_step].dt_ms;
    m_step++;
    *out_mask  = m_raw_mask;
    *out_fn_on = m_fn_on;
    return 0;
}

uint32_t bp_now_ms(void) { return m_now; }
void bp_sleep_ms(long ms) { (void)ms; }
int  bp_init(uint32_t f) { (void)f; return 0; }
void bp_shutdown(void) {}
void bp_keep_awake_acquire(const char *t) { (void)t; }
void bp_keep_awake_release(const char *t) { (void)t; }
int  bp_is_screen_off(void) { return m_screen_off; }
int  bp_led_screen_follow(const char *owner, int prio, int dark) { (void)owner; (void)prio; (void)dark; return 0; }
void bp_screen_wake(void) { m_screen_off = 0; }
int  bp_powerkey_get_fd(void) { return -1; }
int  bp_powerkey_is_down(void) { return 0; }
BpPowerKeyEvent bp_powerkey_poll(uint32_t t) { (void)t; return BP_PWRKEY_NONE; }
void bp_poll_sys_status(BpSysStatus *o) { memset(o, 0, sizeof(*o)); o->bat_pct = 88; snprintf(o->clock_str, sizeof(o->clock_str), "12:00"); }
int  bp_system_deep_sleep(void) { return 0; }
void bp_system_poweroff(void) {}

/* ---- Mock UI widgets ---- */
int  bu_gfx_init(const char *t) { (void)t; return 0; }
void bu_gfx_shutdown(void) {}
void bu_gfx_set_frosted_modals(int on) { (void)on; }
void bu_gfx_clear(BuColor c) { (void)c; ui_frame(); }
void bu_gfx_present(void) {}
void bu_screen_off(void) { m_screen_off = 1; }
void bu_tex_flush_deferred(void) {}
void bu_draw_topbar(const BuTopbarModel *m) { ui_add("T\t24\t12\t400\t40\t32\t0\t240\t240\t236\t%s\n", m->title); }
void bu_draw_bottombar(const BuHintItem *h, int n) {
    for (int i = 0; i < n; i++) ui_add("T\t%d\t720\t180\t32\t18\t0\t176\t182\t194\t%s %s\n", 24 + i * 190, h[i].key_label, h[i].action_label);
}
void bu_draw_pill(int x, int y, int w, int h, BuColor bg, BuColor bd, BuFontSlot f, const char *t, BuColor tc) {
    (void)bd; (void)f; bu_fill_round_rect(x, y, w, h, h / 2, bg); bu_draw_text_vcenter(BU_FONT_XS, t, x, y, h, w, BU_ALIGN_CENTER, tc);
}
int  bu_text_width(BuFontSlot s, const char *t) { (void)s; return (int)strlen(t) * 8; }
void bu_toast_show(const char *msg, BuToastTone tone, uint32_t dur) { (void)msg; (void)tone; (void)dur; }
int  bu_toast_is_active(uint32_t t) { (void)t; return 0; }
void bu_toast_render(uint32_t t) { (void)t; }
int  bu_anim_take_pending(void) { return 0; }

void bu_menu_init(BuMenu *m, const char *title) { memset(m, 0, sizeof(*m)); snprintf(m->title, sizeof(m->title), "%s", title); }
int  bu_menu_add_item(BuMenu *m, int id, int col, const char *label, const char *val) {
    (void)col; (void)val; m->items[m->count].id = id; m->items[m->count].label = label; return m->count++;
}
int  bu_menu_add_choice(BuMenu *m, int id, int col, const char *label, const char *const *ch, int n, int cur) {
    int i = bu_menu_add_item(m, id, col, label, ch[cur]);
    m->items[i].choice_count = n; m->items[i].choice_idx = cur; return i;
}
int  bu_menu_get_item_choice(const BuMenu *m, int id) {
    for (int i = 0; i < m->count; i++) if (m->items[i].id == id) return m->items[i].choice_idx;
    return 0;
}
int  bu_menu_handle_input(BuMenu *m, const BpInputEvent *ev, int *id) {
    if (ev->kind == BP_EV_DIR_RELEASE) return 1; /* like the real menu: releases do nothing */
    if (ev->btn == BP_BTN_B) m->open = 0;
    else if (ev->btn == BP_BTN_RIGHT && m->items[m->selected].choice_count > 1)
        m->items[m->selected].choice_idx = (m->items[m->selected].choice_idx + 1) % m->items[m->selected].choice_count;
    else if (ev->btn == BP_BTN_A) *id = m->items[m->selected].id;
    return 1;
}
void bu_menu_render(const BuMenu *m, uint32_t t) {
    (void)t;
    m_menu_dump[0] = 0;
    for (int i = 0; i < m->count; i++) {
        snprintf(m_menu_dump + strlen(m_menu_dump), sizeof(m_menu_dump) - strlen(m_menu_dump), "%s|", m->items[i].label);
    }
}
void bu_modal_open_poweroff(BuModal *m) { m->open = 1; }
BuModalResult bu_modal_handle_input(BuModal *m, const BpInputEvent *ev) { (void)m; (void)ev; return BU_MODAL_RES_PENDING; }
void bu_modal_render(const BuModal *m, uint32_t t) { (void)m; (void)t; }

static void sim_host_connected(void) {
    m_bt.state = BT_HID_CONNECTED;
    m_bt.discoverable = 0;
    snprintf(m_bt.host_mac, sizeof(m_bt.host_mac), "AA:BB:CC:DD:EE:FF");
    snprintf(m_bt.host_name, sizeof(m_bt.host_name), "TestPC");
}

int main(void) {
    setenv("BRICK_CONFIG_DIR", "/tmp", 1);
    unlink("/tmp/gamepad.conf");
    ui_theme_init();

    static struct { uint32_t mask; int fn; uint32_t dt_ms; void (*hook)(void); } seq[] = {
        { 0, 0, 20, NULL },                                /* Waiting screen */
        { BIT(BP_BTN_X), 0, 20, NULL },                    /* Press X -> Start pairing */
        { 0, 0, 20, sim_host_connected },                  /* Host connects */
        { BIT(BP_BTN_B) | BIT(BP_BTN_RIGHT), 0, 20, NULL },/* Press South(A) + Right in Xbox gamepad */
        { BIT(BP_BTN_MENU), 0, 100, NULL },                /* Start holding MENU */
        { BIT(BP_BTN_MENU), 0, 850, NULL },                /* Hold >= 800ms -> open app menu + release all */
        { 0, 0, 20, NULL },                                /* Release MENU while menu open */
        { BIT(BP_BTN_RIGHT), 0, 20, NULL },                /* Switch Mode: Gamepad -> Media */
        { BIT(BP_BTN_B), 0, 20, NULL },                    /* Close menu -> applies Media mode */
        { BIT(BP_BTN_A), 0, 20, NULL },                    /* Media mode: A -> Play/Pause (Consumer 0x00CD) */
    };
    m_script = seq;
    m_script_n = (int)(sizeof(seq) / sizeof(seq[0]));

    char *argv[] = { "brick_gamepad", NULL };
    assert(gamepad_main(1, argv) == 0);

    assert(m_start_calls == 1 && m_stop_calls == 1);
    assert(m_discov_calls == 1);
    assert(m_tx_count >= 5);
    /* First transmitted report should be Gamepad (ID 1) with South(bit0) + Hat E(2) */
    assert(m_tx_log[0].data[0] == HID_RPT_ID_GAMEPAD);
    assert(m_tx_log[0].data[1] == 0x01u && m_tx_log[0].data[3] == 2u);
    /* Media Play/Pause packet must appear in TX log */
    int saw_media_play = 0;
    for (int i = 0; i < m_tx_count; i++) {
        if (m_tx_log[i].data[0] == HID_RPT_ID_CONSUMER &&
            m_tx_log[i].data[1] == 0xCDu && m_tx_log[i].data[2] == 0x00u) {
            saw_media_play = 1;
        }
    }
    assert(saw_media_play == 1);
    /* The B that closed the menu is still held on re-entry and must not reach the host. */
    for (int i = 0; i < m_tx_count && i < 64; i++)
        assert(!(m_tx_log[i].data[0] == HID_RPT_ID_CONSUMER && m_tx_log[i].data[1] == 0xB7u));
    assert(strstr(m_menu_dump, "操控模式") != NULL);

    ui_dump("gamepad_final");
    unlink("/tmp/gamepad.conf");
    puts("test_gamepad_app: OK");
    return 0;
}
