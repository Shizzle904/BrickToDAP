/* Adaptive clock inside the daemon: the real control-line handler, the real IPC senders and the
 * real power.conf code, with the hardware replaced by a few variables.
 * daemon_main.c is found through -Idaemons/powertuner/src. */
#define main powertuner_daemon_main
#include "daemon_main.c"
#undef main

#include <assert.h>
#include <stdarg.h>

static uint32_t now = 100000;
static int cpu_khz = 2000000, cpu_cores = 4, cpu_uv = 0;
static int dim_on, bl = 100, eco_on, tuned = -1;
static BpThermalMode thermal = BP_THERMAL_STOCK;

static const int k_step[] = { 0, 408000, 600000, 816000, 1008000, 1200000, 1416000, 1608000, 1800000, 2000000 };

uint32_t bp_now_ms(void) { return now; }
int  bp_dim_is_active(void) { return dim_on; }
int  bp_disp_get_brightness(void) { return bl; }
int  bp_cpu_freq_step_count(void) { return 10; }
int  bp_cpu_freq_step_khz(int i) { return (i > 0 && i < 10) ? k_step[i] : 0; }
void bp_cpu_freq_set_step(int i) { cpu_khz = bp_cpu_freq_step_khz(i); }
int  bp_cpu_freq_get_step(void) { for (int i = 1; i < 10; i++) if (k_step[i] == cpu_khz) return i; return 0; }
void bp_cpu_cores_set(int c) { cpu_cores = c; }
int  bp_cpu_cores_get(void) { return cpu_cores; }
int  bp_cpu_uv_set_steps(int s) { cpu_uv = s; return 0; }
int  bp_cpu_uv_get_steps(void) { return cpu_uv; }
int  bp_cpu_uv_set_tier(BpUvTier t) { (void)t; return 0; }
int  bp_cpu_uv_steps_for_tier(int khz, BpUvTier t) { (void)khz; return (int)t; }
void bp_tune_apply_preset(BpTunePreset p) { tuned = (int)p; cpu_khz = 2000000; cpu_cores = 4; cpu_uv = 0; }
void bp_eco_apply_screen_off(void) { eco_on = 1; cpu_khz = 600000; cpu_cores = 3; }
void bp_eco_restore_screen_on(BpTunePreset p) { (void)p; eco_on = 0; }
void bp_eco_set_mode(BpEcoMode m) { (void)m; }
void bp_eco_set_audio_floor(int khz, int cores) { (void)khz; (void)cores; }
void bp_cpu_boost_floor(int khz, int cores, BpUvTier t) { (void)t; if (khz > cpu_khz) cpu_khz = khz; if (cores > cpu_cores) cpu_cores = cores; }
int  bp_bt_stream_floor_check(int *k, int *c) { *k = *c = 0; return 0; }
BpThermalMode bp_thermal_get_mode(void) { return thermal; }
void bp_thermal_set_mode(BpThermalMode m) { thermal = m; }
/* Reached by "reload": language, theme, fonts and the charger are not under test */
int  bu_lang_reload(void) { return 0; }
int  bu_theme_reload_if_changed(void) { return 0; }
void osd_render_invalidate_fonts(void) { }
int  bp_pmic_set_charge_enable(int on) { (void)on; return 0; }
int  bp_pmic_battery_is_charging(void) { return 0; }

static DaemonCtx ctx;

