#define _POSIX_C_SOURCE 200809L

#include "bp_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/joystick.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef SW_TABLET_MODE
#define SW_TABLET_MODE 0x01
#endif

#define BRICK_DEADZONE         16000
#define BRICK_AXIS_L2          2
#define BRICK_AXIS_R2          5
#define BP_OVERLAY_ACTIVE_PATH "/tmp/pt_overlay.active"
#define BP_OVERLAY_SEQ_PATH    "/tmp/pt_overlay.seq"
#define BP_MENU_TAP_MAX_MS     450u

static const int g_js_btn_map[BP_BTN_COUNT] = {
    -1, /* BP_BTN_UP */
    -1, /* BP_BTN_DOWN */
    -1, /* BP_BTN_LEFT */
    -1, /* BP_BTN_RIGHT */
    1,  /* BP_BTN_A */
    0,  /* BP_BTN_B */
    3,  /* BP_BTN_X */
    2,  /* BP_BTN_Y */
    4,  /* BP_BTN_L1 */
    5,  /* BP_BTN_R1 */
    -1, /* BP_BTN_L2 (axis 2) */
    -1, /* BP_BTN_R2 (axis 5) */
    6,  /* BP_BTN_SELECT */
    7,  /* BP_BTN_START */
    8,  /* BP_BTN_MENU */
    9,  /* BP_BTN_F1: the key sends BTN_THUMBL (L3) */
    10, /* BP_BTN_F2: the key sends BTN_THUMBR (R3) */
    -1  /* BP_BTN_FN (evdev SW_TABLET_MODE + gpio243) */
};

static int      g_js_fd = -1;
static uint32_t g_js_btn_mask = 0;
static int      g_js_ax_prev[16];
static int      g_js_trig_prev[2];
static uint32_t g_bg_hk_cooldown_until = 0;

/* Chord-aware foreground MENU shielding */
static int      g_menu_pending = 0;
static int      g_menu_chorded = 0;
static uint32_t g_menu_down_ms = 0;
static uint32_t g_menu_down_seq = 0;
static uint32_t g_last_seen_ov_seq = 0;

/* Optional auxiliary evdev node + gpio243 for F1 / F2 / FN physical switch */
static int      g_aux_fd = -1;
static int      g_fn_state = 0;
static int      g_hold_active = 0;
static int      g_fn_gpio_ok = 0;
static uint32_t g_fn_gpio_last_poll = 0;

/* Overlay exclusive grab on TRIMUI Player1 */
static int      g_ov_fd = -1;
static int      g_ov_owned = 0;
static int      g_ov_menu_held = 0;
static int      g_ov_select_held = 0;
static int      g_ov_b_held = 0;
static int      g_ov_hat_prev[2];
static int      g_ov_stick_prev[2];
static int      g_ov_trig_prev[2];
static int      g_ov_trig_thresh[2] = { 128, 128 };
static uint32_t g_ov_open_ms = 0;
static BpButton g_ov_rep_btn = BP_BTN_COUNT;
static uint32_t g_ov_rep_next_ms = 0;

static uint32_t read_overlay_seq(void) {
    static uint32_t        s_cached_seq = 0;
    static int             s_seq_valid = 0;
    static struct timespec s_seq_mtim = {0};
    static ino_t           s_seq_ino = 0;
    static off_t           s_seq_size = -1;

    struct stat st;
    if (stat(BP_OVERLAY_SEQ_PATH, &st) != 0) {
        s_seq_valid = 0;
        s_cached_seq = 0;
        return 0;
    }
    if (s_seq_valid &&
        st.st_ino == s_seq_ino &&
        st.st_size == s_seq_size &&
        st.st_mtim.tv_sec == s_seq_mtim.tv_sec &&
        st.st_mtim.tv_nsec == s_seq_mtim.tv_nsec) {
        return s_cached_seq;
    }
    FILE *f = fopen(BP_OVERLAY_SEQ_PATH, "r");
    if (!f) return s_cached_seq;
    char buf[32] = "";
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    s_cached_seq = (uint32_t)strtoul(buf, NULL, 10);
    s_seq_mtim = st.st_mtim;
    s_seq_ino = st.st_ino;
    s_seq_size = st.st_size;
    s_seq_valid = 1;
    return s_cached_seq;
}

static void bump_overlay_seq(void) {
    uint32_t seq = read_overlay_seq() + 1u;
    if (seq == 0) seq = 1u;
    char tmp[64];
    snprintf(tmp, sizeof(tmp), "%s.tmp", BP_OVERLAY_SEQ_PATH);
    FILE *f = fopen(tmp, "w");
    if (f) {
        fprintf(f, "%u\n", (unsigned)seq);
        fclose(f);
        rename(tmp, BP_OVERLAY_SEQ_PATH);
    }
}

