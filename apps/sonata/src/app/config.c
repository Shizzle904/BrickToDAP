#define _GNU_SOURCE
#include "../app_state.h"
#include "brick_file.h"
#include "bi_sound.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include <unistd.h>

/* ============================ input & config state ============================ */
int bl_default = 128;

/* Joystick button indices (TrimUI Brick stock mapping). Override in buttons.ini. */
int jmap[BT_COUNT]  = { -1, -1, -1, -1, 1, 0, 3, 2, 4, 5, 6, 7, 8, -1, -1 };
int jsmap[BT_COUNT] = { -1, -1, -1, -1, 1, 0, 3, 2, 4, 5, 6, 7, 8, -1, -1 };   /* /dev/input/js0 button numbers */
static const char *bt_names[BT_COUNT] = {
    "UP", "DOWN", "LEFT", "RIGHT", "A", "B", "X", "Y", "L1", "R1", "SELECT", "START", "MENU", "L2", "R2"
};

Hotkey hks[HK_N];
int audio_log = 0;
int start_dim = 0;         /* 1 = START also enters Dim/Night mode; 0 = Shuffle/Album (SELECT or MENU toggles Dim) */
int toast_on  = 1;
int clock_12h = 0;
int vis_ms    = 33;        /* vis_ms: milliseconds per visualizer frame */
int axis_l2   = 2;         /* L2/R2 triggers are analog axes on the Brick */
int axis_r2   = 5;

static int bt_from_name(const char *n) {
    for (int i = 0; i < BT_COUNT; i++) if (!strcasecmp(n, bt_names[i])) return i;
    return -1;
}

static void parse_hk(Hotkey *h, const char *v) {      /* "MENU+R1" or "MENU+SELECT@800" (hold ms) */
    char b[64];
    snprintf(b, sizeof b, "%s", v);
    b[strcspn(b, "\r\n")] = 0;
    h->mask = 0; h->hold = 0; h->armed = h->fired = 0;
    char *at = strchr(b, '@');
    if (at) { *at = 0; h->hold = atoi(at + 1); }
    char *saveptr = NULL;
    for (char *t = strtok_r(b, "+ \t", &saveptr); t; t = strtok_r(NULL, "+ \t", &saveptr)) {
        int i = bt_from_name(t);
        if (i >= BT_A) h->mask |= 1u << i;
    }
}

void load_buttons(void) {
    int screen_ioctl = 1, screen_backlight = 0;
    int dim_brightness_cfg = 2, dim_overlay_alpha_cfg = 165, led_dim_scale_cfg = 15;
    int led_screen_off = 0;
    parse_hk(&hks[HK_PAUSE], "MENU+START");
    parse_hk(&hks[HK_NEXT],  "MENU+R1");
    parse_hk(&hks[HK_PREV],  "MENU+L1");
    FILE *f = fopen("buttons.ini", "r");
    if (!f) return;
    char line[300];
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq || line[0] == '#') continue;
        *eq = 0;
        const char *val = eq + 1;
        int v = atoi(val);
        line[strcspn(line, " \t")] = 0;
        if (!strcasecmp(line, "screen_ioctl")) { screen_ioctl = v; continue; }
        if (!strcasecmp(line, "screen_backlight")) { screen_backlight = v; continue; }
        if (!strcasecmp(line, "dim_brightness")) { dim_brightness_cfg = v; continue; }
        if (!strcasecmp(line, "dim_overlay_alpha")) { dim_overlay_alpha_cfg = v; continue; }
        if (!strcasecmp(line, "led_dim_scale")) { led_dim_scale_cfg = v; continue; }
        if (!strcasecmp(line, "start_dim")) { start_dim = v != 0; continue; }
        if (!strcasecmp(line, "audio_log")) { audio_log = v; continue; }
        if (!strcasecmp(line, "led_screen_off")) { led_screen_off = v; continue; }
        if (!strcasecmp(line, "vis_sync_ms")) { engine_set_vis_sync(v); continue; }
        if (!strcasecmp(line, "vis_ms")) { vis_ms = v < 16 ? 16 : v > 200 ? 200 : v; continue; }
        if (!strcasecmp(line, "clock_12h")) { clock_12h = v; continue; }
        if (!strncasecmp(line, "js_", 3)) { int i = bt_from_name(line + 3); if (i >= BT_A) jsmap[i] = v; continue; }
        if (!strcasecmp(line, "hk_pause")) { parse_hk(&hks[HK_PAUSE], val); continue; }
        if (!strcasecmp(line, "hk_next"))  { parse_hk(&hks[HK_NEXT], val);  continue; }
        if (!strcasecmp(line, "hk_prev"))  { parse_hk(&hks[HK_PREV], val);  continue; }
        if (!strcasecmp(line, "toast"))    { toast_on = v; continue; }
        if (!strcasecmp(line, "axis_l2"))  { axis_l2 = v; continue; }
        if (!strcasecmp(line, "axis_r2"))  { axis_r2 = v; continue; }
        if (!strcasecmp(line, "brightness")) { bl_default = v; continue; }
        int i = bt_from_name(line);
        if (i >= BT_A) jmap[i] = v;
    }
    fclose(f);
    platform_set_display_opts(screen_ioctl, screen_backlight, bl_default);
    platform_set_dim_opts(dim_brightness_cfg, dim_overlay_alpha_cfg, led_dim_scale_cfg);
    platform_led_set_screen_off_dark(led_screen_off);
}

