#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "audio_ctrl.h"
#include "brick_ipc.h"
#include "brick_ui.h"
#include "cJSON.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static char             g_appdir[256] = ".";
static char             g_settings_path[320];
static char             g_presets_path[320];
static UsbAudioSettings g_settings;
static time_t           g_settings_mtime = 0;
static off_t            g_settings_size  = -1;
static int              g_eq_target = EQ_TARGET_USB;
static EqPreset         g_presets[USBEQ_MAX_PRESETS];
static int              g_preset_count = USBEQ_MAX_PRESETS;

static uint64_t settings_file_fnv(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
    uint64_t h = 14695981039346656037ULL;
    unsigned char buf[512];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) {
        for (size_t i = 0; i < n; i++) {
            h ^= (uint64_t)buf[i];
            h *= 1099511628211ULL;
        }
    }
    fclose(fp);
    return h;
}

static uint64_t g_settings_hash = 0;

static void update_settings_stamp(void) {
    struct stat st;
    if (stat(g_settings_path, &st) == 0) {
        g_settings_mtime = st.st_mtime;
        g_settings_size = st.st_size;
        g_settings_hash = settings_file_fnv(g_settings_path);
    }
}

static const char *resolve_usbaudio_dir(void) {
    if (access("/mnt/SDCARD/System/bricktodap/daemons/usbaudio/scripts/daemon.sh", F_OK) == 0) {
        return "/mnt/SDCARD/System/bricktodap/daemons/usbaudio";
    }
    if (access("/mnt/SDCARD/Apps/UsbAudio/scripts/daemon.sh", F_OK) == 0) {
        return "/mnt/SDCARD/Apps/UsbAudio";
    }
    return ".";
}

static int run_daemon_sh(const char *arg) {
    char script[320];
    snprintf(script, sizeof(script), "%s/scripts/daemon.sh", g_appdir);
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDOUT_FILENO);
            dup2(dn, STDERR_FILENO);
            if (dn > STDERR_FILENO) close(dn);
        }
        for (int fd = 3; fd < 256; fd++) close(fd);
        execl("/bin/sh", "sh", script, arg, (char *)NULL);
        _exit(127);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int file_contains(const char *path, const char *needle) {
    FILE *fp = fopen(path, "r");
    if (!fp) return 0;
    char line[256];
    int ok = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (strstr(line, needle)) { ok = 1; break; }
    }
    fclose(fp);
    return ok;
}

static int read_daemon_pid(void) {
    FILE *fp = fopen(USBEQ_DAEMON_PID, "r");
    if (!fp) return 0;
    int pid = 0;
    if (fscanf(fp, "%d", &pid) != 1) pid = 0;
    fclose(fp);
    if (pid > 1 && kill(pid, 0) == 0) return pid;
    return 0;
}

void audio_ctrl_init(const char *appdir) {
    const char *base = (appdir && appdir[0]) ? appdir : resolve_usbaudio_dir();
    snprintf(g_appdir, sizeof(g_appdir), "%s", base);
    snprintf(g_settings_path, sizeof(g_settings_path), "%s/settings.json", g_appdir);
    snprintf(g_presets_path, sizeof(g_presets_path), "%s/eq_presets.json", g_appdir);

    g_preset_count = eq_load_presets_json(g_presets_path, g_presets, USBEQ_MAX_PRESETS);
    if (g_preset_count <= 0) {
        eq_init_builtin_presets(g_presets, &g_preset_count);
    }
    if (eq_load_settings_json(g_settings_path, &g_settings) != 0) {
        eq_settings_default(&g_settings);
        (void)eq_save_settings_json(g_settings_path, &g_settings);
    }
    update_settings_stamp();
    (void)audio_ctrl_select_target_from_active_route();
    audio_ctrl_push_eq_live();
}

int audio_ctrl_reload_settings_if_changed(void) {
    struct stat st;
    if (!g_settings_path[0] || stat(g_settings_path, &st) != 0) return 0;
    uint64_t h = settings_file_fnv(g_settings_path);
    if (st.st_mtime == g_settings_mtime && st.st_size == g_settings_size &&
        h != 0 && h == g_settings_hash) {
        return 0;
    }
    if (eq_load_settings_json(g_settings_path, &g_settings) == 0) {
        g_settings_mtime = st.st_mtime;
        g_settings_size = st.st_size;
        g_settings_hash = h;
        return 1;
    }
    return 0;
}

