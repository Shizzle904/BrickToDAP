#define _GNU_SOURCE
#include "bt_common.h"
#include "bt_reconn.h"
#include "bt_vol.h"
#include "brick_ipc.h"
#include "cJSON.h"

#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;
static char g_appdir[256] = "/mnt/SDCARD/Apps/BtAudio";
static char g_settings_path[320];
static char g_last_mac_path[320];
static BtSettings g_cfg;
static int g_orig_min_freq = 0;
static int g_cpu_floor_applied = 0;
static int g_orig_printk = -1;
static int g_pid_lock_fd = -1;
static char g_last_auto_pcm[160] = "";
static char g_last_action[96] = "守护已就绪";
static pthread_mutex_t g_last_action_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_dlog_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_bt_op_mu = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_bt_op_gen = 0;
static int g_bt_op_active = 0;
static int g_force_sync = 0;
static int g_force_snap = 0;

static void set_last_action(const char *fmt, ...) {
    char buf[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    pthread_mutex_lock(&g_last_action_mu);
    snprintf(g_last_action, sizeof(g_last_action), "%s", buf);
    pthread_mutex_unlock(&g_last_action_mu);
}

static void get_last_action(char *out, size_t sz) {
    if (!out || sz == 0) return;
    pthread_mutex_lock(&g_last_action_mu);
    snprintf(out, sz, "%s", g_last_action);
    pthread_mutex_unlock(&g_last_action_mu);
}

/* TrimUI libshmvar.so runtime loader (zero extra NEEDED dep; identical to UsbAudioBrick).
 * keymon updates shmvar key 0 ("vol", 0..20) on every Brick hardware VOL+/VOL- press. */
typedef struct {
    int   id;
    void *addr;
    char  pad[48];
} TrimuiKeyShmInfo;

typedef int (*fn_init_key_shm)(TrimuiKeyShmInfo *);
typedef int (*fn_get_key_shm)(TrimuiKeyShmInfo *, int);
typedef int (*fn_uninit_key_shm)(TrimuiKeyShmInfo *);
typedef int (*fn_set_key_shm)(TrimuiKeyShmInfo *, int, int);

static void             *g_shmvar_dl = NULL;
static TrimuiKeyShmInfo  g_keyshm;
static int               g_keyshm_ok = 0;
static fn_init_key_shm   g_fn_init_shm = NULL;
static fn_get_key_shm    g_fn_get_shm = NULL;
static fn_uninit_key_shm g_fn_uninit_shm = NULL;
static fn_set_key_shm    g_fn_set_shm = NULL;
static BtVolSync         g_vol;
static char              g_vol_path[320];
static uint64_t          g_vol_save_at_ms = 0;
static int               g_post_boost_resync_ticks = 0;
static char              g_last_mac[24] = "";
static char              g_preferred_mac[24] = "";
static char              g_conn_macs[BT_MAX_PAIRED][24];
static int               g_conn_mac_count = 0;
static int               g_manual_disconnect = 0;
static BtReconnState     g_reconn;
static int               g_bt_bat_pct = -1;
static uint32_t          g_bt_bat_last_s = 0;
static char              g_bt_bat_mac[24] = "";
static char              g_hfp_tried_mac[24] = "";
static int               g_hfp_op_active = 0;
#define BTAUDIO_HFP_HF_UUID "0000111e-0000-1000-8000-00805f9b34fb"

/* ==================== AVRCP Media Key Monitor (BT-Q3, read-only NO EVIOCGRAB) ==================== */
#define MAX_AVRCP_FDS 4
typedef struct {
    int  fd;
    char dev[32];
} AvrcpDev;

static AvrcpDev g_avrcp[MAX_AVRCP_FDS];
static int g_bt_ino_fd = -1;

static int avrcp_test_bit(unsigned int bit, const unsigned long *arr, size_t bytes) {
    if ((size_t)(bit / (8u * sizeof(unsigned long))) >= bytes / sizeof(unsigned long)) return 0;
    return (arr[bit / (8u * sizeof(unsigned long))] & (1UL << (bit % (8u * sizeof(unsigned long))))) != 0;
}

static void avrcp_init(void) {
    for (int i = 0; i < MAX_AVRCP_FDS; i++) {
        g_avrcp[i].fd = -1;
        g_avrcp[i].dev[0] = '\0';
    }
    g_bt_ino_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (g_bt_ino_fd >= 0) {
        (void)inotify_add_watch(g_bt_ino_fd, "/dev/input", IN_CREATE | IN_DELETE | IN_ATTRIB);
    }
}

static void avrcp_close_slot(int idx) {
    if (idx < 0 || idx >= MAX_AVRCP_FDS) return;
    if (g_avrcp[idx].fd >= 0) close(g_avrcp[idx].fd);
    g_avrcp[idx].fd = -1;
    g_avrcp[idx].dev[0] = '\0';
}

static void avrcp_shutdown(void) {
    for (int i = 0; i < MAX_AVRCP_FDS; i++) avrcp_close_slot(i);
    if (g_bt_ino_fd >= 0) { close(g_bt_ino_fd); g_bt_ino_fd = -1; }
}

static int avrcp_already_open(const char *devname) {
    for (int i = 0; i < MAX_AVRCP_FDS; i++) {
        if (g_avrcp[i].fd >= 0 && strcmp(g_avrcp[i].dev, devname) == 0) return 1;
    }
    return 0;
}

static void avrcp_rescan(void) {
    DIR *dir = opendir("/dev/input");
    if (!dir) return;
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;
        if (de->d_name[5] < '0' || de->d_name[5] > '9') continue;
        if (avrcp_already_open(de->d_name)) continue;

        int slot = -1;
        for (int i = 0; i < MAX_AVRCP_FDS; i++) {
            if (g_avrcp[i].fd < 0) { slot = i; break; }
        }
        if (slot < 0) break;

        char path[280];
        snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;

        char name[128] = "";
        (void)ioctl(fd, EVIOCGNAME(sizeof(name)), name);
        struct input_id id;
        memset(&id, 0, sizeof(id));
        (void)ioctl(fd, EVIOCGID, &id);

        if (id.bustype != BUS_BLUETOOTH && !strstr(name, "AVRCP") && !strstr(name, "avrcp")) {
            close(fd);
            continue;
        }
        unsigned long kbits[(KEY_MAX + sizeof(unsigned long) * 8) / (sizeof(unsigned long) * 8)];
        memset(kbits, 0, sizeof(kbits));
        if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(kbits)), kbits) < 0 ||
            (!avrcp_test_bit(KEY_PLAYCD, kbits, sizeof(kbits)) &&
             !avrcp_test_bit(KEY_PAUSECD, kbits, sizeof(kbits)) &&
             !avrcp_test_bit(KEY_PLAYPAUSE, kbits, sizeof(kbits)) &&
             !avrcp_test_bit(KEY_NEXTSONG, kbits, sizeof(kbits)) &&
             !avrcp_test_bit(KEY_PREVIOUSSONG, kbits, sizeof(kbits)) &&
             !avrcp_test_bit(KEY_PLAY, kbits, sizeof(kbits)) &&
             !avrcp_test_bit(KEY_PAUSE, kbits, sizeof(kbits)))) {
            close(fd);
            continue;
        }
        g_avrcp[slot].fd = fd;
        snprintf(g_avrcp[slot].dev, sizeof(g_avrcp[slot].dev), "%.31s", de->d_name);
    }
    closedir(dir);
}

static void avrcp_dispatch_key(unsigned short code) {
    const char *cmd = NULL;
    if (code == KEY_PLAYPAUSE) cmd = "toggle";
    else if (code == KEY_PLAYCD || code == KEY_PLAY) cmd = "play";
    else if (code == KEY_PAUSECD || code == KEY_PAUSE || code == KEY_STOPCD) cmd = "pause";
    else if (code == KEY_NEXTSONG) cmd = "next";
    else if (code == KEY_PREVIOUSSONG) cmd = "prev";
    if (!cmd) return;

    BiPlayerState ps;
    if (bi_player_get_active(&ps)) {
        (void)bi_player_send_cmd(ps.player, cmd);
    }
}

static int pid_matches_comm(int pid, const char *comm) {
    if (pid <= 1 || !comm || !comm[0]) return 0;
    if (kill((pid_t)pid, 0) != 0 && errno == ESRCH) return 0;
    char p[48], name[64];
    snprintf(p, sizeof(p), "/proc/%d/comm", pid);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    int ok = 0;
    if (fgets(name, sizeof(name), f)) {
        size_t l = strlen(name);
        while (l > 0 && (name[l - 1] == '\n' || name[l - 1] == '\r')) name[--l] = '\0';
        ok = (strcmp(name, comm) == 0);
    }
    fclose(f);
    return ok;
}

static int cached_find_pid(int *cache, const char *comm) {
    if (*cache > 1 && pid_matches_comm(*cache, comm)) return *cache;
    *cache = bt_find_pid_by_comm(comm);
    return *cache;
}

static int hci0_has_acl_link(void) {
    DIR *d = opendir("/sys/class/bluetooth/hci0");
    if (!d) return 0;
    struct dirent *de;
    int has = 0;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "hci0:", 5) == 0) {
            has = 1;
            break;
        }
    }
    closedir(d);
    return has;
}

/* utime+stime of a process in clock ticks, -1 when unavailable */
static long proc_cpu_ticks(int pid) {
    if (pid <= 1) return -1;
    char p[64], buf[512];
    snprintf(p, sizeof(p), "/proc/%d/stat", pid);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t nr = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (nr <= 0) return -1;
    buf[nr] = '\0';
    const char *s = strrchr(buf, ')');
    unsigned long ut = 0, stm = 0;
    if (!s || sscanf(s + 1, " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &ut, &stm) != 2) return -1;
    return (long)(ut + stm);
}

/*
 * While a headset is linked every loop used to fork "sh -c bluealsa-cli" twice (1.5 s period).
 * BlueALSA's own CPU time already tells us whether it is encoding, so as long as that agrees with
 * the last snapshot and the ACL link is unchanged, one full query every BT_STABLE_QUERY_S is enough.
 */
#define BT_STABLE_QUERY_S 6u
static int bt_snapshot_is_stable(int ba_pid, int last_streaming) {
    static int  s_pid = 0;
    static long s_ticks = -1;
    long t = proc_cpu_ticks(ba_pid);
    long d = (t >= 0 && s_ticks >= 0 && s_pid == ba_pid) ? (t - s_ticks) : -1;
    s_pid = ba_pid;
    s_ticks = t;
    if (d < 0) return 0;
    return (d >= 2) == (last_streaming != 0);
}

static void bt_copy_query_fields(BtSnapshot *dst, const BtSnapshot *src) {
    snprintf(dst->bluealsa_version, sizeof(dst->bluealsa_version), "%s", src->bluealsa_version);
    snprintf(dst->bluealsa_codecs, sizeof(dst->bluealsa_codecs), "%s", src->bluealsa_codecs);
    dst->connected       = src->connected;
    dst->stream_running  = src->stream_running;
    memcpy(dst->dev_mac, src->dev_mac, sizeof(dst->dev_mac));
    memcpy(dst->dev_name, src->dev_name, sizeof(dst->dev_name));
    memcpy(dst->pcm_path, src->pcm_path, sizeof(dst->pcm_path));
    memcpy(dst->active_codec, src->active_codec, sizeof(dst->active_codec));
    memcpy(dst->avail_codecs, src->avail_codecs, sizeof(dst->avail_codecs));
    dst->avail_codec_count = src->avail_codec_count;
    memcpy(dst->format, src->format, sizeof(dst->format));
    dst->sample_rate     = src->sample_rate;
    dst->channels        = src->channels;
    dst->delay_tenth_ms  = src->delay_tenth_ms;
    dst->vol_l           = src->vol_l;
    dst->vol_r           = src->vol_r;
    dst->soft_volume     = src->soft_volume;
}

static uint32_t bt_mono_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)ts.tv_sec;
}

static int bt_snapshot_sem_equal(const BtSnapshot *a, const BtSnapshot *b) {
    BtSnapshot ca = *a;
    BtSnapshot cb = *b;
    ca.cpu_mhz = 0; ca.daemon_rss_kb = 0;
    cb.cpu_mhz = 0; cb.daemon_rss_kb = 0;
    /* Encoder delay jitters by fractions of a millisecond: not worth waking every reader for */
    if (abs(ca.delay_tenth_ms - cb.delay_tenth_ms) < 50) cb.delay_tenth_ms = ca.delay_tenth_ms;
    return memcmp(&ca, &cb, sizeof(ca)) == 0;
}

static int g_bt_tmp_ino_fd = -1;

static void bt_sleep_poll_avrcp_ms(int wait_ms) {
    if (g_bt_ino_fd >= 0) {
        char ibuf[512];
        ssize_t n;
        int need_scan = 0;
        while ((n = read(g_bt_ino_fd, ibuf, sizeof(ibuf))) > 0) {
            need_scan = 1;
        }
        if (need_scan) avrcp_rescan();
    }
    struct pollfd pfds[MAX_AVRCP_FDS + 2];
    nfds_t nfds = 0;
    int map[MAX_AVRCP_FDS];
    int ino_idx = -1, tmp_idx = -1;
    if (g_bt_ino_fd >= 0) {
        ino_idx = (int)nfds;
        pfds[nfds].fd = g_bt_ino_fd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        nfds++;
    }
    if (g_bt_tmp_ino_fd >= 0) {
        tmp_idx = (int)nfds;
        pfds[nfds].fd = g_bt_tmp_ino_fd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        nfds++;
    }
    for (int i = 0; i < MAX_AVRCP_FDS; i++) {
        map[i] = -1;
        if (g_avrcp[i].fd >= 0 && nfds < MAX_AVRCP_FDS + 2) {
            map[i] = (int)nfds;
            pfds[nfds].fd = g_avrcp[i].fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }
    }
    if (nfds == 0) {
        struct timespec ts = { wait_ms / 1000, (long)(wait_ms % 1000) * 1000000L };
        nanosleep(&ts, NULL);
        return;
    }
    int pr = poll(pfds, nfds, wait_ms);
    if (pr <= 0) return;
    if (ino_idx >= 0 && (pfds[ino_idx].revents & POLLIN)) {
        char ibuf[512];
        while (read(g_bt_ino_fd, ibuf, sizeof(ibuf)) > 0) {}
        avrcp_rescan();
    }
    if (tmp_idx >= 0 && (pfds[tmp_idx].revents & POLLIN)) {
        char tbuf[1024] __attribute__((aligned(__alignof__(struct inotify_event))));
        ssize_t n;
        int wake = 0;
        while ((n = read(g_bt_tmp_ino_fd, tbuf, sizeof(tbuf))) > 0) {
            for (ssize_t off = 0; off < n; ) {
                struct inotify_event *ie = (struct inotify_event *)(tbuf + off);
                if (ie->len > 0 &&
                    (strcmp(ie->name, "btaudio_reload") == 0 ||
                     strcmp(ie->name, "btaudio_cmd") == 0 ||
                     strcmp(ie->name, "audio_route") == 0)) {
                    wake = 1;
                }
                off += (ssize_t)(sizeof(struct inotify_event) + ie->len);
            }
        }
        if (wake) return;
    }
    for (int i = 0; i < MAX_AVRCP_FDS; i++) {
        int s = map[i];
        if (s < 0 || g_avrcp[i].fd < 0) continue;
        short rev = pfds[s].revents;
        if (rev & (POLLERR | POLLHUP | POLLNVAL)) {
            avrcp_close_slot(i);
            continue;
        }
        if (!(rev & POLLIN)) continue;
        struct input_event evs[16];
        ssize_t nr;
        while ((nr = read(g_avrcp[i].fd, evs, sizeof(evs))) > 0) {
            size_t cnt = (size_t)nr / sizeof(struct input_event);
            for (size_t k = 0; k < cnt; k++) {
                if (evs[k].type == EV_KEY && evs[k].value == 1) {
                    avrcp_dispatch_key(evs[k].code);
                }
            }
        }
        if (nr == 0 || (nr < 0 && errno != EAGAIN && errno != EINTR)) {
            avrcp_close_slot(i);
        }
    }
}

static int usbaudio_daemon_alive(void) {
    FILE *fp = fopen("/tmp/usbaudio_daemon.pid", "r");
    if (!fp) return 0;
    int pid = 0;
    if (fscanf(fp, "%d", &pid) != 1) pid = 0;
    fclose(fp);
    if (pid <= 1) return 0;
    if (kill((pid_t)pid, 0) != 0 && errno == ESRCH) return 0;
    char p[64], cmd[256];
    snprintf(p, sizeof(p), "/proc/%d/cmdline", pid);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t nr = read(fd, cmd, sizeof(cmd) - 1);
    close(fd);
    if (nr <= 0) return 0;
    cmd[nr] = '\0';
    const char *base = strrchr(cmd, '/');
    base = base ? (base + 1) : cmd;
    return strstr(base, "usbaudio") != NULL ? 1 : 0;
}

static int is_valid_bt_mac(const char *s) {
    return bt_is_valid_mac(s);
}

static void add_paired_entry(BtSnapshot *st, const char *mac, const char *name) {
    if (!st || !is_valid_bt_mac(mac)) return;
    char umac[24];
    for (int i = 0; i < 17; i++) umac[i] = (char)toupper((unsigned char)mac[i]);
    umac[17] = '\0';

    int is_conn = (st->dev_mac[0] && strcasecmp(st->dev_mac, umac) == 0);
    if (!is_conn) {
        for (int k = 0; k < g_conn_mac_count; k++) {
            if (strcasecmp(g_conn_macs[k], umac) == 0) { is_conn = 1; break; }
        }
    }
    for (int i = 0; i < st->paired_count; i++) {
        if (strcasecmp(st->paired[i].mac, umac) == 0) {
            if (name && name[0] && strcmp(st->paired[i].name, umac) == 0) {
                snprintf(st->paired[i].name, sizeof(st->paired[i].name), "%.63s", name);
            }
            if (is_conn) st->paired[i].connected = 1;
            return;
        }
    }
    if (st->paired_count >= BT_MAX_PAIRED) return;
    BtPairedDev *pd = &st->paired[st->paired_count++];
    snprintf(pd->mac, sizeof(pd->mac), "%.17s", umac);
    snprintf(pd->name, sizeof(pd->name), "%.63s", (name && name[0]) ? name : umac);
    pd->connected = is_conn ? 1 : 0;
}

