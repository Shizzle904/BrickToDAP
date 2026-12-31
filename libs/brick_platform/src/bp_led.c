#define _POSIX_C_SOURCE 200809L

#include "bp_internal.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define LED_OWNER_LOCK_FILE "/tmp/brick_led_owner"
#define LED_CANARY_PATH     "/sys/class/led_anim/effect_duration_l"
#define LED_CONF_SD_DIR     "/mnt/SDCARD/System/bricktodap"
#define LED_CONF_SD_PATH    "/mnt/SDCARD/System/bricktodap/led.conf"
#define LED_CONF_TMP_PATH   "/tmp/bricktodap_led.conf"
/* The stock top-bar ceiling while we hold it raised; survives an app that was killed. */
#define LED_TOP_STOCK_FILE  "/tmp/brick_led_top_stock"

static const char *LED_ZONES[4]     = { "m", "f1", "f2", "lr" };
static const char *LED_ALL_ZONES[6] = { "m", "f1", "f2", "lr", "l", "r" };
static const char *LED_SCALES[3]    = { "max_scale", "max_scale_f1f2", "max_scale_lr" };

static int  g_rgb_inited = 0;
static int  g_rgb_hw_owned = 0;
static int  g_rgb_canary_armed = 0;
static char g_rgb_saved_hex[4][16];
static int  g_rgb_saved_fx[4];
static int  g_rgb_saved_scale[3] = { -1, -1, -1 };
static int  g_rgb_saved_anim_en = -1;
static int  g_rgb_saved_en = 1;
static int  g_rgb_saved_fx_en = 1;
static char g_rgb_last_frame[256] = "";
static char g_owned_name[48] = "";
static int  g_owned_prio = 0;

void bp_led_format_frame_23(const uint8_t r[BP_RGB_LED_COUNT],
                            const uint8_t g[BP_RGB_LED_COUNT],
                            const uint8_t b[BP_RGB_LED_COUNT],
                            char *out, size_t out_sz) {
    if (!out || out_sz == 0) return;
    int pos = 0;
    int sr = 0, sg = 0, sb = 0;
    for (int i = 0; i < BP_RGB_LED_COUNT; i++) {
        sr += r[i];
        sg += g[i];
        sb += b[i];
        if (pos + 8 < (int)out_sz) {
            pos += snprintf(out + pos, out_sz - (size_t)pos, "%02X%02X%02X ",
                            (unsigned int)r[i], (unsigned int)g[i], (unsigned int)b[i]);
        }
    }
    uint8_t ar = (uint8_t)((sr + BP_RGB_LED_COUNT / 2) / BP_RGB_LED_COUNT);
    uint8_t ag = (uint8_t)((sg + BP_RGB_LED_COUNT / 2) / BP_RGB_LED_COUNT);
    uint8_t ab = (uint8_t)((sb + BP_RGB_LED_COUNT / 2) / BP_RGB_LED_COUNT);
    for (int i = BP_RGB_LED_COUNT; i < 23; i++) {
        if (pos + 8 < (int)out_sz) {
            pos += snprintf(out + pos, out_sz - (size_t)pos, "%02X%02X%02X ",
                            (unsigned int)ar, (unsigned int)ag, (unsigned int)ab);
        }
    }
    out[pos] = '\0';
}

int bp_led_current_owner(char *out_name, size_t n) {
    if (out_name && n > 0) out_name[0] = '\0';
    FILE *f = fopen(LED_OWNER_LOCK_FILE, "r");
    if (!f) return 0;
    char name[48] = "";
    int pid = 0, prio = 0;
    int got = fscanf(f, "%47s %d %d", name, &pid, &prio);
    fclose(f);
    if (got < 2 || pid <= 1) return 0;
    if (kill((pid_t)pid, 0) != 0) {
        unlink(LED_OWNER_LOCK_FILE);
        return 0;
    }
    if (out_name && n > 0) snprintf(out_name, n, "%s", name);
    return prio;
}