int audio_ctrl_select_target_from_active_route(void) {
    BiAudioRouteState rst;
    memset(&rst, 0, sizeof(rst));
    if (bi_audio_route_read(&rst, NULL) == 0) {
        if (rst.effective == BI_ROUTE_BT) g_eq_target = EQ_TARGET_BLUETOOTH;
        else if (rst.effective == BI_ROUTE_USB) g_eq_target = EQ_TARGET_USB;
        else g_eq_target = EQ_TARGET_BUILTIN;
    } else {
        g_eq_target = EQ_TARGET_BUILTIN;
    }
    return g_eq_target;
}

void audio_ctrl_poll(AudioSnapshot *snap) {
    memset(snap, 0, sizeof(*snap));
    snap->card_index = -1;
    snap->builtin_card_index = 0;
    snap->daemon_pid = read_daemon_pid();
    snap->daemon_running = (snap->daemon_pid > 0) ? 1 : 0;
    snap->boot_autostart = (access(USBEQ_BOOT_FILE, F_OK) == 0) ? 1 : 0;
    snap->eq_plugin_installed = (access(USBEQ_PLUGIN_DST, F_OK) == 0) ? 1 : 0;
    snap->asound_hooked = file_contains("/etc/asound.conf", "BEGIN USBAUDIO_EQ");
    snap->builtin_dmix_eq_hooked = file_contains("/etc/asound.conf", "pcm.!Playback");
    snap->usb_eq_enabled = g_settings.eq_enabled ? 1 : 0;
    snap->builtin_eq_enabled = g_settings.builtin_eq.eq_enabled ? 1 : 0;
    snap->bt_eq_hooked = file_contains("/etc/asound.conf", "pcm.!bluealsa_direct");
    snap->bt_eq_enabled = g_settings.bt_eq.eq_enabled ? 1 : 0;
    snap->vol_curve = g_settings.vol_curve;

    FILE *fp = fopen(USBEQ_STATE_PATH, "rb");
    if (!fp) return;
    char buf[2048];
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    buf[n] = '\0';

    cJSON *root = cJSON_Parse(buf);
    if (!root) return;

    cJSON *v;
    v = cJSON_GetObjectItemCaseSensitive(root, "rss_kb");
    if (cJSON_IsNumber(v)) snap->rss_kb = v->valueint;
    v = cJSON_GetObjectItemCaseSensitive(root, "connected");
    if (cJSON_IsBool(v)) snap->connected = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) snap->connected = v->valueint ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "card_index");
    if (cJSON_IsNumber(v)) snap->card_index = v->valueint;
    v = cJSON_GetObjectItemCaseSensitive(root, "card_name");
    if (cJSON_IsString(v) && v->valuestring) snprintf(snap->card_name, sizeof(snap->card_name), "%s", v->valuestring);
    v = cJSON_GetObjectItemCaseSensitive(root, "mixer_name");
    if (cJSON_IsString(v) && v->valuestring) snprintf(snap->mixer_name, sizeof(snap->mixer_name), "%s", v->valuestring);
    v = cJSON_GetObjectItemCaseSensitive(root, "hw_min");
    if (cJSON_IsNumber(v)) snap->hw_min = (long)v->valuedouble;
    v = cJSON_GetObjectItemCaseSensitive(root, "hw_max");
    if (cJSON_IsNumber(v)) snap->hw_max = (long)v->valuedouble;
    v = cJSON_GetObjectItemCaseSensitive(root, "hw_cur");
    if (cJSON_IsNumber(v)) snap->hw_cur = (long)v->valuedouble;
    v = cJSON_GetObjectItemCaseSensitive(root, "db_min");
    if (cJSON_IsNumber(v)) snap->db_min = v->valuedouble;
    v = cJSON_GetObjectItemCaseSensitive(root, "db_max");
    if (cJSON_IsNumber(v)) snap->db_max = v->valuedouble;
    v = cJSON_GetObjectItemCaseSensitive(root, "db_cur");
    if (cJSON_IsNumber(v)) snap->db_cur = v->valuedouble;
    v = cJSON_GetObjectItemCaseSensitive(root, "sys_vol");
    if (cJSON_IsNumber(v)) snap->sys_vol = v->valueint;
    v = cJSON_GetObjectItemCaseSensitive(root, "muted");
    if (cJSON_IsBool(v)) snap->muted = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) snap->muted = v->valueint ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "sw_vol_fallback");
    if (cJSON_IsBool(v)) snap->sw_vol_fallback = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) snap->sw_vol_fallback = v->valueint ? 1 : 0;

    snap->num_supported_rates = 0;
    cJSON *rarr = cJSON_GetObjectItemCaseSensitive(root, "supported_rates");
    if (cJSON_IsArray(rarr)) {
        int rn = cJSON_GetArraySize(rarr);
        for (int i = 0; i < rn && snap->num_supported_rates < USBAUDIO_MAX_RATES; i++) {
            cJSON *el = cJSON_GetArrayItem(rarr, i);
            if (cJSON_IsNumber(el) && el->valueint >= 8000) {
                snap->supported_rates[snap->num_supported_rates++] = el->valueint;
            }
        }
    }

    v = cJSON_GetObjectItemCaseSensitive(root, "hid_connected");
    if (cJSON_IsBool(v)) snap->hid_connected = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) snap->hid_connected = v->valueint ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "hid_dev");
    if (cJSON_IsString(v) && v->valuestring) snprintf(snap->hid_dev, sizeof(snap->hid_dev), "%s", v->valuestring);
    v = cJSON_GetObjectItemCaseSensitive(root, "hid_name");
    if (cJSON_IsString(v) && v->valuestring) snprintf(snap->hid_name, sizeof(snap->hid_name), "%s", v->valuestring);
    v = cJSON_GetObjectItemCaseSensitive(root, "hid_last_key");
    if (cJSON_IsString(v) && v->valuestring) snprintf(snap->hid_last_key, sizeof(snap->hid_last_key), "%s", v->valuestring);

    v = cJSON_GetObjectItemCaseSensitive(root, "builtin_card_index");
    if (cJSON_IsNumber(v)) snap->builtin_card_index = v->valueint;
    v = cJSON_GetObjectItemCaseSensitive(root, "hp_plugged");
    if (cJSON_IsBool(v)) snap->hp_plugged = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) snap->hp_plugged = v->valueint ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "eq_enabled");
    if (cJSON_IsBool(v)) snap->usb_eq_enabled = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) snap->usb_eq_enabled = v->valueint ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "builtin_eq_enabled");
    if (cJSON_IsBool(v)) snap->builtin_eq_enabled = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) snap->builtin_eq_enabled = v->valueint ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "builtin_dmix_eq_hooked");
    if (cJSON_IsBool(v)) snap->builtin_dmix_eq_hooked = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) snap->builtin_dmix_eq_hooked = v->valueint ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "bt_eq_enabled");
    if (cJSON_IsBool(v)) snap->bt_eq_enabled = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) snap->bt_eq_enabled = v->valueint ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "bt_eq_hooked");
    if (cJSON_IsBool(v)) snap->bt_eq_hooked = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) snap->bt_eq_hooked = v->valueint ? 1 : 0;

    cJSON_Delete(root);
}