/* ============================ settings.cfg ============================ */
static const char *const sort_cfg_names[SORT_LIST_COUNT] = { "albums", "artists", "songs", "folders" };

/* Publishes the sound settings as the system-wide defaults that other apps read. */
static void sound_publish(void) {
    static const double scale[ENGINE_TUBE_NPARAM] = { 100.0, 100.0, 10.0, 1.0, 10.0 };
    BiSoundCfg c;
    double tv[ENGINE_TUBE_NPARAM];
    bi_sound_defaults(&c);
    c.tube_on = engine_get_tube();
    c.tube_preset = engine_get_tube_preset();
    c.tube_match = engine_get_tube_match();
    engine_get_tube_custom(tv);
    for (int i = 0; i < ENGINE_TUBE_NPARAM; i++) c.tube_v[i] = (int)lround(tv[i] * scale[i]);
    c.xf_on = engine_get_crossfeed();
    engine_get_crossfeed_params(&c.xf_fcut, &c.xf_feed);
    engine_get_style(&c.style, &c.style_level, &c.style_opt1, &c.style_opt2);
    c.ir_on = engine_get_ir();
    c.ir_mix = engine_get_ir_mix();
    engine_get_ir_file(c.ir_file, sizeof(c.ir_file));
    c.os_out = (int)g_os_out_mode;
    c.os_filter = (int)g_os_filter;
    c.os_mult = (int)g_os_mult;
    c.os_avoid_352k = g_os_avoid_352k;
    c.os_dsd = (int)g_os_dsd_mode;
    c.os_headroom = g_os_headroom;
    c.bt_loud = g_bt_gain_mode;
    bi_sound_save(&c);
}