int bp_led_claim_owner(const char *owner_name, int priority) {
    if (!owner_name || !owner_name[0]) return -1;
    char cur_name[48] = "";
    int cur_pid = 0;
    int cur_prio = 0;
    int have_file = 0;
    FILE *f = fopen(LED_OWNER_LOCK_FILE, "r");
    if (f) {
        if (fscanf(f, "%47s %d %d", cur_name, &cur_pid, &cur_prio) >= 2 && cur_pid > 1) {
            have_file = 1;
        }
        fclose(f);
    }
    if (have_file) {
        if (cur_pid == (int)getpid() && cur_prio == priority && strcmp(cur_name, owner_name) == 0) {
            snprintf(g_owned_name, sizeof(g_owned_name), "%s", owner_name);
            g_owned_prio = priority;
            return 0;
        }
        if (kill((pid_t)cur_pid, 0) != 0) {
            unlink(LED_OWNER_LOCK_FILE);
        } else if (cur_prio > priority && strcmp(cur_name, owner_name) != 0) {
            return -1;
        }
    }
    char tmp[96];
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", LED_OWNER_LOCK_FILE, (long)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    char buf[96];
    int n = snprintf(buf, sizeof(buf), "%s %ld %d\n", owner_name, (long)getpid(), priority);
    ssize_t w = write(fd, buf, (size_t)n);
    close(fd);
    if (w != (ssize_t)n || rename(tmp, LED_OWNER_LOCK_FILE) != 0) {
        unlink(tmp);
        return -1;
    }
    snprintf(g_owned_name, sizeof(g_owned_name), "%s", owner_name);
    g_owned_prio = priority;
    return 0;
}

void bp_led_release_owner(const char *owner_name) {
    FILE *f = fopen(LED_OWNER_LOCK_FILE, "r");
    if (f) {
        char cur_name[48] = "";
        int pid = 0, prio = 0;
        int got = fscanf(f, "%47s %d %d", cur_name, &pid, &prio);
        fclose(f);
        if (got >= 2 && (pid <= 1 || pid == (int)getpid() || kill((pid_t)pid, 0) != 0) &&
            (!owner_name || strcmp(cur_name, owner_name) == 0)) {
            unlink(LED_OWNER_LOCK_FILE);
        }
    }
    g_owned_name[0] = '\0';
    g_owned_prio = 0;
}

static int rgb_read_scale(const char *node) {
    char p[96], v[16] = "";
    snprintf(p, sizeof(p), "/sys/class/led_anim/%s", node);
    return bp_sysfs_read(p, v, sizeof(v)) ? atoi(v) : -1;
}

/* The top bar sits behind a darker diffuser than the other lamps: the stock ceiling of 14 (the
 * others get 40) looks dim, and so does 40. 60 is the most the driver accepts, and the frame
 * values get a further gain below. Returns the ceiling to raise to, or 0. */
#define LED_TOP_CEILING  60
#define LED_TOP_COUNT    8
#define LED_TOP_GAIN_PCT 130

static int rgb_top_target(int *out_cur) {
    int top = rgb_read_scale("max_scale");
    if (out_cur) *out_cur = top;
    return top >= 0 && top < LED_TOP_CEILING ? LED_TOP_CEILING : 0;
}

/* Brighten one top-bar LED without changing its hue. */
static void rgb_top_gain(uint8_t *r, uint8_t *g, uint8_t *b) {
    int hi = *r > *g ? *r : *g;
    if (*b > hi) hi = *b;
    if (!hi) return;
    int pct = hi * LED_TOP_GAIN_PCT > 25500 ? 25500 / hi : LED_TOP_GAIN_PCT;
    *r = (uint8_t)(*r * pct / 100);
    *g = (uint8_t)(*g * pct / 100);
    *b = (uint8_t)(*b * pct / 100);
}

static void rgb_raise_top(void) {
    int cur = -1;
    int want = rgb_top_target(&cur);
    if (!want || cur < 0) return;
    if (access(LED_TOP_STOCK_FILE, F_OK) != 0) {
        char tmp[96];
        snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", LED_TOP_STOCK_FILE, (long)getpid());
        FILE *f = fopen(tmp, "w");
        if (!f) return;                 /* cannot remember the stock value: leave it alone */
        int bad = (fprintf(f, "%d\n", cur) < 0);
        if (fflush(f) != 0) bad = 1;
        if (fclose(f) != 0 || bad || rename(tmp, LED_TOP_STOCK_FILE) != 0) {
            unlink(tmp);
            return;
        }
    }
    char v[16];
    snprintf(v, sizeof(v), "%d", want);
    (void)bp_sysfs_write("/sys/class/led_anim/max_scale", v);
}

