#define _POSIX_C_SOURCE 200809L

#include "usbaudio_internal.h"
#include "cJSON.h"
#include "i18n.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

UsbLinkState g_usblink_state;

static unsigned int     g_last_poll_ms = 0;
static unsigned int     g_last_fast_ipc_ms = 0;
static unsigned int     g_last_app_probe_ms = 0;
static FileStamp        g_state_stamp;
static int              g_prev_alive = 0;
static int              g_prev_connected = 0;
static int              g_prev_card = -1;
static int              g_prev_hp = 0;
static int              g_prev_bt_connected = 0;
static int              g_prev_bt_rate = 0;
static char             g_prev_bt_codec[24] = "";
static char             g_prev_bt_mac[24] = "";
static int              g_prev_route_valid = 0;
static BiAudioRoute     g_prev_route_eff = BI_ROUTE_BUILTIN;
static int              g_prev_route_manual = 0;

static BiFileCache      g_bt_cache;
static BiBtState        g_bt_st;
static int              g_bt_ok = 0;

static BiFileCache      g_route_cache;
static BiAudioRouteState g_route_st;
static int              g_route_ok = 0;

static void clear_btaudio_state(void) {
    memset(&g_bt_cache, 0, sizeof(g_bt_cache));
    memset(&g_bt_st, 0, sizeof(g_bt_st));
    g_bt_ok = 0;
    g_usblink_state.bt_connected = 0;
    g_usblink_state.bt_dev_mac[0] = '\0';
    g_usblink_state.bt_dev_name[0] = '\0';
    g_usblink_state.bt_codec[0] = '\0';
    g_usblink_state.bt_format[0] = '\0';
    g_usblink_state.bt_sample_rate = 0;
    g_usblink_state.bt_bit_depth = 0;
}

static void parse_btaudio_state(int force) {
    if (force) g_bt_cache.valid = 0;
    int rc = bi_bt_state_read(&g_bt_st, &g_bt_cache);
    if (rc == 0) {
        g_bt_ok = 1;
    } else if (rc < 0) {
        clear_btaudio_state();
        return;
    }
    if (!g_bt_ok || !g_bt_st.daemon_running || !g_bt_st.connected) {
        g_usblink_state.bt_connected = 0;
        g_usblink_state.bt_dev_mac[0] = '\0';
        g_usblink_state.bt_dev_name[0] = '\0';
        g_usblink_state.bt_codec[0] = '\0';
        g_usblink_state.bt_format[0] = '\0';
        g_usblink_state.bt_sample_rate = 0;
        g_usblink_state.bt_bit_depth = 0;
        return;
    }

    g_usblink_state.bt_connected = 1;
    snprintf(g_usblink_state.bt_dev_mac, sizeof(g_usblink_state.bt_dev_mac), "%.23s", g_bt_st.dev_mac);
    snprintf(g_usblink_state.bt_dev_name, sizeof(g_usblink_state.bt_dev_name), "%.63s",
             g_bt_st.dev_name[0] ? g_bt_st.dev_name : "Bluetooth Audio");
    snprintf(g_usblink_state.bt_codec, sizeof(g_usblink_state.bt_codec), "%.23s",
             g_bt_st.active_codec[0] ? g_bt_st.active_codec : "A2DP");
    int sr = (g_bt_st.sample_rate >= 8000) ? g_bt_st.sample_rate : 48000;
    g_usblink_state.bt_sample_rate = sr;
    int is_hi = (strcasecmp(g_usblink_state.bt_codec, "LDAC") == 0 ||
                 strcasecmp(g_usblink_state.bt_codec, "aptX-HD") == 0);
    g_usblink_state.bt_bit_depth = is_hi ? 24 : 16;
    snprintf(g_usblink_state.bt_format, sizeof(g_usblink_state.bt_format), "%s",
             is_hi ? "S32_LE" : "S16_LE");
}