static void query_paired_devices(BtSnapshot *st) {
    if (!st) return;
    st->paired_count = 0;
    const char *roots[3] = { "/etc/lib/bluetooth", "/var/lib/bluetooth", "/etc/bluetooth/keys" };
    for (int r = 0; r < 3; r++) {
        DIR *ad = opendir(roots[r]);
        if (!ad) continue;
        struct dirent *ade;
        while ((ade = readdir(ad)) != NULL) {
            if (ade->d_name[0] == '.') continue;
            if (!is_valid_bt_mac(ade->d_name)) continue;
            char apath[320];
            snprintf(apath, sizeof(apath), "%s/%.17s", roots[r], ade->d_name);
            DIR *dd = opendir(apath);
            if (!dd) continue;
            struct dirent *dde;
            while ((dde = readdir(dd)) != NULL) {
                if (!is_valid_bt_mac(dde->d_name)) continue;
                char ipath[384];
                snprintf(ipath, sizeof(ipath), "%s/%.17s/%.17s/info", roots[r], ade->d_name, dde->d_name);
                FILE *f = fopen(ipath, "r");
                if (!f) continue;
                char name[64] = "";
                char line[192];
                while (fgets(line, sizeof(line), f)) {
                    if (strncmp(line, "Alias=", 6) == 0 || strncmp(line, "Name=", 5) == 0) {
                        char *val = strchr(line, '=') + 1;
                        bt_trim_ws(val);
                        if (val[0]) {
                            snprintf(name, sizeof(name), "%.63s", val);
                            if (strncmp(line, "Alias=", 6) == 0) break;
                        }
                    }
                }
                fclose(f);
                add_paired_entry(st, dde->d_name, name);
            }
            closedir(dd);
        }
        closedir(ad);
    }

    FILE *jf = fopen("/usr/trimui/bluetooth_devices", "rb");
    if (jf) {
        char jbuf[4096];
        size_t n = fread(jbuf, 1, sizeof(jbuf) - 1, jf);
        fclose(jf);
        jbuf[n] = '\0';
        cJSON *arr = cJSON_Parse(jbuf);
        if (arr && cJSON_IsArray(arr)) {
            const cJSON *el = NULL;
            cJSON_ArrayForEach(el, arr) {
                const cJSON *ja = cJSON_GetObjectItemCaseSensitive(el, "addr");
                const cJSON *jn = cJSON_GetObjectItemCaseSensitive(el, "name");
                if (cJSON_IsString(ja) && ja->valuestring) {
                    const char *nm = (cJSON_IsString(jn) && jn->valuestring) ? jn->valuestring : "";
                    add_paired_entry(st, ja->valuestring, nm);
                }
            }
        }
        if (arr) cJSON_Delete(arr);
    }

    /* Fallback to bluetoothctl paired-devices only when disk dirs had 0 paired devices (throttled >= 15s) */
    if (st->paired_count == 0 && st->hci0_up) {
        static time_t s_last_btctl_try = 0;
        static int s_prev_hci0_up = 0;
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        time_t now_m = ts.tv_sec;
        if (!s_prev_hci0_up || s_last_btctl_try == 0 || (now_m - s_last_btctl_try) >= 15) {
            s_last_btctl_try = now_m;
            FILE *p = popen("/usr/bin/bluetoothctl paired-devices < /dev/null 2>/dev/null", "r");
            if (p) {
                char line[256];
                while (fgets(line, sizeof(line), p)) {
                    if (strncmp(line, "Device ", 7) == 0 && strlen(line) >= 24) {
                        char mac[24];
                        snprintf(mac, sizeof(mac), "%.17s", line + 7);
                        char *nm = line + 24;
                        while (*nm == ' ') nm++;
                        bt_trim_ws(nm);
                        add_paired_entry(st, mac, nm);
                    }
                }
                pclose(p);
            }
        }
        s_prev_hci0_up = st->hci0_up;
    }
    if (st->connected && is_valid_bt_mac(st->dev_mac)) {
        add_paired_entry(st, st->dev_mac, st->dev_name);
    }
}

static void extract_mac_from_pcm(const char *pcm, char *out, size_t cap) {
    out[0] = '\0';
    const char *dp = strstr(pcm ? pcm : "", "dev_");
    if (!dp) return;
    dp += 4;
    size_t j = 0;
    for (size_t i = 0; dp[i] && j + 1 < cap && j < 17; i++) {
        char ch = dp[i];
        if (ch == '_') ch = ':';
        if (isxdigit((unsigned char)ch) || ch == ':') {
            out[j++] = (char)toupper((unsigned char)ch);
        } else break;
    }
    out[j] = '\0';
}

static int pcm_matches_mac(const char *pcm, const char *mac) {
    if (!pcm || !is_valid_bt_mac(mac)) return 0;
    char cmac[24];
    extract_mac_from_pcm(pcm, cmac, sizeof(cmac));
    return (is_valid_bt_mac(cmac) && strcasecmp(cmac, mac) == 0) ? 1 : 0;
}

/* Perceptual 21-step volume maps (TrimUI 0..20 -> BlueALSA 0..127)
 * - SoftVolume: BlueALSA applies deep -96 dB log curve, so lift low steps
 * - AVRCP HW  : Headset's internal amp already maps 0..127 perceptually (Android/iOS scale) */
static const int k_bt_vol_map[21] = {
    0,  34, 41, 47, 53, 59, 64, 69, 75, 80, 85,
    90, 95, 99, 104, 108, 112, 116, 120, 124, 127
};

static void shmvar_init(void) {
    memset(&g_keyshm, 0, sizeof(g_keyshm));
    g_keyshm.id = -1;
    g_keyshm.addr = (void *)-1;
    void *dl = dlopen("/usr/trimui/lib/libshmvar.so", RTLD_LAZY);
    if (!dl) dl = dlopen("libshmvar.so", RTLD_LAZY);
    if (!dl) return;
    g_fn_init_shm   = (fn_init_key_shm)dlsym(dl, "InitKeyShm");
    g_fn_get_shm    = (fn_get_key_shm)dlsym(dl, "GetKeyShm");
    g_fn_uninit_shm = (fn_uninit_key_shm)dlsym(dl, "UninitKeyShm");
    g_fn_set_shm    = (fn_set_key_shm)dlsym(dl, "SetKeyShm");
    if (!g_fn_init_shm || !g_fn_get_shm) {
        dlclose(dl);
        return;
    }
    if (g_fn_init_shm(&g_keyshm) == 0 && g_keyshm.addr && g_keyshm.addr != (void *)-1) {
        g_shmvar_dl = dl;
        g_keyshm_ok = 1;
    } else {
        dlclose(dl);
    }
}

static void shmvar_close(void) {
    if (g_keyshm_ok && g_fn_uninit_shm) g_fn_uninit_shm(&g_keyshm);
    g_keyshm_ok = 0;
    if (g_shmvar_dl) {
        dlclose(g_shmvar_dl);
        g_shmvar_dl = NULL;
    }
}

static int shmvar_read_vol(int *out_vol) {
    if (!g_keyshm_ok || !g_fn_get_shm) return -1;
    int v = g_fn_get_shm(&g_keyshm, 0);
    if (v < 0 || v > 20) return -1;
    *out_vol = v;
    return 0;
}

/* Zero-fork in-process ALSA mixer controller via dlopen("libasound.so.2").
 * Eliminates fork/exec spikes (amixer/sh/bluealsa-cli) on every VOL+/VOL- click,
 * keeping 96 kHz LDAC + oversampling 100% stutter-free even at 600 MHz CPU! */
typedef struct _snd_mixer snd_mixer_t;
typedef struct _snd_mixer_elem snd_mixer_elem_t;
typedef int (*fn_mx_open)(snd_mixer_t **, int);
typedef int (*fn_mx_close)(snd_mixer_t *);
typedef int (*fn_mx_attach)(snd_mixer_t *, const char *);
typedef int (*fn_mx_selem_reg)(snd_mixer_t *, void *, void *);
typedef int (*fn_mx_load)(snd_mixer_t *);
typedef int (*fn_mx_handle_events)(snd_mixer_t *);
typedef snd_mixer_elem_t *(*fn_mx_first_elem)(snd_mixer_t *);
typedef snd_mixer_elem_t *(*fn_mx_elem_next)(snd_mixer_elem_t *);
typedef const char *(*fn_mx_selem_name)(snd_mixer_elem_t *);
typedef int (*fn_mx_has_pvol)(snd_mixer_elem_t *);
typedef int (*fn_mx_set_pvol_all)(snd_mixer_elem_t *, long);
typedef int (*fn_mx_has_psw)(snd_mixer_elem_t *);
typedef int (*fn_mx_set_psw_all)(snd_mixer_elem_t *, int);
typedef int (*fn_mx_get_pvol)(snd_mixer_elem_t *, int, long *);

static struct {
    void               *dl;
    int                 tried;
    fn_mx_open          open;
    fn_mx_close         close;
    fn_mx_attach        attach;
    fn_mx_selem_reg     selem_reg;
    fn_mx_load          load;
    fn_mx_handle_events handle_events;
    fn_mx_first_elem    first_elem;
    fn_mx_elem_next     elem_next;
    fn_mx_selem_name    selem_name;
    fn_mx_has_pvol      has_pvol;
    fn_mx_set_pvol_all  set_pvol_all;
    fn_mx_has_psw       has_psw;
    fn_mx_set_psw_all   set_psw_all;
    fn_mx_get_pvol      get_pvol;
    snd_mixer_t        *handle;
    snd_mixer_elem_t   *elem;
    char                target_mac[24];
    char                target_name[64];
} g_mx;

static int alsa_mx_init_api(void) {
    if (g_mx.tried) return (g_mx.dl != NULL);
    g_mx.tried = 1;
    void *dl = dlopen("libasound.so.2", RTLD_LAZY);
    if (!dl) dl = dlopen("/usr/lib64/libasound.so.2", RTLD_LAZY);
    if (!dl) dl = dlopen("/usr/lib/libasound.so.2", RTLD_LAZY);
    if (!dl) return 0;
    g_mx.open          = (fn_mx_open)dlsym(dl, "snd_mixer_open");
    g_mx.close         = (fn_mx_close)dlsym(dl, "snd_mixer_close");
    g_mx.attach        = (fn_mx_attach)dlsym(dl, "snd_mixer_attach");
    g_mx.selem_reg     = (fn_mx_selem_reg)dlsym(dl, "snd_mixer_selem_register");
    g_mx.load          = (fn_mx_load)dlsym(dl, "snd_mixer_load");
    g_mx.handle_events = (fn_mx_handle_events)dlsym(dl, "snd_mixer_handle_events");
    g_mx.first_elem    = (fn_mx_first_elem)dlsym(dl, "snd_mixer_first_elem");
    g_mx.elem_next     = (fn_mx_elem_next)dlsym(dl, "snd_mixer_elem_next");
    g_mx.selem_name    = (fn_mx_selem_name)dlsym(dl, "snd_mixer_selem_get_name");
    g_mx.has_pvol      = (fn_mx_has_pvol)dlsym(dl, "snd_mixer_selem_has_playback_volume");
    g_mx.set_pvol_all  = (fn_mx_set_pvol_all)dlsym(dl, "snd_mixer_selem_set_playback_volume_all");
    g_mx.has_psw       = (fn_mx_has_psw)dlsym(dl, "snd_mixer_selem_has_playback_switch");
    g_mx.set_psw_all   = (fn_mx_set_psw_all)dlsym(dl, "snd_mixer_selem_set_playback_switch_all");
    g_mx.get_pvol      = (fn_mx_get_pvol)dlsym(dl, "snd_mixer_selem_get_playback_volume");
    if (!g_mx.open || !g_mx.close || !g_mx.attach || !g_mx.selem_reg ||
        !g_mx.load || !g_mx.first_elem || !g_mx.elem_next || !g_mx.selem_name ||
        !g_mx.has_pvol || !g_mx.set_pvol_all) {
        dlclose(dl);
        memset(&g_mx, 0, sizeof(g_mx));
        g_mx.tried = 1;
        return 0;
    }
    g_mx.dl = dl;
    return 1;
}

static void alsa_mx_close_handle(void) {
    if (g_mx.handle && g_mx.close) {
        g_mx.close(g_mx.handle);
    }
    g_mx.handle = NULL;
    g_mx.elem = NULL;
    g_mx.target_mac[0] = '\0';
    g_mx.target_name[0] = '\0';
}

static void alsa_mx_shutdown(void) {
    alsa_mx_close_handle();
    if (g_mx.dl) {
        dlclose(g_mx.dl);
        g_mx.dl = NULL;
    }
}

/* ==================== Headless Preview Tone via dlopen("libasound.so.2") ==================== */
typedef struct _snd_pcm snd_pcm_t;
typedef int (*fn_pcm_open)(snd_pcm_t **, const char *, int, int);
typedef int (*fn_pcm_close)(snd_pcm_t *);
typedef int (*fn_pcm_set_params)(snd_pcm_t *, int, int, unsigned int, unsigned int, int, unsigned int);
typedef long (*fn_pcm_writei)(snd_pcm_t *, const void *, unsigned long);
typedef int (*fn_pcm_wait)(snd_pcm_t *, int);
typedef int (*fn_pcm_recover)(snd_pcm_t *, int, int);
typedef int (*fn_pcm_drop)(snd_pcm_t *);
typedef const char *(*fn_snd_strerror)(int);

static pthread_t g_prev_thr;
static int       g_prev_thr_created = 0;
static int       g_prev_running = 0;
static int       g_prev_active = 0;
static int       g_prev_exited = 1;
static int       g_prev_init_st = 0;

static void *bt_preview_thread(void *arg) {
    (void)arg;
    void *dl = dlopen("libasound.so.2", RTLD_LAZY);
    if (!dl) dl = dlopen("/usr/lib64/libasound.so.2", RTLD_LAZY);
    if (!dl) dl = dlopen("/usr/lib/libasound.so.2", RTLD_LAZY);
    if (!dl) {
        set_last_action("试听失败: 未找到 libasound.so.2");
        __atomic_store_n(&g_prev_init_st, -1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_prev_running, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_prev_active, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_prev_exited, 1, __ATOMIC_RELEASE);
        return NULL;
    }

    fn_pcm_open       p_open       = (fn_pcm_open)dlsym(dl, "snd_pcm_open");
    fn_pcm_close      p_close      = (fn_pcm_close)dlsym(dl, "snd_pcm_close");
    fn_pcm_set_params p_set_params = (fn_pcm_set_params)dlsym(dl, "snd_pcm_set_params");
    fn_pcm_writei     p_writei     = (fn_pcm_writei)dlsym(dl, "snd_pcm_writei");
    fn_pcm_wait       p_wait       = (fn_pcm_wait)dlsym(dl, "snd_pcm_wait");
    fn_pcm_recover    p_recover    = (fn_pcm_recover)dlsym(dl, "snd_pcm_recover");
    fn_pcm_drop       p_drop       = (fn_pcm_drop)dlsym(dl, "snd_pcm_drop");
    fn_snd_strerror   p_strerror   = (fn_snd_strerror)dlsym(dl, "snd_strerror");
    if (!p_open || !p_close || !p_set_params || !p_writei || !p_wait || !p_recover || !p_drop) {
        dlclose(dl);
        set_last_action("试听失败: ALSA 符号缺失");
        __atomic_store_n(&g_prev_init_st, -1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_prev_running, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_prev_active, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_prev_exited, 1, __ATOMIC_RELEASE);
        return NULL;
    }

    snd_pcm_t *pcm = NULL;
    /* SND_PCM_STREAM_PLAYBACK=0, SND_PCM_NONBLOCK=1, SND_PCM_FORMAT_S16_LE=2, SND_PCM_ACCESS_RW_INTERLEAVED=3 */
    int err = p_open(&pcm, "bluealsa", 0, 1);
    if (err < 0 || !pcm) {
        set_last_action("打开 bluealsa 失败: %s",
                        p_strerror ? p_strerror(err) : "err");
        dlclose(dl);
        __atomic_store_n(&g_prev_init_st, -1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_prev_running, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_prev_active, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_prev_exited, 1, __ATOMIC_RELEASE);
        return NULL;
    }

    unsigned int rate = 48000;
    err = p_set_params(pcm, 2, 3, 2, rate, 1, 120000);
    if (err < 0) {
        rate = 44100;
        err = p_set_params(pcm, 2, 3, 2, rate, 1, 120000);
    }
    if (err < 0) {
        set_last_action("配置蓝牙试听失败: %s",
                        p_strerror ? p_strerror(err) : "err");
        p_close(pcm);
        dlclose(dl);
        __atomic_store_n(&g_prev_init_st, -1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_prev_running, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_prev_active, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_prev_exited, 1, __ATOMIC_RELEASE);
        return NULL;
    }

    static const double notes[4] = { 261.63, 329.63, 392.00, 493.88 };
    static const double pi2 = 6.28318530717958647692;
    double ph[4] = { 0, 0, 0, 0 };
    double lfo_ph = 0.0;
    double env = 0.0;
    const int frames = 1024;
    int16_t buf[1024 * 2];

    __atomic_store_n(&g_prev_active, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_prev_init_st, 1, __ATOMIC_RELEASE);
    set_last_action("已开启蓝牙立体声测试音");

    while (__atomic_load_n(&g_prev_running, __ATOMIC_ACQUIRE) && !g_stop) {
        for (int i = 0; i < frames; i++) {
            if (env < 1.0) env += 1.0 / ((double)rate * 0.25);
            if (env > 1.0) env = 1.0;

            double pan = 0.5 + 0.35 * sin(lfo_ph);
            lfo_ph += pi2 * 0.22 / (double)rate;
            if (lfo_ph > pi2) lfo_ph -= pi2;

            double s_l = 0.0, s_r = 0.0;
            for (int k = 0; k < 4; k++) {
                double v = sin(ph[k]) + 0.18 * sin(ph[k] * 2.0);
                ph[k] += pi2 * notes[k] / (double)rate;
                if (ph[k] > pi2) ph[k] -= pi2;
                double w = (k == 0) ? 0.26 : (k == 1 ? 0.22 : (k == 2 ? 0.20 : 0.16));
                if (k % 2 == 0) {
                    s_l += v * w * (1.0 - 0.3 * pan);
                    s_r += v * w * (0.7 + 0.3 * pan);
                } else {
                    s_l += v * w * (0.7 + 0.3 * pan);
                    s_r += v * w * (1.0 - 0.3 * pan);
                }
            }
            double gain = 0.38 * env;
            int il = (int)(s_l * gain * 32767.0);
            int ir = (int)(s_r * gain * 32767.0);
            if (il > 32767) il = 32767; else if (il < -32768) il = -32768;
            if (ir > 32767) ir = 32767; else if (ir < -32768) ir = -32768;
            buf[i * 2]     = (int16_t)il;
            buf[i * 2 + 1] = (int16_t)ir;
        }

        int off = 0;
        while (off < frames && __atomic_load_n(&g_prev_running, __ATOMIC_ACQUIRE) && !g_stop) {
            long w = p_writei(pcm, buf + off * 2, (unsigned long)(frames - off));
            if (w == -EAGAIN) {
                int wrc = p_wait(pcm, 80);
                if (wrc < 0 && p_recover(pcm, wrc, 1) < 0) {
                    __atomic_store_n(&g_prev_running, 0, __ATOMIC_RELEASE);
                    break;
                }
                continue;
            }
            if (w < 0) {
                w = p_recover(pcm, (int)w, 1);
                if (w < 0) {
                    __atomic_store_n(&g_prev_running, 0, __ATOMIC_RELEASE);
                    break;
                }
            } else if (w == 0) {
                struct timespec ts = { 0, 2000000L };
                nanosleep(&ts, NULL);
            } else {
                off += (int)w;
            }
        }
    }

    p_drop(pcm);
    p_close(pcm);
    dlclose(dl);
    __atomic_store_n(&g_prev_active, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_prev_running, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_prev_exited, 1, __ATOMIC_RELEASE);
    return NULL;
}