static void rgb_backup_once(void) {
    if (g_rgb_inited) return;
    char buf[16] = "";
    for (int z = 0; z < 4; z++) {
        char p[96];
        snprintf(p, sizeof(p), "/sys/class/led_anim/effect_rgb_hex_%s", LED_ZONES[z]);
        if (!bp_sysfs_read(p, g_rgb_saved_hex[z], sizeof(g_rgb_saved_hex[z]))) {
            snprintf(g_rgb_saved_hex[z], sizeof(g_rgb_saved_hex[z]), "FFFFFF");
        }
        snprintf(p, sizeof(p), "/sys/class/led_anim/effect_%s", LED_ZONES[z]);
        g_rgb_saved_fx[z] = bp_sysfs_read(p, buf, sizeof(buf)) ? atoi(buf) : 4;
    }
    for (int i = 0; i < 3; i++) {
        char p[96];
        snprintf(p, sizeof(p), "/sys/class/led_anim/%s", LED_SCALES[i]);
        g_rgb_saved_scale[i] = bp_sysfs_read(p, buf, sizeof(buf)) ? atoi(buf) : -1;
    }
    g_rgb_saved_anim_en = bp_sysfs_read("/sys/class/led_anim/anim_frames_enable", buf, sizeof(buf))
                        ? atoi(buf) : -1;
    g_rgb_saved_en      = bp_sysfs_read("/sys/class/led_anim/enable", buf, sizeof(buf))
                        ? atoi(buf) : 1;
    g_rgb_saved_fx_en   = bp_sysfs_read("/sys/class/led_anim/effect_enable", buf, sizeof(buf))
                        ? atoi(buf) : 1;
    g_rgb_inited = 1;
}

static void rgb_disable_stock_fx(void) {
    (void)bp_sysfs_write("/sys/class/led_anim/anim_frames_enable", "0");
    (void)bp_sysfs_write("/sys/class/led_anim/effect_enable", "0");
    (void)bp_sysfs_write("/sys/class/led_anim/enable", "1");
    for (int z = 0; z < 6; z++) {
        char p[96];
        snprintf(p, sizeof(p), "/sys/class/led_anim/effect_%s", LED_ALL_ZONES[z]);
        (void)bp_sysfs_write(p, "0");
        snprintf(p, sizeof(p), "/sys/class/led_anim/effect_cycles_%s", LED_ALL_ZONES[z]);
        (void)bp_sysfs_write(p, "0");
        snprintf(p, sizeof(p), "/sys/class/led_anim/effect_duration_%s", LED_ALL_ZONES[z]);
        (void)bp_sysfs_write(p, "0");
    }
    /* Ensure each scale node > 0 so frame_hex is physically visible during takeover */
    for (int i = 0; i < 3; i++) {
        char p[96], sb[16] = "";
        snprintf(p, sizeof(p), "/sys/class/led_anim/%s", LED_SCALES[i]);
        if (bp_sysfs_read(p, sb, sizeof(sb)) && atoi(sb) <= 0) {
            (void)bp_sysfs_write(p, "40");
        }
    }
    rgb_raise_top();
    (void)bp_sysfs_write(LED_CANARY_PATH, "1");
    g_rgb_canary_armed = 1;
    g_rgb_hw_owned = 1;
}

static int rgb_needs_reassert(void) {
    if (!g_rgb_hw_owned) return 1;
    static uint32_t s_last_check_ms = 0;
    uint32_t now = bp_now_ms();
    if (s_last_check_ms != 0 && (int32_t)(now - s_last_check_ms) < 1000) return 0;
    s_last_check_ms = now;
    char buf[16];
    if (bp_sysfs_read("/sys/class/led_anim/anim_frames_enable", buf, sizeof(buf)) && buf[0] != '0') return 1;
    if (bp_sysfs_read("/sys/class/led_anim/effect_enable", buf, sizeof(buf)) && buf[0] != '0') return 1;
    if (bp_sysfs_read("/sys/class/led_anim/enable", buf, sizeof(buf)) && buf[0] == '0') return 1;
    if (g_rgb_canary_armed && bp_sysfs_read(LED_CANARY_PATH, buf, sizeof(buf)) && buf[0] == '0') return 1;
    if (rgb_top_target(NULL)) return 1;
    return 0;
}

void bp_led_init(void) {
    rgb_backup_once();
}