static void poll_audio_route_ipc(int force) {
    if (force) g_route_cache.valid = 0;
    int rc = bi_audio_route_read(&g_route_st, &g_route_cache);
    if (rc == 0) {
        g_route_ok = 1;
    } else if (rc < 0) {
        g_route_ok = 0;
        memset(&g_route_st, 0, sizeof(g_route_st));
    }
    g_usblink_state.route_valid = g_route_ok;
    if (g_route_ok) {
        g_usblink_state.route_effective = g_route_st.effective;
        g_usblink_state.route_manual_override = g_route_st.manual_override;
        g_usblink_state.route_manual = g_route_st.manual_route;
    } else {
        g_usblink_state.route_effective = BI_ROUTE_BUILTIN;
        g_usblink_state.route_manual_override = 0;
        g_usblink_state.route_manual = BI_ROUTE_BUILTIN;
    }
}

static int detect_builtin_card_index(void) {
    for (int i = 0; i < 8; i++) {
        char p[64];
        snprintf(p, sizeof(p), "/proc/asound/card%d/id", i);
        FILE *fp = fopen(p, "re");
        if (!fp) continue;
        char id[64] = "";
        int ok = 0;
        if (fgets(id, (int)sizeof(id), fp)) {
            size_t l = strlen(id);
            while (l > 0 && (id[l - 1] == '\n' || id[l - 1] == '\r' || id[l - 1] == ' ')) id[--l] = '\0';
            if (strcmp(id, "audiocodec") == 0) ok = 1;
        }
        fclose(fp);
        if (ok) return i;
    }
    return 0;
}

static void populate_builtin_defaults(void) {
    static const int k_def_rates[4] = { 44100, 48000, 96000, 192000 };
    if (g_usblink_state.builtin_card_index < 0) {
        g_usblink_state.builtin_card_index = detect_builtin_card_index();
    }
    if (g_usblink_state.num_builtin_rates <= 0) {
        for (int i = 0; i < 4; i++) g_usblink_state.builtin_rates[i] = k_def_rates[i];
        g_usblink_state.num_builtin_rates = 4;
    }
    if (g_usblink_state.builtin_fmt_mask == 0u) {
        g_usblink_state.builtin_fmt_mask = USBLINK_FMT_S16 | USBLINK_FMT_S24;
    }
}

/* Joinable async daemon launcher state (R5) */
static pthread_mutex_t g_launch_mu = PTHREAD_MUTEX_INITIALIZER;
static int             g_launch_status = 0; /* 0=idle, 1=launching, 2=ok, 3=fail */
static int             g_launch_thread_active = 0;
static int             g_launch_cancel = 0;
static pthread_t       g_launch_thread;

static int detect_installed_appdir(char *out_dir, size_t sz) {
    static const char *const candidates[] = {
        "/mnt/SDCARD/System/bricktodap/daemons/usbaudio",
        "/mnt/SDCARD/Apps/UsbAudio",
        "/mnt/SDCARD/Apps/UsbAudioBrick"
    };
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        char sh_path[300], bin_path[300];
        snprintf(sh_path, sizeof(sh_path), "%s/scripts/daemon.sh", candidates[i]);
        snprintf(bin_path, sizeof(bin_path), "%s/bin/usbaudio_daemon", candidates[i]);
        if (access(sh_path, F_OK) == 0 && access(bin_path, F_OK) == 0) {
            if (out_dir && sz > 0) snprintf(out_dir, sz, "%s", candidates[i]);
            return 1;
        }
    }
    return 0;
}

static int detect_daemon_pid(void) {
    FILE *fp = fopen(USBEQ_DAEMON_PID, "re");
    if (!fp) return 0;
    int pid = 0;
    if (fscanf(fp, "%d", &pid) != 1 || pid <= 1) {
        fclose(fp);
        return 0;
    }
    fclose(fp);

    if (kill((pid_t)pid, 0) != 0 && errno != EPERM) {
        return 0;
    }

    char cmd_path[64];
    snprintf(cmd_path, sizeof(cmd_path), "/proc/%d/cmdline", pid);
    FILE *cf = fopen(cmd_path, "rbe");
    if (!cf) return 0;
    char cmd[256];
    size_t n = fread(cmd, 1, sizeof(cmd) - 1, cf);
    fclose(cf);
    if (n == 0) return 0;
    for (size_t i = 0; i < n; i++) {
        if (cmd[i] == '\0') cmd[i] = ' ';
    }
    cmd[n] = '\0';
    if (!strstr(cmd, "usbaudio_daemon")) {
        return 0;
    }
    return pid;
}

