/* The charge-limit row of System Settings, driven by key events against a pretend daemon:
 * the real page and the real IPC, drawing recorded instead of shown. */
#include "../apps/settings_ui/src/pages/system/page_system.c"
#include "ui_record.h"

#include <assert.h>
#include <fcntl.h>
#include <sys/stat.h>

#define PID_FILE   "/tmp/powertuner_daemon.pid"
#define STATE_FILE "/tmp/powertuner_state.json"

static int      daemon_up;
static uint32_t now = 1000;
static int      fifo = -1;
static char     toast[160];

int bp_pid_is_alive(int pid, const char *name) { (void)pid; (void)name; return daemon_up; }
uint32_t bp_now_ms(void) { return now; }
void bp_input_get_config(BpInputConfig *c) { memset(c, 0, sizeof(*c)); }
void bp_idle_config_load(BpIdleConfig *c) { memset(c, 0, sizeof(*c)); }
int  bp_disp_get_brightness(void) { return 100; }
int  bp_bl_level_index(int raw) { (void)raw; return 7; }
int  bp_dim_is_active(void) { return 0; }
void wifi_get_status(BtWifiStatus *o) { memset(o, 0, sizeof(*o)); }
void wifi_mgr_init(void) {}
void wifi_mgr_shutdown(void) {}
void wifi_mgr_get_snapshot(BtWifiSnapshot *o) { memset(o, 0, sizeof(*o)); }
void wifi_mgr_refresh_async(void) {}
void wifi_mgr_set_enabled_async(int enabled) { (void)enabled; }
void wifi_mgr_scan_async(void) {}
void wifi_mgr_connect_async(const char *ssid, const char *psk, int saved_id,
                            BtWifiSec sec, int pmf_required) {
    (void)ssid; (void)psk; (void)saved_id; (void)sec; (void)pmf_required;
}
void wifi_mgr_forget_async(int saved_id, const char *ssid) { (void)saved_id; (void)ssid; }
void wifi_mgr_cancel_async(void) {}
int  bu_theme_list_skins(BuSkinMeta *l, int n) { (void)l; (void)n; return 0; }
int  bu_palette_list(BuPaletteMeta *l, int n) { (void)l; (void)n; return 0; }
void bu_toast_show(const char *m, BuToastTone t, uint32_t ms) { (void)t; (void)ms; snprintf(toast, sizeof(toast), "%s", m); }

/* What the daemon publishes (daemon_main.c, write_powertuner_state_json). */
static void daemon_state(int stop, int hold, int ok) {
    FILE *f = fopen(STATE_FILE, "w");
    assert(f);
    fprintf(f, "{\"preset\":3,\"uv_tier\":2,\"freq_step\":0,\"cores\":4,\"uv_steps\":0,\"eco_mode\":2,\"thermal_mode\":0,"
               "\"charge_stop\":%d,\"charge_hold\":%d,\"charge_ok\":%d}\n", stop, hold, ok);
    fclose(f);
}

static const char *sent(void) {
    static char b[256];
    ssize_t n = read(fifo, b, sizeof(b) - 1);
    b[n > 0 ? n : 0] = 0;
    return b;
}

static void press(BpButton btn, BpInputEventKind kind) {
    BpInputEvent ev = { .kind = kind, .btn = btn, .value = 1 };
    int quit = 0;
    pg_handle_input(&ev, &quit);
    assert(quit == 0);
}
static void dir(BpButton b) { press(b, BP_EV_DIR_PRESS); }
static void key(BpButton b) { press(b, BP_EV_PRESS); }

static void draw(const char *name) {
    ui_frame();
    pg_render(now);
    ui_dump(name);
}

static int poll_page(void) {
    now += 2100;
    return pg_update(now);
}

int main(void) {
    ui_theme_init();
    char ctl[BI_MAX_PATH];
    snprintf(ctl, sizeof(ctl), "%s/powertuner.ctl", bi_get_runtime_dir());
    unlink(ctl);
    assert(mkfifo(ctl, 0600) == 0);
    fifo = open(ctl, O_RDWR | O_NONBLOCK);
    assert(fifo >= 0);
    FILE *f = fopen(PID_FILE, "w");
    assert(f);
    fprintf(f, "%d\n", (int)getpid());
    fclose(f);

    /* No daemon: the row says so and takes no input, even with a state file left behind. */
    daemon_up = 0;
    daemon_state(80, 1, 1);
    pg_init();
    pg_on_enter();
    key(BP_BTN_SELECT);
    key(BP_BTN_SELECT);
    assert(g_sys.sub_tab == SYS_SUB_POWER);
    for (int i = 0; i < 3; i++) dir(BP_BTN_DOWN);
    draw("charge_no_daemon");
    assert(ui_has("充电保护 (插电时)") && ui_has("后台服务未运行") && !ui_has("已停充"));
    dir(BP_BTN_RIGHT);
    assert(sent()[0] == 0);

    /* Daemon up, limit off. */
    daemon_up = 1;
    daemon_state(0, 0, 1);
    assert(poll_page() == 1);
    draw("charge_off");
    assert(ui_has("< 关 (充满) >") && ui_has("低 5% 再充"));

    /* Left/right step through the three choices and ask the daemon each time. */
    dir(BP_BTN_RIGHT);
    assert(strcmp(sent(), "charge_limit 80\n") == 0 && strstr(toast, "充到 80%"));
    daemon_state(80, 0, 1);
    poll_page();
    dir(BP_BTN_RIGHT);
    assert(strcmp(sent(), "charge_limit 60\n") == 0);
    daemon_state(60, 0, 1);
    poll_page();
    dir(BP_BTN_RIGHT);
    assert(strcmp(sent(), "charge_limit 0\n") == 0);
    daemon_state(0, 0, 1);
    poll_page();
    dir(BP_BTN_LEFT);
    assert(strcmp(sent(), "charge_limit 60\n") == 0);

    /* The popup offers the same three. */
    daemon_state(0, 0, 1);
    poll_page();
    key(BP_BTN_A);
    assert(g_sys.sub_open);
    draw("charge_popup");
    assert(ui_has("充到 80%") && ui_has("充到 60%"));
    dir(BP_BTN_DOWN);
    key(BP_BTN_A);
    assert(!g_sys.sub_open && strcmp(sent(), "charge_limit 80\n") == 0);

    /* What the daemon reports shows up by itself. */
    daemon_state(80, 1, 1);
    assert(poll_page() == 1);
    draw("charge_holding");
    assert(ui_has("< 充到 80% · 已停充 >"));
    assert(poll_page() == 0);
    daemon_state(80, 0, 0);
    poll_page();
    draw("charge_no_effect");
    assert(ui_has("停充无效"));
    daemon_state(70, 0, 1);      /* set by hand in charge.conf */
    poll_page();
    draw("charge_custom");
    assert(ui_has("< 70% >"));

    /* A daemon that dies takes the row with it. */
    daemon_up = 0;
    assert(poll_page() == 1);
    draw("charge_daemon_died");
    assert(ui_has("后台服务未运行"));

    close(fifo);
    unlink(ctl);
    unlink(PID_FILE);
    unlink(STATE_FILE);
    puts("test_settings_charge: OK");
    return 0;
}