static void bt_daemon_preview_stop(void) {
    __atomic_store_n(&g_prev_running, 0, __ATOMIC_RELEASE);
    if (!g_prev_thr_created) {
        __atomic_store_n(&g_prev_active, 0, __ATOMIC_RELEASE);
        return;
    }
    for (int i = 0; i < 35 && !__atomic_load_n(&g_prev_exited, __ATOMIC_ACQUIRE); i++) {
        struct timespec ts = { 0, 10000000L };
        nanosleep(&ts, NULL);
    }
    if (__atomic_load_n(&g_prev_exited, __ATOMIC_ACQUIRE)) {
        pthread_join(g_prev_thr, NULL);
    } else {
        pthread_detach(g_prev_thr);
    }
    g_prev_thr_created = 0;
    __atomic_store_n(&g_prev_active, 0, __ATOMIC_RELEASE);
}

static void bt_daemon_preview_start(const BtSnapshot *st) {
    if (__atomic_load_n(&g_prev_running, __ATOMIC_ACQUIRE)) return;
    if (!st || !st->connected) {
        set_last_action("请先连接蓝牙耳机再试听");
        return;
    }
    if (!__atomic_load_n(&g_prev_exited, __ATOMIC_ACQUIRE)) {
        set_last_action("试听释放中，请稍候");
        return;
    }
    if (g_prev_thr_created) {
        pthread_join(g_prev_thr, NULL);
        g_prev_thr_created = 0;
    }
    __atomic_store_n(&g_prev_running, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_prev_exited, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_prev_init_st, 0, __ATOMIC_RELEASE);
    if (pthread_create(&g_prev_thr, NULL, bt_preview_thread, NULL) != 0) {
        __atomic_store_n(&g_prev_running, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_prev_exited, 1, __ATOMIC_RELEASE);
        set_last_action("启动蓝牙试听线程失败");
        return;
    }
    g_prev_thr_created = 1;
    set_last_action("正在开启蓝牙立体声测试音");
}

static int bt_daemon_preview_is_playing(void) {
    return __atomic_load_n(&g_prev_active, __ATOMIC_ACQUIRE) ? 1 : 0;
}

static int ci_contains(const char *haystack, const char *needle) {
    if (!haystack || !needle || !needle[0]) return 0;
    size_t nlen = strlen(needle);
    for (const char *p = haystack; *p; p++) {
        if (strncasecmp(p, needle, nlen) == 0) return 1;
    }
    return 0;
}

static int alsa_mx_name_matches_dev(const char *elem_name, const char *dev_mac, const char *dev_name) {
    if (!elem_name || !elem_name[0]) return 0;
    if (dev_name && dev_name[0]) {
        if (ci_contains(elem_name, dev_name)) return 1;
        if (strlen(dev_name) >= 8) {
            char prefix[12];
            memcpy(prefix, dev_name, 8);
            prefix[8] = '\0';
            if (ci_contains(elem_name, prefix)) return 1;
        }
    }
    if (dev_mac && dev_mac[0]) {
        if (ci_contains(elem_name, dev_mac)) return 1;
        char mac_us[24];
        size_t j = 0;
        for (size_t i = 0; dev_mac[i] && j + 1 < sizeof(mac_us); i++) {
            mac_us[j++] = (dev_mac[i] == ':') ? '_' : dev_mac[i];
        }
        mac_us[j] = '\0';
        if (ci_contains(elem_name, mac_us)) return 1;
    }
    return 0;
}

static snd_mixer_elem_t *alsa_mx_find_a2dp_elem(snd_mixer_t *h, const char *dev_mac, const char *dev_name) {
    if (!h) return NULL;
    snd_mixer_elem_t *only_a2dp = NULL;
    snd_mixer_elem_t *matched_a2dp = NULL;
    snd_mixer_elem_t *only_other = NULL;
    int a2dp_count = 0;
    int other_count = 0;
    for (snd_mixer_elem_t *e = g_mx.first_elem(h); e; e = g_mx.elem_next(e)) {
        if (!g_mx.has_pvol(e)) continue;
        const char *nm = g_mx.selem_name(e);
        if (nm && strstr(nm, "A2DP") != NULL) {
            a2dp_count++;
            if (!only_a2dp) only_a2dp = e;
            if (!matched_a2dp && alsa_mx_name_matches_dev(nm, dev_mac, dev_name)) {
                matched_a2dp = e;
            }
        } else {
            other_count++;
            if (!only_other) only_other = e;
        }
    }
    if (matched_a2dp) return matched_a2dp;
    if (a2dp_count == 1) return only_a2dp;
    if (a2dp_count > 1) return NULL; /* multiple headsets: force pcm_path-exact CLI fallback */
    return (other_count == 1) ? only_other : NULL;
}

static int alsa_mx_ensure_elem(const char *dev_mac, const char *dev_name) {
    if (g_mx.handle && g_mx.elem && dev_mac && dev_mac[0] &&
        g_mx.target_mac[0] && strcasecmp(g_mx.target_mac, dev_mac) != 0) {
        alsa_mx_close_handle();
    }
    if (g_mx.handle && g_mx.elem) {
        /* Drain pending BlueALSA D-Bus PropertiesChanged / InterfacesAdded/Removed signals so
         * bluealsa-ctl's cached pcm->volume and elem->active never go stale or silently skip writes. */
        if (g_mx.handle_events) {
            int ev = g_mx.handle_events(g_mx.handle);
            if (ev < 0) {
                alsa_mx_close_handle();
            } else if (ev > 0) {
                g_mx.elem = alsa_mx_find_a2dp_elem(g_mx.handle,
                                                  dev_mac && dev_mac[0] ? dev_mac : g_mx.target_mac,
                                                  dev_name && dev_name[0] ? dev_name : g_mx.target_name);
                if (!g_mx.elem) alsa_mx_close_handle();
            }
        }
        if (g_mx.handle && g_mx.elem) return 1;
    }
    if (!alsa_mx_init_api()) return 0;
    alsa_mx_close_handle();
    snd_mixer_t *h = NULL;
    if (g_mx.open(&h, 0) < 0 || !h) return 0;
    if (g_mx.attach(h, "bluealsa") < 0 ||
        g_mx.selem_reg(h, NULL, NULL) < 0 ||
        g_mx.load(h) < 0) {
        g_mx.close(h);
        return 0;
    }
    snd_mixer_elem_t *best = alsa_mx_find_a2dp_elem(h, dev_mac, dev_name);
    if (!best) {
        g_mx.close(h);
        return 0;
    }
    g_mx.handle = h;
    g_mx.elem = best;
    snprintf(g_mx.target_mac, sizeof(g_mx.target_mac), "%s", dev_mac ? dev_mac : "");
    snprintf(g_mx.target_name, sizeof(g_mx.target_name), "%s", dev_name ? dev_name : "");
    return 1;
}

static int alsa_mx_set_vol(const char *dev_mac, const char *dev_name, int ba_vol, int mute_on, int force_fresh) {
    if (force_fresh) alsa_mx_close_handle();
    for (int attempt = 0; attempt < 2; attempt++) {
        if (!alsa_mx_ensure_elem(dev_mac, dev_name)) return -1;
        int rc = g_mx.set_pvol_all(g_mx.elem, (long)ba_vol);
        if (rc == 0) {
            if (g_mx.has_psw && g_mx.set_psw_all && g_mx.has_psw(g_mx.elem)) {
                (void)g_mx.set_psw_all(g_mx.elem, mute_on ? 0 : 1);
            }
            if (g_mx.handle_events) {
                (void)g_mx.handle_events(g_mx.handle);
            }
            return 0;
        }
        /* Handle stale after disconnect/codec switch: reopen once */
        alsa_mx_close_handle();
    }
    return -1;
}

/* Left channel as BlueALSA holds it now (0..127), -1 when the mixer is unavailable. */
static int alsa_mx_get_vol(const char *dev_mac, const char *dev_name) {
    if (!alsa_mx_ensure_elem(dev_mac, dev_name) || !g_mx.get_pvol) return -1;
    long v = -1;
    if (g_mx.get_pvol(g_mx.elem, 0 /* SND_MIXER_SCHN_FRONT_LEFT */, &v) != 0) return -1;
    return (int)v;
}

/* Safe signature-verified BlueZ 5.54 AVRCP SetAbsoluteVolume patcher (--patch-btd <src> <dst>).
 * Stock BlueZ 5.54 transport.c volume_exists() returns (a2dp->volume <= 127), which hides
 * MediaTransport1.Volume (UnknownProperty) until the headset reports a volume first, trapping
 * Sony WF-1000XM4 / AirPods at ~50% internal hardware amp volume.
 * Patching only the single 4-byte instruction at 0x236cc (cset w0,ls -> mov w0,#1) on a tmpfs
 * bind-mount copy unlocks native AVRCP 1.6 SetAbsoluteVolume without touching rootfs. */
static int patch_bluetoothd_avrcp_vol(const char *src_path, const char *dst_path) {
    static const unsigned char k_orig[16] = {
        0x20, 0x38, 0x40, 0xf9,  /* ldr  x0, [x1, #112] */
        0x00, 0x14, 0x40, 0x79,  /* ldrh w0, [x0, #10]  */
        0x1f, 0xfc, 0x01, 0x71,  /* cmp  w0, #0x7f      */
        0xe0, 0x87, 0x9f, 0x1a   /* cset w0, ls         */
    };
    static const unsigned char k_patched[16] = {
        0x20, 0x38, 0x40, 0xf9,
        0x00, 0x14, 0x40, 0x79,
        0x1f, 0xfc, 0x01, 0x71,
        0x20, 0x00, 0x80, 0x52   /* mov  w0, #1         */
    };
    const size_t off = 0x236c0u;

    FILE *in = fopen(src_path, "rb");
    if (!in) return 1;
    if (fseek(in, 0, SEEK_END) != 0) { fclose(in); return 1; }
    long sz = ftell(in);
    if (sz < (long)(off + 16u) || sz > 8 * 1024 * 1024) { fclose(in); return 2; }
    rewind(in);

    unsigned char *buf = (unsigned char *)malloc((size_t)sz);
    if (!buf) { fclose(in); return 1; }
    if (fread(buf, 1, (size_t)sz, in) != (size_t)sz) { free(buf); fclose(in); return 1; }
    fclose(in);

    if (memcmp(buf + off, k_orig, 16) == 0) {
        memcpy(buf + off + 12, k_patched + 12, 4);
    } else if (memcmp(buf + off, k_patched, 16) != 0) {
        free(buf);
        return 2; /* Different bluetoothd build: skip safely */
    }

    char tmp[320];
    snprintf(tmp, sizeof(tmp), "%s.tmp", dst_path);
    FILE *out = fopen(tmp, "wb");
    if (!out) { free(buf); return 1; }
    size_t nw = fwrite(buf, 1, (size_t)sz, out);
    int sync_ok = (nw == (size_t)sz && fflush(out) == 0 && fsync(fileno(out)) == 0);
    if (fclose(out) != 0) sync_ok = 0;
    free(buf);
    if (!sync_ok) { unlink(tmp); return 1; }
    chmod(tmp, 0755);
    if (rename(tmp, dst_path) != 0) { unlink(tmp); return 1; }
    return 0;
}

static void on_sig(int sig) {
    (void)sig;
    g_stop = 1;
}

static void dlog(const char *fmt, ...) {
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    char ts[24];
    strftime(ts, sizeof(ts), "%H:%M:%S", &tmv);
    pthread_mutex_lock(&g_dlog_mu);
    fprintf(stdout, "[%s] ", ts);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    fprintf(stdout, "\n");
    fflush(stdout);
    pthread_mutex_unlock(&g_dlog_mu);
}

static int read_int_file(const char *path, int def) {
    FILE *f = fopen(path, "r");
    if (!f) return def;
    int v = def;
    if (fscanf(f, "%d", &v) != 1) v = def;
    fclose(f);
    return v;
}

static int write_str_file(const char *path, const char *s) {
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    int rc = (fputs(s, f) == EOF) ? -1 : 0;
    if (fclose(f) != 0) rc = -1;
    return rc;
}

static void apply_printk_policy(int silence) {
    int cur = read_int_file("/proc/sys/kernel/printk", 8);
    if (silence) {
        if (g_orig_printk < 0 && cur > 1) g_orig_printk = cur;
        if (cur > 1 && write_str_file("/proc/sys/kernel/printk", "1 4 1 7\n") == 0) {
            dlog("Silenced ttyS0 printk console level (%d -> 1)", cur);
        }
    } else if (g_orig_printk > 1 && cur <= 1) {
        char buf[32];
        snprintf(buf, sizeof(buf), "%d 4 1 7\n", g_orig_printk);
        if (write_str_file("/proc/sys/kernel/printk", buf) == 0) {
            dlog("Restored ttyS0 printk console level (1 -> %d)", g_orig_printk);
        }
    }
}

static int write_cpu_min_freq(int khz) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%d\n", khz);
    if (write_str_file("/sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq", buf) == 0) {
        return 0;
    }
    return write_str_file("/sys/devices/system/cpu/cpu0/cpufreq/scaling_min_freq", buf);
}

static void restore_cpu_floor(void) {
    if (g_cpu_floor_applied && g_orig_min_freq > 0) {
        if (write_cpu_min_freq(g_orig_min_freq) == 0) {
            dlog("Restored scaling_min_freq to %d kHz", g_orig_min_freq);
        }
        g_cpu_floor_applied = 0;
        (void)bi_powertuner_send_cmd("check_screen");
    }
}

static void update_cpu_floor(int stream_running, int floor_mhz, int sample_rate, const char *codec) {
    if (floor_mhz <= 0 || !stream_running) {
        restore_cpu_floor();
        return;
    }
    int eff_floor_mhz = floor_mhz;
    if ((sample_rate >= 88200 ||
         (codec && (strstr(codec, "LDAC") != NULL || strstr(codec, "aptX-HD") != NULL))) &&
        eff_floor_mhz < 816) {
        eff_floor_mhz = 816;
    }

    int target_khz = eff_floor_mhz * 1000;
    int cur_max = read_int_file("/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq", 0);
    if (cur_max <= 0) cur_max = read_int_file("/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq", 0);
    if (cur_max > 0 && target_khz > cur_max) {
        /* Never raise scaling_max_freq directly due to TCS4838 UV; ask powertuner_daemon to lift safely. */
        static uint32_t s_last_pt_ping_s = 0;
        uint32_t now_s = bt_mono_sec();
        if (s_last_pt_ping_s == 0 || (now_s - s_last_pt_ping_s) >= 2u) {
            s_last_pt_ping_s = now_s;
            (void)bi_powertuner_send_cmd("check_screen");
        }
        target_khz = cur_max;
    }

    int cur_min = read_int_file("/sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq", 0);
    if (cur_min <= 0) cur_min = read_int_file("/sys/devices/system/cpu/cpu0/cpufreq/scaling_min_freq", 0);
    if (!g_cpu_floor_applied && cur_min > 0) {
        g_orig_min_freq = cur_min;
    }
    if (cur_min < target_khz || (g_cpu_floor_applied && cur_min != target_khz)) {
        if (write_cpu_min_freq(target_khz) == 0) {
            g_cpu_floor_applied = 1;
            dlog("Set scaling_min_freq to %d kHz for active HD BT stream", target_khz);
        }
    }
}

static int get_self_rss_kb(void) {
    FILE *f = fopen("/proc/self/status", "r");
    if (!f) return 0;
    char line[128];
    int rss = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "VmRSS:", 6) == 0) {
            sscanf(line + 6, "%d", &rss);
            break;
        }
    }
    fclose(f);
    return rss;
}

static int check_wifi_up(void) {
    FILE *f = fopen("/sys/class/net/wlan0/operstate", "r");
    if (!f) return 0;
    char buf[32] = "";
    if (fgets(buf, sizeof(buf), f)) {}
    fclose(f);
    return (strncmp(buf, "up", 2) == 0) ? 1 : 0;
}