static void send_line(const char *fmt, ...) {
    char line[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    handle_ctl_line(&ctx, line);
    adapt_step(&ctx);   /* the main loop does this after draining the pipe */
}

static void wait_ms(uint32_t ms) { now += ms; adapt_step(&ctx); }

/* Past the boost and the lowering delay */
static void settle(void) { wait_ms(AD_CHANGE_MS + 1); wait_ms(AD_DOWN_MS + 1); }

static int file_has(const char *path, const char *text) {
    char buf[1024] = "";
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = 0;
    fclose(f);
    return strstr(buf, text) != NULL;
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    int me = (int)getpid();
    unlink(PT_CONF_TMP_PATH);
    ctx.screen_on_preset = BP_TUNE_STOCK;
    ctx.uv_tier = BP_UV_RECOMMENDED;
    ctx.eco_mode = BP_ECO_BALANCED;

    /* Off by default: declarations change nothing */
    send_line("adapt %d 1 408000 2", me);
    assert(!ctx.ad_applied && cpu_khz == 2000000);

    /* Switched on: takes over, persisted, published */
    send_line("adaptive 1");
    assert(ctx.ad_applied);
    settle();
    assert(cpu_khz == 600000 && cpu_cores == 2);
    assert(cpu_uv == (int)BP_UV_RECOMMENDED);
    assert(file_has(PT_CONF_TMP_PATH, "adaptive=1"));
    assert(file_has(PT_STATE_PATH, "\"ad_active\":1") && file_has(PT_STATE_PATH, "\"ad_khz\":600000"));
    DaemonCtx other;
    memset(&other, 0, sizeof(other));
    load_power_conf(&other);
    assert(other.adaptive == 1);

    /* A clock without a validated undervolt point runs at stock voltage */
    send_line("adapt %d 1 1416000 4", me);
    settle();
    assert(cpu_khz == 1416000 && cpu_cores == 4 && cpu_uv == 0);

    /* Underruns push one step up */
    send_line("adapt_xrun %d 2", me);
    assert(cpu_khz == 1608000 && file_has(PT_STATE_PATH, "\"xruns\":2"));

    /* Screen lit and the declaring app is in the background: hands off, preset back */
    tuned = -1;
    send_line("adapt %d 0 816000 4", me);
    assert(!ctx.ad_applied && tuned == BP_TUNE_STOCK && cpu_khz == 2000000);

    /* Dimmed: it counts again */
    dim_on = 1;
    send_line("adapt %d 0 816000 4", me);
    settle();
    assert(ctx.ad_applied && cpu_khz == 816000);
    dim_on = 0;

    /* Screen off: eco gives way to the adaptive clock, and gets the CPU back when it expires */
    bl = 0;
    send_line("check_screen");
    assert(ctx.screen_is_off && ctx.ad_applied && !eco_on && cpu_khz == 816000);
    wait_ms(AD_TTL_MS + 1);
    assert(!ctx.ad_applied && eco_on);
    bl = 100;
    check_screen_eco(&ctx, bl);
    assert(!ctx.screen_is_off && !eco_on);

    /* A clock picked by hand inside a player wins, then the adaptive clock resumes */
    send_line("adapt %d 1 408000 2", me);
    settle();
    set_app_tune(&ctx, 1200000, 4, 0, me);
    adapt_step(&ctx);
    assert(!ctx.ad_applied && cpu_khz == 1200000);
    set_app_tune(&ctx, 0, 0, 0, me);
    wait_ms(1);
    assert(ctx.ad_applied);
    send_line("adapt %d 1 408000 2", me);   /* apps repeat every 5 s */
    settle();
    assert(cpu_khz == 600000);

    /* A player that only sends audio_floor keeps its floor */
    send_line("audio_floor 1200000 4 %d", me + 1);
    assert(cpu_khz == 1200000 && cpu_cores == 4);
    send_line("audio_floor 0 0 %d", me + 1);
    send_line("adapt %d 1 408000 2", me);
    settle();
    assert(cpu_khz == 600000);

    /* The receiver's steady declaration: no boost, no third core */
    send_line("adapt %d 1 408000 2", me);
    send_line("adapt %d 1 816000 2 1", me);
    assert(cpu_khz == 816000 && cpu_cores == 2);
    send_line("adapt %d 1 408000 2 1", me);
    assert(cpu_khz == 600000);

    /* Declarations of a dead process are dropped */
    send_line("adapt 999999999 1 2000000 4");
    assert(cpu_khz == 2000000);
    reap_app_tune(&ctx);
    send_line("adapt %d 1 408000 2", me);
    settle();
    assert(cpu_khz == 600000 && !ad_has_pid(&ctx.ad, 999999999));

    /* Picking a preset turns it off, and that is persisted */
    tuned = -1;
    send_line("tune %d", (int)BP_TUNE_BALANCED);
    assert(!ctx.adaptive && !ctx.ad_applied && tuned == BP_TUNE_BALANCED);
    assert(!file_has(PT_CONF_TMP_PATH, "adaptive=1"));

    /* Settings writes power.conf and says reload */
    send_line("adaptive 1");
    assert(ctx.ad_applied);
    FILE *f = fopen(PT_CONF_TMP_PATH, "w");
    assert(f);
    fprintf(f, "screen_on_preset=%d\nuv_tier=2\neco_mode=2\nthermal_mode=0\n", (int)BP_TUNE_STOCK);
    fclose(f);
    send_line("reload");
    assert(!ctx.adaptive && !ctx.ad_applied);

    /* The messages the apps really send are understood */
    char fifo_path[BI_MAX_PATH], buf[256];
    snprintf(fifo_path, sizeof(fifo_path), "%s/powertuner.ctl", bi_get_runtime_dir());
    unlink(fifo_path);
    assert(mkfifo(fifo_path, 0600) == 0);
    int fd = open(fifo_path, O_RDWR | O_NONBLOCK);
    assert(fd >= 0);
    memset(&ctx.ad, 0, sizeof(ctx.ad));
    bi_powertuner_adapt(816000, 4, 1);
    bi_powertuner_adapt_boost(1200000, 1500);
    bi_powertuner_adapt_xruns(3);
    bi_powertuner_adapt(816000, 4, 1);   /* unchanged: not sent again */
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    assert(n > 0);
    buf[n] = 0;
    int lines = 0;
    for (char *p = strtok(buf, "\n"); p; p = strtok(NULL, "\n"), lines++) handle_ctl_line(&ctx, p);
    assert(lines == 3 && ad_has_pid(&ctx.ad, me) && ctx.ad.xruns == 3 && ctx.ad.boost_khz >= 1200000);
    close(fd);
    unlink(fifo_path);
    unlink(PT_CONF_TMP_PATH);
    unlink(PT_STATE_PATH);

    printf("test_adaptive_daemon: OK\n");
    return 0;
}