void settings_save(void) {
    FILE *f = fopen("settings.cfg.tmp", "w");
    if (!f) return;
    fprintf(f, "theme=%s\nvis=%d\nled=%d\nled_mode=%d\nlang=%s\nkeep_awake=%d\neco_mode=%d\ncpu_uv_mode=%d\ncpu_mode=%d\n",
            themes[theme_cur].name, vis_mode, platform_led_get_mode() != LED_MODE_OFF ? 1 : 0,
            (int)platform_led_get_mode(), g_ui_lang == LANG_ZH ? "zh" : "en",
            g_keep_awake_cfg, (int)platform_eco_get_mode(), (int)platform_cpu_uv_get_mode(), (int)platform_cpu_get_mode());
    fprintf(f, "usb_link_enabled=%d\nusb_hi_res_32bit=%d\nusb_native_rate=%d\nusb_hotplug_mode=%d\nusb_dim_eq_preset=%d\nusb_bypass_builtin_eq=%d\nos_out_mode=%d\nos_filter=%d\nos_mult=%d\nos_avoid_352k=%d\nos_dsd_mode=%d\nos_headroom=%d\nbt_gain=%d\nreplaygain=%d\nlrc_view=%d\neq=",
            g_usb_cfg.enabled, g_usb_cfg.hi_res_32bit, g_usb_cfg.native_rate,
            g_usb_cfg.hotplug_mode, g_usb_cfg.dim_eq_preset, g_usb_cfg.auto_bypass_builtin_eq,
            (int)g_os_out_mode, (int)g_os_filter, (int)g_os_mult, g_os_avoid_352k, (int)g_os_dsd_mode, g_os_headroom,
            g_bt_gain_mode,
            (int)engine_get_replaygain_mode(), g_lrc_view);
    for (int k = 0; k < 10; k++) fprintf(f, "%d%s", (int)lroundf(engine_eq_get(k)), k < 9 ? "," : "\n");
    fprintf(f, "skin=%s\npalette=%s\n", g_skin_ovr[0] ? g_skin_ovr : "follow", g_pal_ovr[0] ? g_pal_ovr : "follow");
    fprintf(f, "sleep_end=%d\n", g_sleep_end);
    fprintf(f, "tube=%d\ntube_preset=%d\ntube_match=%d\n",
            engine_get_tube(), engine_get_tube_preset(), engine_get_tube_match());
    {
        /* Custom tube parameters as scaled integers (locale-proof): voice dB x100,
         * even x100, knee dB x10, soft %, output dB x10. */
        double tv[ENGINE_TUBE_NPARAM];
        engine_get_tube_custom(tv);
        fprintf(f, "tube_custom=%ld,%ld,%ld,%ld,%ld\n", lround(tv[0] * 100.0), lround(tv[1] * 100.0),
                lround(tv[2] * 10.0), lround(tv[3]), lround(tv[4] * 10.0));
    }
    for (int i = 0; i < SORT_LIST_COUNT; i++) {
        int rev, key = (int)browse_get_sort((SortList)i, &rev);
        fprintf(f, "sort_%s=%d,%d\n", sort_cfg_names[i], key, rev);
    }
    {
        int fcut, feed;
        engine_get_crossfeed_params(&fcut, &feed);
        fprintf(f, "xfeed=%d\nxfeed_fcut=%d\nxfeed_feed=%d\n", engine_get_crossfeed(), fcut, feed);
    }
    {
        int kind, level, opt1, opt2;
        engine_get_style(&kind, &level, &opt1, &opt2);
        fprintf(f, "style=%d\nstyle_level=%d\nstyle_opt1=%d\nstyle_opt2=%d\n", kind, level, opt1, opt2);
    }
    {
        char name[112];
        engine_get_ir_file(name, sizeof(name));
        fprintf(f, "ir=%d\nir_mix=%d\nir_file=%s\n", engine_get_ir(), engine_get_ir_mix(), name);
    }
    bi_file_commit(f, "settings.cfg.tmp", "settings.cfg");
    sound_publish();
}