static void touch_overlay_active(int on) {
    if (on) {
        int fd = open(BP_OVERLAY_ACTIVE_PATH, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (fd >= 0) close(fd);
    } else {
        unlink(BP_OVERLAY_ACTIVE_PATH);
    }
}

static void reset_menu_chord_state(void) {
    g_menu_pending = 0;
    g_menu_chorded = 0;
    g_menu_down_ms = 0;
    g_menu_down_seq = 0;
}

static BpInputConfig g_in_cfg;
static int           g_cfg_inited = 0;

void bp_input_config_default(BpInputConfig *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->fn_action = BP_FN_BOTH;
    cfg->f1_action = BP_QK_BRIGHTNESS_CYCLE;
    cfg->f2_action = BP_QK_NONE;
}

/* Config strings; "screen_off" is the historical name of the dim action */
static BpFnAction parse_fn_action(const char *s) {
    if (strcmp(s, "hold") == 0)       return BP_FN_HOLD;
    if (strcmp(s, "screen_off") == 0 || strcmp(s, "dim") == 0) return BP_FN_SCREEN_OFF;
    if (strcmp(s, "none") == 0)       return BP_FN_NONE;
    if (strcmp(s, "blank") == 0)      return BP_FN_BLANK;
    if (strcmp(s, "blank_hold") == 0) return BP_FN_BLANK_HOLD;
    if (strcmp(s, "pause") == 0)      return BP_FN_PAUSE;
    return BP_FN_BOTH;
}

static const char *fn_action_str(BpFnAction a) {
    switch (a) {
    case BP_FN_HOLD:       return "hold";
    case BP_FN_SCREEN_OFF: return "screen_off";
    case BP_FN_NONE:       return "none";
    case BP_FN_BLANK:      return "blank";
    case BP_FN_BLANK_HOLD: return "blank_hold";
    case BP_FN_PAUSE:      return "pause";
    default:               return "both";
    }
}

int bp_fn_action_holds(BpFnAction a) {
    return a == BP_FN_HOLD || a == BP_FN_BOTH || a == BP_FN_BLANK_HOLD;
}
int bp_fn_action_dims(BpFnAction a) {
    return a == BP_FN_SCREEN_OFF || a == BP_FN_BOTH;
}
int bp_fn_action_blanks(BpFnAction a) {
    return a == BP_FN_BLANK || a == BP_FN_BLANK_HOLD;
}
int bp_fn_action_pauses(BpFnAction a) {
    return a == BP_FN_PAUSE;
}

static const struct { BpQuickKeyAction a; const char *s; } QK_NAMES[] = {
    { BP_QK_BRIGHTNESS_CYCLE, "brightness_cycle" },
    { BP_QK_ROUTE_CYCLE,      "route_cycle" },
    { BP_QK_DIM_TOGGLE,       "dim_toggle" },
    { BP_QK_SKIN_CYCLE,       "skin_cycle" },
    { BP_QK_PALETTE_CYCLE,    "palette_cycle" },
    { BP_QK_PLAY_TOGGLE,      "play_toggle" },
    { BP_QK_NEXT_TRACK,       "next_track" },
    { BP_QK_PREV_TRACK,       "prev_track" },
    { BP_QK_SCREEN_OFF,       "screen_off" },
    { BP_QK_RESUME_PLAYER,    "resume_player" },
    { BP_QK_QUICK_MENU,       "quick_menu" },
    { BP_QK_MTP_TOGGLE,       "mtp_toggle" },
    { BP_QK_CUSTOM,           "custom" }
};

static BpQuickKeyAction parse_qk_action(const char *s) {
    for (size_t i = 0; i < sizeof(QK_NAMES) / sizeof(QK_NAMES[0]); i++) {
        if (strcmp(s, QK_NAMES[i].s) == 0) return QK_NAMES[i].a;
    }
    return BP_QK_NONE;
}

static const char *qk_action_str(BpQuickKeyAction a) {
    for (size_t i = 0; i < sizeof(QK_NAMES) / sizeof(QK_NAMES[0]); i++) {
        if (QK_NAMES[i].a == a) return QK_NAMES[i].s;
    }
    return "none";
}

int bp_input_config_load(const char *path, BpInputConfig *cfg) {
    if (!cfg) return -1;
    bp_input_config_default(cfg);
    if (!path || !path[0]) path = "/mnt/SDCARD/System/bricktodap/input.conf";

    FILE *f = fopen(path, "r");
    if (!f) return -1;

    char line[160];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#' || line[0] == ';' || line[0] == '[' ||
            line[0] == '\n' || line[0] == '\r') {
            continue;
        }
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = line;
        char *v = eq + 1;
        k[strcspn(k, " \t\r\n")] = '\0';
        while (*v == ' ' || *v == '\t') v++;
        v[strcspn(v, " \t\r\n")] = '\0';

        if (strcmp(k, "fn_action") == 0) {
            cfg->fn_action = parse_fn_action(v);
        } else if (strcmp(k, "f1_action") == 0) {
            cfg->f1_action = parse_qk_action(v);
        } else if (strcmp(k, "f2_action") == 0) {
            cfg->f2_action = parse_qk_action(v);
        }
    }
    fclose(f);
    return 0;
}