void bp_led_shutdown(void) {
    if (g_rgb_hw_owned && g_rgb_inited) {
        if (g_rgb_canary_armed) {
            (void)bp_sysfs_write(LED_CANARY_PATH, "0");
            g_rgb_canary_armed = 0;
        }
        /* Another of our processes may have raised the top bar before this one looked. */
        FILE *stock = fopen(LED_TOP_STOCK_FILE, "r");
        if (stock) {
            int v = -1;
            if (fscanf(stock, "%d", &v) == 1 && v >= 0) g_rgb_saved_scale[0] = v;
            fclose(stock);
            unlink(LED_TOP_STOCK_FILE);
        }
        for (int i = 0; i < 3; i++) {
            if (g_rgb_saved_scale[i] >= 0) {
                char p[96], v[16];
                snprintf(p, sizeof(p), "/sys/class/led_anim/%s", LED_SCALES[i]);
                snprintf(v, sizeof(v), "%d", g_rgb_saved_scale[i]);
                (void)bp_sysfs_write(p, v);
            }
        }
        if (g_rgb_saved_anim_en >= 0) {
            char v[16];
            snprintf(v, sizeof(v), "%d", g_rgb_saved_anim_en);
            (void)bp_sysfs_write("/sys/class/led_anim/anim_frames_enable", v);
        }
        (void)bp_sysfs_write("/sys/class/led_anim/enable", g_rgb_saved_en ? "1" : "0");
        (void)bp_sysfs_write("/sys/class/led_anim/effect_enable", g_rgb_saved_fx_en ? "1" : "0");
        for (int z = 0; z < 4; z++) {
            char p[96], v[16];
            snprintf(p, sizeof(p), "/sys/class/led_anim/effect_rgb_hex_%s", LED_ZONES[z]);
            (void)bp_sysfs_write(p, g_rgb_saved_hex[z]);
            snprintf(p, sizeof(p), "/sys/class/led_anim/effect_%s", LED_ZONES[z]);
            snprintf(v, sizeof(v), "%d", g_rgb_saved_fx[z]);
            (void)bp_sysfs_write(p, v);
        }
        g_rgb_hw_owned = 0;
        g_rgb_last_frame[0] = '\0';
    }
    if (g_owned_name[0]) bp_led_release_owner(g_owned_name);
}

void bp_led_write_frame_14(const uint8_t r[BP_RGB_LED_COUNT],
                           const uint8_t g[BP_RGB_LED_COUNT],
                           const uint8_t b[BP_RGB_LED_COUNT]) {
    if (!r || !g || !b) return;
    if (access("/sys/class/led_anim/frame_hex", F_OK) != 0) return;

    uint8_t or_[BP_RGB_LED_COUNT], og[BP_RGB_LED_COUNT], ob[BP_RGB_LED_COUNT];
    memcpy(or_, r, sizeof or_);
    memcpy(og, g, sizeof og);
    memcpy(ob, b, sizeof ob);
    for (int i = 0; i < LED_TOP_COUNT; i++) rgb_top_gain(&or_[i], &og[i], &ob[i]);

    char frame[256];
    bp_led_format_frame_23(or_, og, ob, frame, sizeof(frame));

    rgb_backup_once();
    int same = (strcmp(frame, g_rgb_last_frame) == 0);
    if (same && !rgb_needs_reassert()) return;
    if (!same && rgb_needs_reassert()) {
        rgb_disable_stock_fx();
    } else if (same) {
        rgb_disable_stock_fx();
    }

    if (bp_sysfs_write("/sys/class/led_anim/frame_hex", frame) == 0) {
        snprintf(g_rgb_last_frame, sizeof(g_rgb_last_frame), "%s", frame);
    }
}

void bp_led_update_vu(uint8_t accent_r, uint8_t accent_g, uint8_t accent_b,
                      float vu_l, float vu_r, int playing,
                      int low_power_dim, int bat_pct, int charging) {
    /* Low battery (<= 10% and discharging): yield LEDs to system warning */
    if (!charging && bat_pct > 0 && bat_pct <= 10) {
        if (g_rgb_hw_owned) bp_led_shutdown();
        return;
    }

    uint8_t r[BP_RGB_LED_COUNT], g[BP_RGB_LED_COUNT], b[BP_RGB_LED_COUNT];
    bp_led_vu_frame(accent_r, accent_g, accent_b, vu_l, vu_r, playing, r, g, b);
    if (low_power_dim) {
        for (int i = 0; i < BP_RGB_LED_COUNT; i++) {
            r[i] = (uint8_t)((float)r[i] * 0.15f);
            g[i] = (uint8_t)((float)g[i] * 0.15f);
            b[i] = (uint8_t)((float)b[i] * 0.15f);
        }
    }
    bp_led_write_frame_14(r, g, b);
}