static void add_unique_rate(int *rates, int *count, int max_rates, int r) {
    if (r < 8000 || r > 384000) return;
    for (int i = 0; i < *count; i++) {
        if (rates[i] == r) return;
    }
    if (*count < max_rates) rates[(*count)++] = r;
}

static int infer_bit_depth_from_fmt(const char *fmt) {
    if (!fmt) return 0;
    if (strstr(fmt, "32") || strstr(fmt, "FLOAT")) return 32;
    if (strstr(fmt, "24")) return 24;
    if (strstr(fmt, "16")) return 16;
    if (strstr(fmt, "8"))  return 8;
    return 0;
}

static int probe_usb_raw_dsd_subslot(int card_idx) {
    char link_path[96], resolved[PATH_MAX], cur[PATH_MAX];
    snprintf(link_path, sizeof(link_path), "/sys/class/sound/card%d/device", card_idx);
    if (!realpath(link_path, resolved)) return 0;
    snprintf(cur, sizeof(cur), "%s", resolved);
    char desc_path[PATH_MAX + 24];
    int found = 0;
    for (int depth = 0; depth < 6; depth++) {
        snprintf(desc_path, sizeof(desc_path), "%s/descriptors", cur);
        if (access(desc_path, R_OK) == 0) { found = 1; break; }
        char *slash = strrchr(cur, '/');
        if (!slash || slash == cur) break;
        *slash = '\0';
    }
    if (!found) return 0;
    FILE *fp = fopen(desc_path, "rb");
    if (!fp) return 0;
    unsigned char buf[8192];
    size_t n = fread(buf, 1, sizeof(buf), fp);
    fclose(fp);
    int in_as = 0, cand_raw = 0, best_sub = 0;
    size_t off = 0;
    while (off + 2 <= n) {
        unsigned char dlen = buf[off], dtype = buf[off + 1];
        if (dlen < 2 || off + dlen > n) break;
        const unsigned char *d = buf + off;
        if (dtype == 0x04 && dlen >= 9) {
            in_as = (d[5] == 0x01 && d[6] == 0x02 && d[7] == 0x20 && d[3] > 0);
            cand_raw = 0;
        } else if (in_as && dtype == 0x24) {
            if (d[2] == 0x01 && dlen >= 11) {
                unsigned int bm = (unsigned int)d[6] | ((unsigned int)d[7] << 8) |
                                  ((unsigned int)d[8] << 16) | ((unsigned int)d[9] << 24);
                if (d[5] == 1 && (bm & 0x80000000u) && d[10] == 2) cand_raw = 1;
            } else if (cand_raw && d[2] == 0x02 && dlen >= 6) {
                if ((d[4] == 4 || d[4] == 2) && d[4] > best_sub) best_sub = d[4];
            }
        }
        off += dlen;
    }
    return best_sub;
}