static void parse_state_json_if_changed(int force) {
    struct stat st;
    if (stat(USBEQ_STATE_PATH, &st) != 0) return;
    if (!force && usblink_stamp_matches(&g_state_stamp, &st)) return;
    usblink_stamp_set(&g_state_stamp, &st);

    char *txt = usblink_read_whole_file(USBEQ_STATE_PATH);
    if (!txt) return;
    cJSON *root = cJSON_Parse(txt);
    free(txt);
    if (!root) return;

    cJSON *v;
    v = cJSON_GetObjectItemCaseSensitive(root, "daemon_pid");
    if (cJSON_IsNumber(v)) g_usblink_state.daemon_pid = v->valueint;
    v = cJSON_GetObjectItemCaseSensitive(root, "connected");
    if (cJSON_IsBool(v)) g_usblink_state.connected = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) g_usblink_state.connected = v->valueint ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "card_index");
    if (cJSON_IsNumber(v)) g_usblink_state.card_index = v->valueint;
    v = cJSON_GetObjectItemCaseSensitive(root, "card_name");
    if (cJSON_IsString(v) && v->valuestring) {
        snprintf(g_usblink_state.card_name, sizeof(g_usblink_state.card_name), "%s", v->valuestring);
    } else {
        g_usblink_state.card_name[0] = '\0';
    }
    v = cJSON_GetObjectItemCaseSensitive(root, "mixer_name");
    if (cJSON_IsString(v) && v->valuestring) {
        snprintf(g_usblink_state.mixer_name, sizeof(g_usblink_state.mixer_name), "%s", v->valuestring);
    } else {
        g_usblink_state.mixer_name[0] = '\0';
    }
    v = cJSON_GetObjectItemCaseSensitive(root, "db_min");
    if (cJSON_IsNumber(v)) g_usblink_state.db_min = v->valuedouble;
    v = cJSON_GetObjectItemCaseSensitive(root, "db_max");
    if (cJSON_IsNumber(v)) g_usblink_state.db_max = v->valuedouble;
    v = cJSON_GetObjectItemCaseSensitive(root, "db_cur");
    if (cJSON_IsNumber(v)) g_usblink_state.db_cur = v->valuedouble;
    v = cJSON_GetObjectItemCaseSensitive(root, "sys_vol");
    if (cJSON_IsNumber(v)) g_usblink_state.sys_vol = v->valueint;
    v = cJSON_GetObjectItemCaseSensitive(root, "muted");
    if (cJSON_IsBool(v)) g_usblink_state.muted = cJSON_IsTrue(v) ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "sw_vol_fallback");
    if (cJSON_IsBool(v)) g_usblink_state.sw_vol_fallback = cJSON_IsTrue(v) ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "eq_plugin_installed");
    if (cJSON_IsBool(v)) g_usblink_state.eq_plugin_installed = cJSON_IsTrue(v) ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "asound_hooked");
    if (cJSON_IsBool(v)) g_usblink_state.asound_hooked = cJSON_IsTrue(v) ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "appdir");
    if (cJSON_IsString(v) && v->valuestring && v->valuestring[0]) {
        snprintf(g_usblink_state.appdir, sizeof(g_usblink_state.appdir), "%s", v->valuestring);
        g_usblink_state.app_installed = 1;
    }

    g_usblink_state.num_supported_rates = 0;
    cJSON *rarr = cJSON_GetObjectItemCaseSensitive(root, "supported_rates");
    if (cJSON_IsArray(rarr)) {
        int n = cJSON_GetArraySize(rarr);
        for (int i = 0; i < n && g_usblink_state.num_supported_rates < USBLINK_MAX_RATES; i++) {
            cJSON *el = cJSON_GetArrayItem(rarr, i);
            if (cJSON_IsNumber(el) && el->valueint >= 8000) {
                g_usblink_state.supported_rates[g_usblink_state.num_supported_rates++] = el->valueint;
            }
        }
    }

    g_usblink_state.hid_connected = 0;
    g_usblink_state.hid_dev[0] = '\0';
    g_usblink_state.hid_name[0] = '\0';
    g_usblink_state.hid_last_key[0] = '\0';
    v = cJSON_GetObjectItemCaseSensitive(root, "hid_connected");
    if (cJSON_IsBool(v)) g_usblink_state.hid_connected = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) g_usblink_state.hid_connected = v->valueint ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "hid_dev");
    if (cJSON_IsString(v) && v->valuestring) {
        snprintf(g_usblink_state.hid_dev, sizeof(g_usblink_state.hid_dev), "%s", v->valuestring);
    }
    v = cJSON_GetObjectItemCaseSensitive(root, "hid_name");
    if (cJSON_IsString(v) && v->valuestring) {
        snprintf(g_usblink_state.hid_name, sizeof(g_usblink_state.hid_name), "%s", v->valuestring);
    }
    v = cJSON_GetObjectItemCaseSensitive(root, "hid_last_key");
    if (cJSON_IsString(v) && v->valuestring) {
        snprintf(g_usblink_state.hid_last_key, sizeof(g_usblink_state.hid_last_key), "%s", v->valuestring);
    }

    /* Built-in audiocodec metadata (strictly additive) */
    v = cJSON_GetObjectItemCaseSensitive(root, "builtin_card_index");
    if (cJSON_IsNumber(v) && v->valueint >= 0) g_usblink_state.builtin_card_index = v->valueint;
    else g_usblink_state.builtin_card_index = detect_builtin_card_index();

    g_usblink_state.num_builtin_rates = 0;
    cJSON *brarr = cJSON_GetObjectItemCaseSensitive(root, "builtin_rates");
    if (cJSON_IsArray(brarr)) {
        int n = cJSON_GetArraySize(brarr);
        for (int i = 0; i < n && g_usblink_state.num_builtin_rates < USBLINK_MAX_RATES; i++) {
            cJSON *el = cJSON_GetArrayItem(brarr, i);
            if (cJSON_IsNumber(el) && el->valueint >= 8000) {
                g_usblink_state.builtin_rates[g_usblink_state.num_builtin_rates++] = el->valueint;
            }
        }
    }
    unsigned int bmask = 0u;
    cJSON *bfarr = cJSON_GetObjectItemCaseSensitive(root, "builtin_formats");
    if (cJSON_IsArray(bfarr)) {
        int n = cJSON_GetArraySize(bfarr);
        for (int i = 0; i < n; i++) {
            cJSON *el = cJSON_GetArrayItem(bfarr, i);
            if (cJSON_IsString(el) && el->valuestring) {
                if (strstr(el->valuestring, "S32")) bmask |= USBLINK_FMT_S32;
                else if (strstr(el->valuestring, "S24")) bmask |= USBLINK_FMT_S24;
                else if (strstr(el->valuestring, "S16")) bmask |= USBLINK_FMT_S16;
            }
        }
    }
    g_usblink_state.builtin_fmt_mask = bmask;
    v = cJSON_GetObjectItemCaseSensitive(root, "hp_plugged");
    if (cJSON_IsBool(v)) g_usblink_state.hp_plugged = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) g_usblink_state.hp_plugged = v->valueint ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "eq_enabled");
    if (cJSON_IsBool(v)) g_usblink_state.eq_enabled = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) g_usblink_state.eq_enabled = v->valueint ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "builtin_dmix_eq_hooked");
    if (cJSON_IsBool(v)) g_usblink_state.builtin_dmix_eq_hooked = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) g_usblink_state.builtin_dmix_eq_hooked = v->valueint ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "builtin_eq_enabled");
    if (cJSON_IsBool(v)) g_usblink_state.builtin_eq_enabled = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) g_usblink_state.builtin_eq_enabled = v->valueint ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "bt_eq_enabled");
    if (cJSON_IsBool(v)) g_usblink_state.bt_eq_enabled = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) g_usblink_state.bt_eq_enabled = v->valueint ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "bt_eq_hooked");
    if (cJSON_IsBool(v)) g_usblink_state.bt_eq_hooked = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) g_usblink_state.bt_eq_hooked = v->valueint ? 1 : 0;

    populate_builtin_defaults();
    cJSON_Delete(root);

    if (g_usblink_state.connected && g_usblink_state.card_index >= 0) {
        int proc_rates[USBLINK_MAX_RATES];
        int proc_n = 0;
        unsigned int proc_mask = 0u;
        int proc_dsd = 0;
        usbaudio_procfs_query_caps(g_usblink_state.card_index,
                                   proc_rates, &proc_n, USBLINK_MAX_RATES,
                                   &proc_mask, &proc_dsd);
        /* Preserve cached caps if stream0 is temporarily absent during exclusive usbdevfs DSD256 */
        if (proc_mask != 0u || proc_n > 0) {
            g_usblink_state.dac_fmt_mask = proc_mask;
            g_usblink_state.max_native_dsd_osr = proc_dsd;
        }
        if (proc_n > g_usblink_state.num_supported_rates) {
            memcpy(g_usblink_state.supported_rates, proc_rates, (size_t)proc_n * sizeof(int));
            g_usblink_state.num_supported_rates = proc_n;
        }
    } else {
        g_usblink_state.dac_fmt_mask = 0u;
        g_usblink_state.max_native_dsd_osr = 0;
    }
}

