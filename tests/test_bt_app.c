/* The Bluetooth receiver app and DAC mode are one program: run its real main loop with scripted
 * keys and a pretend audio engine, and check what each of the two shows and asks for. */
#define main dac_main
#include "../apps/dac/src/main.c"
#undef main
#include "ui_record.h"

#include <assert.h>

/* ---- what the program asked for ---- */
static int  saved_mode, started_mode, format_changes, cmds, muted_calls;
static char menu_dump[1024], menu_title[64], modal_title[96], topbar[64];

/* ---- what the engine reports ---- */
static DacStatus eng;
static BtSinkInfo phone;

int  engine_start(DacMode m, int rate, int bits) { (void)rate; (void)bits; started_mode = m; return 0; }
void engine_stop(void) {}
void engine_set_format(DacMode m, int rate, int bits) { (void)m; (void)rate; (void)bits; format_changes++; }
void engine_set_muted(int on) { eng.muted = on; muted_calls++; }
void engine_set_metering(int on) { (void)on; }
void engine_vu(float *l, float *r) { *l = *r = 0.2f; }
void engine_status(DacStatus *s) { *s = eng; }
void btsink_config(BtSinkCfg *c) { c->buffer_ms = 200; c->idle_min = 10; c->auto_reconnect = 1; }
void btsink_set_auto_reconnect(int on) { (void)on; }
int  btsink_has_last_device(void) { return 0; }
void btsink_info(BtSinkInfo *o) { *o = phone; }
void btsink_command(BtSinkCmd c) { (void)c; cmds++; }
void panel_init(DacCfg *c) { c->mode = saved_mode; }
void panel_save(const DacCfg *c) { (void)c; }
void panel_shutdown(void) {}
void panel_poll(void) {}
void panel_open(void) {}
int  panel_is_open(void) { return 0; }
void panel_draw(void) {}
void panel_eq_text(char *o, int n) { snprintf(o, (size_t)n, "%s", ""); }
const char *panel_tube_name(int p) { (void)p; return ""; }
const BiSoundCfg *panel_sound(void) { static BiSoundCfg c; return &c; }
int  os_cpu_floor_khz(OsOutMode m, OsFilter f) { (void)m; (void)f; return 0; }
int  os_adaptive_dac_khz(OsOutMode m, OsFilter f, int tube, int rate, int bt) { (void)m; (void)f; (void)tube; (void)rate; (void)bt; return 816000; }
void high_ask(int o, void (*a)(int)) { (void)o; (void)a; }
int  high_asking(void) { return 0; }
void high_draw(uint32_t t) { (void)t; }
static unsigned int qk_suppress_mask;
void remote_set_fn(RemoteFnKey f1, RemoteFnKey f2) { (void)f1; (void)f2; }
const char *remote_fn_name(RemoteFnKey k, int zh) { (void)k; return zh ? "跟随全局" : "Follow global"; }
const char *remote_fn_short(RemoteFnKey k, int zh) { (void)k; return zh ? "全局" : "Global"; }
int  remote_input(RemoteLayout l, const BpInputEvent *ev) { (void)l; (void)ev; return 0; }
void remote_release(void) {}
void remote_tick(void) {}
const RemoteHelp *remote_help(RemoteLayout l, int *n) { (void)l; *n = 0; return NULL; }

TTF_Font *TTF_OpenFont(const char *p, int s) { (void)p; (void)s; return NULL; }