void bp_led_vu_frame(uint8_t accent_r, uint8_t accent_g, uint8_t accent_b,
                     float vu_l, float vu_r, int playing,
                     uint8_t r[BP_RGB_LED_COUNT], uint8_t g[BP_RGB_LED_COUNT],
                     uint8_t b[BP_RGB_LED_COUNT]) {
    float base = playing ? 0.20f : 0.12f;

    if (vu_l < 0.0f) vu_l = 0.0f;
    if (vu_l > 1.0f) vu_l = 1.0f;
    if (vu_r < 0.0f) vu_r = 0.0f;
    if (vu_r > 1.0f) vu_r = 1.0f;

    /* 0..7 top bar (split L/R), 8..9 F2/F1, 10..11 L1/L2, 12..13 R1/R2 */
    for (int i = 0; i < BP_RGB_LED_COUNT; i++) {
        float lv = base;
        if (playing) {
            if (i < 4)       lv = 0.15f + 0.85f * (vu_l * ((float)(4 - i) / 4.0f));
            else if (i < 8)  lv = 0.15f + 0.85f * (vu_r * ((float)(i - 3) / 4.0f));
            else if (i == 10 || i == 11) lv = 0.20f + 0.80f * vu_l;
            else if (i == 12 || i == 13) lv = 0.20f + 0.80f * vu_r;
            else             lv = 0.18f + 0.60f * ((vu_l + vu_r) * 0.5f);
        }
        if (lv > 1.0f) lv = 1.0f;
        r[i] = (uint8_t)((float)accent_r * lv);
        g[i] = (uint8_t)((float)accent_g * lv);
        b[i] = (uint8_t)((float)accent_b * lv);
    }
}

void bp_led_internal_init(void)     { bp_led_init(); }
void bp_led_internal_shutdown(void) { bp_led_shutdown(); }

typedef struct {
    const char *zh;
    const char *en;
    uint8_t     r, g, b;
    int         use_theme;
} BpLedColorOpt;

static const BpLedColorOpt k_led_colors[BP_LED_COLOR_COUNT] = {
    { "主题强调色", "Theme Accent", 0,   0,   0,   1 },
    { "冰蓝青",     "Ice Cyan",     56,  198, 255, 0 },
    { "霓虹紫",     "Neon Purple",  188, 120, 255, 0 },
    { "琥珀金",     "Amber Gold",   255, 188, 64,  0 },
    { "翡翠绿",     "Emerald Mint", 82,  226, 150, 0 },
    { "绯红光",     "Crimson",      255, 86,  104, 0 },
    { "纯净白",     "Pure White",   235, 240, 250, 0 }
};

void bp_led_config_default(BpLedConfig *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->mode = BP_RGB_STATIC;
    cfg->bright_pct = 50;
    cfg->color_idx = 0;
}

static void normalize_led_cfg(BpLedConfig *cfg) {
    if (!cfg) return;
    if (cfg->mode < 0 || cfg->mode >= BP_RGB_MODE_COUNT || cfg->mode == BP_RGB_VU) {
        cfg->mode = BP_RGB_STATIC;
    }
    if (cfg->bright_pct <= 0) cfg->bright_pct = 50;
    if (cfg->bright_pct < 5) cfg->bright_pct = 5;
    if (cfg->bright_pct > 100) cfg->bright_pct = 100;
    if (cfg->color_idx < 0 || cfg->color_idx >= BP_LED_COLOR_COUNT) cfg->color_idx = 0;
    for (int z = 0; z < BP_ZONE_COUNT; z++) {
        if ((int)cfg->zone[z].fx < 0 || cfg->zone[z].fx >= BP_ZFX_COUNT) cfg->zone[z].fx = BP_ZFX_FOLLOW;
        if (cfg->zone[z].color_idx < 0 || cfg->zone[z].color_idx >= BP_LED_COLOR_COUNT)
            cfg->zone[z].color_idx = 0;
    }
    cfg->status = cfg->status ? 1 : 0;
}

static const char *const k_zone_keys[BP_ZONE_COUNT] = { "zone_top", "zone_shoulder", "zone_f" };
static const char *const k_zone_fx[BP_ZFX_COUNT] = { "follow", "off", "static", "breathe", "run", "bat" };

static void parse_zone_key(BpLedConfig *cfg, const char *k, const char *v) {
    for (int z = 0; z < BP_ZONE_COUNT; z++) {
        size_t n = strlen(k_zone_keys[z]);
        if (strncmp(k, k_zone_keys[z], n) != 0) continue;
        if (strcmp(k + n, "_color") == 0) {
            cfg->zone[z].color_idx = atoi(v);
        } else if (k[n] == '\0') {
            for (int f = 0; f < BP_ZFX_COUNT; f++)
                if (strcmp(v, k_zone_fx[f]) == 0) cfg->zone[z].fx = (BpZoneFx)f;
        }
    }
}