void usbaudio_link_init(void) {
    pthread_mutex_lock(&g_launch_mu);
    g_launch_cancel = 0;
    pthread_mutex_unlock(&g_launch_mu);

    memset(&g_usblink_state, 0, sizeof(g_usblink_state));
    g_usblink_state.card_index = -1;
    g_usblink_state.builtin_card_index = -1;
    populate_builtin_defaults();
    usbaudio_eq_init();

    if (detect_installed_appdir(g_usblink_state.appdir, sizeof(g_usblink_state.appdir))) {
        g_usblink_state.app_installed = 1;
    }
    memset(&g_state_stamp, 0, sizeof(g_state_stamp));
    memset(&g_bt_cache, 0, sizeof(g_bt_cache));
    memset(&g_route_cache, 0, sizeof(g_route_cache));
    memset(&g_bt_st, 0, sizeof(g_bt_st));
    memset(&g_route_st, 0, sizeof(g_route_st));
    g_bt_ok = 0;
    g_route_ok = 0;
    g_last_poll_ms = 0;
    g_last_fast_ipc_ms = 0;
    g_last_app_probe_ms = 0;

    usbaudio_link_poll(0, 0, 1, NULL);
    g_prev_alive = g_usblink_state.daemon_alive;
    g_prev_connected = g_usblink_state.connected;
    g_prev_card = g_usblink_state.card_index;
    g_prev_hp = g_usblink_state.hp_plugged;
    g_prev_bt_connected = g_usblink_state.bt_connected;
    g_prev_bt_rate = g_usblink_state.bt_sample_rate;
    snprintf(g_prev_bt_codec, sizeof(g_prev_bt_codec), "%s", g_usblink_state.bt_codec);
    snprintf(g_prev_bt_mac, sizeof(g_prev_bt_mac), "%s", g_usblink_state.bt_dev_mac);
    g_prev_route_valid = g_usblink_state.route_valid;
    g_prev_route_eff = g_usblink_state.route_effective;
    g_prev_route_manual = g_usblink_state.route_manual_override;
}