static void lookup_bt_device_name(const char *mac, char *out_name, size_t cap) {
    out_name[0] = '\0';
    if (!mac || !mac[0]) return;
    /* Check BlueZ storage dirs (TinaLinux uses /etc/lib/bluetooth) — zero fork! */
    const char *roots[3] = { "/etc/lib/bluetooth", "/var/lib/bluetooth", "/etc/bluetooth/keys" };
    for (int r = 0; r < 3; r++) {
        DIR *d = opendir(roots[r]);
        if (!d) continue;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (de->d_name[0] == '.') continue;
            char info_path[320];
            snprintf(info_path, sizeof(info_path), "%s/%.32s/%.24s/info", roots[r], de->d_name, mac);
            FILE *f = fopen(info_path, "r");
            if (!f) continue;
            char line[192];
            while (fgets(line, sizeof(line), f)) {
                if (strncmp(line, "Alias=", 6) == 0 || strncmp(line, "Name=", 5) == 0) {
                    char *val = strchr(line, '=') + 1;
                    bt_trim_ws(val);
                    if (val[0]) {
                        snprintf(out_name, cap, "%s", val);
                        if (strncmp(line, "Alias=", 6) == 0) break;
                    }
                }
            }
            fclose(f);
            if (out_name[0]) {
                closedir(d);
                return;
            }
        }
        closedir(d);
    }
    /* Fallback: /usr/trimui/bluetooth_devices JSON array used by Trimui Stock OS */
    {
        FILE *jf = fopen("/usr/trimui/bluetooth_devices", "rb");
        if (jf) {
            char jbuf[4096];
            size_t n = fread(jbuf, 1, sizeof(jbuf) - 1, jf);
            fclose(jf);
            jbuf[n] = '\0';
            cJSON *arr = cJSON_Parse(jbuf);
            if (arr && cJSON_IsArray(arr)) {
                const cJSON *el = NULL;
                cJSON_ArrayForEach(el, arr) {
                    const cJSON *ja = cJSON_GetObjectItemCaseSensitive(el, "addr");
                    const cJSON *jn = cJSON_GetObjectItemCaseSensitive(el, "name");
                    if (cJSON_IsString(ja) && cJSON_IsString(jn) &&
                        ja->valuestring && jn->valuestring &&
                        strcasecmp(ja->valuestring, mac) == 0) {
                        snprintf(out_name, cap, "%s", jn->valuestring);
                        cJSON_Delete(arr);
                        return;
                    }
                }
            }
            if (arr) cJSON_Delete(arr);
        }
    }
    snprintf(out_name, cap, "%s", mac);
}

/* Bounded non-blocking shell command capture (max 2.5s) so a stalled bluealsa/dbus/btmgmt
 * call can NEVER wedge the 50ms hardware volume takeover loop! */
static int run_cmd_capture(const char *cmd, char *buf, size_t cap) {
    if (!cmd || !buf || cap == 0) return -1;
    buf[0] = '\0';
    int pfd[2];
    if (pipe(pfd) != 0) return -1;

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (pid == 0) {
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            if (dn > 2) close(dn);
        }
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[0]);
        close(pfd[1]);
        for (int fd = 3; fd < 256; fd++) close(fd);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }

    close(pfd[1]);
    int fl = fcntl(pfd[0], F_GETFL, 0);
    if (fl >= 0) fcntl(pfd[0], F_SETFL, fl | O_NONBLOCK);

    size_t used = 0;
    int status = 0;
    int reaped = 0;
    struct timespec start_ts;
    clock_gettime(CLOCK_MONOTONIC, &start_ts);

    while (!g_stop) {
        struct pollfd pf = { pfd[0], POLLIN, 0 };
        int pr = poll(&pf, 1, 50);
        if (pr > 0) {
            for (;;) {
                if (used + 1 < cap) {
                    ssize_t r = read(pfd[0], buf + used, cap - 1 - used);
                    if (r > 0) { used += (size_t)r; buf[used] = '\0'; continue; }
                } else {
                    char discard[256];
                    if (read(pfd[0], discard, sizeof(discard)) > 0) continue;
                }
                break;
            }
        }
        pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid) {
            reaped = 1;
            /* Final non-blocking drain after child exit */
            while (used + 1 < cap) {
                ssize_t r = read(pfd[0], buf + used, cap - 1 - used);
                if (r <= 0) break;
                used += (size_t)r;
                buf[used] = '\0';
            }
            break;
        }
        struct timespec now_ts;
        clock_gettime(CLOCK_MONOTONIC, &now_ts);
        long elapsed_ms = (now_ts.tv_sec - start_ts.tv_sec) * 1000L +
                          (now_ts.tv_nsec - start_ts.tv_nsec) / 1000000L;
        if (elapsed_ms >= 2500) break;
    }

    if (!reaped) {
        kill(pid, SIGKILL);
        (void)waitpid(pid, &status, 0);
    }
    close(pfd[0]);
    if (!reaped) return -1;
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -1;
}

static int is_valid_codec_token(const char *c) {
    if (!c || !c[0]) return 0;
    for (const char *p = c; *p; p++) {
        if (!isalnum((unsigned char)*p) && *p != '-' && *p != '_' && *p != '+') return 0;
    }
    return 1;
}

static int is_valid_dbus_path(const char *p) {
    if (!p || p[0] != '/') return 0;
    for (const char *s = p; *s; s++) {
        if (!isalnum((unsigned char)*s) && *s != '/' && *s != '_') return 0;
    }
    return 1;
}

static void ensure_hci0_bondable(void) {
    if (access("/sys/class/bluetooth/hci0", F_OK) != 0) return;
    if (access("/usr/bin/btmgmt", X_OK) != 0) return;
    char out[256];
    int rc = run_cmd_capture(
        "/usr/bin/btmgmt bondable on >/dev/null 2>&1 < /dev/null; "
        "/usr/bin/btmgmt connectable on >/dev/null 2>&1 < /dev/null; "
        "/usr/bin/btmgmt fast-conn off >/dev/null 2>&1 < /dev/null",
        out, sizeof(out));
    (void)rc;
    dlog("Enforced hci0 bondable + connectable (fast-conn off for standby)");
}

static int switch_pcm_codec(const char *pcm_path, const char *codec, const char *hex_cfg) {
    if (!is_valid_dbus_path(pcm_path) || !is_valid_codec_token(codec)) return -1;
    if (access(BTAUDIO_RT_CLI, X_OK) != 0) return -1;
    char cmd[448], out[256];
    if (hex_cfg && hex_cfg[0] && is_valid_codec_token(hex_cfg)) {
        snprintf(cmd, sizeof(cmd),
                 "LD_LIBRARY_PATH=/tmp/btaudio_rt/lib:/usr/lib:/usr/lib64 '%s' codec '%s' '%s' '%s' 2>&1",
                 BTAUDIO_RT_CLI, pcm_path, codec, hex_cfg);
    } else {
        snprintf(cmd, sizeof(cmd),
                 "LD_LIBRARY_PATH=/tmp/btaudio_rt/lib:/usr/lib:/usr/lib64 '%s' codec '%s' '%s' 2>&1",
                 BTAUDIO_RT_CLI, pcm_path, codec);
    }
    int rc = run_cmd_capture(cmd, out, sizeof(out));
    bt_trim_ws(out);
    if (rc == 0) {
        dlog("Switched codec on %s -> %s%s%s", pcm_path, codec,
             (hex_cfg && hex_cfg[0]) ? " cfg=" : "", (hex_cfg && hex_cfg[0]) ? hex_cfg : "");
        set_last_action("已切换编码: %s", codec);
        return 0;
    } else {
        dlog("Codec switch failed (%s -> %s): %s", pcm_path, codec, out);
        set_last_action("切换 %s 失败: %.48s", codec, out[0] ? out : "耳机拒绝");
        return -1;
    }
}

static int avail_has_codec(const BtSnapshot *st, const char *want) {
    for (int i = 0; i < st->avail_codec_count; i++) {
        if (strcasecmp(st->avail_codecs[i], want) == 0) return 1;
    }
    return 0;
}

static void query_bluealsa_cli(BtSnapshot *st) {
    if (!st->bluealsa_running || access(BTAUDIO_RT_CLI, X_OK) != 0) return;

    static int cached_ba_pid = -1;
    static char cached_ba_ver[48] = "";
    static char cached_ba_codecs[128] = "";

    char out[2048];
    /* 1. bluealsa-cli status -> cache per bluealsa_pid (static for process lifetime) */
    if (st->bluealsa_pid != cached_ba_pid || !cached_ba_ver[0]) {
        cached_ba_ver[0] = '\0';
        cached_ba_codecs[0] = '\0';
        if (run_cmd_capture("LD_LIBRARY_PATH=/tmp/btaudio_rt/lib:/usr/lib:/usr/lib64 "
                            BTAUDIO_RT_CLI " status 2>/dev/null", out, sizeof(out)) == 0) {
            char *line = out;
            while (line && *line) {
                char *nl = strchr(line, '\n');
                if (nl) *nl = '\0';
                bt_trim_ws(line);
                if (strncmp(line, "Version:", 8) == 0) {
                    char *v = line + 8; bt_trim_ws(v);
                    snprintf(cached_ba_ver, sizeof(cached_ba_ver), "%s", v);
                } else if (strncmp(line, "Codecs:", 7) == 0) {
                    char *v = line + 7; bt_trim_ws(v);
                    snprintf(cached_ba_codecs, sizeof(cached_ba_codecs), "%s", v);
                }
                line = nl ? (nl + 1) : NULL;
            }
            if (cached_ba_ver[0]) cached_ba_pid = st->bluealsa_pid;
        }
    }
    snprintf(st->bluealsa_version, sizeof(st->bluealsa_version), "%s", cached_ba_ver);
    snprintf(st->bluealsa_codecs, sizeof(st->bluealsa_codecs), "%s", cached_ba_codecs);

    /* 2. bluealsa-cli list-pcms -> find active a2dpsrc/pcm (honor g_preferred_mac when multi-headset) */
    g_conn_mac_count = 0;
    if (run_cmd_capture("LD_LIBRARY_PATH=/tmp/btaudio_rt/lib:/usr/lib:/usr/lib64 "
                        BTAUDIO_RT_CLI " list-pcms 2>/dev/null", out, sizeof(out)) == 0) {
        char first_pcm[160] = "";
        char pref_pcm[160] = "";
        char *line = out;
        while (line && *line) {
            char *nl = strchr(line, '\n');
            if (nl) *nl = '\0';
            bt_trim_ws(line);
            if (strstr(line, "/a2dpsrc/") != NULL && is_valid_dbus_path(line)) {
                char cmac[24];
                extract_mac_from_pcm(line, cmac, sizeof(cmac));
                if (is_valid_bt_mac(cmac) && g_conn_mac_count < BT_MAX_PAIRED) {
                    snprintf(g_conn_macs[g_conn_mac_count++], 24, "%.17s", cmac);
                }
                if (!first_pcm[0]) snprintf(first_pcm, sizeof(first_pcm), "%s", line);
                if (g_preferred_mac[0] && pcm_matches_mac(line, g_preferred_mac)) {
                    snprintf(pref_pcm, sizeof(pref_pcm), "%s", line);
                }
            }
            line = nl ? (nl + 1) : NULL;
        }
        if (pref_pcm[0]) {
            snprintf(st->pcm_path, sizeof(st->pcm_path), "%s", pref_pcm);
            st->connected = 1;
        } else if (first_pcm[0]) {
            snprintf(st->pcm_path, sizeof(st->pcm_path), "%s", first_pcm);
            st->connected = 1;
        }
    }

    if (!st->connected || !is_valid_dbus_path(st->pcm_path)) return;

    /* 3. bluealsa-cli info <pcm> */
    char cmd[320];
    snprintf(cmd, sizeof(cmd),
             "LD_LIBRARY_PATH=/tmp/btaudio_rt/lib:/usr/lib:/usr/lib64 "
             BTAUDIO_RT_CLI " info '%s' 2>/dev/null", st->pcm_path);
    if (run_cmd_capture(cmd, out, sizeof(out)) == 0) {
        char *line = out;
        while (line && *line) {
            char *nl = strchr(line, '\n');
            if (nl) *nl = '\0';
            bt_trim_ws(line);
            if (strncmp(line, "Device:", 7) == 0) {
                /* /org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF */
                const char *dp = strstr(line, "dev_");
                if (dp) {
                    dp += 4;
                    size_t j = 0;
                    for (size_t i = 0; dp[i] && j + 1 < sizeof(st->dev_mac); i++) {
                        char ch = dp[i];
                        if (ch == '_') ch = ':';
                        if (isxdigit((unsigned char)ch) || ch == ':') {
                            st->dev_mac[j++] = (char)toupper((unsigned char)ch);
                        } else break;
                    }
                    st->dev_mac[j] = '\0';
                }
            } else if (strncmp(line, "Running:", 8) == 0) {
                st->stream_running = (strstr(line + 8, "true") != NULL || strstr(line + 8, "yes") != NULL) ? 1 : 0;
            } else if (strncmp(line, "Format:", 7) == 0) {
                char *v = line + 7; bt_trim_ws(v);
                snprintf(st->format, sizeof(st->format), "%s", v);
            } else if (strncmp(line, "Channels:", 9) == 0) {
                st->channels = atoi(line + 9);
            } else if (strncmp(line, "Sampling:", 9) == 0) {
                st->sample_rate = atoi(line + 9);
            } else if (strncmp(line, "Available codecs:", 17) == 0) {
                char *v = line + 17; bt_trim_ws(v);
                char *savep = NULL;
                char *tok = strtok_r(v, " \t,", &savep);
                st->avail_codec_count = 0;
                while (tok && st->avail_codec_count < BT_MAX_AVAIL_CODECS) {
                    snprintf(st->avail_codecs[st->avail_codec_count],
                             sizeof(st->avail_codecs[0]), "%s", tok);
                    st->avail_codec_count++;
                    tok = strtok_r(NULL, " \t,", &savep);
                }
            } else if (strncmp(line, "Selected codec:", 15) == 0) {
                char *v = line + 15; bt_trim_ws(v);
                snprintf(st->active_codec, sizeof(st->active_codec), "%s", v);
            } else if (strncmp(line, "Delay:", 6) == 0) {
                double d = atof(line + 6);
                st->delay_tenth_ms = (int)(d * 10.0 + 0.5);
            } else if (strncmp(line, "SoftVolume:", 11) == 0) {
                st->soft_volume = (strstr(line + 11, "true") != NULL) ? 1 : 0;
            } else if (strncmp(line, "Volume:", 7) == 0) {
                int l = 0, r = 0;
                const char *lp = strstr(line, "L:");
                const char *rp = strstr(line, "R:");
                if (lp) l = atoi(lp + 2);
                if (rp) r = atoi(rp + 2);
                st->vol_l = l;
                st->vol_r = r;
            }
            line = nl ? (nl + 1) : NULL;
        }
    }

    if (st->dev_mac[0]) {
        lookup_bt_device_name(st->dev_mac, st->dev_name, sizeof(st->dev_name));
    }
}

static int apply_bt_volume_to_pcm(const char *pcm_path, const char *dev_mac, const char *dev_name,
                                  int sys_vol, int use_softvol, int force_fresh) {
    if (!is_valid_dbus_path(pcm_path)) return -1;
    if (sys_vol < 0) sys_vol = 0;
    if (sys_vol > 20) sys_vol = 20;
    int ba_vol = use_softvol ? k_bt_vol_map[sys_vol] : bt_vol_avrcp_map[sys_vol];
    /* Fast zero-fork in-process ALSA mixer write (<0.3ms, zero stutter even at 600 MHz) */
    if (alsa_mx_set_vol(dev_mac, dev_name, ba_vol, sys_vol == 0, force_fresh) == 0) {
        return 0;
    }
    /* Fallback to bluealsa-cli if ctl.bluealsa is unavailable or ambiguous across multiple headsets */
    if (access(BTAUDIO_RT_CLI, X_OK) != 0) return -1;
    char cmd[320], out[128];
    snprintf(cmd, sizeof(cmd),
             "LD_LIBRARY_PATH=/tmp/btaudio_rt/lib:/usr/lib:/usr/lib64 '%s' volume '%s' %d >/dev/null 2>&1",
             BTAUDIO_RT_CLI, pcm_path, ba_vol);
    int vrc = run_cmd_capture(cmd, out, sizeof(out));
    if (vrc != 0) return -1;
    snprintf(cmd, sizeof(cmd),
             "LD_LIBRARY_PATH=/tmp/btaudio_rt/lib:/usr/lib:/usr/lib64 '%s' mute '%s' %s >/dev/null 2>&1",
             BTAUDIO_RT_CLI, pcm_path, (sys_vol == 0) ? "on" : "off");
    (void)run_cmd_capture(cmd, out, sizeof(out));
    return 0;
}

static int bt_cli_get_vol(const char *pcm_path, uint64_t now_ms) {
    static uint64_t s_last_ms = 0;
    static char s_last_pcm[128] = "";
    if (!is_valid_dbus_path(pcm_path) || access(BTAUDIO_RT_CLI, X_OK) != 0) return -1;
    if (strcmp(s_last_pcm, pcm_path) == 0 && s_last_ms != 0 && now_ms - s_last_ms < 1500u) {
        return -1;
    }
    s_last_ms = now_ms;
    snprintf(s_last_pcm, sizeof(s_last_pcm), "%s", pcm_path);
    char cmd[320], out[128];
    snprintf(cmd, sizeof(cmd),
             "LD_LIBRARY_PATH=/tmp/btaudio_rt/lib:/usr/lib:/usr/lib64 '%s' volume '%s' 2>/dev/null",
             BTAUDIO_RT_CLI, pcm_path);
    if (run_cmd_capture(cmd, out, sizeof(out)) != 0) return -1;
    const char *p = strstr(out, "L:");
    if (p) p += 2;
    else p = out;
    while (*p && (*p < '0' || *p > '9')) p++;
    if (!*p) return -1;
    int v = atoi(p);
    return (v >= 0 && v <= 127) ? v : -1;
}

static uint64_t bt_mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void shmvar_write_vol(int vol) {
    if (g_keyshm_ok && g_fn_set_shm) (void)g_fn_set_shm(&g_keyshm, 0, vol);
}

/* The speaker plays whatever "digital volume" holds, and keymon rewrites it on every key press,
 * headset or not. Restoring only the shared value would leave the headset's level on the speaker.
 * fork/exec directly: this also runs while the daemon is stopping. */