void settings_load(void) {
    FILE *f = fopen("settings.cfg", "r");
    if (!f) return;
    char line[128];
    int has_led_mode = 0;
    int has_os_v2 = 0;
    int legacy_os_algo = -1;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "vis=", 4)) vis_mode = atoi(line + 4) & 3;
        else if (!strncmp(line, "led_mode=", 9)) {
            int m = atoi(line + 9);
            if (m >= 0 && m < LED_MODE_COUNT) { platform_led_set_mode((LedMode)m); has_led_mode = 1; }
        }
        else if (!strncmp(line, "led=", 4)) {
            if (!has_led_mode) platform_led_set_mode(atoi(line + 4) ? LED_MODE_VU : LED_MODE_OFF);
        }
        else if (!strncmp(line, "lang=", 5)) {
            g_ui_lang = (!strcasecmp(line + 5, "en")) ? LANG_EN : LANG_ZH;
        }
        else if (!strncmp(line, "keep_awake=", 11)) g_keep_awake_cfg = atoi(line + 11) != 0;
        else if (!strncmp(line, "eco_mode=", 9)) {
            int m = atoi(line + 9);
            if (m >= 0 && m < ECO_MODE_COUNT) platform_eco_load_saved((EcoMode)m);
        }
        else if (!strncmp(line, "cpu_uv_mode=", 12)) {
            int m = atoi(line + 12);
            if (m >= 0 && m < CPU_UV_COUNT) platform_cpu_uv_set_mode((CpuUvMode)m);
        }
        else if (!strncmp(line, "cpu_mode=", 9)) {
            int m = atoi(line + 9);
            if (m >= 0 && m < CPU_MODE_COUNT) platform_cpu_set_mode((CpuMode)m);
        }
        else if (!strncmp(line, "usb_link_enabled=", 17)) g_usb_cfg.enabled = atoi(line + 17) != 0;
        else if (!strncmp(line, "usb_hi_res_32bit=", 17)) g_usb_cfg.hi_res_32bit = atoi(line + 17) != 0;
        else if (!strncmp(line, "usb_native_rate=", 16))  g_usb_cfg.native_rate = atoi(line + 16) != 0;
        else if (!strncmp(line, "usb_hotplug_mode=", 17)) {
            int m = atoi(line + 17);
            if (m >= 0 && m < USB_HOTPLUG_MODE_COUNT) g_usb_cfg.hotplug_mode = m;
        }
        else if (!strncmp(line, "usb_dim_eq_preset=", 18)) {
            int m = atoi(line + 18);
            if (m >= 0 && m < USB_DIM_EQ_COUNT) g_usb_cfg.dim_eq_preset = m;
        }
        else if (!strncmp(line, "usb_bypass_builtin_eq=", 22)) g_usb_cfg.auto_bypass_builtin_eq = atoi(line + 22) != 0;
        else if (!strncmp(line, "os_out_mode=", 12)) {
            int m = atoi(line + 12);
            if (m >= 0 && m < OS_OUT_COUNT) { g_os_out_mode = (OsOutMode)m; has_os_v2 = 1; }
        }
        else if (!strncmp(line, "os_filter=", 10)) {
            int m = atoi(line + 10);
            if (m >= 0 && m < OS_FLT_COUNT) { g_os_filter = (OsFilter)m; has_os_v2 = 1; }
        }
        else if (!strncmp(line, "os_algo=", 8)) {
            legacy_os_algo = atoi(line + 8);
        }
        else if (!strncmp(line, "os_mult=", 8)) {
            int m = atoi(line + 8);
            if (m >= 0 && m < OS_MULT_COUNT) g_os_mult = (OsMult)m;
        }
        else if (!strncmp(line, "os_avoid_352k=", 14)) {
            g_os_avoid_352k = atoi(line + 14) ? 1 : 0;
        }
        else if (!strncmp(line, "os_dsd_mode=", 12)) {
            int m = atoi(line + 12);
            if (m >= 0 && m < OS_DSD_MODE_COUNT) g_os_dsd_mode = (OsDsdMode)m;
        }
        else if (!strncmp(line, "os_headroom=", 12)) {
            int m = atoi(line + 12);
            if (m >= 0 && m < OS_HR_COUNT) g_os_headroom = m;
        }
        else if (!strncmp(line, "bt_gain=", 8)) {
            int m = atoi(line + 8);
            if (m < 0) m = 0;
            if (m > 3) m = 3;
            g_bt_gain_mode = m;
        }
        else if (!strncmp(line, "replaygain=", 11)) {
            int m = atoi(line + 11);
            if (m >= 0 && m < RG_COUNT) engine_set_replaygain_mode((ReplayGainMode)m);
        }
        else if (!strncmp(line, "sort_mode=", 10)) {
            /* Up to 0.1.4 one key was shared by albums and songs: 1 = artist, 2 = track count / path */
            int m = atoi(line + 10);
            if (m == 1 || m == 2) {
                browse_set_sort(SORT_LIST_ALBUMS, m == 1 ? SORT_ARTIST : SORT_AMOUNT, 0);
                browse_set_sort(SORT_LIST_SONGS, m == 1 ? SORT_ARTIST : SORT_PATH, 0);
            }
        }
        else if (!strncmp(line, "sort_", 5)) {
            for (int i = 0; i < SORT_LIST_COUNT; i++) {
                size_t n = strlen(sort_cfg_names[i]);
                int key, rev;
                if (!strncmp(line + 5, sort_cfg_names[i], n) && sscanf(line + 5 + n, "=%d,%d", &key, &rev) == 2)
                    browse_set_sort((SortList)i, (SortKey)key, rev);
            }
        }
        else if (!strncmp(line, "lrc_view=", 9)) g_lrc_view = atoi(line + 9) != 0;
        else if (!strncmp(line, "sleep_end=", 10)) {
            int m = atoi(line + 10);
            if (m >= 0 && m < SLEEP_END_COUNT) g_sleep_end = m;
        }
        else if (!strncmp(line, "tube_preset=", 12)) engine_set_tube_preset(atoi(line + 12));
        else if (!strncmp(line, "tube_custom=", 12)) {
            static const double scale[ENGINE_TUBE_NPARAM] = { 100.0, 100.0, 10.0, 1.0, 10.0 };
            double tv[ENGINE_TUBE_NPARAM];
            engine_get_tube_custom(tv);
            const char *p = line + 12;
            for (int k = 0; k < ENGINE_TUBE_NPARAM && *p; k++) {
                tv[k] = (double)atoi(p) / scale[k];
                p = strchr(p, ',');
                if (!p) break;
                p++;
            }
            engine_set_tube_custom(tv);
        }
        else if (!strncmp(line, "tube_match=", 11)) engine_set_tube_match(atoi(line + 11) != 0);
        else if (!strncmp(line, "tube=", 5)) engine_set_tube(atoi(line + 5) != 0);
        else if (!strncmp(line, "xfeed=", 6)) engine_set_crossfeed(atoi(line + 6) != 0);
        else if (!strncmp(line, "xfeed_fcut=", 11)) {
            int feed;
            engine_get_crossfeed_params(NULL, &feed);
            engine_set_crossfeed_params(atoi(line + 11), feed);
        }
        else if (!strncmp(line, "xfeed_feed=", 11)) {
            int fcut;
            engine_get_crossfeed_params(&fcut, NULL);
            engine_set_crossfeed_params(fcut, atoi(line + 11));
        }
        else if (!strncmp(line, "style=", 6)) engine_set_style(atoi(line + 6));
        else if (!strncmp(line, "style_", 6)) {
            int level, opt1, opt2;
            engine_get_style(NULL, &level, &opt1, &opt2);
            if (!strncmp(line, "style_level=", 12)) level = atoi(line + 12);
            else if (!strncmp(line, "style_opt1=", 11)) opt1 = atoi(line + 11);
            else if (!strncmp(line, "style_opt2=", 11)) opt2 = atoi(line + 11);
            engine_set_style_params(level, opt1, opt2);
        }
        else if (!strncmp(line, "ir=", 3)) engine_set_ir(atoi(line + 3) != 0);
        else if (!strncmp(line, "ir_mix=", 7)) engine_set_ir_mix(atoi(line + 7));
        else if (!strncmp(line, "ir_file=", 8)) engine_set_ir_file(line + 8);
        else if (!strncmp(line, "eq=", 3)) {
            char *p = line + 3;
            for (int k = 0; k < 10 && *p; k++) {
                engine_eq_set(k, (float)atoi(p));
                char *c = strchr(p, ',');
                if (!c) break;
                p = c + 1;
            }
        }
        else if (!strncmp(line, "theme=", 6)) {
            /* Legacy accent themes were retired with the layout skins: colours now come from the
             * global palette (desktop or Sonata override), so the old name is ignored. */
            theme_cur = 0;
        }
        else if (!strncmp(line, "skin=", 5)) {
            const char *v = line + 5;
            snprintf(g_skin_ovr, sizeof(g_skin_ovr), "%s", (strcmp(v, "follow") == 0) ? "" : v);
        }
        else if (!strncmp(line, "palette=", 8)) {
            const char *v = line + 8;
            snprintf(g_pal_ovr, sizeof(g_pal_ovr), "%s", (strcmp(v, "follow") == 0) ? "" : v);
        }
    }
    fclose(f);
    if (!has_os_v2 && legacy_os_algo >= 0) {
        os_migrate_legacy_algo(legacy_os_algo, &g_os_out_mode, &g_os_filter);
    }
    g_os_filter = os_normalize_filter_for_out(g_os_filter, g_os_out_mode);
    sound_publish();
}