int bp_input_config_save(const char *path, const BpInputConfig *cfg) {
    if (!cfg) return -1;
    if (!path || !path[0]) path = "/mnt/SDCARD/System/bricktodap/input.conf";
    char tmp[300];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    int rc = fprintf(f,
        "# BrickToDAP Input Configuration (LF)\n"
        "[input]\n"
        "fn_action = %s\n"
        "f1_action = %s\n"
        "f2_action = %s\n",
        fn_action_str(cfg->fn_action),
        qk_action_str(cfg->f1_action),
        qk_action_str(cfg->f2_action));
    if (fflush(f) != 0 || fsync(fileno(f)) != 0 || fclose(f) != 0 || rc < 0) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

void bp_input_set_config(const BpInputConfig *cfg) {
    if (!cfg) return;
    g_in_cfg = *cfg;
    g_cfg_inited = 1;
}

void bp_input_get_config(BpInputConfig *out) {
    if (!out) return;
    if (!g_cfg_inited) {
        bp_input_config_default(&g_in_cfg);
        g_cfg_inited = 1;
    }
    *out = g_in_cfg;
}

/* -------- brightness action auto-repeat -------- */
#define BL_REPEAT_DELAY_MS 400
#define BL_REPEAT_MS       150
#define BL_REPEAT_STALE_MS 1000   /* the loop was away (an app was launched): forget the hold */

static BpButton g_rep_btn = BP_BTN_COUNT;
static uint32_t g_rep_next_ms = 0;
static unsigned int g_qk_suppress = 0u;

void bp_input_set_qk_suppress(unsigned int mask) {
    g_qk_suppress = mask & (BP_QK_SUPPRESS_F1 | BP_QK_SUPPRESS_F2);
    if ((g_rep_btn == BP_BTN_F1 && (g_qk_suppress & BP_QK_SUPPRESS_F1)) ||
        (g_rep_btn == BP_BTN_F2 && (g_qk_suppress & BP_QK_SUPPRESS_F2))) {
        g_rep_btn = BP_BTN_COUNT;
    }
}

static void probe_aux_evdev_once(void);
static int  read_fn_gpio(int *out_val);

/* Asked from the kernel, so a release can never be missed */
static int quick_key_down(BpButton btn) {
    if (g_aux_fd < 0) probe_aux_evdev_once();
    if (g_aux_fd < 0) return 0;
    const int bpl = 8 * (int)sizeof(unsigned long);
    unsigned long bits[KEY_CNT / (8 * sizeof(unsigned long)) + 1];
    memset(bits, 0, sizeof(bits));
    if (ioctl(g_aux_fd, EVIOCGKEY(sizeof(bits)), bits) < 0) return 0;
    int pad = (btn == BP_BTN_F1) ? BTN_THUMBL : BTN_THUMBR;
    int kbd = (btn == BP_BTN_F1) ? KEY_F1 : KEY_F2;
    return ((bits[pad / bpl] >> (pad % bpl)) & 1UL) || ((bits[kbd / bpl] >> (kbd % bpl)) & 1UL);
}

/* Dimmed, blanked or locked: the brightness key must do nothing, like every other key. The lever is read
 * live because an app started while it is already on never gets a change event for it. */
static int quick_key_blocked(void) {
    if (g_hold_active || bp_is_screen_off() || bp_dim_is_active()) return 1;
    int lever = g_fn_state;
    (void)read_fn_gpio(&lever);
    return lever && bp_fn_action_holds(g_in_cfg.fn_action);
}

static int bl_at_end(int raw) {
    return raw <= bp_bl_level_value(0) || raw >= bp_bl_level_value(BP_BL_LEVELS - 1);
}

int bp_quick_key_repeat(void) {
    if (g_rep_btn == BP_BTN_COUNT) return -1;
    uint32_t now = bp_now_ms();
    int32_t late = (int32_t)(now - g_rep_next_ms);
    if (late > BL_REPEAT_STALE_MS || quick_key_blocked() || !quick_key_down(g_rep_btn)) {
        g_rep_btn = BP_BTN_COUNT;
        return -1;
    }
    if (late >= 0) {
        /* A hold stops at the darkest / brightest level; the next press turns around */
        if (bl_at_end(bp_disp_cycle_brightness())) {
            g_rep_btn = BP_BTN_COUNT;
            return -1;
        }
        g_rep_next_ms = now + BL_REPEAT_MS;
    }
    return (int)(g_rep_next_ms - now);
}

int bp_quick_key_brightness(BpButton btn) {
    if (btn != BP_BTN_F1 && btn != BP_BTN_F2) return 0;
    if (btn == BP_BTN_F1 && (g_qk_suppress & BP_QK_SUPPRESS_F1)) return 0;
    if (btn == BP_BTN_F2 && (g_qk_suppress & BP_QK_SUPPRESS_F2)) return 0;
    BpInputConfig cfg;
    if (!g_cfg_inited) {
        (void)bp_input_config_load(NULL, &g_in_cfg);   /* leaves the defaults if there is no file */
        g_cfg_inited = 1;
    }
    cfg = g_in_cfg;
    if ((btn == BP_BTN_F1 ? cfg.f1_action : cfg.f2_action) != BP_QK_BRIGHTNESS_CYCLE) return 0;
    if (quick_key_blocked()) {
        g_rep_btn = BP_BTN_COUNT;
        return 1;   /* swallowed, so no app acts on it either */
    }
    int raw = bp_disp_cycle_brightness();
    g_rep_btn = bl_at_end(raw) ? BP_BTN_COUNT : btn;
    g_rep_next_ms = bp_now_ms() + BL_REPEAT_DELAY_MS;
    return 1;
}

static int read_fn_gpio(int *out_val) {
    char buf[16] = "";
    if (!bp_sysfs_read("/sys/class/gpio/gpio243/value", buf, sizeof(buf))) {
        return -1;
    }
    if (buf[0] == '0' || buf[0] == '1') {
        if (out_val) *out_val = (buf[0] == '1') ? 1 : 0;
        return 0;
    }
    return -1;
}

static void probe_aux_evdev_once(void) {
    if (g_aux_fd >= 0) return;
    int fallback_fd = -1;
    for (int i = 0; i < 16; i++) {
        char path[64], name[128] = "";
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        if (ioctl(fd, EVIOCGNAME(sizeof(name)), name) >= 0) {
            if (strstr(name, "TRIMUI Player1") != NULL) {
                if (fallback_fd >= 0) close(fallback_fd);
                g_aux_fd = fd;
                return;
            }
            if (fallback_fd < 0 &&
                (strstr(name, "gpio") || strstr(name, "trimui-key") || strstr(name, "fn"))) {
                fallback_fd = fd;
                continue;
            }
        }
        close(fd);
    }
    if (fallback_fd >= 0) g_aux_fd = fallback_fd;
}

void bp_input_internal_init(void) {
    if (!g_cfg_inited) {
        if (bp_input_config_load("/mnt/SDCARD/System/bricktodap/input.conf", &g_in_cfg) != 0) {
            bp_input_config_default(&g_in_cfg);
        }
        g_cfg_inited = 1;
    }
    bp_js0_open();
    probe_aux_evdev_once();

    int gv = 0;
    if (read_fn_gpio(&gv) == 0) {
        g_fn_gpio_ok = 1;
        g_fn_state = gv;
        g_fn_gpio_last_poll = bp_now_ms();
    } else if (g_aux_fd >= 0) {
        unsigned long sw_bits[2] = {0};
        if (ioctl(g_aux_fd, EVIOCGSW(sizeof(sw_bits)), sw_bits) >= 0) {
            g_fn_state = ((sw_bits[0] & (1UL << SW_TABLET_MODE)) != 0);
        }
    }
}

void bp_input_internal_shutdown(void) {
    bp_overlay_grab_stop();
    bp_js0_close();
    if (g_aux_fd >= 0) {
        close(g_aux_fd);
        g_aux_fd = -1;
    }
    g_fn_gpio_ok = 0;
}

int bp_js0_open(void) {
    if (g_js_fd >= 0) return 0;
    g_js_fd = open("/dev/input/js0", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    g_js_btn_mask = 0;
    memset(g_js_ax_prev, 0, sizeof(g_js_ax_prev));
    memset(g_js_trig_prev, 0, sizeof(g_js_trig_prev));
    reset_menu_chord_state();
    g_last_seen_ov_seq = read_overlay_seq();
    if (g_js_fd >= 0) {
        struct js_event ev;
        while (read(g_js_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
            if (g_js_btn_map[BP_BTN_FN] >= 0 &&
                (ev.type & JS_EVENT_INIT) &&
                (ev.type & ~JS_EVENT_INIT) == JS_EVENT_BUTTON &&
                ev.number == (uint8_t)g_js_btn_map[BP_BTN_FN]) {
                g_fn_state = (ev.value != 0);
            }
        }
        return 0;
    }
    return -1;
}

void bp_js0_close(void) {
    if (g_js_fd >= 0) {
        close(g_js_fd);
        g_js_fd = -1;
    }
    g_js_btn_mask = 0;
    g_qk_suppress = 0u;
    g_rep_btn = BP_BTN_COUNT;
    reset_menu_chord_state();
}

void bp_input_aux_close_or_drain(int fg_entering) {
    if (fg_entering) {
        if (g_aux_fd < 0) probe_aux_evdev_once();
        if (g_aux_fd >= 0) {
            struct input_event ev;
            while (read(g_aux_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {}
        }
    } else if (g_aux_fd >= 0) {
        close(g_aux_fd);
        g_aux_fd = -1;
    }
}

void bp_js0_drain(void) {
    if (g_js_fd < 0) return;
    struct js_event ev;
    while (read(g_js_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {}
    g_js_btn_mask = 0;
    memset(g_js_ax_prev, 0, sizeof(g_js_ax_prev));
    memset(g_js_trig_prev, 0, sizeof(g_js_trig_prev));
    reset_menu_chord_state();
    g_last_seen_ov_seq = read_overlay_seq();
}

static void poll_aux_evdev(BpInputEvent *out, int max_ev, int *cnt) {
    if (!out || !cnt) return;
    if (g_aux_fd >= 0) {
        struct input_event ev;
        while (*cnt < max_ev) {
            ssize_t n = read(g_aux_fd, &ev, sizeof(ev));
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                close(g_aux_fd);
                g_aux_fd = -1;
                break;
            }
            if (n != (ssize_t)sizeof(ev)) break;
            if (ev.type == EV_KEY && ev.value == 1) {
                if (ev.code == KEY_F1) {
                    out[*cnt].kind = BP_EV_PRESS;
                    out[*cnt].btn  = BP_BTN_F1;
                    out[*cnt].value = 1;
                    (*cnt)++;
                } else if (ev.code == KEY_F2) {
                    out[*cnt].kind = BP_EV_PRESS;
                    out[*cnt].btn  = BP_BTN_F2;
                    out[*cnt].value = 1;
                    (*cnt)++;
                } else if (ev.code == KEY_FN) {
                    g_fn_state = !g_fn_state;
                    out[*cnt].kind = BP_EV_FN_CHANGED;
                    out[*cnt].btn  = BP_BTN_FN;
                    out[*cnt].value = g_fn_state;
                    (*cnt)++;
                }
            } else if (ev.type == EV_SW &&
                       (ev.code == SW_TABLET_MODE || ev.code == SW_RFKILL_ALL || ev.code == 0x0f)) {
                int nv = (ev.value != 0);
                int gv = 0;
                if (g_fn_gpio_ok && read_fn_gpio(&gv) == 0) {
                    nv = gv;
                    g_fn_gpio_last_poll = bp_now_ms();
                }
                if (nv != g_fn_state) {
                    g_fn_state = nv;
                    out[*cnt].kind = BP_EV_FN_CHANGED;
                    out[*cnt].btn  = BP_BTN_FN;
                    out[*cnt].value = nv;
                    (*cnt)++;
                }
            }
        }
    }
    if (g_fn_gpio_ok && *cnt < max_ev) {
        uint32_t now = bp_now_ms();
        uint32_t iv = (g_aux_fd >= 0) ? 250u : 60u;
        if ((now - g_fn_gpio_last_poll) >= iv) {
            g_fn_gpio_last_poll = now;
            int gv = 0;
            if (read_fn_gpio(&gv) == 0 && gv != g_fn_state) {
                g_fn_state = gv;
                out[*cnt].kind  = BP_EV_FN_CHANGED;
                out[*cnt].btn   = BP_BTN_FN;
                out[*cnt].value = gv;
                (*cnt)++;
            }
        }
    }
}

int bp_js0_poll_fg(BpInputEvent *out, int max_ev) {
    if (g_js_fd < 0) (void)bp_js0_open();
    if (!out || max_ev <= 0) return 0;
    (void)bp_quick_key_repeat();

    int cnt = 0;
    uint32_t cur_ov_seq = read_overlay_seq();
    if (cur_ov_seq != g_last_seen_ov_seq && access(BP_OVERLAY_ACTIVE_PATH, F_OK) != 0) {
        g_last_seen_ov_seq = cur_ov_seq;
        g_js_btn_mask = 0;
        memset(g_js_ax_prev, 0, sizeof(g_js_ax_prev));
        memset(g_js_trig_prev, 0, sizeof(g_js_trig_prev));
        reset_menu_chord_state();
    }

    if (g_js_fd >= 0) {
        struct js_event ev;
        while (cnt < max_ev) {
            ssize_t n = read(g_js_fd, &ev, sizeof(ev));
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                bp_js0_close();
                break;
            }
            if (n != (ssize_t)sizeof(ev)) break;
            if (ev.type & JS_EVENT_INIT) continue;

            uint8_t type = ev.type & ~JS_EVENT_INIT;
            if (type == JS_EVENT_BUTTON) {
                if (ev.number < 32) {
                    uint32_t bit = 1u << ev.number;
                    if (ev.value) g_js_btn_mask |= bit;
                    else          g_js_btn_mask &= ~bit;
                }
                if (g_js_btn_map[BP_BTN_FN] >= 0 && ev.number == (uint8_t)g_js_btn_map[BP_BTN_FN]) {
                    int nv = (ev.value != 0);
                    if (nv != g_fn_state) {
                        g_fn_state = nv;
                        out[cnt].kind  = BP_EV_FN_CHANGED;
                        out[cnt].btn   = BP_BTN_FN;
                        out[cnt].value = nv;
                        cnt++;
                    }
                    continue;
                }
                /* Defer MENU until release so chords (MENU+START / MENU+SELECT) never leak MENU */
                if (g_js_btn_map[BP_BTN_MENU] >= 0 && ev.number == (uint8_t)g_js_btn_map[BP_BTN_MENU]) {
                    if (ev.value) {
                        g_menu_pending  = 1;
                        g_menu_chorded  = 0;
                        g_menu_down_ms  = bp_now_ms();
                        g_menu_down_seq = read_overlay_seq();
                    } else if (g_menu_pending) {
                        uint32_t held_ms     = bp_now_ms() - g_menu_down_ms;
                        int      ov_happened = (read_overlay_seq() != g_menu_down_seq);
                        int      should_fire = (!g_menu_chorded && !ov_happened && held_ms <= BP_MENU_TAP_MAX_MS);
                        reset_menu_chord_state();
                        if (should_fire && access(BP_OVERLAY_ACTIVE_PATH, F_OK) != 0) {
                            out[cnt].kind  = BP_EV_PRESS;
                            out[cnt].btn   = BP_BTN_MENU;
                            out[cnt].value = 1;
                            cnt++;
                        }
                    }
                    continue;
                }
                if (ev.value) {
                    int menu_active = ((g_js_btn_mask & (1u << 8)) != 0) || g_menu_pending;
                    if (g_menu_pending) g_menu_chorded = 1;
                    /* Never deliver START or SELECT while MENU is down or pending chord */
                    if (menu_active && (ev.number == (uint8_t)g_js_btn_map[BP_BTN_START] ||
                                        ev.number == (uint8_t)g_js_btn_map[BP_BTN_SELECT])) {
                        /* ... except as the MENU+START chord, which is its own event */
                        if (ev.number == (uint8_t)g_js_btn_map[BP_BTN_START]) {
                            out[cnt].kind  = BP_EV_MENU_START;
                            out[cnt].btn   = BP_BTN_START;
                            out[cnt].value = 1;
                            cnt++;
                        }
                        continue;
                    }
                    for (int i = BP_BTN_A; i < BP_BTN_FN; i++) {
                        if (g_js_btn_map[i] == (int)ev.number) {
                            out[cnt].kind  = BP_EV_PRESS;
                            out[cnt].btn   = (BpButton)i;
                            out[cnt].value = 1;
                            cnt++;
                            break;
                        }
                    }
                }
            } else if (type == JS_EVENT_AXIS) {
                int a = (int)ev.number;
                if (a == BRICK_AXIS_L2 || a == BRICK_AXIS_R2) {
                    int idx = (a == BRICK_AXIS_R2) ? 1 : 0;
                    int pressed = (ev.value > BRICK_DEADZONE);
                    if (pressed && g_menu_pending) g_menu_chorded = 1;
                    if (pressed && !g_js_trig_prev[idx]) {
                        g_js_trig_prev[idx] = 1;
                        out[cnt].kind  = BP_EV_PRESS;
                        out[cnt].btn   = (a == BRICK_AXIS_L2) ? BP_BTN_L2 : BP_BTN_R2;
                        out[cnt].value = ev.value;
                        cnt++;
                    } else if (!pressed) {
                        g_js_trig_prev[idx] = 0;
                    }
                } else if (a == 0 || a == 1 || a == 6 || a == 7) {
                    int is_y = (a == 1 || a == 7);
                    int s = (ev.value > BRICK_DEADZONE) ? 1
                          : (ev.value < -BRICK_DEADZONE) ? -1 : 0;
                    if (s != 0 && g_menu_pending) g_menu_chorded = 1;
                    if (s != g_js_ax_prev[a]) {
                        if (s == -1) {
                            out[cnt].kind  = BP_EV_DIR_PRESS;
                            out[cnt].btn   = is_y ? BP_BTN_UP : BP_BTN_LEFT;
                            out[cnt].value = 1;
                            cnt++;
                        } else if (s == 1) {
                            out[cnt].kind  = BP_EV_DIR_PRESS;
                            out[cnt].btn   = is_y ? BP_BTN_DOWN : BP_BTN_RIGHT;
                            out[cnt].value = 1;
                            cnt++;
                        } else {
                            out[cnt].kind  = BP_EV_DIR_RELEASE;
                            out[cnt].btn   = is_y ? ((g_js_ax_prev[a] < 0) ? BP_BTN_UP : BP_BTN_DOWN)
                                                  : ((g_js_ax_prev[a] < 0) ? BP_BTN_LEFT : BP_BTN_RIGHT);
                            out[cnt].value = 0;
                            cnt++;
                        }
                        g_js_ax_prev[a] = s;
                    }
                }
            }
        }
    }

    /* Filter js0 events if HOLD is active BEFORE poll_aux_evdev so FN_CHANGED/F1/F2 never starve */
    if (g_hold_active) {
        int keep = 0;
        for (int i = 0; i < cnt; i++) {
            if (out[i].kind == BP_EV_FN_CHANGED || out[i].kind == BP_EV_QUIT) {
                out[keep++] = out[i];
            }
        }
        cnt = keep;
    }

    poll_aux_evdev(out, max_ev, &cnt);

    if (g_hold_active) {
        int keep = 0;
        for (int i = 0; i < cnt; i++) {
            if (out[i].kind == BP_EV_FN_CHANGED || out[i].kind == BP_EV_QUIT) {
                out[keep++] = out[i];
            }
        }
        cnt = keep;
    }

    /* Brightness is handled here so it works on every page of every app */
    int keep = 0;
    for (int i = 0; i < cnt; i++) {
        if (out[i].kind == BP_EV_PRESS && bp_quick_key_brightness(out[i].btn)) continue;
        out[keep++] = out[i];
    }
    return keep;
}

int bp_input_wait_timeout(int timeout_ms) {
    if (timeout_ms <= 0) return 0;
    if (g_js_fd < 0) (void)bp_js0_open();
    if (g_aux_fd < 0) probe_aux_evdev_once();

    struct pollfd pfds[3];
    nfds_t nfds = 0;
    int pwr_fd = bp_powerkey_get_fd();
    if (g_js_fd >= 0)  { pfds[nfds].fd = g_js_fd;  pfds[nfds].events = POLLIN; pfds[nfds].revents = 0; nfds++; }
    if (g_aux_fd >= 0) { pfds[nfds].fd = g_aux_fd; pfds[nfds].events = POLLIN; pfds[nfds].revents = 0; nfds++; }
    if (pwr_fd >= 0)   { pfds[nfds].fd = pwr_fd;   pfds[nfds].events = POLLIN; pfds[nfds].revents = 0; nfds++; }

    int cap = timeout_ms;
    uint32_t gpio_cap = (g_aux_fd >= 0) ? 250u : 60u;
    /* Screen off: the FN lever still wakes us through evdev, so the GPIO cross-check can relax */
    if (g_aux_fd >= 0 && bp_is_screen_off()) gpio_cap = 1000u;
    if (g_fn_gpio_ok && cap > (int)gpio_cap) cap = (int)gpio_cap;
    if (bp_powerkey_is_down() && cap > 100) cap = 100; /* Keep long-press detection accurate */
    if (g_rep_btn != BP_BTN_COUNT) {                   /* Wake for the next brightness step */
        int32_t due = (int32_t)(g_rep_next_ms - bp_now_ms());
        if (due < 1) due = 1;
        if (cap > (int)due) cap = (int)due;
    }
    if (nfds == 0) {
        bp_sleep_ms(cap);
        return 0;
    }
    int pr = poll(pfds, nfds, cap);
    return (pr > 0) ? 1 : 0;
}

int bp_js0_get_fd(void) {
    if (g_js_fd < 0) (void)bp_js0_open();
    return g_js_fd;
}

BpBgHotkey bp_js0_poll_bg_hotkey(void) {
    if (g_js_fd < 0) (void)bp_js0_open();
    if (g_js_fd < 0) return BP_HK_NONE;

    uint32_t now = bp_now_ms();
    BpBgHotkey fired = BP_HK_NONE;
    struct js_event ev;
    for (;;) {
        ssize_t n = read(g_js_fd, &ev, sizeof(ev));
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            bp_js0_close();
            break;
        }
        if (n != (ssize_t)sizeof(ev)) break;
        if ((ev.type & ~JS_EVENT_INIT) != JS_EVENT_BUTTON) continue;
        if (ev.number >= 32) continue;

        uint32_t bit = 1u << ev.number;
        if (ev.value) {
            g_js_btn_mask |= bit;
            /* MENU(8) + SELECT(6) only; START(7) with MENU belongs to the apps */
            if (!(ev.type & JS_EVENT_INIT) && (int32_t)(now - g_bg_hk_cooldown_until) >= 0) {
                int has_menu   = (g_js_btn_mask & (1u << 8)) != 0;
                int has_start  = (g_js_btn_mask & (1u << 7)) != 0;
                int has_select = (g_js_btn_mask & (1u << 6)) != 0;
                if (has_menu && has_select && !has_start && (ev.number == 6 || ev.number == 8)) {
                    fired = BP_HK_OVERLAY_MENU;
                }
            }
        } else {
            g_js_btn_mask &= ~bit;
        }
    }
    return fired;
}

int bp_input_fn_state(void) {
    return g_fn_state;
}

int bp_input_fn_poll(int *out_state) {
    static int      s_inited = 0;
    static uint32_t s_last_ms = 0;

    uint32_t now = bp_now_ms();
    if (s_last_ms != 0 && (int32_t)(now - s_last_ms) < 120) return 0;
    s_last_ms = now;

    int gv = 0;
    if (read_fn_gpio(&gv) != 0) return -1;

    if (!s_inited) {
        s_inited = 1;
        g_fn_state = gv;
        if (out_state) *out_state = gv;
        return 0;
    }
    if (gv != g_fn_state) {
        g_fn_state = gv;
        if (out_state) *out_state = gv;
        return 1;
    }
    return 0;
}

int bp_input_is_hold_active(void) {
    return g_hold_active;
}

void bp_input_set_hold(int active) {
    g_hold_active = (active != 0);
}

int bp_overlay_grab_start(void) {
    if (g_ov_fd >= 0) return 0;

    touch_overlay_active(1);
    bump_overlay_seq();

    /* Let stock keymon see real MENU UP before EVIOCGRAB, otherwise keymon stays stuck in menu_pressed=1 */
    uint32_t wait_dl = bp_now_ms() + 600u;
    while (g_js_fd >= 0 && (g_js_btn_mask & (1u << 8)) != 0 && (int32_t)(bp_now_ms() - wait_dl) < 0) {
        struct js_event jev;
        int got = 0;
        while (read(g_js_fd, &jev, sizeof(jev)) == (ssize_t)sizeof(jev)) {
            got = 1;
            if ((jev.type & JS_EVENT_INIT) == 0 && (jev.type & ~JS_EVENT_INIT) == JS_EVENT_BUTTON && jev.number < 32) {
                uint32_t bit = 1u << jev.number;
                if (jev.value) g_js_btn_mask |= bit;
                else           g_js_btn_mask &= ~bit;
            }
        }
        if (!got) {
            struct timespec ts = { 0, 10000000L };
            nanosleep(&ts, NULL);
        }
    }

    for (int i = 0; i < 16; i++) {
        char path[64], name[128] = "";
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        if (ioctl(fd, EVIOCGNAME(sizeof(name)), name) >= 0 &&
            strstr(name, "TRIMUI Player1") != NULL) {
            if (ioctl(fd, EVIOCGRAB, 1) == 0) {
                struct input_event ev;
                while (read(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {}
                g_ov_fd = fd;
                g_ov_owned = 1;
                unsigned long key_bits[64] = {0};
                if (ioctl(fd, EVIOCGKEY(sizeof(key_bits)), key_bits) >= 0) {
                    const size_t bpw = sizeof(unsigned long) * 8u;
                    g_ov_menu_held  = ((key_bits[316 / bpw] >> (316 % bpw)) & 1UL) != 0;
                    g_ov_select_held = ((key_bits[314 / bpw] >> (314 % bpw)) & 1UL) != 0;
                    g_ov_b_held     = ((key_bits[304 / bpw] >> (304 % bpw)) & 1UL) != 0;
                } else {
                    g_ov_menu_held = 0;
                    g_ov_select_held = 0;
                    g_ov_b_held = 0;
                }
                g_ov_hat_prev[0] = g_ov_hat_prev[1] = 0;
                g_ov_stick_prev[0] = g_ov_stick_prev[1] = 0;
                {
                    struct input_absinfo az, arz;
                    if (ioctl(fd, EVIOCGABS(ABS_Z), &az) == 0 && az.maximum > az.minimum) {
                        g_ov_trig_thresh[0] = (az.minimum + az.maximum) / 2;
                        g_ov_trig_prev[0] = (az.value > g_ov_trig_thresh[0]) ? 1 : 0;
                    } else {
                        g_ov_trig_thresh[0] = 128;
                        g_ov_trig_prev[0] = 0;
                    }
                    if (ioctl(fd, EVIOCGABS(ABS_RZ), &arz) == 0 && arz.maximum > arz.minimum) {
                        g_ov_trig_thresh[1] = (arz.minimum + arz.maximum) / 2;
                        g_ov_trig_prev[1] = (arz.value > g_ov_trig_thresh[1]) ? 1 : 0;
                    } else {
                        g_ov_trig_thresh[1] = 128;
                        g_ov_trig_prev[1] = 0;
                    }
                }
                g_ov_open_ms = bp_now_ms();
                g_ov_rep_btn = BP_BTN_COUNT;
                g_ov_rep_next_ms = 0;
                return 0;
            }
        }
        close(fd);
    }
    touch_overlay_active(0);
    bump_overlay_seq();
    g_ov_open_ms = bp_now_ms();
    return -1;
}

void bp_overlay_grab_stop(void) {
    int was_owned = g_ov_owned;
    if (g_ov_fd >= 0) {
        /* Drain remaining releases up to 280ms so MENU/SELECT/B never leak after close */
        uint32_t deadline = bp_now_ms() + 280u;
        while ((g_ov_menu_held || g_ov_select_held || g_ov_b_held) && (int32_t)(bp_now_ms() - deadline) < 0) {
            struct input_event ev;
            int got = 0;
            while (read(g_ov_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
                got = 1;
                if (ev.type == EV_KEY) {
                    if (ev.code == 316) g_ov_menu_held = (ev.value != 0);
                    else if (ev.code == 314) g_ov_select_held = (ev.value != 0);
                    else if (ev.code == 304) g_ov_b_held = (ev.value != 0);
                }
            }
            if (!got) {
                struct timespec ts = { 0, 10000000L };
                nanosleep(&ts, NULL);
            }
        }
        struct input_event ev;
        while (read(g_ov_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {}
        ioctl(g_ov_fd, EVIOCGRAB, 0);
        close(g_ov_fd);
        g_ov_fd = -1;
    }
    g_ov_owned = 0;
    g_ov_menu_held = 0;
    g_ov_select_held = 0;
    g_ov_b_held = 0;
    g_ov_rep_btn = BP_BTN_COUNT;
    g_ov_rep_next_ms = 0;
    if (was_owned) {
        touch_overlay_active(0);
        bump_overlay_seq();
        bp_js0_drain();
        g_bg_hk_cooldown_until = bp_now_ms() + 400u;
    }
}

int bp_overlay_poll(BpInputEvent *out, int max_ev, int *out_combo_close) {
    if (out_combo_close) *out_combo_close = 0;
    if (!out || max_ev <= 0) return 0;
    if (g_ov_fd < 0) return bp_js0_poll_fg(out, max_ev);

    uint32_t now = bp_now_ms();
    int cnt = 0;
    struct input_event ev;
    while (cnt < max_ev) {
        ssize_t n = read(g_ov_fd, &ev, sizeof(ev));
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            bp_overlay_grab_stop();
            break;
        }
        if (n != (ssize_t)sizeof(ev)) break;

        if (ev.type == EV_KEY) {
            if (ev.code == 316) { /* BTN_MODE / MENU */
                g_ov_menu_held = (ev.value != 0);
                if (ev.value == 1 && g_ov_select_held && (now - g_ov_open_ms) >= 350u) {
                    if (out_combo_close) *out_combo_close = 1;
                    continue;
                }
            } else if (ev.code == 314) { /* BTN_SELECT */
                g_ov_select_held = (ev.value != 0);
                if (ev.value == 1 && g_ov_menu_held && (now - g_ov_open_ms) >= 350u) {
                    if (out_combo_close) *out_combo_close = 1;
                    continue;
                }
            } else if (ev.code == 304) { /* BTN_B */
                g_ov_b_held = (ev.value != 0);
            }
            if (ev.value == 1) {
                BpButton btn = BP_BTN_COUNT;
                switch (ev.code) {
                case 304: btn = BP_BTN_B; break;
                case 305: btn = BP_BTN_A; break;
                case 307: btn = BP_BTN_Y; break;
                case 308: btn = BP_BTN_X; break;
                case 310: btn = BP_BTN_L1; break;
                case 311: btn = BP_BTN_R1; break;
                case 312: btn = BP_BTN_L2; break;
                case 313: btn = BP_BTN_R2; break;
                case 314: btn = BP_BTN_SELECT; break;
                default: break;
                }
                if (btn < BP_BTN_COUNT) {
                    out[cnt].kind  = BP_EV_PRESS;
                    out[cnt].btn   = btn;
                    out[cnt].value = 1;
                    cnt++;
                }
            }
        } else if (ev.type == EV_ABS) {
            if (ev.code == ABS_HAT0X || ev.code == ABS_HAT0Y) {
                int idx = (ev.code == ABS_HAT0Y) ? 1 : 0;
                int s = (ev.value > 0) ? 1 : ((ev.value < 0) ? -1 : 0);
                if (s != g_ov_hat_prev[idx]) {
                    if (s == -1) {
                        BpButton db = idx ? BP_BTN_UP : BP_BTN_LEFT;
                        out[cnt].kind  = BP_EV_DIR_PRESS;
                        out[cnt].btn   = db;
                        out[cnt].value = 1;
                        cnt++;
                        g_ov_rep_btn = db;
                        g_ov_rep_next_ms = now + 320u;
                    } else if (s == 1) {
                        BpButton db = idx ? BP_BTN_DOWN : BP_BTN_RIGHT;
                        out[cnt].kind  = BP_EV_DIR_PRESS;
                        out[cnt].btn   = db;
                        out[cnt].value = 1;
                        cnt++;
                        g_ov_rep_btn = db;
                        g_ov_rep_next_ms = now + 320u;
                    } else {
                        if ((idx == 0 && (g_ov_rep_btn == BP_BTN_LEFT || g_ov_rep_btn == BP_BTN_RIGHT)) ||
                            (idx == 1 && (g_ov_rep_btn == BP_BTN_UP || g_ov_rep_btn == BP_BTN_DOWN))) {
                            g_ov_rep_btn = BP_BTN_COUNT;
                            g_ov_rep_next_ms = 0;
                        }
                    }
                    g_ov_hat_prev[idx] = s;
                }
            } else if (ev.code == ABS_X || ev.code == ABS_Y) {
                int idx = (ev.code == ABS_Y) ? 1 : 0;
                int s = (ev.value > BRICK_DEADZONE) ? 1
                      : (ev.value < -BRICK_DEADZONE) ? -1 : 0;
                if (s != g_ov_stick_prev[idx]) {
                    if (s == -1) {
                        BpButton db = idx ? BP_BTN_UP : BP_BTN_LEFT;
                        out[cnt].kind  = BP_EV_DIR_PRESS;
                        out[cnt].btn   = db;
                        out[cnt].value = 1;
                        cnt++;
                        g_ov_rep_btn = db;
                        g_ov_rep_next_ms = now + 320u;
                    } else if (s == 1) {
                        BpButton db = idx ? BP_BTN_DOWN : BP_BTN_RIGHT;
                        out[cnt].kind  = BP_EV_DIR_PRESS;
                        out[cnt].btn   = db;
                        out[cnt].value = 1;
                        cnt++;
                        g_ov_rep_btn = db;
                        g_ov_rep_next_ms = now + 320u;
                    } else {
                        if ((idx == 0 && (g_ov_rep_btn == BP_BTN_LEFT || g_ov_rep_btn == BP_BTN_RIGHT)) ||
                            (idx == 1 && (g_ov_rep_btn == BP_BTN_UP || g_ov_rep_btn == BP_BTN_DOWN))) {
                            g_ov_rep_btn = BP_BTN_COUNT;
                            g_ov_rep_next_ms = 0;
                        }
                    }
                    g_ov_stick_prev[idx] = s;
                }
            } else if (ev.code == ABS_Z || ev.code == ABS_RZ) {
                int idx = (ev.code == ABS_RZ) ? 1 : 0;
                int pressed = (ev.value > g_ov_trig_thresh[idx]);
                if (pressed && !g_ov_trig_prev[idx]) {
                    g_ov_trig_prev[idx] = 1;
                    out[cnt].kind  = BP_EV_PRESS;
                    out[cnt].btn   = idx ? BP_BTN_R2 : BP_BTN_L2;
                    out[cnt].value = ev.value;
                    cnt++;
                } else if (!pressed) {
                    g_ov_trig_prev[idx] = 0;
                }
            }
        }
    }
    if (cnt < max_ev && g_ov_rep_btn != BP_BTN_COUNT && (int32_t)(bp_now_ms() - g_ov_rep_next_ms) >= 0) {
        out[cnt].kind  = BP_EV_DIR_PRESS;
        out[cnt].btn   = g_ov_rep_btn;
        out[cnt].value = 1;
        cnt++;
        g_ov_rep_next_ms = bp_now_ms() + 110u;
    }
    return cnt;
}

int bp_overlay_poll_wait(BpInputEvent *out, int max_ev, int *out_combo_close, int timeout_ms) {
    if (out_combo_close) *out_combo_close = 0;
    if (!out || max_ev <= 0) return 0;
    int n = bp_overlay_poll(out, max_ev, out_combo_close);
    if (n > 0 || (out_combo_close && *out_combo_close)) return n;
    int wait_ms = timeout_ms;
    if (g_ov_rep_btn != BP_BTN_COUNT && wait_ms > 0) {
        int32_t rem = (int32_t)(g_ov_rep_next_ms - bp_now_ms());
        if (rem <= 0) wait_ms = 1;
        else if (rem < wait_ms) wait_ms = (int)rem;
    }
    if (g_ov_fd >= 0 && wait_ms > 0) {
        struct pollfd pfd;
        pfd.fd = g_ov_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        (void)poll(&pfd, 1, wait_ms);
        return bp_overlay_poll(out, max_ev, out_combo_close);
    } else if (wait_ms > 0) {
        bp_sleep_ms(wait_ms);
        return bp_overlay_poll(out, max_ev, out_combo_close);
    }
    return 0;
}

static int open_trimui_player1_evdev(void) {
    for (int i = 0; i < 16; i++) {
        char path[64], name[128] = "";
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        if (ioctl(fd, EVIOCGNAME(sizeof(name)), name) >= 0 &&
            strstr(name, "TRIMUI Player1") != NULL) {
            return fd;
        }
        close(fd);
    }
    return -1;
}

int bp_boot_check_l2_r2_held(int timeout_ms) {
    if (timeout_ms <= 0) timeout_ms = 1200;

    int js_fd = -1;
    int ev_fd = -1;
    int js_l2 = 0, js_r2 = 0;
    int ev_l2 = 0, ev_r2 = 0;
    int js_l2_val = -32767, js_r2_val = -32767;
    int abs_z = -1, abs_rz = -1;
    int result = 0;
    int ready_seen = 0;
    uint32_t ready_since_ms = 0;
    uint32_t deadline = bp_now_ms() + (uint32_t)timeout_ms;

    for (;;) {
        if (js_fd < 0) js_fd = open("/dev/input/js0", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (ev_fd < 0) ev_fd = open_trimui_player1_evdev();

        if (js_fd >= 0) {
            struct js_event ev;
            while (read(js_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
                uint8_t tp = ev.type & ~JS_EVENT_INIT;
                if (tp == JS_EVENT_AXIS) {
                    if (ev.number == BRICK_AXIS_L2) {
                        js_l2_val = ev.value;
                        js_l2 = (ev.value > 0);
                    } else if (ev.number == BRICK_AXIS_R2) {
                        js_r2_val = ev.value;
                        js_r2 = (ev.value > 0);
                    }
                }
            }
        }

        if (ev_fd >= 0) {
            struct input_event iev;
            while (read(ev_fd, &iev, sizeof(iev)) == (ssize_t)sizeof(iev)) {}
            struct input_absinfo az, arz;
            if (ioctl(ev_fd, EVIOCGABS(ABS_Z), &az) == 0 && az.maximum > az.minimum) {
                abs_z = az.value;
                ev_l2 = (az.value > (az.minimum + az.maximum) / 2);
            }
            if (ioctl(ev_fd, EVIOCGABS(ABS_RZ), &arz) == 0 && arz.maximum > arz.minimum) {
                abs_rz = arz.value;
                ev_r2 = (arz.value > (arz.minimum + arz.maximum) / 2);
            }
        }

        if ((js_l2 || ev_l2) && (js_r2 || ev_r2)) {
            result = 1;
            break;
        }

        uint32_t now = bp_now_ms();
        /* Fast-exit on normal boot once both input devices are open and neither trigger is pressed. */
        if (js_fd >= 0 && ev_fd >= 0) {
            if (!ready_seen) {
                ready_seen = 1;
                ready_since_ms = now;
            }
            if (!(js_l2 || ev_l2) && !(js_r2 || ev_r2) &&
                (uint32_t)(now - ready_since_ms) >= 180u) {
                break;
            }
        }
        if ((int32_t)(now - deadline) >= 0) break;

        int rem = (int)(deadline - now);
        if (rem > 25) rem = 25;

        struct pollfd pfds[2];
        nfds_t nfds = 0;
        if (js_fd >= 0) { pfds[nfds].fd = js_fd; pfds[nfds].events = POLLIN; pfds[nfds].revents = 0; nfds++; }
        if (ev_fd >= 0) { pfds[nfds].fd = ev_fd; pfds[nfds].events = POLLIN; pfds[nfds].revents = 0; nfds++; }
        if (nfds > 0) {
            poll(pfds, nfds, rem);
        } else {
            bp_sleep_ms(rem);
        }
    }

    FILE *lf = fopen("/tmp/brick_boot_check.log", "w");
    if (lf) {
        fprintf(lf, "js0_fd=%d ev_fd=%d l2=%d r2=%d js_l2=%d js_r2=%d abs_z=%d abs_rz=%d result=%d\n",
                js_fd, ev_fd, (js_l2 || ev_l2), (js_r2 || ev_r2),
                js_l2_val, js_r2_val, abs_z, abs_rz, result);
        fclose(lf);
    }

    if (js_fd >= 0) close(js_fd);
    if (ev_fd >= 0) close(ev_fd);
    return result;
}