/* ---- platform ---- */
static uint32_t now = 1000;
uint32_t bp_now_ms(void) { return now; }
int  bp_init(uint32_t f) { (void)f; return 0; }
void bp_shutdown(void) {}
void bp_keep_awake_acquire(const char *t) { (void)t; }
void bp_keep_awake_release(const char *t) { (void)t; }
int  bp_is_screen_off(void) { return 0; }
int  bp_led_screen_follow(const char *owner, int prio, int dark) { (void)owner; (void)prio; (void)dark; return 0; }
int  bp_dim_is_active(void) { return 0; }
int  bp_input_is_hold_active(void) { return 0; }
void bp_input_set_qk_suppress(unsigned int mask) { qk_suppress_mask = mask; }
void bp_poll_sys_status(BpSysStatus *o) { memset(o, 0, sizeof(*o)); }
BpPowerKeyEvent bp_powerkey_poll(uint32_t t) { (void)t; return BP_PWRKEY_NONE; }

/* ---- widgets: just enough menu and modal ---- */
int  bu_gfx_init(const char *t) { (void)t; return 0; }
void bu_gfx_shutdown(void) {}
void bu_gfx_set_frosted_modals(int on) { (void)on; }
void bu_gfx_clear(BuColor c) { (void)c; ui_frame(); }
void bu_gfx_present(void) {}
SDL_Renderer *bu_gfx_renderer(void) { return NULL; }
void bu_draw_topbar(const BuTopbarModel *m) { snprintf(topbar, sizeof(topbar), "%s", m->title); ui_add("T\t24\t12\t600\t40\t32\t0\t240\t240\t236\t%s\n", m->title); }
void bu_draw_bottombar(const BuHintItem *h, int n) {
    for (int i = 0, x = 24; i < n; i++, x += 190) ui_add("T\t%d\t720\t186\t32\t18\t0\t176\t182\t194\t%s %s\n", x, h[i].key_label, h[i].action_label);
}
void bu_draw_pill(int x, int y, int w, int h, BuColor bg, BuColor bd, BuFontSlot f, const char *t, BuColor tc) {
    (void)bd; (void)f; bu_fill_round_rect(x, y, w, h, h / 2, bg); bu_draw_text_vcenter(BU_FONT_XS, t, x, y, h, w, BU_ALIGN_CENTER, tc);
}
int  bu_text_width(BuFontSlot s, const char *t) { (void)s; return (int)strlen(t) * 7; }
int  bu_toast_is_active(uint32_t t) { (void)t; return 0; }
void bu_toast_render(uint32_t t) { (void)t; }
int  bu_anim_take_pending(void) { return 0; }