/* ============================ queue.cfg (custom queue persistence) ============================ */
void queue_save(void) {
    int *q = NULL;
    int cur = -1;
    int n = engine_get_queue_all(&q, &cur);
    if (n <= 0 || !q) { free(q); return; }
    FILE *f = fopen("queue.cfg.tmp", "w");
    if (!f) { free(q); return; }
    for (int i = 0; i < n; i++) {
        int s = q[i];
        if (s < 0 || s >= g_nsongs) continue;
        char key[560];
        song_stable_key(&g_songs[s], key, sizeof(key));
        fprintf(f, "%s\n", key);
    }
    free(q);
    bi_file_commit(f, "queue.cfg.tmp", "queue.cfg");
}

int queue_load(int **out_songs) {
    if (!out_songs) return 0;
    *out_songs = NULL;
    FILE *f = fopen("queue.cfg", "r");
    if (!f) return 0;
    int *arr = NULL, n = 0, cap = 0;
    char line[600];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (!line[0]) continue;
        int idx = browse_find_song_by_path(line);
        if (idx < 0) continue;
        if (n == cap) {
            int ncap = cap ? cap * 2 : 64;
            int *na = realloc(arr, (size_t)ncap * sizeof(int));
            if (!na) break;
            arr = na;
            cap = ncap;
        }
        arr[n++] = idx;
    }
    fclose(f);
    if (n <= 0) { free(arr); return 0; }
    *out_songs = arr;
    return n;
}