void usbaudio_link_shutdown(void) {
    pthread_t th;
    int need_join = 0;

    pthread_mutex_lock(&g_launch_mu);
    g_launch_cancel = 1;
    if (g_launch_thread_active) {
        th = g_launch_thread;
        g_launch_thread_active = 0;
        need_join = 1;
    }
    pthread_mutex_unlock(&g_launch_mu);

    if (need_join) {
        pthread_join(th, NULL);
    }
}

void usbaudio_link_poll(unsigned int now_ms, int screen_off, int force,
                        UsbHotplugEvent *out_event) {
    if (out_event) *out_event = USB_HOTPLUG_NONE;

    unsigned int fast_iv = screen_off ? 400u : 200u;
    if (!force && g_last_fast_ipc_ms != 0 && (now_ms - g_last_fast_ipc_ms) < fast_iv) {
        return;
    }
    g_last_fast_ipc_ms = now_ms ? now_ms : 1u;

    unsigned int slow_iv = screen_off
                         ? ((g_usblink_state.connected || g_usblink_state.bt_connected) ? 1500u : 5000u)
                         : 1500u;
    int do_slow = force || (g_last_poll_ms == 0) || ((now_ms - g_last_poll_ms) >= slow_iv);
    if (do_slow) {
        g_last_poll_ms = now_ms ? now_ms : 1u;

        int pid = 0;
        if (!force && g_prev_alive && g_usblink_state.daemon_pid > 1 &&
            kill((pid_t)g_usblink_state.daemon_pid, 0) == 0) {
            pid = g_usblink_state.daemon_pid;
        } else {
            pid = detect_daemon_pid();
        }
        int alive = (pid > 0 && access(USBEQ_STATE_PATH, R_OK) == 0);
        g_usblink_state.daemon_alive = alive;
        g_usblink_state.daemon_pid = alive ? pid : 0;

        if (alive) {
            parse_state_json_if_changed(force || !g_prev_alive);
            if (!g_usblink_state.appdir[0]) {
                detect_installed_appdir(g_usblink_state.appdir, sizeof(g_usblink_state.appdir));
            }
            if (g_usblink_state.appdir[0]) {
                g_usblink_state.app_installed = 1;
                usbaudio_eq_load_presets_if_changed(force || !g_prev_alive);
                usbaudio_eq_load_settings_if_changed(force || !g_prev_alive);
            }
        } else {
            memset(&g_state_stamp, 0, sizeof(g_state_stamp));
            g_usblink_state.connected = 0;
            g_usblink_state.card_index = -1;
            g_usblink_state.card_name[0] = '\0';
            g_usblink_state.mixer_name[0] = '\0';
            g_usblink_state.num_supported_rates = 0;
            g_usblink_state.dac_fmt_mask = 0u;
            g_usblink_state.max_native_dsd_osr = 0;
            g_usblink_state.sw_vol_fallback = 0;
            g_usblink_state.eq_plugin_installed = 0;
            g_usblink_state.asound_hooked = 0;
            g_usblink_state.eq_enabled = 0;
            g_usblink_state.builtin_eq_enabled = 0;
            g_usblink_state.builtin_dmix_eq_hooked = 0;
            g_usblink_state.hp_plugged = 0;
            g_usblink_state.hid_connected = 0;
            g_usblink_state.hid_dev[0] = '\0';
            g_usblink_state.hid_name[0] = '\0';
            g_usblink_state.hid_last_key[0] = '\0';
            populate_builtin_defaults();
            if (!g_usblink_state.app_installed &&
                (force || g_last_app_probe_ms == 0 || (now_ms - g_last_app_probe_ms) >= 30000u)) {
                g_last_app_probe_ms = now_ms ? now_ms : 1u;
                if (detect_installed_appdir(g_usblink_state.appdir, sizeof(g_usblink_state.appdir))) {
                    g_usblink_state.app_installed = 1;
                }
            }
        }
    }

    int alive = g_usblink_state.daemon_alive;
    parse_btaudio_state(force);
    poll_audio_route_ipc(force);

    int route_changed =
        (g_usblink_state.route_valid != g_prev_route_valid) ||
        (g_usblink_state.route_valid &&
         (g_usblink_state.route_effective != g_prev_route_eff ||
          g_usblink_state.route_manual_override != g_prev_route_manual));
    int bt_mac_switched =
        (g_prev_bt_connected && g_usblink_state.bt_connected &&
         strcmp(g_usblink_state.bt_dev_mac, g_prev_bt_mac) != 0);

    if (out_event) {
        if (do_slow && g_prev_alive && !alive) {
            *out_event = USB_HOTPLUG_DAEMON_LOST;
        } else if (do_slow && alive && !g_prev_connected && g_usblink_state.connected && g_usblink_state.card_index >= 0) {
            *out_event = USB_HOTPLUG_CONNECTED;
        } else if (do_slow && alive && g_prev_connected && !g_usblink_state.connected) {
            *out_event = USB_HOTPLUG_DISCONNECTED;
        } else if (do_slow && alive && g_prev_connected && g_usblink_state.connected &&
                   g_usblink_state.card_index != g_prev_card && g_usblink_state.card_index >= 0) {
            *out_event = USB_HOTPLUG_CONNECTED;
        } else if (g_prev_bt_connected && !g_usblink_state.bt_connected) {
            *out_event = USB_HOTPLUG_BT_DISCONNECTED;
        } else if (route_changed || bt_mac_switched) {
            *out_event = USB_HOTPLUG_ROUTE_CHANGED;
        } else if (!g_prev_bt_connected && g_usblink_state.bt_connected) {
            *out_event = USB_HOTPLUG_BT_CONNECTED;
        } else if (g_prev_bt_connected && g_usblink_state.bt_connected &&
                   (g_usblink_state.bt_sample_rate != g_prev_bt_rate ||
                    strcmp(g_usblink_state.bt_codec, g_prev_bt_codec) != 0)) {
            *out_event = USB_HOTPLUG_BT_CODEC_CHANGED;
        } else if (do_slow && alive && !g_usblink_state.connected && !g_usblink_state.bt_connected && g_prev_hp && !g_usblink_state.hp_plugged) {
            *out_event = USB_HOTPLUG_HP_UNPLUGGED;
        } else if (do_slow && alive && !g_usblink_state.connected && !g_usblink_state.bt_connected && !g_prev_hp && g_usblink_state.hp_plugged) {
            *out_event = USB_HOTPLUG_HP_PLUGGED;
        }
    }

    if (do_slow) {
        g_prev_alive = alive;
        g_prev_connected = g_usblink_state.connected;
        g_prev_card = g_usblink_state.card_index;
        g_prev_hp = g_usblink_state.hp_plugged;
    }
    g_prev_bt_connected = g_usblink_state.bt_connected;
    g_prev_bt_rate = g_usblink_state.bt_sample_rate;
    snprintf(g_prev_bt_codec, sizeof(g_prev_bt_codec), "%s", g_usblink_state.bt_codec);
    snprintf(g_prev_bt_mac, sizeof(g_prev_bt_mac), "%s", g_usblink_state.bt_dev_mac);
    g_prev_route_valid = g_usblink_state.route_valid;
    g_prev_route_eff = g_usblink_state.route_effective;
    g_prev_route_manual = g_usblink_state.route_manual_override;
}

