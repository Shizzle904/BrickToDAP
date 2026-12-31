/*
 * Per-zone effects, status colours and the screen-off frame, layered over the 14-LED frame.
 * LEDs: 0..7 top bar, 8..9 F2/F1, 10..13 L1 L2 R1 R2.
 */
#include "bp_internal.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define SLEEP_HINT_MS 300000u

static const struct { int first, count; } k_zone[BP_ZONE_COUNT] = {
    [BP_ZONE_TOP]      = { 0, 8 },
    [BP_ZONE_SHOULDER] = { 10, 4 },
    [BP_ZONE_F]        = { 8, 2 },
};

/* 0..1..0 over one period, squared so the dim end lasts longer. */
static float breathe(uint32_t now_ms, uint32_t period, float floor) {
    float x = (float)(now_ms % period) / (float)period;
    float tri = x < 0.5f ? x * 2.0f : 2.0f - x * 2.0f;
    return floor + (1.0f - floor) * tri * tri;
}

static void put(uint8_t *r, uint8_t *g, uint8_t *b, int i, const uint8_t c[3], float k) {
    r[i] = (uint8_t)((float)c[0] * k);
    g[i] = (uint8_t)((float)c[1] * k);
    b[i] = (uint8_t)((float)c[2] * k);
}

static void fill(uint8_t *r, uint8_t *g, uint8_t *b, int zone, const uint8_t c[3], float k) {
    for (int i = 0; i < k_zone[zone].count; i++) put(r, g, b, k_zone[zone].first + i, c, k);
}

void bp_led_apply_zones(const BpLedConfig *cfg, uint32_t now_ms, int bat_pct,
                        uint8_t theme_r, uint8_t theme_g, uint8_t theme_b,
                        uint8_t r[BP_RGB_LED_COUNT], uint8_t g[BP_RGB_LED_COUNT],
                        uint8_t b[BP_RGB_LED_COUNT]) {
    if (!cfg) return;
    float scale = (float)cfg->bright_pct / 100.0f;
    for (int z = 0; z < BP_ZONE_COUNT; z++) {
        BpZoneFx fx = cfg->zone[z].fx;
        if (fx == BP_ZFX_FOLLOW) continue;
        int first = k_zone[z].first, n = k_zone[z].count;
        uint8_t c[3];
        bp_led_resolve_color(cfg->zone[z].color_idx, theme_r, theme_g, theme_b, &c[0], &c[1], &c[2]);
        if (fx == BP_ZFX_OFF) {
            fill(r, g, b, z, c, 0.0f);
        } else if (fx == BP_ZFX_STATIC) {
            fill(r, g, b, z, c, scale);
        } else if (fx == BP_ZFX_BREATHE) {
            fill(r, g, b, z, c, scale * breathe(now_ms, 2600u, 0.12f));
        } else if (fx == BP_ZFX_RUN) {
            int head = (int)((now_ms / 140u) % (uint32_t)n);
            for (int i = 0; i < n; i++) {
                int d = (head - i + n) % n;
                put(r, g, b, first + i, c, scale * (d == 0 ? 1.0f : d == 1 ? 0.35f : 0.08f));
            }
        } else {
            int cap = bat_pct < 0 ? 0 : bat_pct > 100 ? 100 : bat_pct;
            uint8_t bc[3] = { 80, 225, 140 };
            if (cap <= 15) { bc[0] = 255; bc[1] = 65; bc[2] = 65; }
            else if (cap <= 40) { bc[0] = 250; bc[1] = 180; bc[2] = 50; }
            int lit = (cap * n + 99) / 100;
            if (lit < 1) lit = 1;
            for (int i = 0; i < n; i++) put(r, g, b, first + i, bc, i < lit ? scale : 0.0f);
        }
    }
}

static int has(const char *s, const char *word) {
    size_t n = strlen(word);
    for (; s && *s; s++)
        if (strncasecmp(s, word, n) == 0) return 1;
    return 0;
}