/* ============================ resume.cfg ============================ */
void resume_save(void) {
    if (!sn.valid || sn.ended || sn.song < 0 || sn.song >= g_nsongs) return;
    if (q_kind == 6) queue_save();
    FILE *f = fopen("resume.cfg.tmp", "w");
    if (!f) return;
    double pos = sn.dur > 0 && sn.elapsed > sn.dur - 3.0 ? 0.0 : sn.elapsed;      /* nearly finished: start that song over */
    char key[560];
    song_stable_key(&g_songs[sn.song], key, sizeof(key));
    fprintf(f, "kind=%d\nshuffle=%d\nrepeat=%d\npos=%.1f\npath=%s\nplaylist=%s\nfolder=%s\n",
            q_kind ? q_kind : 1, sn.shuffle, sn.repeat, pos, key,
            (q_kind == 4) ? q_pl_name : "",
            (q_kind == 5) ? q_folder_dir : "");
    bi_file_commit(f, "resume.cfg.tmp", "resume.cfg");
}

void resume_load(void) {
    FILE *f = fopen("resume.cfg", "r");
    if (!f) return;
    char line[600];
    int got = 0;
    rs_pl_name[0] = '\0';
    rs_folder_dir[0] = '\0';
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "kind=", 5)) rs_kind = atoi(line + 5);
        else if (!strncmp(line, "shuffle=", 8)) rs_shuffle = atoi(line + 8);
        else if (!strncmp(line, "repeat=", 7)) rs_repeat = atoi(line + 7);
        else if (!strncmp(line, "pos=", 4)) rs_pos = atof(line + 4);
        else if (!strncmp(line, "playlist=", 9)) snprintf(rs_pl_name, sizeof rs_pl_name, "%s", line + 9);
        else if (!strncmp(line, "folder=", 7)) snprintf(rs_folder_dir, sizeof rs_folder_dir, "%s", line + 7);
        else if (!strncmp(line, "path=", 5)) { snprintf(rs_path, sizeof rs_path, "%s", line + 5); got = 1; }
    }
    fclose(f);
    rs_valid = got;
}

void resume_tick(void) {                       /* save on song/pause changes, and every 45s while playing to reduce flash wear */
    static Uint32 last_ms;
    static int last_song = -1, last_paused = -1;
    static double last_pos = -100;
    if (!sn.valid) return;
    Uint32 now = SDL_GetTicks();
    int forced = sn.song != last_song || sn.paused != last_paused;
    if (!forced && (now - last_ms < 45000u || fabs(sn.elapsed - last_pos) < 1.0)) return;
    last_ms = now;
    last_song = sn.song;
    last_paused = sn.paused;
    last_pos = sn.elapsed;
    resume_save();
}