static void trim_ws(char *s) {
    size_t l = strlen(s);
    while (l > 0 && (s[l - 1] == '\n' || s[l - 1] == '\r' || s[l - 1] == ' ' || s[l - 1] == '\t')) {
        s[--l] = '\0';
    }
}

int audio_ctrl_get_dac_detail(const AudioSnapshot *snap, UsbDacDetail *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    out->card_index = -1;
    if (!snap || !snap->connected || snap->card_index < 0) return -1;

    int card = snap->card_index;
    out->valid = 1;
    out->card_index = card;
    snprintf(out->card_name, sizeof(out->card_name), "%s", snap->card_name);
    snprintf(out->mixer_name, sizeof(out->mixer_name), "%s", snap->mixer_name);
    out->db_min = snap->db_min;
    out->db_max = snap->db_max;
    out->db_cur = snap->db_cur;
    out->sw_vol_fallback = snap->sw_vol_fallback;

    char path[96];
    snprintf(path, sizeof(path), "/proc/asound/card%d/usbid", card);
    FILE *fp = fopen(path, "r");
    if (fp) {
        if (fgets(out->usbid, (int)sizeof(out->usbid), fp)) trim_ws(out->usbid);
        fclose(fp);
    }

    snprintf(path, sizeof(path), "/proc/asound/card%d/stream0", card);
    fp = fopen(path, "r");
    if (fp) {
        char line[256];
        int in_playback = 0;
        UsbDacAltset *cur = NULL;
        while (fgets(line, sizeof(line), fp)) {
            if (strncmp(line, "Playback:", 9) == 0) { in_playback = 1; cur = NULL; continue; }
            if (strncmp(line, "Capture:", 8) == 0)  { in_playback = 0; cur = NULL; continue; }
            if (!in_playback) continue;

            char *p;
            if ((p = strstr(line, "Altset ")) != NULL) {
                int aid = atoi(p + 7);
                if (out->num_altsets < USBAUDIO_MAX_ALTSETS) {
                    cur = &out->altsets[out->num_altsets++];
                    memset(cur, 0, sizeof(*cur));
                    cur->altset_id = aid;
                } else {
                    cur = NULL;
                }
                continue;
            }
            if (!cur) continue;

            if ((p = strstr(line, "Format:")) != NULL) {
                p += 7;
                while (*p == ' ' || *p == '\t') p++;
                snprintf(cur->format, sizeof(cur->format), "%s", p);
                trim_ws(cur->format);
                if (strstr(cur->format, "SPECIAL") && !strstr(cur->format, "DSD")) {
                    int sub = probe_usb_raw_dsd_subslot(card);
                    if (sub == 4 || sub == 2) {
                        snprintf(cur->format, sizeof(cur->format),
                                 (sub == 4) ? "DSD_U32_BE (USB)" : "DSD_U16_BE (USB)");
                        cur->bit_depth = 1;
                    }
                }
                if (strstr(cur->format, "DSD")) {
                    cur->bit_depth = 1;
                } else if (cur->bit_depth == 0) {
                    cur->bit_depth = infer_bit_depth_from_fmt(cur->format);
                }
            } else if ((p = strstr(line, "Channels:")) != NULL) {
                cur->channels = atoi(p + 9);
            } else if ((p = strstr(line, "Bits:")) != NULL) {
                int b = atoi(p + 5);
                if (b > 0) cur->bit_depth = b;
            } else if ((p = strstr(line, "Rates:")) != NULL) {
                p += 6;
                if (strstr(p, "continuous")) {
                    long lo = 0, hi = 0;
                    if (sscanf(p, " %ld - %ld", &lo, &hi) == 2 && hi >= lo) {
                        cur->continuous = 1;
                        cur->rate_min = (int)lo;
                        cur->rate_max = (int)hi;
                        static const int std_rates[] = { 44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000 };
                        for (size_t i = 0; i < sizeof(std_rates) / sizeof(std_rates[0]); i++) {
                            if (std_rates[i] >= lo && std_rates[i] <= hi) {
                                add_unique_rate(cur->rates, &cur->num_rates, USBAUDIO_MAX_RATES, std_rates[i]);
                            }
                        }
                    }
                } else {
                    while (*p) {
                        while (*p && (*p < '0' || *p > '9')) p++;
                        if (!*p) break;
                        char *endp = NULL;
                        long v = strtol(p, &endp, 10);
                        if (endp == p) break;
                        add_unique_rate(cur->rates, &cur->num_rates, USBAUDIO_MAX_RATES, (int)v);
                        p = endp;
                    }
                }
                for (int i = 0; i < cur->num_rates; i++) {
                    for (int j = i + 1; j < cur->num_rates; j++) {
                        if (cur->rates[j] < cur->rates[i]) {
                            int t = cur->rates[i]; cur->rates[i] = cur->rates[j]; cur->rates[j] = t;
                        }
                    }
                }
            }
        }
        fclose(fp);
    }

    snprintf(path, sizeof(path), "/proc/asound/card%d/pcm0p/sub0/hw_params", card);
    fp = fopen(path, "r");
    if (fp) {
        char line[128];
        while (fgets(line, sizeof(line), fp)) {
            trim_ws(line);
            if (strcmp(line, "closed") == 0) { out->hw_active = 0; break; }
            if (strncmp(line, "format:", 7) == 0) {
                const char *p = line + 7;
                while (*p == ' ' || *p == '\t') p++;
                snprintf(out->hw_format, sizeof(out->hw_format), "%s", p);
                out->hw_active = 1;
            } else if (strncmp(line, "channels:", 9) == 0) {
                out->hw_channels = atoi(line + 9);
            } else if (strncmp(line, "rate:", 5) == 0) {
                out->hw_rate = atoi(line + 5);
            }
        }
        fclose(fp);
    }
    return 0;
}