/* Colour for the top bar; 0 when nothing is playing or the format is unknown. */
static int quality_color(const BpLedStatus *st, uint8_t c[3]) {
    static const struct { const char *word; uint8_t rgb[3]; } k_bt[] = {
        { "LDAC", { 188, 120, 255 } }, { "APTX", { 64, 128, 255 } },
        { "AAC",  { 0, 220, 230 } },   { "SBC",  { 232, 236, 242 } },
    };
    if (!st->playing) return 0;
    for (size_t i = 0; i < sizeof k_bt / sizeof k_bt[0]; i++) {
        if (has(st->output, k_bt[i].word)) { memcpy(c, k_bt[i].rgb, 3); return 1; }
    }
    static const uint8_t dsd[3] = { 255, 188, 64 }, hires[3] = { 127, 233, 255 },
                         lossless[3] = { 82, 226, 150 }, lossy[3] = { 232, 236, 242 };
    const uint8_t *pick = NULL;
    if (has(st->format, "DSD") || has(st->format, "DSF") || has(st->format, "DFF")) pick = dsd;
    else if (st->sample_rate >= 88200) pick = hires;
    else if (has(st->format, "FLAC") || has(st->format, "WAV") || has(st->format, "ALAC") ||
             has(st->format, "APE") || has(st->format, "AIF") || has(st->format, "WV") ||
             has(st->format, "TTA")) pick = lossless;
    else if (has(st->format, "MP3") || has(st->format, "AAC") || has(st->format, "M4A") ||
             has(st->format, "OGG") || has(st->format, "OPUS") || has(st->format, "WMA")) pick = lossy;
    if (!pick) return 0;
    memcpy(c, pick, 3);
    return 1;
}

static int low_battery(const BpLedStatus *st) {
    return !st->charging && st->bat_pct > 10 && st->bat_pct <= 15;
}

static int sleep_near(const BpLedStatus *st) {
    return st->sleep_rem_ms > 0 && st->sleep_rem_ms <= SLEEP_HINT_MS;
}

void bp_led_apply_status(const BpLedConfig *cfg, const BpLedStatus *st, uint32_t now_ms,
                         uint8_t r[BP_RGB_LED_COUNT], uint8_t g[BP_RGB_LED_COUNT],
                         uint8_t b[BP_RGB_LED_COUNT]) {
    if (!cfg || !st || !cfg->status) return;
    float scale = (float)cfg->bright_pct / 100.0f;
    uint8_t c[3];
    if (quality_color(st, c)) fill(r, g, b, BP_ZONE_TOP, c, scale);
    if (sleep_near(st)) {
        static const uint8_t night[3] = { 143, 168, 255 };
        float fade = 0.35f + 0.65f * (float)st->sleep_rem_ms / (float)SLEEP_HINT_MS;
        fill(r, g, b, BP_ZONE_SHOULDER, night, scale * fade * breathe(now_ms, 5000u, 0.15f));
    }
    if (low_battery(st)) {
        static const uint8_t red[3] = { 255, 86, 104 };
        fill(r, g, b, BP_ZONE_F, red, scale * breathe(now_ms, 3600u, 0.12f));
    } else if (st->charge_hold) {
        static const uint8_t green[3] = { 82, 226, 150 };
        fill(r, g, b, BP_ZONE_F, green, scale * 0.25f);
    }
}

uint32_t bp_led_zones_interval(const BpLedConfig *cfg, const BpLedStatus *st) {
    if (!cfg) return 0;
    uint32_t iv = 0;
    for (int z = 0; z < BP_ZONE_COUNT; z++) {
        if (cfg->zone[z].fx == BP_ZFX_BREATHE || cfg->zone[z].fx == BP_ZFX_RUN) iv = 66u;
    }
    if (!iv && cfg->status && st && (sleep_near(st) || low_battery(st))) iv = 100u;
    return iv;
}

static uint32_t s_key_ms;

void bp_led_note_key(uint32_t now_ms) {
    s_key_ms = now_ms ? now_ms : 1u;
}

BpRgbMode bp_led_desktop_mode(void) {
    BpLedConfig cfg;
    (void)bp_led_config_load(NULL, &cfg);
    return cfg.mode;
}

int bp_led_key_fading(void) {
    return s_key_ms && bp_now_ms() - s_key_ms < 400u && bp_led_desktop_mode() == BP_RGB_KEY_REACTIVE;
}