static void resolve_led_conf_path(const char *path, char *out, size_t n, int for_write) {
    if (path && path[0]) {
        snprintf(out, n, "%s", path);
        return;
    }
    const char *env_dir = getenv("BRICK_CONFIG_DIR");
    if (env_dir && env_dir[0]) {
        if (for_write) (void)mkdir(env_dir, 0755);
        snprintf(out, n, "%s/led.conf", env_dir);
        return;
    }
    if (access("/mnt/SDCARD/System", F_OK) == 0) {
        if (for_write) {
            (void)mkdir(LED_CONF_SD_DIR, 0755);
            snprintf(out, n, "%s", LED_CONF_SD_PATH);
            return;
        }
        if (access(LED_CONF_SD_PATH, R_OK) == 0) {
            snprintf(out, n, "%s", LED_CONF_SD_PATH);
            return;
        }
    }
    snprintf(out, n, "%s", LED_CONF_TMP_PATH);
}

static const char *rgb_mode_to_str(BpRgbMode m) {
    switch (m) {
    case BP_RGB_OFF:          return "off";
    case BP_RGB_STATIC:       return "static";
    case BP_RGB_KEY_REACTIVE: return "key_reactive";
    case BP_RGB_BAT_SOLID:    return "bat_solid";
    case BP_RGB_BAT_BAR:      return "bat_bar";
    case BP_RGB_MARQUEE:      return "marquee";
    case BP_RGB_CHASER:       return "chaser";
    default:                  return "static";
    }
}

static BpRgbMode parse_rgb_mode(const char *val) {
    if (!val || !val[0]) return BP_RGB_STATIC;
    if (strcmp(val, "off") == 0)          return BP_RGB_OFF;
    if (strcmp(val, "static") == 0)       return BP_RGB_STATIC;
    if (strcmp(val, "key_reactive") == 0) return BP_RGB_KEY_REACTIVE;
    if (strcmp(val, "bat_solid") == 0)    return BP_RGB_BAT_SOLID;
    if (strcmp(val, "bat_bar") == 0)      return BP_RGB_BAT_BAR;
    if (strcmp(val, "marquee") == 0)      return BP_RGB_MARQUEE;
    if (strcmp(val, "chaser") == 0)       return BP_RGB_CHASER;
    if (isdigit((unsigned char)val[0])) {
        int n = atoi(val);
        if (n >= 0 && n < BP_RGB_MODE_COUNT && n != BP_RGB_VU) return (BpRgbMode)n;
    }
    return BP_RGB_STATIC;
}

static int         g_led_cfg_cached = 0;
static char        g_led_cfg_path[320];
static dev_t       g_led_cfg_dev = 0;
static ino_t       g_led_cfg_ino = 0;
static time_t      g_led_cfg_mtime = 0;
static long        g_led_cfg_mtime_ns = 0;
static time_t      g_led_cfg_ctime = 0;
static long        g_led_cfg_ctime_ns = 0;
static off_t       g_led_cfg_size = 0;
static BpLedConfig g_led_cfg_val;

int bp_led_config_load(const char *path, BpLedConfig *cfg) {
    if (!cfg) return -1;
    bp_led_config_default(cfg);

    char resolved[320];
    resolve_led_conf_path(path, resolved, sizeof(resolved), 0);

    struct stat sb;
    if (stat(resolved, &sb) == 0) {
        if (g_led_cfg_cached && strcmp(resolved, g_led_cfg_path) == 0 &&
            sb.st_dev == g_led_cfg_dev && sb.st_ino == g_led_cfg_ino &&
            sb.st_mtime == g_led_cfg_mtime && sb.st_mtim.tv_nsec == g_led_cfg_mtime_ns &&
            sb.st_ctime == g_led_cfg_ctime && sb.st_ctim.tv_nsec == g_led_cfg_ctime_ns &&
            sb.st_size == g_led_cfg_size) {
            *cfg = g_led_cfg_val;
            return 0;
        }
    }

    FILE *f = fopen(resolved, "r");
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
        while (*k == ' ' || *k == '\t') k++;
        size_t kl = strlen(k);
        while (kl > 0 && (k[kl - 1] == ' ' || k[kl - 1] == '\t')) k[--kl] = '\0';
        while (*v == ' ' || *v == '\t') v++;
        v[strcspn(v, "\r\n")] = '\0';
        size_t vl = strlen(v);
        while (vl > 0 && (v[vl - 1] == ' ' || v[vl - 1] == '\t')) v[--vl] = '\0';

        if (strcmp(k, "mode") == 0) {
            cfg->mode = parse_rgb_mode(v);
        } else if (strcmp(k, "bright_pct") == 0) {
            cfg->bright_pct = atoi(v);
        } else if (strcmp(k, "color_idx") == 0) {
            cfg->color_idx = atoi(v);
        } else if (strcmp(k, "status") == 0) {
            cfg->status = atoi(v);
        } else if (strcmp(k, "night_off") == 0) {
            cfg->night_off = atoi(v) != 0;
        } else {
            parse_zone_key(cfg, k, v);
        }
    }
    fclose(f);
    normalize_led_cfg(cfg);
    if (stat(resolved, &sb) == 0) {
        snprintf(g_led_cfg_path, sizeof(g_led_cfg_path), "%s", resolved);
        g_led_cfg_dev = sb.st_dev;
        g_led_cfg_ino = sb.st_ino;
        g_led_cfg_mtime = sb.st_mtime;
        g_led_cfg_mtime_ns = sb.st_mtim.tv_nsec;
        g_led_cfg_ctime = sb.st_ctime;
        g_led_cfg_ctime_ns = sb.st_ctim.tv_nsec;
        g_led_cfg_size = sb.st_size;
        g_led_cfg_val = *cfg;
        g_led_cfg_cached = 1;
    }
    return 0;
}