int audio_ctrl_daemon_start(void)    { return run_daemon_sh("start"); }
int audio_ctrl_daemon_stop(void)     { return run_daemon_sh("stop"); }
int audio_ctrl_install_eq(void)      { return run_daemon_sh("install_eq"); }
int audio_ctrl_uninstall_eq(void)    { return run_daemon_sh("uninstall_eq"); }

int audio_ctrl_set_boot_autostart(int enable) {
    if (!enable) {
        if (unlink(USBEQ_BOOT_FILE) != 0 && errno != ENOENT) return -1;
        return 0;
    }
    mkdir(USBEQ_BOOT_DIR, 0755);
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.tmp", USBEQ_BOOT_FILE);
    FILE *fp = fopen(tmp, "wb");
    if (!fp) return -1;
    fprintf(fp, "#!/bin/sh\n%s/scripts/daemon.sh boot >/tmp/usbaudio_boot.log 2>&1 &\n", g_appdir);
    if (fflush(fp) != 0 || fsync(fileno(fp)) != 0 || fclose(fp) != 0) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, USBEQ_BOOT_FILE) != 0) {
        unlink(tmp);
        return -1;
    }
    chmod(USBEQ_BOOT_FILE, 0755);
    return 0;
}

UsbAudioSettings *audio_ctrl_settings(void) { return &g_settings; }
int audio_ctrl_get_eq_target(void) { return g_eq_target; }