void bu_menu_init(BuMenu *m, const char *title) { memset(m, 0, sizeof(*m)); snprintf(menu_title, sizeof(menu_title), "%s", title); }
int  bu_menu_add_item(BuMenu *m, int id, int col, const char *label, const char *value) {
    (void)col; (void)value; m->items[m->count].id = id; m->items[m->count].label = label; return m->count++;
}
int  bu_menu_add_choice(BuMenu *m, int id, int col, const char *label, const char *const *ch, int n, int cur) {
    int i = bu_menu_add_item(m, id, col, label, ch[cur]);
    m->items[i].choice_count = n; m->items[i].choice_idx = cur; return i;
}
int  bu_menu_get_item_choice(const BuMenu *m, int id) {
    for (int i = 0; i < m->count; i++) if (m->items[i].id == id) return m->items[i].choice_idx;
    return -1;
}
int  bu_menu_set_item_choice(BuMenu *m, int id, int c) { (void)m; (void)id; (void)c; return 0; }
int  bu_menu_handle_input(BuMenu *m, const BpInputEvent *ev, int *id) {
    if (ev->btn == BP_BTN_B) m->open = 0;
    else if (ev->btn == BP_BTN_DOWN) m->selected = (m->selected + 1) % m->count;
    else if (ev->btn == BP_BTN_A) *id = m->items[m->selected].id;
    return 1;
}
void bu_menu_render(const BuMenu *m, uint32_t t) {
    (void)t;
    bu_draw_modal_backdrop(1.f);
    bu_fill_round_rect(232, 90, 560, 80 + m->count * 58, 16, ui_theme.colors[BU_COL_MODAL_BG]);
    bu_draw_text(BU_FONT_M, menu_title, 256, 108, 512, BU_ALIGN_LEFT, ui_theme.colors[BU_COL_TEXT]);
    menu_dump[0] = 0;
    for (int i = 0; i < m->count; i++) {
        snprintf(menu_dump + strlen(menu_dump), sizeof(menu_dump) - strlen(menu_dump), "%s|", m->items[i].label);
        bu_draw_text(BU_FONT_S, m->items[i].label, 256, 164 + i * 58, 400, BU_ALIGN_LEFT, ui_theme.colors[BU_COL_TEXT_SUB]);
    }
}
void bu_modal_open(BuModal *m, BuModalKind k, const char *title, const char *body, const char *a, const char *b) {
    (void)k; (void)a; (void)b; m->open = 1; snprintf(m->title, sizeof(m->title), "%s", title);
    snprintf(m->body, sizeof(m->body), "%s", body); snprintf(modal_title, sizeof(modal_title), "%s", title);
}
BuModalResult bu_modal_handle_input(BuModal *m, const BpInputEvent *ev) {
    if (ev->btn == BP_BTN_A) { m->open = 0; return BU_MODAL_RES_PRIMARY; }
    if (ev->btn == BP_BTN_B) { m->open = 0; return BU_MODAL_RES_CANCELLED; }
    return BU_MODAL_RES_PENDING;
}
void bu_modal_render(const BuModal *m, uint32_t t) {
    (void)t;
    if (!m->open) return;
    bu_draw_modal_backdrop(1.f);
    bu_fill_round_rect(232, 260, 560, 220, 16, ui_theme.colors[BU_COL_MODAL_BG]);
    bu_draw_text(BU_FONT_M, m->title, 256, 290, 512, BU_ALIGN_LEFT, ui_theme.colors[BU_COL_TEXT]);
    bu_draw_text(BU_FONT_S, m->body, 256, 350, 512, BU_ALIGN_LEFT, ui_theme.colors[BU_COL_TEXT_SUB]);
}

/* ---- the script ---- */
typedef void (*Step)(void);
static const struct Key { BpButton btn; Step before; } *script;
static int script_n, step_at;

int bu_loop_wait(int timeout, BpInputEvent *ev, int max, int *dirty) {
    (void)timeout; (void)max;
    now += 100;
    *dirty = 1;
    if (step_at >= script_n) { ev[0] = (BpInputEvent){ .kind = BP_EV_QUIT }; return 1; }
    const struct Key *k = &script[step_at++];
    if (k->before) k->before();
    if (k->btn == BP_BTN_COUNT) return 0;
    ev[0] = (BpInputEvent){ .kind = BP_EV_PRESS, .btn = k->btn, .value = 1 };
    return 1;
}

static void run(const char *arg, int mode_on_disk, const struct Key *s, int n) {
    char *argv[] = { "brick", (char *)arg, NULL };
    saved_mode = mode_on_disk;
    started_mode = -1;
    format_changes = cmds = muted_calls = step_at = 0;
    menu_dump[0] = modal_title[0] = 0;
    memset(&eng, 0, sizeof(eng));
    memset(&phone, 0, sizeof(phone));
    memset(&s_st, 0, sizeof(s_st));
    eng.usb = DAC_USB_READY;
    script = s;
    script_n = n;
    assert(dac_main(arg ? 2 : 1, argv) == 0);
}