static void card0_write_vol(int vol) {
    static const int k_raw[21] = {
        63, 36, 34, 32, 30, 28, 26, 24, 22, 20,
        19, 17, 15, 13, 11,  9,  7,  5,  3,  1, 0
    };
    char arg[16];
    snprintf(arg, sizeof(arg), "%d", k_raw[vol]);
    pid_t pid = fork();
    if (pid == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDOUT_FILENO);
            dup2(dn, STDERR_FILENO);
        }
        execlp("amixer", "amixer", "-D", "hw:audiocodec", "cset", "name=digital volume", arg, (char *)NULL);
        _exit(127);
    }
    if (pid > 0) {
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    }
}

/* The stock volume pop-up, so the number on screen follows changes no key press announced. */
static void osd_show_volume(int vol) {
    static const char path[] = "/tmp/trimui_osd/osd_toast_msg";
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f,
            "{\"type\":\"volume\",\"id\":\"com.trimui.osd.msg.volumeglobal\",\"duration\":1000,"
            "\"size\":0,\"x\":40,\"y\":80,\"w\":300,\"h\":80,\"message\":\"%d / 20\",\"font\":\"\","
            "\"bg\":\"\",\"icon\":\"\",\"fontsize\":24,\"fontcolor\":\"FFFFFFFF\"}\n",
            vol);
    fclose(f);
}

static void vol_save(int now) {
    if (!g_vol.dirty) {
        g_vol_save_at_ms = 0;
        return;
    }
    /* Holding a key changes the level many times a second: spare the SD card. */
    if (!now) {
        if (!g_vol_save_at_ms) g_vol_save_at_ms = bt_mono_ms() + 3000u;
        if (bt_mono_ms() < g_vol_save_at_ms) return;
    }
    if (bt_vol_save(g_vol_path, &g_vol.store) == 0) g_vol.dirty = 0;
    g_vol_save_at_ms = 0;
}

/* Put the volume from before Bluetooth back on the shared value and the built-in codec. */
static void vol_leave(int immediate) {
    int level = bt_vol_leave(&g_vol, immediate, bt_mono_ms());
    if (level < 0) return;
    card0_write_vol(level);
    shmvar_write_vol(level);
    dlog("Volume: Bluetooth no longer the output, restored %d/20", level);
    vol_save(1);
}

/* A headset is the output unless a USB DAC has it or the user chose the speaker. The route file
 * can lag a fresh connection by a moment, so "not yet bt" still counts as the headset. */
static int bt_is_output(void) {
    static BiFileCache cache;
    static BiAudioRouteState route;
    static int ok = 0;
    int rc = bi_audio_route_read(&route, &cache);
    if (rc == 0) ok = 1;
    else if (rc < 0) ok = 0;
    if (!ok) return 1;
    if (route.effective == BI_ROUTE_USB) return 0;
    return !(route.manual_override && route.manual_route == BI_ROUTE_BUILTIN);
}

/* Runs every 100-200 ms while linked: system volume -> headset, headset buttons -> system volume,
 * and hand the speaker/DAC its own volume back afterwards. force = the transport is new. */
static void sync_bt_volume_from_shmvar(const BtSnapshot *st, int force) {
    static uint64_t s_vol_retry_after_ms = 0;
    int v = -1;
    if (shmvar_read_vol(&v) != 0) return;

    int linked = st && st->connected && st->pcm_path[0] && st->dev_mac[0];
    if (!linked || !bt_is_output()) {
        s_vol_retry_after_ms = 0;
        vol_leave(linked);
        vol_save(0);
        return;
    }

    uint64_t now = bt_mono_ms();
    if (force) {
        s_vol_retry_after_ms = 0;
        bt_vol_rearm(&g_vol, now);
    }

    int enter = bt_vol_enter(&g_vol, st->dev_mac, v, now);
    if (enter >= 0) {
        v = enter;
        shmvar_write_vol(v);
        osd_show_volume(v);
        dlog("Volume: %s starts at %d/20", st->dev_mac, v);
    }

    int write = bt_vol_system(&g_vol, v);
    if (!write) {
        int cur_avrcp = alsa_mx_get_vol(st->dev_mac, st->dev_name);
        if (cur_avrcp < 0) {
            cur_avrcp = bt_cli_get_vol(st->pcm_path, now);
        }
        int level = -1;
        BtVolAction act = bt_vol_report(&g_vol, cur_avrcp, now, &level);
        if (act == BT_VOL_REASSERT) {
            write = 1;
        } else if (act == BT_VOL_ADOPT && level != v) {
            shmvar_write_vol(level);
            osd_show_volume(level);
            dlog("Volume: headset changed it to %d/20", level);
        }
    }
    if (write && now >= s_vol_retry_after_ms) {
        if (apply_bt_volume_to_pcm(st->pcm_path, st->dev_mac, st->dev_name, g_vol.sys, st->soft_volume, force) == 0) {
            int sent = st->soft_volume ? k_bt_vol_map[g_vol.sys] : bt_vol_avrcp_map[g_vol.sys];
            bt_vol_wrote(&g_vol, sent, now);
            s_vol_retry_after_ms = 0;
        } else {
            g_vol.written = -1;
            s_vol_retry_after_ms = now + 500u;
            dlog("Volume: write failed for %s (sys=%d/20), will retry", st->dev_mac, g_vol.sys);
        }
    }
    vol_save(0);
}

/* Explicitly align BlueALSA PCM SoftVolume with g_cfg.a2dp_volume (overrides any stale value
 * restored from /var/lib/bluealsa storage across reconnects or mode toggles). */
static void enforce_soft_volume_policy(BtSnapshot *st) {
    if (!st || !st->connected || !is_valid_dbus_path(st->pcm_path)) return;
    int want_soft = g_cfg.a2dp_volume ? 0 : 1;
    if (st->soft_volume == want_soft) return;
    if (access(BTAUDIO_RT_CLI, X_OK) != 0) return;
    char scmd[320], sout[128];
    snprintf(scmd, sizeof(scmd),
             "LD_LIBRARY_PATH=/tmp/btaudio_rt/lib:/usr/lib:/usr/lib64 '%s' soft-volume '%s' %s >/dev/null 2>&1",
             BTAUDIO_RT_CLI, st->pcm_path, want_soft ? "on" : "off");
    if (run_cmd_capture(scmd, sout, sizeof(sout)) == 0) {
        st->soft_volume = want_soft;
        alsa_mx_close_handle();
        dlog("Enforced SoftVolume=%s on %s", want_soft ? "on" : "off", st->pcm_path);
    }
}

/* Push headset's own internal hardware amp to 100% via TRUE AVRCP 1.6 SetAbsoluteVolume
 * (org.bluez.MediaTransport1.Volume = 127) asynchronously.
 * ONLY safe when BlueALSA SoftVolume is active (attenuated to user's shmvar vol)! */
static void boost_avrcp_hw_volume_async(const char *mac, int initial_delay_ms) {
    if (!mac || strlen(mac) != 17) return;
    if (access("/usr/bin/dbus-send", X_OK) != 0) return;
    if (initial_delay_ms < 0) initial_delay_ms = 0;
    char dev_prefix[128];
    snprintf(dev_prefix, sizeof(dev_prefix), "/org/bluez/hci0/dev_%c%c_%c%c_%c%c_%c%c_%c%c_%c%c/",
             mac[0], mac[1], mac[3], mac[4], mac[6], mac[7],
             mac[9], mac[10], mac[12], mac[13], mac[15], mac[16]);
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        pid_t p2 = fork();
        if (p2 != 0) _exit(0);
        (void)setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDOUT_FILENO);
            dup2(dn, STDERR_FILENO);
            if (dn > 2) close(dn);
        }
        for (int fd = 3; fd < 256; fd++) close(fd);

        /* Wait briefly for AVRCP + MediaTransport1 (/fdN or /sepN/fdN) to register */
        char trp_path[160] = "";
        for (int attempt = 0; attempt < 4 && !trp_path[0]; attempt++) {
            int ms = (attempt == 0) ? initial_delay_ms : 500;
            if (ms > 0) {
                struct timespec wt = { ms / 1000, (long)(ms % 1000) * 1000000L };
                nanosleep(&wt, NULL);
            }
            FILE *p = popen("/usr/bin/dbus-send --system --dest=org.bluez --print-reply / "
                            "org.freedesktop.DBus.ObjectManager.GetManagedObjects 2>/dev/null", "r");
            if (!p) break;
            char line[512];
            while (fgets(line, sizeof(line), p)) {
                char *hit = strstr(line, dev_prefix);
                if (hit && strstr(hit, "/fd") != NULL) {
                    size_t j = 0;
                    while (hit[j] && hit[j] != '"' && hit[j] != '\'' && hit[j] != '\n' &&
                           hit[j] != ' ' && j + 1 < sizeof(trp_path)) {
                        trp_path[j] = hit[j];
                        j++;
                    }
                    trp_path[j] = '\0';
                    break;
                }
            }
            pclose(p);
        }

        if (trp_path[0]) {
            /* Send 126 then 127 so BlueZ set_volume()'s (prev == arg) dedup NEVER skips sending
             * AVRCP_SET_ABSOLUTE_VOLUME (0x50) to WF-1000XM4 on manual re-trigger! */
            const char *vals[2] = { "variant:uint16:126", "variant:uint16:127" };
            for (int k = 0; k < 2; k++) {
                pid_t c = fork();
                if (c == 0) {
                    execl("/usr/bin/dbus-send", "dbus-send", "--system", "--dest=org.bluez",
                          "--print-reply", trp_path, "org.freedesktop.DBus.Properties.Set",
                          "string:org.bluez.MediaTransport1", "string:Volume", vals[k], (char *)NULL);
                    _exit(127);
                } else if (c > 0) {
                    (void)waitpid(c, NULL, 0);
                }
                if (k == 0) {
                    struct timespec g = { 0, 90000000L };
                    nanosleep(&g, NULL);
                }
            }
        }
        _exit(0);
    }
    (void)waitpid(pid, NULL, 0);
}

static uint32_t g_pcm_policy_gen = 0;
static int      g_pcm_policy_resync = 0;
static int      g_pcm_policy_boosted = 0;

typedef struct {
    uint32_t   gen;
    BtSnapshot snap;
    BtSettings cfg;
} PcmPolicyJob;

static int enforce_soft_volume_policy_bg(BtSnapshot *st, int want_soft) {
    if (!st || !st->connected || !is_valid_dbus_path(st->pcm_path)) return 0;
    if (st->soft_volume == want_soft) return 0;
    if (access(BTAUDIO_RT_CLI, X_OK) != 0) return 0;
    char scmd[320], sout[128];
    snprintf(scmd, sizeof(scmd),
             "LD_LIBRARY_PATH=/tmp/btaudio_rt/lib:/usr/lib:/usr/lib64 '%s' soft-volume '%s' %s >/dev/null 2>&1",
             BTAUDIO_RT_CLI, st->pcm_path, want_soft ? "on" : "off");
    if (run_cmd_capture(scmd, sout, sizeof(sout)) == 0) {
        st->soft_volume = want_soft;
        dlog("Enforced SoftVolume=%s on %s", want_soft ? "on" : "off", st->pcm_path);
        return 1;
    }
    return 0;
}

static void *pcm_policy_worker(void *arg) {
    PcmPolicyJob *job = (PcmPolicyJob *)arg;
    BtSnapshot *st = &job->snap;
    const BtSettings *cfg = &job->cfg;
    uint32_t gen = job->gen;
    int want_soft = cfg->a2dp_volume ? 0 : 1;

    /* Wait briefly for BlueZ AVDTP CONFIGURED -> OPEN handshake to settle before
     * applying codec switch or publishing /tmp/btdev_addr to MainUI. */
    struct timespec settle = { 0, 450000000L };
    nanosleep(&settle, NULL);
    if (g_stop || __atomic_load_n(&g_pcm_policy_gen, __ATOMIC_ACQUIRE) != gen) {
        free(job);
        return NULL;
    }

    /* Enforce BlueALSA SoftVolume on/off to match cfg->a2dp_volume (overrides /var/lib/bluealsa) */
    (void)enforce_soft_volume_policy_bg(st, want_soft);
    if (g_stop || __atomic_load_n(&g_pcm_policy_gen, __ATOMIC_ACQUIRE) != gen) {
        free(job);
        return NULL;
    }

    const char *want = NULL;
    if (cfg->codec_policy == POLICY_PREFER_LDAC) {
        if (avail_has_codec(st, "LDAC")) want = "LDAC";
    } else if (cfg->codec_policy == POLICY_AUTO_HD) {
        const char *order[] = { "LDAC", "aptX-HD", "aptX", "AAC", NULL };
        for (int i = 0; order[i]; i++) {
            if (avail_has_codec(st, order[i])) { want = order[i]; break; }
        }
    } else if (cfg->codec_policy == POLICY_PREFER_APTX_HD) {
        if (avail_has_codec(st, "aptX-HD")) want = "aptX-HD";
    } else if (cfg->codec_policy == POLICY_PREFER_APTX) {
        if (avail_has_codec(st, "aptX")) want = "aptX";
    } else if (cfg->codec_policy == POLICY_PREFER_AAC) {
        if (avail_has_codec(st, "AAC")) want = "AAC";
    }

    int switched = 0;
    if (want && strcasecmp(st->active_codec, want) != 0) {
        const char *cfg_hex = (strcasecmp(want, "LDAC") == 0) ? bt_ldac_rate_hex(cfg->ldac_rate) : NULL;
        dlog("Auto-selecting preferred codec %s (was %s)", want, st->active_codec);
        if (switch_pcm_codec(st->pcm_path, want, cfg_hex) == 0) {
            snprintf(st->active_codec, sizeof(st->active_codec), "%s", want);
            switched = 1;
        }
    }

    if (g_stop || __atomic_load_n(&g_pcm_policy_gen, __ATOMIC_ACQUIRE) != gen) {
        free(job);
        return NULL;
    }

    /* If active codec is LDAC, enforce configured LDAC sample rate (e.g. 96 kHz for SonataBrick oversampling) */
    if (strcasecmp(st->active_codec, "LDAC") == 0) {
        int want_hz = bt_ldac_rate_hz(cfg->ldac_rate);
        const char *cfg_hex = bt_ldac_rate_hex(cfg->ldac_rate);
        if (want_hz > 0 && cfg_hex && st->sample_rate != want_hz) {
            dlog("Upgrading LDAC sample rate %d Hz -> %d Hz (%s)", st->sample_rate, want_hz, cfg_hex);
            if (switch_pcm_codec(st->pcm_path, "LDAC", cfg_hex) == 0) {
                set_last_action("LDAC 已设为 %s / 24-bit",
                                bt_ldac_rate_short(cfg->ldac_rate));
                switched = 1;
            }
        }
    }

    if (switched) {
        struct timespec ts = { 0, 250000000L };
        nanosleep(&ts, NULL);
        if (g_stop || __atomic_load_n(&g_pcm_policy_gen, __ATOMIC_ACQUIRE) != gen) {
            free(job);
            return NULL;
        }
        (void)enforce_soft_volume_policy_bg(st, want_soft);
    }

    if (g_stop || __atomic_load_n(&g_pcm_policy_gen, __ATOMIC_ACQUIRE) != gen) {
        free(job);
        return NULL;
    }

    /* When libshmvar takeover is active, keep /tmp/bt_alsa_volume_dev REMOVED so keymon stops
     * forking 'amixer -D bluealsa' (which caused CPU stutter at 600 MHz & fought our volume curve). */
    if (g_keyshm_ok) {
        unlink("/tmp/bt_alsa_volume_dev");
    } else if (st->dev_name[0]) {
        char vbuf[128];
        int vn = snprintf(vbuf, sizeof(vbuf), "%s A2DP\n", st->dev_name);
        if (vn > 0) (void)bt_write_file_atomic("/tmp/bt_alsa_volume_dev", vbuf, (size_t)vn);
    }
    if (st->dev_mac[0]) {
        char mbuf[32];
        int mn = snprintf(mbuf, sizeof(mbuf), "%s\n", st->dev_mac);
        if (mn > 0) (void)bt_write_file_atomic("/tmp/btdev_addr", mbuf, (size_t)mn);
    }

    int boosted = 0;
    if (!cfg->a2dp_volume && st->soft_volume && st->dev_mac[0]) {
        boost_avrcp_hw_volume_async(st->dev_mac, 700);
        boosted = 1;
        dlog("Sent AVRCP SetAbsoluteVolume(127) ceiling boost to %s (SoftVolume active)", st->dev_mac);
    }

    if (__atomic_load_n(&g_pcm_policy_gen, __ATOMIC_ACQUIRE) == gen) {
        if (boosted) __atomic_store_n(&g_pcm_policy_boosted, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_pcm_policy_resync, 1, __ATOMIC_RELEASE);
    }
    free(job);
    return NULL;
}

static void maybe_apply_policy_on_new_pcm(BtSnapshot *st) {
    if (!st->connected || !st->pcm_path[0]) {
        if (g_last_auto_pcm[0] || access("/tmp/btdev_addr", F_OK) == 0) {
            /* Remove stale /tmp/btdev_addr on disconnect so MainUI never crash-loops on PCM not found! */
            unlink("/tmp/btdev_addr");
            unlink("/tmp/bt_alsa_volume_dev");
        }
        __atomic_add_fetch(&g_pcm_policy_gen, 1u, __ATOMIC_ACQ_REL);
        __atomic_store_n(&g_pcm_policy_resync, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_pcm_policy_boosted, 0, __ATOMIC_RELEASE);
        alsa_mx_close_handle();
        g_last_auto_pcm[0] = '\0';
        g_post_boost_resync_ticks = 0;
        return;
    }

    if (strcmp(g_last_auto_pcm, st->pcm_path) == 0) {
        if (__atomic_exchange_n(&g_pcm_policy_resync, 0, __ATOMIC_ACQ_REL)) {
            int boosted = __atomic_exchange_n(&g_pcm_policy_boosted, 0, __ATOMIC_ACQ_REL);
            alsa_mx_close_handle();
            query_bluealsa_cli(st);
            sync_bt_volume_from_shmvar(st, 1);
            if (boosted) g_post_boost_resync_ticks = 2;
        }
        return;
    }

    snprintf(g_last_auto_pcm, sizeof(g_last_auto_pcm), "%s", st->pcm_path);
    alsa_mx_close_handle();

    dlog("Detected BT headset: %s (%s), codec=%s, rate=%dHz",
         st->dev_name, st->dev_mac, st->active_codec, st->sample_rate);

    sync_bt_volume_from_shmvar(st, 1);

    uint32_t gen = __atomic_add_fetch(&g_pcm_policy_gen, 1u, __ATOMIC_ACQ_REL);
    __atomic_store_n(&g_pcm_policy_resync, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pcm_policy_boosted, 0, __ATOMIC_RELEASE);

    PcmPolicyJob *job = (PcmPolicyJob *)calloc(1, sizeof(*job));
    if (!job) return;
    job->gen = gen;
    job->snap = *st;
    job->cfg = g_cfg;

    pthread_t thr;
    pthread_attr_t ta;
    pthread_attr_init(&ta);
    pthread_attr_setdetachstate(&ta, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&thr, &ta, pcm_policy_worker, job) != 0) {
        pthread_attr_destroy(&ta);
        free(job);
        dlog("WARN: failed to start pcm_policy_worker thread");
        return;
    }
    pthread_attr_destroy(&ta);
}