void audio_ctrl_set_eq_target(int target) {
    if (target == EQ_TARGET_BUILTIN) g_eq_target = EQ_TARGET_BUILTIN;
    else if (target == EQ_TARGET_BLUETOOTH) g_eq_target = EQ_TARGET_BLUETOOTH;
    else g_eq_target = EQ_TARGET_USB;
}

const char *audio_ctrl_eq_target_label(int target) {
    if (target == EQ_TARGET_BUILTIN) return bu_tr("内置声卡", "Built-in");
    if (target == EQ_TARGET_BLUETOOTH) return bu_tr("蓝牙音频", "Bluetooth");
    return "USB DAC";
}

void audio_ctrl_get_target_profile(int target, EqProfile *out) {
    eq_settings_get_profile(&g_settings, target, out);
}

void audio_ctrl_set_target_profile(int target, const EqProfile *src) {
    eq_settings_set_profile(&g_settings, target, src);
}

EqPreset *audio_ctrl_presets(int *out_count) {
    if (out_count) *out_count = g_preset_count;
    return g_presets;
}

const char *audio_ctrl_preset_name_for_target(int target) {
    static char s_custom_id[32];
    EqProfile prof;
    eq_settings_get_profile(&g_settings, target, &prof);
    for (int i = 0; i < g_preset_count; i++) {
        if (strcmp(g_presets[i].id, prof.active_preset_id) == 0) {
            return g_presets[i].name;
        }
    }
    if (strcmp(prof.active_preset_id, "modified") == 0) return bu_tr("已微调", "Modified");
    if (prof.active_preset_id[0]) {
        snprintf(s_custom_id, sizeof(s_custom_id), "%s", prof.active_preset_id);
        return s_custom_id;
    }
    return bu_tr("平直原声", "Flat");
}

const char *audio_ctrl_active_preset_name(void) {
    return audio_ctrl_preset_name_for_target(g_eq_target);
}

void audio_ctrl_push_eq_live(void) {
    UsbEqShm shm_usb, shm_bi, shm_bt;
    eq_settings_to_shm(&g_settings, &shm_usb);
    eq_shm_write(&shm_usb, 1);
    eq_profile_to_shm(&g_settings.builtin_eq, &shm_bi);
    eq_shm_write_builtin(&shm_bi);
    eq_profile_to_shm(&g_settings.bt_eq, &shm_bt);
    eq_shm_write_bt(&shm_bt);
}

int audio_ctrl_save_settings(void) {
    UsbAudioSettings disk;
    if (g_settings_path[0] && eq_load_settings_json(g_settings_path, &disk) == 0) {
        EqProfile keep;
        for (int t = 0; t <= EQ_TARGET_BLUETOOTH; t++) {
            if (t == g_eq_target) continue;
            eq_settings_get_profile(&disk, t, &keep);
            eq_settings_set_profile(&g_settings, t, &keep);
        }
    }
    int rc = eq_save_settings_json(g_settings_path, &g_settings);
    update_settings_stamp();
    audio_ctrl_push_eq_live();
    FILE *fp = fopen(USBEQ_RELOAD_FLAG, "w");
    if (fp) fclose(fp);
    return rc;
}