int usbaudio_link_app_installed(void) {
    return (g_usblink_state.app_installed || g_usblink_state.daemon_alive) ? 1 : 0;
}

int usbaudio_link_daemon_alive(void) {
    return g_usblink_state.daemon_alive ? 1 : 0;
}

static int launch_cancelled(void) {
    pthread_mutex_lock(&g_launch_mu);
    int c = g_launch_cancel;
    pthread_mutex_unlock(&g_launch_mu);
    return c;
}

static void *launch_daemon_thread(void *arg) {
    (void)arg;
    char script[320] = "";
    char dir[256] = "";

    if (launch_cancelled() || !detect_installed_appdir(dir, sizeof(dir))) {
        pthread_mutex_lock(&g_launch_mu);
        g_launch_status = 3;
        pthread_mutex_unlock(&g_launch_mu);
        return NULL;
    }
    snprintf(script, sizeof(script), "%s/scripts/daemon.sh", dir);
    if (access(script, F_OK) != 0) {
        pthread_mutex_lock(&g_launch_mu);
        g_launch_status = 3;
        pthread_mutex_unlock(&g_launch_mu);
        return NULL;
    }

    pid_t pid = fork();
    if (pid < 0) {
        pthread_mutex_lock(&g_launch_mu);
        g_launch_status = 3;
        pthread_mutex_unlock(&g_launch_mu);
        return NULL;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }
        execl("/bin/sh", "sh", script, "boot", (char *)NULL);
        _exit(127);
    }

    int status = 0;
    for (;;) {
        pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid || (w < 0 && errno != EINTR)) break;
        if (launch_cancelled()) break;
        struct timespec ts = {0, 50000000L};
        nanosleep(&ts, NULL);
    }

    int alive = 0;
    for (int i = 0; i < 15; i++) {
        if (launch_cancelled()) break;
        if (detect_daemon_pid() > 0 && access(USBEQ_STATE_PATH, R_OK) == 0) {
            alive = 1;
            break;
        }
        struct timespec ts = {0, 100000000L};
        nanosleep(&ts, NULL);
    }

    pthread_mutex_lock(&g_launch_mu);
    g_launch_status = alive ? 2 : 3;
    pthread_mutex_unlock(&g_launch_mu);
    return NULL;
}