const char *bp_led_mode_short(BpRgbMode mode, int is_zh) {
    switch (mode) {
    case BP_RGB_STATIC:       return is_zh ? "静态常亮" : "Static";
    case BP_RGB_KEY_REACTIVE: return is_zh ? "按键反应" : "Key Reactive";
    case BP_RGB_BAT_SOLID:    return is_zh ? "电量指示色" : "Bat Color";
    case BP_RGB_BAT_BAR:      return is_zh ? "电量进度条" : "Bat Bar";
    case BP_RGB_MARQUEE:      return is_zh ? "环形跑马灯" : "Marquee";
    case BP_RGB_CHASER:       return is_zh ? "流光追逐" : "Chaser";
    default:                  return is_zh ? "关闭" : "Off";
    }
}

/* Zones and status colours are layered over a frame that already carries the brightness. */
static void compose(const BpLedStatus *st, int use_zones, float dim,
                    uint8_t theme_r, uint8_t theme_g, uint8_t theme_b,
                    uint8_t r[BP_RGB_LED_COUNT], uint8_t g[BP_RGB_LED_COUNT],
                    uint8_t b[BP_RGB_LED_COUNT]) {
    BpLedConfig cfg;
    (void)bp_led_config_load(NULL, &cfg);       /* re-read only when the file changes */
    uint32_t now = bp_now_ms();
    if (use_zones)
        bp_led_apply_zones(&cfg, now, st ? st->bat_pct : 100, theme_r, theme_g, theme_b, r, g, b);
    if (st) {
        BpLedStatus s = *st;
        if (!use_zones) s.playing = 0;   /* "all zones": no format colour over the top bar */
        bp_led_apply_status(&cfg, &s, now, r, g, b);
    }
    if (dim < 1.0f) {
        for (int i = 0; i < BP_RGB_LED_COUNT; i++) {
            r[i] = (uint8_t)((float)r[i] * dim);
            g[i] = (uint8_t)((float)g[i] * dim);
            b[i] = (uint8_t)((float)b[i] * dim);
        }
    }
    bp_led_write_frame_14(r, g, b);
}

/* An app's own effect arrives at full scale: apply the brightness the user set for the desktop. */
void bp_led_write_composed(const BpLedStatus *st, int use_zones, float dim,
                           uint8_t theme_r, uint8_t theme_g, uint8_t theme_b,
                           uint8_t r[BP_RGB_LED_COUNT], uint8_t g[BP_RGB_LED_COUNT],
                           uint8_t b[BP_RGB_LED_COUNT]) {
    BpLedConfig cfg;
    (void)bp_led_config_load(NULL, &cfg);
    float scale = (float)cfg.bright_pct / 100.0f;
    for (int i = 0; i < BP_RGB_LED_COUNT; i++) {
        r[i] = (uint8_t)((float)r[i] * scale);
        g[i] = (uint8_t)((float)g[i] * scale);
        b[i] = (uint8_t)((float)b[i] * scale);
    }
    compose(st, use_zones, dim, theme_r, theme_g, theme_b, r, g, b);
}

void bp_led_write_desktop(const BpLedStatus *st, float dim,
                          uint8_t theme_r, uint8_t theme_g, uint8_t theme_b) {
    BpLedConfig cfg;
    (void)bp_led_config_load(NULL, &cfg);
    uint32_t now = bp_now_ms();
    int bat = st && st->bat_pct >= 0 ? st->bat_pct : 100;
    uint8_t r[BP_RGB_LED_COUNT], g[BP_RGB_LED_COUNT], b[BP_RGB_LED_COUNT];
    bp_led_eval_effect(&cfg, now, s_key_ms, bat, theme_r, theme_g, theme_b, r, g, b);
    compose(st, 1, dim, theme_r, theme_g, theme_b, r, g, b);
}

/* The three brightness ceilings differ, so the same value looks brighter on some lamps.
 * Account for bp_led_write_frame_14() raising max_scale to 60 and applying 130% gain on TOP. */