int audio_ctrl_apply_preset(int idx) {
    if (idx < 0 || idx >= g_preset_count) return -1;
    EqProfile prof;
    eq_settings_get_profile(&g_settings, g_eq_target, &prof);
    eq_apply_preset_to_profile(&g_presets[idx], &prof);
    if (strcmp(g_presets[idx].id, "flat") != 0 && !prof.eq_enabled) {
        prof.eq_enabled = 1;
    }
    eq_settings_set_profile(&g_settings, g_eq_target, &prof);
    return audio_ctrl_save_settings();
}

int audio_ctrl_save_custom_preset(int custom_slot_idx) {
    if (custom_slot_idx < 0 || custom_slot_idx >= USBEQ_CUSTOM_SLOTS) return -1;
    int idx = USBEQ_BUILTIN_PRESETS + custom_slot_idx;
    if (idx >= g_preset_count) return -1;

    EqProfile prof;
    eq_settings_get_profile(&g_settings, g_eq_target, &prof);
    EqPreset *dst = &g_presets[idx];
    dst->eq_mode = prof.eq_mode;
    dst->auto_preamp = prof.auto_preamp;
    dst->preamp_db = prof.preamp_db;
    for (int i = 0; i < USBEQ_MAX_BANDS; i++) {
        dst->bands[i] = prof.bands[i];
    }
    snprintf(prof.active_preset_id, sizeof(prof.active_preset_id), "%s", dst->id);
    eq_settings_set_profile(&g_settings, g_eq_target, &prof);

    int rc = eq_save_presets_json(g_presets_path, g_presets, g_preset_count);
    if (rc == 0) rc = audio_ctrl_save_settings();
    return rc;
}

int audio_ctrl_reset_custom_preset(int custom_slot_idx) {
    if (custom_slot_idx < 0 || custom_slot_idx >= USBEQ_CUSTOM_SLOTS) return -1;
    int idx = USBEQ_BUILTIN_PRESETS + custom_slot_idx;
    if (idx >= g_preset_count) return -1;

    EqPreset *dst = &g_presets[idx];
    dst->eq_mode = EQ_MODE_GEQ;
    dst->auto_preamp = 1;
    dst->preamp_db = 0.0f;
    for (int i = 0; i < USBEQ_MAX_BANDS; i++) {
        dst->bands[i].type = EQ_TYPE_PK;
        dst->bands[i].enabled = 1;
        dst->bands[i].freq_hz = USBEQ_DEFAULT_FREQS[i];
        dst->bands[i].gain_db = 0.0f;
        dst->bands[i].q = 1.414f;
    }
    return eq_save_presets_json(g_presets_path, g_presets, g_preset_count);
}

int audio_ctrl_read_log_lines(char lines[][160], int max_lines) {
    FILE *fp;
    char buf[512];
    int total = 0;
    int cap = max_lines > 0 ? max_lines : 1;
    int write_idx = 0;

    if (!lines || max_lines <= 0) return 0;
    fp = fopen(USBEQ_DAEMON_LOG, "r");
    if (!fp) return 0;

    while (fgets(buf, sizeof(buf), fp) != NULL) {
        size_t len = strlen(buf);
        while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) buf[--len] = '\0';
        snprintf(lines[write_idx], 160, "%.159s", buf);
        write_idx = (write_idx + 1) % cap;
        total++;
    }
    fclose(fp);

    if (total <= cap) return total;

    char (*ordered)[160] = calloc((size_t)cap, 160);
    if (!ordered) return cap;
    for (int i = 0; i < cap; i++) {
        int src = (write_idx + i) % cap;
        memcpy(ordered[i], lines[src], 160);
    }
    memcpy(lines, ordered, (size_t)cap * 160);
    free(ordered);
    return cap;
}

void audio_ctrl_clear_log(void) {
    FILE *fp = fopen(USBEQ_DAEMON_LOG, "w");
    if (fp) fclose(fp);
}