int usbaudio_link_launch_daemon_async(void) {
    pthread_mutex_lock(&g_launch_mu);
    if (g_launch_status == 1) {
        pthread_mutex_unlock(&g_launch_mu);
        return 0;
    }
    if (g_launch_cancel) {
        pthread_mutex_unlock(&g_launch_mu);
        return -1;
    }
    if (g_launch_thread_active) {
        pthread_t prev = g_launch_thread;
        g_launch_thread_active = 0;
        pthread_mutex_unlock(&g_launch_mu);
        pthread_join(prev, NULL);
        pthread_mutex_lock(&g_launch_mu);
        if (g_launch_status == 1) {
            pthread_mutex_unlock(&g_launch_mu);
            return 0;
        }
        if (g_launch_cancel) {
            pthread_mutex_unlock(&g_launch_mu);
            return -1;
        }
    }

    g_launch_status = 1;
    pthread_t th;
    if (pthread_create(&th, NULL, launch_daemon_thread, NULL) != 0) {
        g_launch_status = 3;
        pthread_mutex_unlock(&g_launch_mu);
        return -1;
    }
    g_launch_thread = th;
    g_launch_thread_active = 1;
    pthread_mutex_unlock(&g_launch_mu);
    return 0;
}

int usbaudio_link_launch_status(int consume_done) {
    pthread_t th_to_join;
    int need_join = 0;

    pthread_mutex_lock(&g_launch_mu);
    int st = g_launch_status;
    if (st == 2 || st == 3) {
        if (g_launch_thread_active) {
            th_to_join = g_launch_thread;
            g_launch_thread_active = 0;
            need_join = 1;
        }
        if (consume_done) {
            g_launch_status = 0;
        }
    }
    pthread_mutex_unlock(&g_launch_mu);

    if (need_join) {
        pthread_join(th_to_join, NULL);
    }
    return st;
}