static int write_led_conf_atomic(const char *dst, const BpLedConfig *c) {
    char tmp[360];
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", dst, (long)getpid());
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    int rc = fprintf(f,
                     "# BrickToDAP 14-LED Configuration (LF)\n"
                     "[led]\n"
                     "mode = %s\n"
                     "bright_pct = %d\n"
                     "color_idx = %d\n",
                     rgb_mode_to_str(c->mode),
                     c->bright_pct,
                     c->color_idx);
    for (int z = 0; z < BP_ZONE_COUNT; z++) {
        fprintf(f, "%s = %s\n%s_color = %d\n", k_zone_keys[z], k_zone_fx[c->zone[z].fx],
                k_zone_keys[z], c->zone[z].color_idx);
    }
    fprintf(f, "status = %d\n", c->status);
    fprintf(f, "night_off = %d\n", c->night_off ? 1 : 0);
    int ferr = ferror(f);
    if (fflush(f) != 0 || fsync(fileno(f)) != 0) ferr = 1;
    if (fclose(f) != 0 || ferr || rc < 0) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, dst) != 0) {
        unlink(tmp);
        return -1;
    }
    g_led_cfg_cached = 0;
    return 0;
}

int bp_led_config_save(const char *path, const BpLedConfig *cfg) {
    if (!cfg) return -1;
    BpLedConfig c = *cfg;
    normalize_led_cfg(&c);

    char resolved[320];
    resolve_led_conf_path(path, resolved, sizeof(resolved), 1);
    if (write_led_conf_atomic(resolved, &c) == 0) return 0;
    if ((!path || !path[0]) && strcmp(resolved, LED_CONF_TMP_PATH) != 0) {
        return write_led_conf_atomic(LED_CONF_TMP_PATH, &c);
    }
    return -1;
}

const char *bp_led_color_label(int color_idx, int is_zh) {
    if (color_idx < 0 || color_idx >= BP_LED_COLOR_COUNT) color_idx = 0;
    return is_zh ? k_led_colors[color_idx].zh : k_led_colors[color_idx].en;
}

void bp_led_resolve_color(int color_idx,
                          uint8_t theme_r, uint8_t theme_g, uint8_t theme_b,
                          uint8_t *out_r, uint8_t *out_g, uint8_t *out_b) {
    if (color_idx < 0 || color_idx >= BP_LED_COLOR_COUNT) color_idx = 0;
    const BpLedColorOpt *opt = &k_led_colors[color_idx];
    uint8_t r = opt->use_theme ? theme_r : opt->r;
    uint8_t g = opt->use_theme ? theme_g : opt->g;
    uint8_t b = opt->use_theme ? theme_b : opt->b;
    if (opt->use_theme && r == 0 && g == 0 && b == 0) {
        r = 90; g = 200; b = 250;
    }
    if (out_r) *out_r = r;
    if (out_g) *out_g = g;
    if (out_b) *out_b = b;
}

static float bp_sinf_fast(float x) {
    const float pi = 3.14159265f;
    const float two_pi = 6.28318530f;
    while (x > pi)  x -= two_pi;
    while (x < -pi) x += two_pi;
    float abs_x = (x < 0.0f) ? -x : x;
    float y = (4.0f / pi) * x - (4.0f / (pi * pi)) * x * abs_x;
    float abs_y = (y < 0.0f) ? -y : y;
    return 0.225f * (y * abs_y - y) + y;
}