static void spawn_daemon_sh_bg(const char *arg) {
    char sh_path[320];
    snprintf(sh_path, sizeof(sh_path), "%s/scripts/daemon.sh", g_appdir);
    if (access(sh_path, R_OK) != 0) return;
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        pid_t p2 = fork();
        if (p2 != 0) _exit(0);
        (void)setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDOUT_FILENO);
            dup2(dn, STDERR_FILENO);
            if (dn > 2) close(dn);
        }
        for (int fd = 3; fd < 256; fd++) close(fd);
        execl("/bin/sh", "sh", sh_path, arg, (char *)NULL);
        _exit(127);
    }
    (void)waitpid(pid, NULL, 0);
}

/* Self-heal BlueZ 5.54's leaked TRANSPORT_STATE_REQUESTING bug:
 * If MediaTransport1.Acquire() ever times out, BlueZ permanently keeps bluealsa as the transport
 * owner and rejects every subsequent Acquire() with org.bluez.Error.NotAuthorized, causing Stock
 * MainUI to crash-loop on Mix_OpenAudio("bluealsa"). Restarting bluealsa drops its D-Bus owner
 * immediately, clearing the wedged transport and cleanly reconnecting the headset. */
static void check_and_heal_acquire_wedge(const BtSnapshot *st) {
    static long   balog_off = -1;
    static time_t last_heal_ts = 0;

    struct stat sb;
    if (stat(BTAUDIO_BLUEALSA_LOG, &sb) != 0) {
        balog_off = 0;
        return;
    }
    if (balog_off < 0) {
        balog_off = (long)sb.st_size;
        return;
    }
    if ((long)sb.st_size < balog_off) {
        balog_off = 0; /* Log rotated or cleared */
    }
    if ((long)sb.st_size == balog_off) return;

    FILE *f = fopen(BTAUDIO_BLUEALSA_LOG, "rb");
    if (!f) return;
    if (fseek(f, balog_off, SEEK_SET) != 0) {
        fclose(f);
        balog_off = (long)sb.st_size;
        return;
    }
    char chunk[4096];
    size_t n = fread(chunk, 1, sizeof(chunk) - 1, f);
    balog_off = ftell(f);
    if (balog_off < 0) balog_off = (long)sb.st_size;
    fclose(f);
    chunk[n] = '\0';

    if (n > 0 && st && st->connected && !st->stream_running &&
        strstr(chunk, "Operation Not Authorized") != NULL) {
        time_t now = time(NULL);
        if (now - last_heal_ts >= 20) {
            last_heal_ts = now;
            dlog("Detected wedged BlueZ transport (NotAuthorized); auto-healing bluealsa + reconnect");
            set_last_action("检测到蓝牙通道卡死，自动恢复中...");
            spawn_daemon_sh_bg("restart_bluealsa");
        }
    }
}

/* ==================== Standby-Safe On-Demand A2DP Connect Worker ==================== */
static int run_argv_capture_timeout(const char *prog, char *const argv[], char *buf, size_t cap,
                                    int timeout_ms, uint32_t watch_gen) {
    if (buf && cap > 0) buf[0] = '\0';
    if (!prog || !argv || !argv[0]) return -1;
    int pfd[2];
    if (pipe(pfd) != 0) return -1;

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (pid == 0) {
        (void)setpgid(0, 0);
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            if (dn > 2) close(dn);
        }
        dup2(pfd[1], STDOUT_FILENO);
        dup2(pfd[1], STDERR_FILENO);
        close(pfd[0]);
        close(pfd[1]);
        for (int fd = 3; fd < 256; fd++) close(fd);
        execv(prog, argv);
        _exit(127);
    }

    close(pfd[1]);
    int fl = fcntl(pfd[0], F_GETFL, 0);
    if (fl >= 0) fcntl(pfd[0], F_SETFL, fl | O_NONBLOCK);

    size_t used = 0;
    int status = 0;
    int reaped = 0;
    struct timespec start_ts;
    clock_gettime(CLOCK_MONOTONIC, &start_ts);

    while (!g_stop) {
        if (watch_gen != 0 && __atomic_load_n(&g_bt_op_gen, __ATOMIC_ACQUIRE) != watch_gen) {
            break;
        }
        struct pollfd pf = { pfd[0], POLLIN, 0 };
        int pr = poll(&pf, 1, 40);
        if (pr > 0) {
            for (;;) {
                if (buf && used + 1 < cap) {
                    ssize_t r = read(pfd[0], buf + used, cap - 1 - used);
                    if (r > 0) { used += (size_t)r; buf[used] = '\0'; continue; }
                } else {
                    char discard[256];
                    if (read(pfd[0], discard, sizeof(discard)) > 0) continue;
                }
                break;
            }
        }
        pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid) {
            reaped = 1;
            while (buf && used + 1 < cap) {
                ssize_t r = read(pfd[0], buf + used, cap - 1 - used);
                if (r <= 0) break;
                used += (size_t)r;
                buf[used] = '\0';
            }
            break;
        }
        struct timespec now_ts;
        clock_gettime(CLOCK_MONOTONIC, &now_ts);
        long elapsed_ms = (now_ts.tv_sec - start_ts.tv_sec) * 1000L +
                          (now_ts.tv_nsec - start_ts.tv_nsec) / 1000000L;
        if (elapsed_ms >= timeout_ms) break;
    }

    if (!reaped) {
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
        (void)waitpid(pid, &status, 0);
        close(pfd[0]);
        return -2;
    }
    close(pfd[0]);
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -1;
}

static int op_should_abort(uint32_t my_gen) {
    if (g_stop) return 1;
    if (my_gen != 0 && __atomic_load_n(&g_bt_op_gen, __ATOMIC_ACQUIRE) != my_gen) return 1;
    return 0;
}

static void sleep_interruptible_ms(int ms, uint32_t my_gen) {
    int rem = ms;
    while (rem > 0 && !op_should_abort(my_gen)) {
        int step = (rem > 100) ? 100 : rem;
        struct timespec ts = { 0, (long)step * 1000000L };
        nanosleep(&ts, NULL);
        rem -= step;
    }
}

static void bt_ensure_discovery_stopped(uint32_t my_gen) {
    if (access("/usr/bin/dbus-send", X_OK) != 0) return;
    char out[256];
    char *av[] = {
        "dbus-send", "--system", "--print-reply", "--reply-timeout=1500",
        "--dest=org.bluez", "/org/bluez/hci0", "org.bluez.Adapter1.StopDiscovery", NULL
    };
    if (run_argv_capture_timeout("/usr/bin/dbus-send", av, out, sizeof(out), 1800, my_gen) == 0) {
        sleep_interruptible_ms(250, my_gen);
    }
}

static void bt_trust_mac_best_effort(const char *mac, uint32_t my_gen) {
    if (!is_valid_bt_mac(mac) || access("/usr/bin/bluetoothctl", X_OK) != 0) return;
    char out[256];
    char *av[] = { "bluetoothctl", "trust", (char *)mac, NULL };
    (void)run_argv_capture_timeout("/usr/bin/bluetoothctl", av, out, sizeof(out), 1500, my_gen);
}

static int bt_disconnect_sync(const char *mac, uint32_t my_gen) {
    if (!is_valid_bt_mac(mac)) return -1;
    char dev_path[64], out[512];
    int rc = -1;
    if (bt_mac_to_dbus_path(mac, dev_path, sizeof(dev_path)) == 0 &&
        access("/usr/bin/dbus-send", X_OK) == 0) {
        char *av[] = {
            "dbus-send", "--system", "--print-reply", "--reply-timeout=3500",
            "--dest=org.bluez", dev_path, "org.bluez.Device1.Disconnect", NULL
        };
        rc = run_argv_capture_timeout("/usr/bin/dbus-send", av, out, sizeof(out), 4000, my_gen);
    }
    if (rc != 0 && !op_should_abort(my_gen) && access("/usr/bin/bluetoothctl", X_OK) == 0) {
        char *av[] = { "bluetoothctl", "disconnect", (char *)mac, NULL };
        rc = run_argv_capture_timeout("/usr/bin/bluetoothctl", av, out, sizeof(out), 4000, my_gen);
    }
    return rc;
}

static int bt_connect_a2dp_sync(const char *mac, const char *label, int max_attempts,
                                int quiet_boot, int fast_switch, uint32_t my_gen,
                                char *err_summary, size_t err_cap) {
    if (err_summary && err_cap > 0) err_summary[0] = '\0';
    char dev_path[64];
    if (bt_mac_to_dbus_path(mac, dev_path, sizeof(dev_path)) != 0) {
        snprintf(err_summary, err_cap, "无效蓝牙地址");
        return -1;
    }
    if (max_attempts < 1) max_attempts = 1;
    if (max_attempts > 3) max_attempts = 3;

    if (!fast_switch) {
        ensure_hci0_bondable();
        bt_ensure_discovery_stopped(my_gen);
        bt_trust_mac_best_effort(mac, my_gen);
    }

    int use_dbus = (access("/usr/bin/dbus-send", X_OK) == 0);
    for (int attempt = 1; attempt <= max_attempts; attempt++) {
        if (op_should_abort(my_gen)) {
            snprintf(err_summary, err_cap, "已取消");
            return -2;
        }
        if (quiet_boot) {
            set_last_action("正在自动回连 %.40s...", label);
        } else {
            set_last_action("正在连接 %.36s (%d/%d)...", label, attempt, max_attempts);
        }
        __atomic_store_n(&g_force_snap, 1, __ATOMIC_RELEASE);

        char out[512];
        int rc = -1;
        int retryable = 1, already_conn = 0, fallback_generic = 1;
        const char *reason = "耳机暂未响应";

        if (use_dbus) {
            char *av_prof[] = {
                "dbus-send", "--system", "--print-reply", "--reply-timeout=8000",
                "--dest=org.bluez", dev_path, "org.bluez.Device1.ConnectProfile",
                "string:" BTAUDIO_A2DP_SINK_UUID, NULL
            };
            rc = run_argv_capture_timeout("/usr/bin/dbus-send", av_prof, out, sizeof(out), 9000, my_gen);
            if (rc == 0) {
                dlog("ConnectProfile(A2DP) succeeded for %s on attempt %d/%d", mac, attempt, max_attempts);
                return 0;
            }
            reason = bt_classify_dbus_error(out, &retryable, &already_conn, &fallback_generic);
            if (already_conn) {
                dlog("Device %s reports AlreadyConnected", mac);
                return 0;
            }
            if (fallback_generic && (!retryable || attempt == max_attempts) && !op_should_abort(my_gen)) {
                char out2[512];
                char *av_conn[] = {
                    "dbus-send", "--system", "--print-reply", "--reply-timeout=8000",
                    "--dest=org.bluez", dev_path, "org.bluez.Device1.Connect", NULL
                };
                int rc2 = run_argv_capture_timeout("/usr/bin/dbus-send", av_conn, out2, sizeof(out2), 9000, my_gen);
                if (rc2 == 0) {
                    dlog("Generic Device1.Connect succeeded for %s on attempt %d/%d", mac, attempt, max_attempts);
                    return 0;
                }
                reason = bt_classify_dbus_error(out2, &retryable, &already_conn, &fallback_generic);
                if (already_conn) return 0;
                if (out2[0]) snprintf(out, sizeof(out), "%s", out2);
            }
        } else {
            char *av_btctl[] = { "bluetoothctl", "connect", (char *)mac, NULL };
            rc = run_argv_capture_timeout("/usr/bin/bluetoothctl", av_btctl, out, sizeof(out), 9000, my_gen);
            if (rc == 0 && strstr(out, "Connection successful")) {
                return 0;
            }
            reason = bt_classify_dbus_error(out, &retryable, &already_conn, &fallback_generic);
            if (already_conn) return 0;
        }

        bt_trim_ws(out);
        for (char *p = out; *p; p++) {
            if (*p == '\n' || *p == '\r' || *p == '\t') *p = ' ';
        }
        dlog("Connect attempt %d/%d failed for %s: [%s] %.160s",
             attempt, max_attempts, mac, reason, out[0] ? out : "(timeout/empty)");
        snprintf(err_summary, err_cap, "%s", reason);

        if (!retryable || op_should_abort(my_gen)) break;
        if (attempt < max_attempts) {
            int backoff_ms = (attempt == 1) ? 600 : 1200;
            sleep_interruptible_ms(backoff_ms, my_gen);
        }
    }
    return -1;
}

typedef enum {
    BT_OP_CONNECT = 0,
    BT_OP_SWITCH,
    BT_OP_DISCONNECT
} BtOpKind;

typedef struct {
    BtOpKind kind;
    char     mac[24];
    char     disc_mac[24];
    char     label[64];
    int      max_attempts;
    int      quiet_boot;
    uint32_t gen;
} BtOpJob;

static int query_bt_battery_pct(const char *mac) {
    if (!is_valid_bt_mac(mac)) return -1;
    char dev_path[64], out[256];
    if (bt_mac_to_dbus_path(mac, dev_path, sizeof(dev_path)) == 0 &&
        access("/usr/bin/dbus-send", X_OK) == 0) {
        char *av[] = {
            "dbus-send", "--system", "--print-reply", "--reply-timeout=1500",
            "--dest=org.bluez", dev_path, "org.freedesktop.DBus.Properties.Get",
            "string:org.bluez.Battery1", "string:Percentage", NULL
        };
        if (run_argv_capture_timeout("/usr/bin/dbus-send", av, out, sizeof(out), 2000, 0) == 0) {
            const char *bp = strstr(out, "byte ");
            if (bp) {
                int v = atoi(bp + 5);
                if (v >= 0 && v <= 100) return v;
            }
        }
    }
    if (g_cfg.hfp_battery && access("/usr/bin/dbus-send", X_OK) == 0) {
        char umac[24];
        for (int i = 0; i < 17; i++) {
            umac[i] = (mac[i] == ':') ? '_' : (char)toupper((unsigned char)mac[i]);
        }
        umac[17] = '\0';
        char ba_path[96];
        snprintf(ba_path, sizeof(ba_path), "/org/bluealsa/hci0/dev_%s/rfcomm", umac);
        char *av[] = {
            "dbus-send", "--system", "--print-reply", "--reply-timeout=1500",
            "--dest=org.bluealsa", ba_path, "org.freedesktop.DBus.Properties.Get",
            "string:org.bluealsa.RFCOMM1", "string:Battery", NULL
        };
        if (run_argv_capture_timeout("/usr/bin/dbus-send", av, out, sizeof(out), 2000, 0) == 0) {
            const char *bp = strstr(out, "byte ");
            if (bp) {
                int v = atoi(bp + 5);
                if (v >= 0 && v <= 100) return v;
            }
        }
    }
    if (g_cfg.hfp_battery && access(BTAUDIO_RT_CLI, X_OK) == 0) {
        char *av[] = { BTAUDIO_RT_CLI, "list-devices", NULL };
        /* Best-effort fallback if BlueALSA CLI is ever present */
        if (run_argv_capture_timeout(BTAUDIO_RT_CLI, av, out, sizeof(out), 1500, 0) == 0 && out[0]) {
            const char *pos = strstr(out, "Battery:");
            if (pos) {
                int v = atoi(pos + 8);
                if (v >= 0 && v <= 100) return v;
            }
        }
    }
    return -1;
}

static void *hfp_connect_worker(void *arg) {
    char *mac = (char *)arg;
    char dev_path[64], out[256];
    char umac[24];
    for (int i = 0; i < 17; i++) {
        umac[i] = (mac[i] == ':') ? '_' : (char)toupper((unsigned char)mac[i]);
    }
    umac[17] = '\0';
    char ba_path[96];
    snprintf(ba_path, sizeof(ba_path), "/org/bluealsa/hci0/dev_%s/rfcomm", umac);

    if (access("/usr/bin/dbus-send", X_OK) == 0 && bt_mac_to_dbus_path(mac, dev_path, sizeof(dev_path)) == 0) {
        char *av_chk[] = {
            "dbus-send", "--system", "--print-reply", "--reply-timeout=1500",
            "--dest=org.bluealsa", ba_path, "org.freedesktop.DBus.Properties.Get",
            "string:org.bluealsa.RFCOMM1", "string:Battery", NULL
        };
        if (run_argv_capture_timeout("/usr/bin/dbus-send", av_chk, out, sizeof(out), 2000, 0) != 0) {
            char *av_hfp[] = {
                "dbus-send", "--system", "--print-reply", "--reply-timeout=3000",
                "--dest=org.bluez", dev_path, "org.bluez.Device1.ConnectProfile",
                "string:" BTAUDIO_HFP_HF_UUID, NULL
            };
            int rc = run_argv_capture_timeout("/usr/bin/dbus-send", av_hfp, out, sizeof(out), 3500, 0);
            dlog("BT-P3.5: HFP battery ConnectProfile(%s) rc=%d", mac, rc);
            if (rc == 0) {
                usleep(1200000);
            }
        }
        g_bt_bat_last_s = 0;
        __atomic_store_n(&g_force_sync, 1, __ATOMIC_RELEASE);
    }
    free(mac);
    __atomic_store_n(&g_hfp_op_active, 0, __ATOMIC_RELEASE);
    return NULL;
}