void usbaudio_link_get_state(UsbLinkState *out) {
    if (!out) return;
    *out = g_usblink_state;
    snprintf(out->active_preset_name, sizeof(out->active_preset_name), "%s",
             usbaudio_eq_localized_preset_name(out->active_preset_idx));
    snprintf(out->builtin_active_preset_name, sizeof(out->builtin_active_preset_name), "%s",
             usbaudio_eq_localized_preset_name(out->builtin_active_preset_idx));
    snprintf(out->bt_active_preset_name, sizeof(out->bt_active_preset_name), "%s",
             usbaudio_eq_localized_preset_name(out->bt_active_preset_idx));
}

int usbaudio_link_is_eq_ready(const UsbLinkConfig *cfg) {
    (void)cfg;
    return (g_usblink_state.daemon_alive &&
            g_usblink_state.eq_plugin_installed && g_usblink_state.asound_hooked) ? 1 : 0;
}

const char *usbaudio_link_hotplug_mode_label(int mode) {
    switch (mode) {
    case USB_HOTPLUG_MODE_OFF:          return TR("关闭", "Off");
    case USB_HOTPLUG_MODE_CONNECT_ONLY: return TR("仅插入自动切换", "Switch on Plug");
    default:                            return TR("插入切换 + 拔出暂停", "Switch + Pause on Unplug");
    }
}