static void dump_waiting(void) { ui_dump("bt_waiting"); }
static void start_reconnecting(void) {
    phone.reconnecting = 1;
    snprintf(phone.reconn_peer, sizeof(phone.reconn_peer), "Test Phone");
}
static void check_reconnecting(void) {
    ui_dump("bt_reconnecting");
    assert(ui_has("正在自动回连…") && ui_has("Test Phone"));
}
static void phone_plays(void) {
    phone.reconnecting = 0;
    phone.reconn_peer[0] = '\0';
    eng.connected = eng.receiving = eng.out_ok = 1;
    eng.in_rate = eng.out_rate = 44100;
    eng.route = BI_ROUTE_BUILTIN;
    snprintf(phone.codec, sizeof(phone.codec), "AAC");
    snprintf(phone.mac, sizeof(phone.mac), "00:11:22:33:44:55");
    snprintf(phone.track.title, sizeof(phone.track.title), "Paper Lantern Waltz");
    snprintf(phone.track.artist, sizeof(phone.track.artist), "The Imaginary Quartet");
    phone.rate = 44100;
    phone.track.duration_ms = 200000;
    phone.track.position_ms = 65000;
}
static void check_menu_bt(void) {
    ui_dump("bt_menu");
    assert(strcmp(menu_title, "蓝牙接收") == 0);
    assert(strcmp(menu_dump, "自动回连|掌机静音|切换输出|音效|退出蓝牙接收|") == 0);
}
static void check_playing(void) {
    ui_dump("bt_playing");
    assert(ui_has("正在接收手机音频") && ui_has("蓝牙 AAC · 立体声") && ui_has("Paper Lantern Waltz"));
}
static void check_leave(void) {
    ui_dump("bt_leave");
    assert(strcmp(modal_title, "退出蓝牙接收？") == 0);
}
static void check_menu_dac(void) {
    ui_dump("dac_menu");
    assert(strcmp(menu_title, "DAC 模式") == 0);
    assert(strcmp(menu_dump, "模式|采样率|位深|按键布局|F1 按键|F2 按键|掌机静音|切换输出|音效|退出 DAC 模式|") == 0);
}

#define N(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define NONE BP_BTN_COUNT

int main(void) {
    ui_theme_init();

    /* The receiver app, whatever an old dac.cfg says. */
    static const struct Key bt[] = {
        { NONE, NULL }, { NONE, dump_waiting }, { NONE, start_reconnecting }, { NONE, check_reconnecting },
        { BP_BTN_MENU, NULL }, { NONE, NULL }, { BP_BTN_B, check_menu_bt },
        { NONE, phone_plays }, { BP_BTN_A, NULL }, { BP_BTN_X, check_playing }, { BP_BTN_B, NULL },
        { NONE, NULL }, { BP_BTN_A, check_leave },
        { BP_BTN_MENU, NULL },          /* not reached: leaving ends the loop */
    };
    run("--bt", DAC_MODE_SOUND, bt, N(bt));
    assert(started_mode == DAC_MODE_BT && format_changes == 0);
    assert(cmds == 1 && muted_calls == 1);
    assert(strcmp(topbar, "蓝牙接收") == 0 && step_at == N(bt) - 1);

    /* Leaving from its menu (the fifth item). */
    static const struct Key bt_menu_exit[] = {
        { BP_BTN_MENU, NULL }, { BP_BTN_DOWN, NULL }, { BP_BTN_DOWN, NULL }, { BP_BTN_DOWN, NULL }, { BP_BTN_DOWN, NULL },
        { BP_BTN_A, NULL }, { BP_BTN_MENU, NULL },
    };
    run("--bt", DAC_MODE_BT, bt_menu_exit, N(bt_menu_exit));
    assert(step_at == N(bt_menu_exit) - 1 && format_changes == 0);

    /* DAC mode no longer offers the receiver, and a saved "Bluetooth" mode becomes plain DAC. */
    static const struct Key dac[] = { { BP_BTN_MENU, NULL }, { NONE, NULL }, { BP_BTN_B, check_menu_dac } };
    run(NULL, DAC_MODE_BT, dac, N(dac));
    assert(started_mode == DAC_MODE_SOUND && strcmp(topbar, "DAC 模式") == 0);
    assert(s_menu.items[0].choice_count == 3);
    assert(qk_suppress_mask == 0u);

    puts("test_bt_app: OK");
    return 0;
}