static void launch_hfp_connect_once(const char *mac) {
    if (!is_valid_bt_mac(mac)) return;
    if (__atomic_exchange_n(&g_hfp_op_active, 1, __ATOMIC_ACQ_REL)) return;
    snprintf(g_hfp_tried_mac, sizeof(g_hfp_tried_mac), "%.17s", mac);
    char *copy = strdup(mac);
    if (!copy) {
        __atomic_store_n(&g_hfp_op_active, 0, __ATOMIC_RELEASE);
        return;
    }
    pthread_t thr;
    if (pthread_create(&thr, NULL, hfp_connect_worker, copy) == 0) {
        pthread_detach(thr);
    } else {
        free(copy);
        __atomic_store_n(&g_hfp_op_active, 0, __ATOMIC_RELEASE);
    }
}

static void *bt_op_worker(void *arg) {
    BtOpJob *job = (BtOpJob *)arg;
    char err_msg[64] = "";

    if (job->kind == BT_OP_DISCONNECT) {
        if (!op_should_abort(job->gen)) {
            int rc = bt_disconnect_sync(job->mac, job->gen);
            if (!op_should_abort(job->gen)) {
                set_last_action(rc == 0 ? "已断开蓝牙" : "断开蓝牙失败");
            }
        }
    } else {
        if (job->kind == BT_OP_SWITCH && is_valid_bt_mac(job->disc_mac) &&
            strcasecmp(job->disc_mac, job->mac) != 0 && !op_should_abort(job->gen)) {
            set_last_action("正在切至 %.40s...", job->label);
            __atomic_store_n(&g_force_snap, 1, __ATOMIC_RELEASE);
            (void)bt_disconnect_sync(job->disc_mac, job->gen);
            for (int w = 0; w < 10 && !op_should_abort(job->gen); w++) {
                if (!hci0_has_acl_link()) break;
                sleep_interruptible_ms(50, job->gen);
            }
        }
        int rc = bt_connect_a2dp_sync(job->mac, job->label, job->max_attempts,
                                      job->quiet_boot, job->kind == BT_OP_SWITCH,
                                      job->gen, err_msg, sizeof(err_msg));
        if (!op_should_abort(job->gen)) {
            if (rc == 0) {
                bt_normalize_mac(job->mac, g_last_mac, sizeof(g_last_mac));
                (void)bt_last_mac_save_if_changed(g_last_mac_path, job->mac);
                set_last_action("已连接 %.48s", job->label);
            } else if (rc == -1) {
                if (job->quiet_boot && strcmp(err_msg, "耳机未开机或不在附近") == 0) {
                    set_last_action("守护已就绪");
                } else {
                    set_last_action("连接失败: %.48s", err_msg[0] ? err_msg : "耳机暂未响应");
                }
            }
        }
    }

    __atomic_store_n(&g_force_sync, 1, __ATOMIC_RELEASE);
    pthread_mutex_lock(&g_bt_op_mu);
    if (job->gen == g_bt_op_gen) {
        g_bt_op_active = 0;
    }
    pthread_mutex_unlock(&g_bt_op_mu);
    free(job);
    return NULL;
}

static void launch_bt_op(BtOpKind kind, const char *mac, const char *disc_mac,
                         const char *opt_label, int max_attempts, int quiet_boot) {
    if (!is_valid_bt_mac(mac)) return;
    BtOpJob *job = (BtOpJob *)calloc(1, sizeof(BtOpJob));
    if (!job) return;

    job->kind = kind;
    bt_normalize_mac(mac, job->mac, sizeof(job->mac));
    if (disc_mac && is_valid_bt_mac(disc_mac)) {
        bt_normalize_mac(disc_mac, job->disc_mac, sizeof(job->disc_mac));
    }
    if (opt_label && opt_label[0]) {
        snprintf(job->label, sizeof(job->label), "%.63s", opt_label);
    } else {
        lookup_bt_device_name(job->mac, job->label, sizeof(job->label));
    }
    job->max_attempts = max_attempts;
    job->quiet_boot = quiet_boot;

    pthread_mutex_lock(&g_bt_op_mu);
    job->gen = ++g_bt_op_gen;
    g_bt_op_active = 1;
    pthread_mutex_unlock(&g_bt_op_mu);

    pthread_t thr;
    if (pthread_create(&thr, NULL, bt_op_worker, job) == 0) {
        pthread_detach(thr);
    } else {
        pthread_mutex_lock(&g_bt_op_mu);
        if (job->gen == g_bt_op_gen) g_bt_op_active = 0;
        pthread_mutex_unlock(&g_bt_op_mu);
        free(job);
    }
}

static const char *find_paired_label(const BtSnapshot *st, const char *mac) {
    if (!st || !mac) return NULL;
    for (int i = 0; i < st->paired_count; i++) {
        if (strcasecmp(st->paired[i].mac, mac) == 0 && st->paired[i].name[0]) {
            return st->paired[i].name;
        }
    }
    return NULL;
}

static void handle_cmd_file(BtSnapshot *st) {
    FILE *f = fopen(BTAUDIO_CMD_PATH, "r");
    if (!f) return;
    char line[256] = "";
    if (fgets(line, sizeof(line), f)) {}
    fclose(f);
    unlink(BTAUDIO_CMD_PATH);
    bt_trim_ws(line);
    if (strcmp(line, "avrcp_max") == 0) {
        if (st->connected && st->dev_mac[0]) {
            if (!st->soft_volume) {
                /* In native AVRCP hardware absolute volume mode, MediaTransport1.Volume IS the
                 * sole volume control (0..127 mapped from Brick VOL+/- 0..20). Pushing 127 here
                 * has zero software attenuation and blasts the headset at 100%. Instead, force a
                 * clean mixer reopen + volume resync from shmvar so VOL+/- stays responsive. */
                sync_bt_volume_from_shmvar(st, 1);
                set_last_action("硬件音量模式请直接按 VOL+ 调节");
                dlog("Ignored avrcp_max in AVRCP HW mode (no SoftVolume); resynced shmvar volume");
            } else {
                /* SoftVolume is active: ensure Brick's software attenuation is applied BEFORE
                 * raising the headset's internal AVRCP hardware amp ceiling to 127, and schedule
                 * a deferred mixer refresh AFTER the async D-Bus boost finishes (~1.5s later). */
                sync_bt_volume_from_shmvar(st, 1);
                boost_avrcp_hw_volume_async(st->dev_mac, 50);
                g_post_boost_resync_ticks = 2;
                set_last_action("已推送 AVRCP 拉满功放 (SoftVol 保护中)");
                dlog("Manual AVRCP SetAbsoluteVolume(127) ceiling boost triggered for %s (SoftVolume active)", st->dev_mac);
            }
        } else {
            set_last_action("未连接蓝牙音频设备");
        }
    } else if (strcmp(line, "preview_start") == 0) {
        bt_daemon_preview_start(st);
    } else if (strcmp(line, "preview_stop") == 0) {
        bt_daemon_preview_stop();
        set_last_action("已停止蓝牙试听测试音");
    } else if (strncmp(line, "codec ", 6) == 0) {
        bt_daemon_preview_stop();
        const char *codec = line + 6;
        if (st->connected && st->pcm_path[0]) {
            const char *cfg_hex = (strcasecmp(codec, "LDAC") == 0) ? bt_ldac_rate_hex(g_cfg.ldac_rate) : NULL;
            if (switch_pcm_codec(st->pcm_path, codec, cfg_hex) == 0) {
                struct timespec ts = { 0, 180000000L };
                nanosleep(&ts, NULL);
                query_bluealsa_cli(st);
                enforce_soft_volume_policy(st);
                /* Transport was recreated: refresh the mixer handle and re-apply the volume
                 * so element numids and the client-side volume snapshot are never stale. */
                sync_bt_volume_from_shmvar(st, 1);
            }
        } else {
            set_last_action("未连接蓝牙音频设备");
        }
    } else if (strncmp(line, "codec_preset ", 13) == 0) {
        bt_daemon_preview_stop();
        const char *preset = line + 13;
        const char *want_codec = NULL;
        if (strcmp(preset, "auto") == 0) {
            g_cfg.codec_policy = POLICY_AUTO_HD;
            g_cfg.ldac_rate = LDAC_RATE_96K;
            want_codec = "LDAC";
        } else if (strcmp(preset, "ldac_hq") == 0) {
            g_cfg.codec_policy = POLICY_PREFER_LDAC;
            g_cfg.ldac_quality = LDAC_QUAL_HIGH;
            g_cfg.ldac_abr = 0;
            want_codec = "LDAC";
        } else if (strcmp(preset, "ldac_abr") == 0) {
            g_cfg.codec_policy = POLICY_PREFER_LDAC;
            g_cfg.ldac_quality = LDAC_QUAL_STANDARD;
            g_cfg.ldac_abr = 1;
            want_codec = "LDAC";
        } else if (strcmp(preset, "aptxhd") == 0) {
            g_cfg.codec_policy = POLICY_PREFER_APTX_HD;
            want_codec = "aptX-HD";
        } else if (strcmp(preset, "aac") == 0) {
            g_cfg.codec_policy = POLICY_PREFER_AAC;
            want_codec = "AAC";
        } else if (strcmp(preset, "sbcxq") == 0) {
            g_cfg.codec_policy = POLICY_FORCE_SBC_XQ;
            want_codec = "SBC";
        }
        if (want_codec) {
            bt_settings_save(g_settings_path, &g_cfg);
            bt_write_args_env(&g_cfg);
            set_last_action("预设: %s", preset);
            if (st->connected && st->pcm_path[0]) {
                const char *cfg_hex = (strcasecmp(want_codec, "LDAC") == 0) ? bt_ldac_rate_hex(g_cfg.ldac_rate) : NULL;
                if (switch_pcm_codec(st->pcm_path, want_codec, cfg_hex) == 0) {
                    struct timespec ts = { 0, 180000000L };
                    nanosleep(&ts, NULL);
                    query_bluealsa_cli(st);
                    enforce_soft_volume_policy(st);
                    sync_bt_volume_from_shmvar(st, 1);
                }
            }
        }
    } else if (strncmp(line, "switch ", 7) == 0) {
        bt_daemon_preview_stop();
        g_manual_disconnect = 1;
        bt_reconn_cancel(&g_reconn);
        const char *arg = line + 7;
        if (is_valid_bt_mac(arg)) {
            (void)bi_player_send_cmd(BI_PLAYER_SONATA, "pause");
            (void)bi_player_send_cmd(BI_PLAYER_KIKOERU, "pause");
            snprintf(g_preferred_mac, sizeof(g_preferred_mac), "%.17s", arg);
            int already_in_pcms = 0;
            for (int i = 0; i < g_conn_mac_count; i++) {
                if (strcasecmp(g_conn_macs[i], g_preferred_mac) == 0) {
                    already_in_pcms = 1;
                    break;
                }
            }
            if (already_in_pcms) {
                g_last_auto_pcm[0] = '\0';
                query_bluealsa_cli(st);
                set_last_action("已切至 %.80s",
                                st->dev_name[0] ? st->dev_name : g_preferred_mac);
            } else {
                const char *disc = (st->connected && is_valid_bt_mac(st->dev_mac)) ? st->dev_mac : NULL;
                const char *lbl = find_paired_label(st, g_preferred_mac);
                set_last_action("正在切至 %.48s...", lbl ? lbl : g_preferred_mac);
                launch_bt_op(BT_OP_SWITCH, g_preferred_mac, disc, lbl, 3, 0);
            }
        }
    } else if (strcmp(line, "disconnect") == 0) {
        bt_daemon_preview_stop();
        g_manual_disconnect = 1;
        bt_reconn_cancel(&g_reconn);
        g_preferred_mac[0] = '\0';
        if (st->connected && is_valid_bt_mac(st->dev_mac)) {
            set_last_action("正在断开蓝牙...");
            launch_bt_op(BT_OP_DISCONNECT, st->dev_mac, NULL, st->dev_name, 1, 0);
        }
    } else if (strcmp(line, "connect") == 0 || strncmp(line, "connect ", 8) == 0) {
        g_manual_disconnect = 0;
        bt_reconn_cancel(&g_reconn);
        const char *arg = (strncmp(line, "connect ", 8) == 0) ? (line + 8) : NULL;
        char target_mac[24] = "";
        char disk_mac[24] = "";
        if (arg && is_valid_bt_mac(arg)) {
            bt_normalize_mac(arg, target_mac, sizeof(target_mac));
        } else if (is_valid_bt_mac(g_preferred_mac)) {
            bt_normalize_mac(g_preferred_mac, target_mac, sizeof(target_mac));
        } else if (bt_last_mac_load(g_last_mac_path, disk_mac, sizeof(disk_mac)) == 0) {
            snprintf(target_mac, sizeof(target_mac), "%.17s", disk_mac);
        } else if (is_valid_bt_mac(g_last_mac)) {
            bt_normalize_mac(g_last_mac, target_mac, sizeof(target_mac));
        } else if (st->paired_count > 0 && is_valid_bt_mac(st->paired[0].mac)) {
            bt_normalize_mac(st->paired[0].mac, target_mac, sizeof(target_mac));
        }
        if (target_mac[0]) {
            const char *lbl = find_paired_label(st, target_mac);
            snprintf(g_preferred_mac, sizeof(g_preferred_mac), "%.17s", target_mac);
            set_last_action("正在连接 %.48s...", lbl ? lbl : target_mac);
            launch_bt_op(BT_OP_CONNECT, target_mac, NULL, lbl, 3, 0);
        } else {
            set_last_action("未找到已配对蓝牙设备");
        }
    }
}