void bp_led_eval_effect(const BpLedConfig *cfg,
                        uint32_t now_ms,
                        uint32_t last_key_ms,
                        int bat_pct,
                        uint8_t theme_r, uint8_t theme_g, uint8_t theme_b,
                        uint8_t out_r[BP_RGB_LED_COUNT],
                        uint8_t out_g[BP_RGB_LED_COUNT],
                        uint8_t out_b[BP_RGB_LED_COUNT]) {
    if (!out_r || !out_g || !out_b) return;
    memset(out_r, 0, BP_RGB_LED_COUNT);
    memset(out_g, 0, BP_RGB_LED_COUNT);
    memset(out_b, 0, BP_RGB_LED_COUNT);

    BpLedConfig c;
    if (cfg) c = *cfg;
    else bp_led_config_default(&c);
    normalize_led_cfg(&c);

    if (c.mode == BP_RGB_OFF) return;

    uint8_t br = 0, bg = 0, bb = 0;
    bp_led_resolve_color(c.color_idx, theme_r, theme_g, theme_b, &br, &bg, &bb);
    float scale = (float)c.bright_pct / 100.0f;

    int cap = bat_pct;
    if (cap < 0) cap = 0;
    if (cap > 100) cap = 100;

    if (c.mode == BP_RGB_STATIC) {
        uint8_t cr = (uint8_t)((float)br * scale);
        uint8_t cg = (uint8_t)((float)bg * scale);
        uint8_t cb = (uint8_t)((float)bb * scale);
        for (int i = 0; i < BP_RGB_LED_COUNT; i++) {
            out_r[i] = cr; out_g[i] = cg; out_b[i] = cb;
        }
    } else if (c.mode == BP_RGB_KEY_REACTIVE) {
        if (last_key_ms != 0 && now_ms >= last_key_ms) {
            uint32_t dt = now_ms - last_key_ms;
            if (dt < 360u) {
                float u = 1.0f - (float)dt / 360.0f;
                float k = u * u;
                for (int i = 0; i < BP_RGB_LED_COUNT; i++) {
                    float zone = (i < 8) ? 1.0f : 0.85f;
                    float amp = scale * k * zone;
                    out_r[i] = (uint8_t)((float)br * amp);
                    out_g[i] = (uint8_t)((float)bg * amp);
                    out_b[i] = (uint8_t)((float)bb * amp);
                }
            }
        }
    } else if (c.mode == BP_RGB_BAT_SOLID || c.mode == BP_RGB_BAT_BAR) {
        uint8_t cr = 80, cg = 225, cb = 140;
        if (cap <= 15) { cr = 255; cg = 65; cb = 65; }
        else if (cap <= 40) { cr = 250; cg = 180; cb = 50; }
        int lit = (c.mode == BP_RGB_BAT_SOLID)
                      ? BP_RGB_LED_COUNT
                      : ((cap * BP_RGB_LED_COUNT + 99) / 100);
        if (lit < 1 && c.mode == BP_RGB_BAT_BAR) lit = 1;
        for (int i = 0; i < lit && i < BP_RGB_LED_COUNT; i++) {
            out_r[i] = (uint8_t)((float)cr * scale);
            out_g[i] = (uint8_t)((float)cg * scale);
            out_b[i] = (uint8_t)((float)cb * scale);
        }
    } else if (c.mode == BP_RGB_MARQUEE) {
        int head = (int)((now_ms / 80u) % BP_RGB_LED_COUNT);
        for (int i = 0; i < BP_RGB_LED_COUNT; i++) {
            int d = (head - i + BP_RGB_LED_COUNT) % BP_RGB_LED_COUNT;
            float k = (d == 0) ? 1.0f : (d == 1 ? 0.55f : (d == 2 ? 0.22f : 0.05f));
            out_r[i] = (uint8_t)((float)br * scale * k);
            out_g[i] = (uint8_t)((float)bg * scale * k);
            out_b[i] = (uint8_t)((float)bb * scale * k);
        }
    } else if (c.mode == BP_RGB_CHASER) {
        float phase = (float)(now_ms % 1800u) / 1800.0f;
        for (int i = 0; i < BP_RGB_LED_COUNT; i++) {
            float pos = (float)i / (float)BP_RGB_LED_COUNT;
            float w = 0.5f + 0.5f * bp_sinf_fast((phase + pos) * 6.2831853f);
            float k = 0.12f + 0.88f * w * w;
            out_r[i] = (uint8_t)((float)br * scale * k);
            out_g[i] = (uint8_t)((float)bg * scale * k);
            out_b[i] = (uint8_t)((float)bb * scale * k);
        }
    }
}