static void even_out(float k[BP_ZONE_COUNT]) {
    static float s_k[BP_ZONE_COUNT] = { 1.0f, 1.0f, 1.0f };
    static uint32_t s_k_ms = 0;
    uint32_t now = bp_now_ms();
    if (s_k_ms && (now - s_k_ms) < 1000u) {
        memcpy(k, s_k, sizeof s_k);
        return;
    }
    static const char *const node[BP_ZONE_COUNT] = {
        [BP_ZONE_TOP]      = "/sys/class/led_anim/max_scale",
        [BP_ZONE_SHOULDER] = "/sys/class/led_anim/max_scale_lr",
        [BP_ZONE_F]        = "/sys/class/led_anim/max_scale_f1f2",
    };
    int v[BP_ZONE_COUNT], low = 0;
    for (int z = 0; z < BP_ZONE_COUNT; z++) {
        char buf[16];
        v[z] = bp_sysfs_read(node[z], buf, sizeof buf) ? atoi(buf) : 0;
        if (z == BP_ZONE_TOP && v[z] > 0) {
            if (v[z] < 60) v[z] = 60;
            v[z] = (v[z] * 130) / 100;
        }
        if (v[z] > 0 && (!low || v[z] < low)) low = v[z];
    }
    for (int z = 0; z < BP_ZONE_COUNT; z++) s_k[z] = v[z] > 0 ? (float)low / (float)v[z] : 1.0f;
    s_k_ms = now ? now : 1u;
    memcpy(k, s_k, sizeof s_k);
}

int bp_led_screen_off(const char *owner, int priority, int all_dark,
                      uint8_t accent_r, uint8_t accent_g, uint8_t accent_b) {
    if (bp_led_claim_owner(owner, priority) != 0) return -1;
    uint8_t r[BP_RGB_LED_COUNT] = {0}, g[BP_RGB_LED_COUNT] = {0}, b[BP_RGB_LED_COUNT] = {0};
    if (!all_dark) {
        BpLedConfig cfg;
        (void)bp_led_config_load(NULL, &cfg);
        all_dark = cfg.night_off;
    }
    if (!all_dark) {
        const uint8_t c[3] = { accent_r, accent_g, accent_b };
        float k[BP_ZONE_COUNT];
        even_out(k);
        for (int z = 0; z < BP_ZONE_COUNT; z++) fill(r, g, b, z, c, 0.08f * k[z]);
    }
    bp_led_write_frame_14(r, g, b);     /* identical frames are dropped, rechecked once a second */
    return 0;
}

int bp_led_night_off(void) {
    BpLedConfig cfg;
    (void)bp_led_config_load(NULL, &cfg);
    return cfg.night_off;
}

int bp_led_screen_vu(const char *owner, int priority, uint8_t accent_r, uint8_t accent_g,
                     uint8_t accent_b, float vu_l, float vu_r) {
    if (bp_led_claim_owner(owner, priority) != 0) return -1;
    uint8_t r[BP_RGB_LED_COUNT] = {0}, g[BP_RGB_LED_COUNT] = {0}, b[BP_RGB_LED_COUNT] = {0};
    if (!bp_led_night_off()) {
        float k[BP_ZONE_COUNT];
        even_out(k);
        bp_led_vu_frame(accent_r, accent_g, accent_b, vu_l, vu_r, 1, r, g, b);
        for (int i = 0; i < BP_RGB_LED_COUNT; i++) {
            /* 0..7 top bar, 8..9 F1/F2, 10..13 shoulders */
            float s = 0.12f * k[i < 8 ? BP_ZONE_TOP : i < 10 ? BP_ZONE_F : BP_ZONE_SHOULDER];
            r[i] = (uint8_t)((float)r[i] * s);
            g[i] = (uint8_t)((float)g[i] * s);
            b[i] = (uint8_t)((float)b[i] * s);
        }
    }
    bp_led_write_frame_14(r, g, b);
    return 0;
}

int bp_led_screen_follow(const char *owner, int priority, int all_dark) {
    static int held, low;
    static uint32_t checked_ms;
    int off = bp_is_screen_off();
    if (off) {
        uint32_t now = bp_now_ms();
        if (!checked_ms || now - checked_ms >= 30000u) {
            BpSysStatus sys;
            bp_poll_sys_status(&sys);
            low = !sys.charging && sys.bat_pct > 0 && sys.bat_pct <= 10;
            checked_ms = now ? now : 1u;
        }
    }
    if (off && !low) {
        if (bp_led_screen_off(owner, priority, all_dark, 90, 200, 250) == 0) held = 1;
        return 0;
    }
    if (!held) return 0;
    bp_led_shutdown();
    held = 0;
    return 1;
}