int main(int argc, char **argv) {
    /* Helper subcommand for daemon.sh: safely patch tmpfs copy of BlueZ 5.54 bluetoothd */
    if (argc == 4 && strcmp(argv[1], "--patch-btd") == 0) {
        return patch_bluetoothd_avrcp_vol(argv[2], argv[3]);
    }

    /* Detach session & close any inherited FDs (GPU/disp/joystick/pipes) */
    (void)setsid();
    for (int fd = 3; fd < 256; fd++) {
        close(fd);
    }

    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--appdir") == 0) {
            snprintf(g_appdir, sizeof(g_appdir), "%s", argv[i + 1]);
            i++;
        }
    }
    snprintf(g_settings_path, sizeof(g_settings_path), "%s/settings.json", g_appdir);
    snprintf(g_last_mac_path, sizeof(g_last_mac_path), "%s/last_mac", g_appdir);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sig;
    sigemptyset(&sa.sa_mask);
    /* No SA_RESTART so SIGTERM interrupts blocking syscalls cleanly */
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    /* Acquire singleton flock on PID file so duplicate daemons cannot race */
    g_pid_lock_fd = open("/tmp/btaudio_daemon.pid", O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (g_pid_lock_fd >= 0) {
        if (flock(g_pid_lock_fd, LOCK_EX | LOCK_NB) != 0) {
            close(g_pid_lock_fd);
            return 0; /* Another btaudio_daemon is already running */
        }
        if (ftruncate(g_pid_lock_fd, 0) == 0) {
            char pbuf[24];
            int pn = snprintf(pbuf, sizeof(pbuf), "%d\n", (int)getpid());
            if (pn > 0 && write(g_pid_lock_fd, pbuf, (size_t)pn) > 0) {}
        }
    }

    int cached_uart_clk_mhz = read_int_file("/sys/kernel/debug/clk/uart1/clk_rate", 24000000) / 1000000;

    bt_settings_load(g_settings_path, &g_cfg);
    if (bt_last_mac_load(g_last_mac_path, g_last_mac, sizeof(g_last_mac)) == 0) {
        dlog("Loaded persisted last headset MAC: %s", g_last_mac);
    }
    bt_write_args_env(&g_cfg);
    apply_printk_policy(g_cfg.silence_printk);
    shmvar_init();
    bt_vol_init(&g_vol);
    snprintf(g_vol_path, sizeof(g_vol_path), "%s/volumes.json", g_appdir);
    (void)bt_vol_load(g_vol_path, &g_vol.store);
    avrcp_init();
    avrcp_rescan();
    g_bt_tmp_ino_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (g_bt_tmp_ino_fd >= 0) {
        if (inotify_add_watch(g_bt_tmp_ino_fd, "/tmp", IN_CREATE | IN_MOVED_TO) < 0) {
            close(g_bt_tmp_ino_fd);
            g_bt_tmp_ino_fd = -1;
        }
    }
    if (g_keyshm_ok) {
        int iv = 0;
        shmvar_read_vol(&iv);
        dlog("Attached TrimUI libshmvar.so for hardware volume takeover (vol=%d/20)", iv);
    }
    dlog("btaudio_daemon started (pid=%d, appdir=%s, policy=%s)",
         (int)getpid(), g_appdir, bt_policy_short(g_cfg.codec_policy));

    int prev_hci0_up = 0;
    int prev_btd_pid = 0;
    int prev_ba_pid = 0;
    int prev_connected = -1;
    char prev_dev_name[96] = "";
    char prev_dev_mac[24] = "";
    int prev_has_acl = -1;
    int ba_pid_cache = 0;
    int btd_pid_cache = 0;
    uint32_t last_cli_sync_s = 0;
    uint32_t last_paired_s = 0;
    uint32_t last_snap_write_s = 0;
    int prev_snap_valid = 0;
    int boot_reconnect_pending = 0;
    uint32_t boot_reconnect_at_s = 0;
    uint32_t boot_reconnect_deadline_s = 0;
    BtSnapshot prev_snap;
    memset(&prev_snap, 0, sizeof(prev_snap));
    BtPairedDev cached_paired[BT_MAX_PAIRED];
    int cached_paired_cnt = 0;
    char cached_ba_ver[48] = "";
    char cached_ba_codecs[128] = "";
    memset(cached_paired, 0, sizeof(cached_paired));

    BiFileCache route_cache;
    BiAudioRouteState route_st;
    int route_ok = 0;
    memset(&route_cache, 0, sizeof(route_cache));
    memset(&route_st, 0, sizeof(route_st));

    while (!g_stop) {
        uint32_t now_s = bt_mono_sec();
        int did_reload = 0;
        int has_pending_cmd = (access(BTAUDIO_CMD_PATH, F_OK) == 0);
        int force_sync = __atomic_exchange_n(&g_force_sync, 0, __ATOMIC_ACQ_REL);
        (void)__atomic_exchange_n(&g_force_snap, 0, __ATOMIC_ACQ_REL);
        if (force_sync) {
            last_cli_sync_s = 0;
            last_paired_s = 0;
        }
        if (access(BTAUDIO_RELOAD_PATH, F_OK) == 0) {
            unlink(BTAUDIO_RELOAD_PATH);
            did_reload = 1;
            BtSettings prev_cfg = g_cfg;
            bt_settings_load(g_settings_path, &g_cfg);
            bt_write_args_env(&g_cfg);
            apply_printk_policy(g_cfg.silence_printk);
            if (g_cfg.codec_policy != prev_cfg.codec_policy ||
                g_cfg.ldac_rate    != prev_cfg.ldac_rate ||
                g_cfg.a2dp_volume  != prev_cfg.a2dp_volume) {
                g_last_auto_pcm[0] = '\0';
            }
            dlog("Reloaded settings (policy=%s, ldac=%s/abr=%d, sbc=%s, floor=%dMHz)",
                 bt_policy_short(g_cfg.codec_policy),
                 bt_ldac_qual_arg(g_cfg.ldac_quality), g_cfg.ldac_abr,
                 bt_sbc_qual_arg(g_cfg.sbc_quality), g_cfg.cpu_floor_mhz);
        }

        BtSnapshot st;
        memset(&st, 0, sizeof(st));
        st.bat_pct        = -1;
        st.daemon_running = 1;
        st.daemon_pid     = (int)getpid();
        st.daemon_rss_kb  = get_self_rss_kb();
        st.hook_active    = bt_hook_is_active();
        st.bluealsa_pid   = cached_find_pid(&ba_pid_cache, "bluealsa");
        st.bluealsa_running = (st.bluealsa_pid > 0) ? 1 : 0;
        {
            static int s_boosted_ba_pid = 0;
            if (st.bluealsa_pid > 1 && st.bluealsa_pid != s_boosted_ba_pid) {
                (void)setpriority(PRIO_PROCESS, (id_t)st.bluealsa_pid, -6);
                s_boosted_ba_pid = st.bluealsa_pid;
            } else if (st.bluealsa_pid <= 0) {
                s_boosted_ba_pid = 0;
            }
        }

        st.bt_rfkill    = read_int_file("/sys/class/rfkill/rfkill0/state", 0);
        st.hci0_up      = (access("/sys/class/bluetooth/hci0", F_OK) == 0) ? 1 : 0;
        int btd_pid     = st.hci0_up ? cached_find_pid(&btd_pid_cache, "bluetoothd") : 0;
        if (st.bt_rfkill && st.hci0_up && btd_pid == 0 && access("/etc/bluetooth/bluetoothd", X_OK) == 0) {
            char dummy[128];
            dlog("bluetoothd missing while hci0 is up; restarting /etc/bluetooth/bluetoothd");
            run_cmd_capture("/etc/bluetooth/bluetoothd start >/dev/null 2>&1 < /dev/null", dummy, sizeof(dummy));
            struct timespec bts = { 0, 600000000L };
            nanosleep(&bts, NULL);
            btd_pid_cache = 0;
            btd_pid = cached_find_pid(&btd_pid_cache, "bluetoothd");
        }
        if (st.hci0_up && (!prev_hci0_up || (btd_pid > 0 && btd_pid != prev_btd_pid))) {
            ensure_hci0_bondable();
        }
        if (st.hci0_up && !prev_hci0_up && is_valid_bt_mac(g_last_mac) && !hci0_has_acl_link()) {
            boot_reconnect_pending = 1;
            boot_reconnect_at_s = now_s + 2u;
            boot_reconnect_deadline_s = now_s + 20u;
        } else if (!st.hci0_up) {
            boot_reconnect_pending = 0;
            boot_reconnect_deadline_s = 0;
        }
        prev_btd_pid = btd_pid;
        snprintf(st.bt_chip, sizeof(st.bt_chip), "XR829_BT");
        snprintf(st.bt_lmp,  sizeof(st.bt_lmp),  "4.1 (EDR 2M/3M)");
        snprintf(st.acl_mtu, sizeof(st.acl_mtu), "1021:8");
        st.uart_baud    = 1500000;
        st.uart_clk_mhz = cached_uart_clk_mhz;

        st.wifi_up         = check_wifi_up();
        st.cpu_mhz         = read_int_file("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", 0) / 1000;
        st.printk_silenced = (read_int_file("/proc/sys/kernel/printk", 8) <= 1) ? 1 : 0;

        if (!st.hook_active && st.bluealsa_running) {
            snprintf(st.bluealsa_version, sizeof(st.bluealsa_version), "v3.1.0 (原厂)");
            snprintf(st.bluealsa_codecs,  sizeof(st.bluealsa_codecs),  "SBC");
        } else {
            if (st.hci0_up && st.bluealsa_running) {
                int has_acl = hci0_has_acl_link();
                int stable = bt_snapshot_is_stable(st.bluealsa_pid, prev_snap.stream_running);
                if (stable && has_acl && prev_has_acl == 1 && prev_connected == 1 && prev_snap_valid &&
                    prev_snap.connected && !did_reload && !has_pending_cmd && !force_sync &&
                    st.bluealsa_pid == prev_ba_pid && g_post_boost_resync_ticks == 0 &&
                    last_cli_sync_s != 0 && (now_s - last_cli_sync_s) < BT_STABLE_QUERY_S) {
                    bt_copy_query_fields(&st, &prev_snap);
                } else if (has_acl || prev_has_acl == 1 || prev_connected == 1 ||
                    did_reload || has_pending_cmd ||
                    st.bluealsa_pid != prev_ba_pid ||
                    last_cli_sync_s == 0 || (now_s - last_cli_sync_s) >= 15u) {
                    query_bluealsa_cli(&st);
                    last_cli_sync_s = now_s;
                    snprintf(cached_ba_ver, sizeof(cached_ba_ver), "%s", st.bluealsa_version);
                    snprintf(cached_ba_codecs, sizeof(cached_ba_codecs), "%s", st.bluealsa_codecs);
                } else {
                    g_conn_mac_count = 0;
                    snprintf(st.bluealsa_version, sizeof(st.bluealsa_version), "%s", cached_ba_ver);
                    snprintf(st.bluealsa_codecs, sizeof(st.bluealsa_codecs), "%s", cached_ba_codecs);
                }
                prev_has_acl = has_acl;
                prev_ba_pid = st.bluealsa_pid;
            } else {
                g_conn_mac_count = 0;
                prev_has_acl = 0;
            }
            if (st.hook_active && !st.bluealsa_version[0]) {
                snprintf(st.bluealsa_version, sizeof(st.bluealsa_version), "v4.1.1-HD (待机)");
            }
            if (st.hook_active && !st.bluealsa_codecs[0]) {
                snprintf(st.bluealsa_codecs, sizeof(st.bluealsa_codecs), "LDAC aptX-HD aptX AAC SBC-XQ");
            }
        }
        if (did_reload || has_pending_cmd || st.hci0_up != prev_hci0_up ||
            last_paired_s == 0 || (now_s - last_paired_s) >= 15u) {
            query_paired_devices(&st);
            cached_paired_cnt = st.paired_count;
            memcpy(cached_paired, st.paired, sizeof(cached_paired));
            last_paired_s = now_s;
        } else {
            st.paired_count = cached_paired_cnt;
            memcpy(st.paired, cached_paired, sizeof(st.paired));
        }
        prev_hci0_up = st.hci0_up;

        handle_cmd_file(&st);
        if (has_pending_cmd) {
            last_cli_sync_s = 0;
            last_paired_s = 0;
        }
        maybe_apply_policy_on_new_pcm(&st);
        check_and_heal_acquire_wedge(&st);
        if (st.connected && is_valid_bt_mac(st.dev_mac)) {
            if (strcasecmp(g_last_mac, st.dev_mac) != 0) {
                bt_normalize_mac(st.dev_mac, g_last_mac, sizeof(g_last_mac));
                (void)bt_last_mac_save_if_changed(g_last_mac_path, g_last_mac);
            }
            boot_reconnect_pending = 0;
        }
        if (boot_reconnect_pending && now_s >= boot_reconnect_at_s) {
            if (st.hci0_up && (!st.bluealsa_running || btd_pid <= 0) && now_s < boot_reconnect_deadline_s) {
                boot_reconnect_at_s = now_s + 2u;
            } else {
                boot_reconnect_pending = 0;
                if (st.hci0_up && st.bluealsa_running && btd_pid > 0 && !st.connected && !hci0_has_acl_link() &&
                    !__atomic_load_n(&g_bt_op_active, __ATOMIC_ACQUIRE) &&
                    __atomic_load_n(&g_bt_op_gen, __ATOMIC_ACQUIRE) == 0 &&
                    is_valid_bt_mac(g_last_mac)) {
                    const char *lbl = find_paired_label(&st, g_last_mac);
                    dlog("Boot/adapter-up reconnect (up to 3 attempts) -> %s", g_last_mac);
                    launch_bt_op(BT_OP_CONNECT, g_last_mac, NULL, lbl, 3, 1);
                }
            }
        }
        if (!st.bt_rfkill || !st.hci0_up || access("/tmp/btaudio_restarting", F_OK) == 0) {
            g_manual_disconnect = 1;
            bt_reconn_cancel(&g_reconn);
        }
        /* Headset battery (zero-intrusion GATT Battery1, throttled 30s; HFP fallback only if opted in) */
        if (st.connected && is_valid_bt_mac(st.dev_mac)) {
            if (prev_connected != 1 || strcasecmp(g_bt_bat_mac, st.dev_mac) != 0 ||
                g_bt_bat_last_s == 0 || (now_s - g_bt_bat_last_s) >= 30u) {
                g_bt_bat_pct = query_bt_battery_pct(st.dev_mac);
                g_bt_bat_last_s = now_s ? now_s : 1u;
                snprintf(g_bt_bat_mac, sizeof(g_bt_bat_mac), "%.17s", st.dev_mac);
            }
            st.bat_pct = g_bt_bat_pct;
            if (g_cfg.hfp_battery && g_bt_bat_pct < 0 &&
                !__atomic_load_n(&g_bt_op_active, __ATOMIC_ACQUIRE) &&
                strcasecmp(g_hfp_tried_mac, st.dev_mac) != 0) {
                launch_hfp_connect_once(st.dev_mac);
            }
            g_manual_disconnect = 0;
            bt_reconn_cancel(&g_reconn);
        } else {
            g_bt_bat_pct = -1;
            g_bt_bat_last_s = 0;
            g_bt_bat_mac[0] = '\0';
            g_hfp_tried_mac[0] = '\0';
            st.bat_pct = -1;
        }
        /* BT-Q2 (A): immediate pause on A2DP disconnect, never auto-resume on reconnect */
        if (st.connected && st.dev_name[0]) {
            snprintf(prev_dev_name, sizeof(prev_dev_name), "%s", st.dev_name);
        }
        if (st.connected && is_valid_bt_mac(st.dev_mac)) {
            snprintf(prev_dev_mac, sizeof(prev_dev_mac), "%.17s", st.dev_mac);
        }
        if (prev_connected == 1 && !st.connected) {
            bt_daemon_preview_stop();
            (void)bi_player_send_cmd(BI_PLAYER_SONATA, "pause");
            (void)bi_player_send_cmd(BI_PLAYER_KIKOERU, "pause");
            last_paired_s = 0;
            dlog("BT-Q2: A2DP disconnected -> paused active players (manual=%d)", g_manual_disconnect);
            (void)bi_osd_device_toast_send("bt", prev_dev_name, 0, 2200);
            if (!g_manual_disconnect && st.bt_rfkill && st.hci0_up && st.bluealsa_running &&
                is_valid_bt_mac(prev_dev_mac) && find_paired_label(&st, prev_dev_mac) != NULL) {
                bt_reconn_arm(&g_reconn, prev_dev_mac, prev_dev_name, now_s);
                dlog("BT-P3.5: unexpected drop for %s -> armed backoff reconnect (5/15/30/60s)", prev_dev_mac);
            }
            prev_dev_name[0] = '\0';
            prev_dev_mac[0] = '\0';
        } else if (prev_connected == 0 && st.connected) {
            last_paired_s = 0;
            if (st.bat_pct >= 0) {
                char tbuf[140];
                snprintf(tbuf, sizeof(tbuf), "%.80s (%s · %d%%)",
                         st.dev_name[0] ? st.dev_name : st.dev_mac,
                         st.active_codec[0] ? st.active_codec : "A2DP",
                         st.bat_pct);
                (void)bi_osd_device_toast_send("bt", tbuf, 1, 2400);
            } else {
                (void)bi_osd_device_toast_send("bt", st.dev_name, 1, 2200);
            }
        }
        prev_connected = st.connected;
        if (!st.connected && g_reconn.active && st.bt_rfkill && st.hci0_up && st.bluealsa_running &&
            !__atomic_load_n(&g_bt_op_active, __ATOMIC_ACQUIRE)) {
            char rmac[24], rlbl[64];
            if (bt_reconn_poll_due(&g_reconn, now_s, rmac, sizeof(rmac), rlbl, sizeof(rlbl))) {
                dlog("BT-P3.5: unexpected-drop reconnect %d/%d -> %s",
                     g_reconn.attempts_done, BT_RECONN_MAX_ATTEMPTS, rmac);
                launch_bt_op(BT_OP_CONNECT, rmac, NULL, rlbl, 1, 1);
            }
        }

        int rrc = bi_audio_route_read(&route_st, &route_cache);
        if (rrc == 0) route_ok = 1;
        else if (rrc < 0) { route_ok = 0; memset(&route_st, 0, sizeof(route_st)); }
        if (!usbaudio_daemon_alive()) {
            int rlfd = bi_audio_route_lock();
            if (rlfd < 0) {
                dlog("WARN: audio_route.lock busy, skipping route write this tick");
            } else {
                rrc = bi_audio_route_read(&route_st, &route_cache);
                if (rrc == 0) route_ok = 1;
                else if (rrc < 0) { route_ok = 0; memset(&route_st, 0, sizeof(route_st)); }
                BiAudioRoute auto_r = st.connected ? BI_ROUTE_BT : BI_ROUTE_BUILTIN;
                BiAudioRouteState base_r;
                memset(&base_r, 0, sizeof(base_r));
                if (route_ok) base_r = route_st;
                int manual_ok = (base_r.manual_route == BI_ROUTE_BUILTIN) ||
                                (base_r.manual_route == BI_ROUTE_BT && st.connected);
                BiAudioRoute eff_r = (base_r.manual_override && manual_ok) ? base_r.manual_route : auto_r;
                if (!route_ok || base_r.effective != eff_r || base_r.auto_route != auto_r) {
                    base_r.effective = eff_r;
                    base_r.auto_route = auto_r;
                    base_r.updated_ms = bt_mono_ms();
                    bi_audio_route_write(&base_r);
                    route_st = base_r;
                    route_ok = 1;
                }
                bi_audio_route_unlock(rlfd);
            }
        }
        int usb_route_active = (route_ok && route_st.effective == BI_ROUTE_USB);

        if (g_keyshm_ok && st.connected && access("/tmp/bt_alsa_volume_dev", F_OK) == 0) {
            /* Keep keymon from forking amixer -D bluealsa if trimui_btmanager recreates this file */
            unlink("/tmp/bt_alsa_volume_dev");
        }
        if (g_post_boost_resync_ticks > 0) {
            g_post_boost_resync_ticks--;
            if (g_post_boost_resync_ticks == 0 && st.connected && st.pcm_path[0] && !usb_route_active) {
                /* Async AVRCP ceiling boost has now finished: drop cached mixer handle & re-apply
                 * shmvar volume so bluealsa-ctl and ALSA mixer stay 100% consistent. */
                sync_bt_volume_from_shmvar(&st, 1);
            }
        }
        sync_bt_volume_from_shmvar(&st, 0);
        update_cpu_floor(st.stream_running, g_cfg.cpu_floor_mhz, st.sample_rate, st.active_codec);

        st.preview_playing = bt_daemon_preview_is_playing();
        get_last_action(st.last_action, sizeof(st.last_action));
        if (!prev_snap_valid || !bt_snapshot_sem_equal(&st, &prev_snap) ||
            (now_s - last_snap_write_s) >= 15u) {
            bt_snapshot_write_json(BTAUDIO_STATE_PATH, &st);
            prev_snap = st;
            prev_snap_valid = 1;
            last_snap_write_s = now_s;
        }

        /* Sleep ~1.5-3.0s. AVRCP keys and /tmp command/reload events interrupt poll() themselves;
         * slices only bound how late a hardware volume step reaches the headset. */
        int slices, slice_ms;
        if (st.connected && st.stream_running) {
            slices = 15; slice_ms = 100;
        } else if (st.connected) {
            slices = 4;  slice_ms = 400;
        } else {
            slices = 1;  slice_ms = st.hci0_up ? 1500 : 3000;
        }
        for (int i = 0; i < slices && !g_stop; i++) {
            sync_bt_volume_from_shmvar(&st, 0);
            if (access(BTAUDIO_RELOAD_PATH, F_OK) == 0 || access(BTAUDIO_CMD_PATH, F_OK) == 0 ||
                __atomic_load_n(&g_force_sync, __ATOMIC_ACQUIRE) != 0 ||
                __atomic_load_n(&g_force_snap, __ATOMIC_ACQUIRE) != 0) {
                break;
            }
            bt_sleep_poll_avrcp_ms(slice_ms);
        }
    }

    bt_daemon_preview_stop();
    for (int w = 0; w < 20; w++) {
        pthread_mutex_lock(&g_bt_op_mu);
        int act = g_bt_op_active;
        pthread_mutex_unlock(&g_bt_op_mu);
        if (!act) break;
        struct timespec ts = { 0, 25000000L };
        nanosleep(&ts, NULL);
    }
    vol_leave(1);
    vol_save(1);
    alsa_mx_shutdown();
    avrcp_shutdown();
    if (g_bt_tmp_ino_fd >= 0) {
        close(g_bt_tmp_ino_fd);
        g_bt_tmp_ino_fd = -1;
    }
    shmvar_close();
    restore_cpu_floor();
    dlog("btaudio_daemon stopping cleanly");
    unlink("/tmp/btaudio_daemon.pid");
    if (g_pid_lock_fd >= 0) {
        close(g_pid_lock_fd);
        g_pid_lock_fd = -1;
    }
    return 0;
}
