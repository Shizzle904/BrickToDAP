#define _POSIX_C_SOURCE 200809L

#include "bt_scan.h"
#include "bt_common.h"
#include "cJSON.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;
static BtScanState g_state;
static int g_shutting_down = 0;
static pid_t g_scan_pid = -1;
static pid_t g_act_pid = -1;
static int g_active_workers = 0;
static pthread_t g_scan_thr;
static int g_scan_thr_active = 0;

static int is_valid_mac(const char *m) {
    if (!m || strlen(m) != 17) return 0;
    for (int i = 0; i < 17; i++) {
        if ((i % 3) == 2) {
            if (m[i] != ':') return 0;
        } else {
            if (!isxdigit((unsigned char)m[i])) return 0;
        }
    }
    return 1;
}

static void normalize_mac(const char *src, char *dst, size_t cap) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0;
    for (; src[i] && i + 1 < cap; i++) {
        dst[i] = (char)toupper((unsigned char)src[i]);
    }
    dst[i] = '\0';
}

static int run_prog_timeout(const char *prog, char *const argv[], char *out, size_t cap, int timeout_ms) {
    if (out && cap > 0) out[0] = '\0';
    int pipefd[2];
    if (pipe(pipefd) != 0) return -1;

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }
    if (pid == 0) {
        (void)setpgid(0, 0);
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            if (dn > 2) close(dn);
        }
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        close(pipefd[0]);
        close(pipefd[1]);
        for (int fd = 3; fd < 256; fd++) close(fd);
        execv(prog, argv);
        _exit(127);
    }

    pthread_mutex_lock(&g_mtx);
    g_act_pid = pid;
    pthread_mutex_unlock(&g_mtx);

    close(pipefd[1]);
    int fl = fcntl(pipefd[0], F_GETFL, 0);
    if (fl >= 0) fcntl(pipefd[0], F_SETFL, fl | O_NONBLOCK);

    size_t used = 0;
    int elapsed = 0;
    int status = 0;
    int done = 0;

    while (elapsed < timeout_ms && !__atomic_load_n(&g_shutting_down, __ATOMIC_ACQUIRE)) {
        for (;;) {
            if (out && used + 1 < cap) {
                ssize_t r = read(pipefd[0], out + used, cap - 1 - used);
                if (r > 0) {
                    used += (size_t)r;
                    out[used] = '\0';
                    continue;
                }
            } else {
                char discard[256];
                ssize_t r = read(pipefd[0], discard, sizeof(discard));
                if (r > 0) continue;
            }
            break;
        }
        pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid) {
            if (out && used + 1 < cap) {
                ssize_t r;
                while ((r = read(pipefd[0], out + used, cap - 1 - used)) > 0) {
                    used += (size_t)r;
                    out[used] = '\0';
                }
            }
            done = 1;
            break;
        }
        struct timespec ts = { 0, 25000000L };
        nanosleep(&ts, NULL);
        elapsed += 25;
    }

    if (!done) {
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
        (void)waitpid(pid, &status, 0);
    }
    pthread_mutex_lock(&g_mtx);
    if (g_act_pid == pid) g_act_pid = -1;
    pthread_mutex_unlock(&g_mtx);
    close(pipefd[0]);
    if (!done) return -2;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static int run_btctl_timeout(char *const argv[], char *out, size_t cap, int timeout_ms) {
    return run_prog_timeout("/usr/bin/bluetoothctl", argv, out, cap, timeout_ms);
}

static void ensure_bluetoothd_running(void) {
    if (access("/sys/class/bluetooth/hci0", F_OK) != 0) return;
    if (bt_find_pid_by_comm("bluetoothd") <= 0 && access("/etc/bluetooth/bluetoothd", X_OK) == 0) {
        char out[128];
        char *av[] = { "bluetoothd", "start", NULL };
        run_prog_timeout("/etc/bluetooth/bluetoothd", av, out, sizeof(out), 2500);
        struct timespec ts = { 0, 700000000L };
        nanosleep(&ts, NULL);
    }
}

static void ensure_hci0_bondable(void) {
    ensure_bluetoothd_running();
    if (access("/usr/bin/btmgmt", X_OK) != 0) return;
    char out[256];
    char *a1[] = { "btmgmt", "bondable", "on", NULL };
    char *a2[] = { "btmgmt", "connectable", "on", NULL };
    char *a3[] = { "btmgmt", "fast-conn", "off", NULL };
    run_prog_timeout("/usr/bin/btmgmt", a1, out, sizeof(out), 1500);
    run_prog_timeout("/usr/bin/btmgmt", a2, out, sizeof(out), 1500);
    run_prog_timeout("/usr/bin/btmgmt", a3, out, sizeof(out), 1500);
}

static void ensure_discovery_stopped(void) {
    if (access("/usr/bin/dbus-send", X_OK) != 0) return;
    char out[256];
    char *av[] = {
        "dbus-send", "--system", "--print-reply", "--reply-timeout=1500",
        "--dest=org.bluez", "/org/bluez/hci0", "org.bluez.Adapter1.StopDiscovery", NULL
    };
    if (run_prog_timeout("/usr/bin/dbus-send", av, out, sizeof(out), 1800) == 0) {
        struct timespec ts = { 0, 250000000L };
        nanosleep(&ts, NULL);
    }
}

static int connect_paired_a2dp_retry(const char *mac, const char *name,
                                     char *err_reason, size_t err_cap) {
    if (err_reason && err_cap > 0) err_reason[0] = '\0';
    char dev_path[64];
    if (bt_mac_to_dbus_path(mac, dev_path, sizeof(dev_path)) != 0) return 0;

    char *a_trust[] = { "bluetoothctl", "trust", (char *)mac, NULL };
    char trust_out[256];
    run_btctl_timeout(a_trust, trust_out, sizeof(trust_out), 1500);

    int use_dbus = (access("/usr/bin/dbus-send", X_OK) == 0);
    char logbuf[2048];
    size_t lused = 0;
    logbuf[0] = '\0';

    for (int attempt = 1; attempt <= 3 && !__atomic_load_n(&g_shutting_down, __ATOMIC_ACQUIRE); attempt++) {
        pthread_mutex_lock(&g_mtx);
        snprintf(g_state.status_msg, sizeof(g_state.status_msg),
                 "正在连接 %.40s (%d/3)...", name, attempt);
        pthread_mutex_unlock(&g_mtx);

        char out[1024];
        int retryable = 1, already_conn = 0, fallback_generic = 1;
        const char *reason = "耳机暂未响应";

        if (use_dbus) {
            char *av_prof[] = {
                "dbus-send", "--system", "--print-reply", "--reply-timeout=8000",
                "--dest=org.bluez", dev_path, "org.bluez.Device1.ConnectProfile",
                "string:" BTAUDIO_A2DP_SINK_UUID, NULL
            };
            int rc = run_prog_timeout("/usr/bin/dbus-send", av_prof, out, sizeof(out), 9000);
            if (rc == 0) {
                FILE *lf = fopen("/tmp/btaudio_pair.log", "w");
                if (lf) {
                    fprintf(lf, "mac=%s paired_a2dp=1 attempt=%d ok=1\n%s\n", mac, attempt, logbuf);
                    fclose(lf);
                }
                return 1;
            }
            reason = bt_classify_dbus_error(out, &retryable, &already_conn, &fallback_generic);
            if (already_conn) return 1;
            if (fallback_generic && (!retryable || attempt == 3) &&
                !__atomic_load_n(&g_shutting_down, __ATOMIC_ACQUIRE)) {
                char out2[1024];
                char *av_conn[] = {
                    "dbus-send", "--system", "--print-reply", "--reply-timeout=8000",
                    "--dest=org.bluez", dev_path, "org.bluez.Device1.Connect", NULL
                };
                int rc2 = run_prog_timeout("/usr/bin/dbus-send", av_conn, out2, sizeof(out2), 9000);
                if (rc2 == 0) return 1;
                reason = bt_classify_dbus_error(out2, &retryable, &already_conn, &fallback_generic);
                if (already_conn) return 1;
                if (out2[0]) snprintf(out, sizeof(out), "%s", out2);
            }
        } else {
            char *a_conn[] = { "bluetoothctl", "connect", (char *)mac, NULL };
            int rc = run_btctl_timeout(a_conn, out, sizeof(out), 9000);
            if (rc == 0 && strstr(out, "Connection successful")) return 1;
            reason = bt_classify_dbus_error(out, &retryable, &already_conn, &fallback_generic);
            if (already_conn) return 1;
        }

        bt_trim_ws(out);
        if (lused + 1 < sizeof(logbuf)) {
            int wn = snprintf(logbuf + lused, sizeof(logbuf) - lused,
                              "[try %d] %s\n", attempt, out[0] ? out : "(timeout)");
            if (wn > 0) lused += (size_t)wn;
        }
        snprintf(err_reason, err_cap, "%s", reason);

        if (!retryable || __atomic_load_n(&g_shutting_down, __ATOMIC_ACQUIRE)) break;
        if (attempt < 3) {
            int sleep_slices = (attempt == 1) ? 12 : 24; /* 600ms / 1200ms in 50ms slices */
            for (int s = 0; s < sleep_slices && !__atomic_load_n(&g_shutting_down, __ATOMIC_ACQUIRE); s++) {
                struct timespec ts = { 0, 50000000L };
                nanosleep(&ts, NULL);
            }
        }
    }

    FILE *lf = fopen("/tmp/btaudio_pair.log", "w");
    if (lf) {
        fprintf(lf, "mac=%s paired_a2dp=1 ok=0 reason=%s\n%s\n",
                mac, err_reason && err_reason[0] ? err_reason : "unknown", logbuf);
        fclose(lf);
    }
    return 0;
}

static int check_device_has_link_key(const char *mac) {
    if (!is_valid_mac(mac)) return 0;
    char umac[24];
    normalize_mac(mac, umac, sizeof(umac));
    const char *roots[2] = { "/etc/lib/bluetooth", "/var/lib/bluetooth" };
    for (int r = 0; r < 2; r++) {
        DIR *d = opendir(roots[r]);
        if (!d) continue;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (de->d_name[0] == '.') continue;
            char p[320];
            snprintf(p, sizeof(p), "%s/%.32s/%s/info", roots[r], de->d_name, umac);
            FILE *f = fopen(p, "r");
            if (!f) continue;
            char line[192];
            int found = 0;
            while (fgets(line, sizeof(line), f)) {
                if (strncmp(line, "[LinkKey]", 9) == 0 || strncmp(line, "[LongTermKey]", 13) == 0) {
                    found = 1;
                    break;
                }
            }
            fclose(f);
            if (found) {
                closedir(d);
                return 1;
            }
        }
        closedir(d);
    }
    return 0;
}

static void drain_fd_nb(int fd, char *out, size_t *used, size_t cap,
                        size_t *m1, size_t *m2, size_t *m3) {
    if (!used) return;
    for (;;) {
        if (!out || cap < 2) {
            char discard[256];
            if (read(fd, discard, sizeof(discard)) <= 0) break;
            continue;
        }
        if (*used + 1 >= cap) {
            size_t drop = cap / 2;
            if (drop > *used) drop = *used;
            size_t keep = *used - drop;
            memmove(out, out + drop, keep);
            *used = keep;
            out[*used] = '\0';
            if (m1) *m1 = (*m1 > drop) ? (*m1 - drop) : 0;
            if (m2) *m2 = (*m2 > drop) ? (*m2 - drop) : 0;
            if (m3) *m3 = (*m3 > drop) ? (*m3 - drop) : 0;
        }
        ssize_t r = read(fd, out + *used, cap - 1 - *used);
        if (r > 0) {
            *used += (size_t)r;
            out[*used] = '\0';
        } else {
            break;
        }
    }
}

static int run_btctl_pair_and_connect(const char *mac, int need_scan, char *out, size_t cap) {
    if (out && cap > 0) out[0] = '\0';
    int inpipe[2], outpipe[2];
    if (pipe(inpipe) != 0) return 0;
    if (pipe(outpipe) != 0) {
        close(inpipe[0]); close(inpipe[1]);
        return 0;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(inpipe[0]); close(inpipe[1]);
        close(outpipe[0]); close(outpipe[1]);
        return 0;
    }
    if (pid == 0) {
        dup2(inpipe[0], STDIN_FILENO);
        dup2(outpipe[1], STDOUT_FILENO);
        dup2(outpipe[1], STDERR_FILENO);
        close(inpipe[0]); close(inpipe[1]);
        close(outpipe[0]); close(outpipe[1]);
        for (int fd = 3; fd < 256; fd++) close(fd);
        execl("/usr/bin/bluetoothctl", "bluetoothctl", "--agent", "NoInputNoOutput", (char *)NULL);
        _exit(127);
    }
    close(inpipe[0]);
    close(outpipe[1]);

    int fl = fcntl(outpipe[0], F_GETFL, 0);
    if (fl >= 0) fcntl(outpipe[0], F_SETFL, fl | O_NONBLOCK);

    size_t used = 0;
    int child_reaped = 0;
    for (int ms = 0; ms < 1800 && !__atomic_load_n(&g_shutting_down, __ATOMIC_ACQUIRE); ms += 50) {
        drain_fd_nb(outpipe[0], out, &used, cap, NULL, NULL, NULL);
        if (out && strstr(out, "Agent registered")) break;
        struct timespec ts = { 0, 50000000L };
        nanosleep(&ts, NULL);
    }

    const char *init_cmds = "power on\npairable on\ndefault-agent\n";
    {
        ssize_t w = write(inpipe[1], init_cmds, strlen(init_cmds));
        (void)w;
    }
    for (int ms = 0; ms < 700 && !__atomic_load_n(&g_shutting_down, __ATOMIC_ACQUIRE); ms += 50) {
        drain_fd_nb(outpipe[0], out, &used, cap, NULL, NULL, NULL);
        if (out && strstr(out, "Default agent request successful")) break;
        struct timespec ts = { 0, 50000000L };
        nanosleep(&ts, NULL);
    }

    if (need_scan && !__atomic_load_n(&g_shutting_down, __ATOMIC_ACQUIRE)) {
        size_t scan_mark = used;
        const char *sc = "scan on\n";
        ssize_t w = write(inpipe[1], sc, strlen(sc));
        (void)w;
        for (int ms = 0; ms < 7000 && !__atomic_load_n(&g_shutting_down, __ATOMIC_ACQUIRE); ms += 50) {
            drain_fd_nb(outpipe[0], out, &used, cap, &scan_mark, NULL, NULL);
            if (out && used > scan_mark && strstr(out + scan_mark, mac)) {
                struct timespec ts2 = { 0, 350000000L };
                nanosleep(&ts2, NULL);
                drain_fd_nb(outpipe[0], out, &used, cap, &scan_mark, NULL, NULL);
                break;
            }
            struct timespec ts = { 0, 50000000L };
            nanosleep(&ts, NULL);
        }
        const char *so = "scan off\n";
        w = write(inpipe[1], so, strlen(so));
        (void)w;
        struct timespec ts3 = { 0, 300000000L };
        nanosleep(&ts3, NULL);
        drain_fd_nb(outpipe[0], out, &used, cap, NULL, NULL, NULL);
    }

    size_t pair_mark = used;
    char pcmd[96];
    snprintf(pcmd, sizeof(pcmd), "pair %s\n", mac);
    {
        ssize_t w = write(inpipe[1], pcmd, strlen(pcmd));
        (void)w;
    }

    int paired_done = 0;
    int connected_ok = 0;
    int sent_connect = 0;
    size_t yes_mark = used;
    size_t conn_mark = 0;

    for (int ms = 0; ms < 18000 && !__atomic_load_n(&g_shutting_down, __ATOMIC_ACQUIRE); ms += 50) {
        drain_fd_nb(outpipe[0], out, &used, cap, &pair_mark, &yes_mark, sent_connect ? &conn_mark : NULL);
        if (out && used > yes_mark) {
            if (strstr(out + yes_mark, "(yes/no)") || strstr(out + yes_mark, "Confirm passkey") ||
                strstr(out + yes_mark, "Authorize service")) {
                ssize_t w = write(inpipe[1], "yes\n", 4);
                (void)w;
                yes_mark = used;
            }
        }
        if (out && !paired_done && used > pair_mark) {
            const char *p = out + pair_mark;
            if (strstr(p, "Pairing successful") || strstr(p, "AlreadyExists")) {
                paired_done = 1;
            } else if (strstr(p, "Failed to pair") || strstr(p, "not available")) {
                paired_done = -1;
                break;
            }
        }
        if (paired_done == 1 && !sent_connect) {
            conn_mark = used;
            char c2[128];
            snprintf(c2, sizeof(c2), "trust %s\nconnect %s\n", mac, mac);
            ssize_t w = write(inpipe[1], c2, strlen(c2));
            (void)w;
            sent_connect = 1;
        }
        if (sent_connect && out && used > conn_mark) {
            const char *c = out + conn_mark;
            if (strstr(c, "Connection successful")) {
                connected_ok = 1;
                break;
            }
            if (strstr(c, "Failed to connect")) break;
        }
        if (waitpid(pid, NULL, WNOHANG) == pid) {
            child_reaped = 1;
            break;
        }
        struct timespec ts = { 0, 50000000L };
        nanosleep(&ts, NULL);
    }

    if (!child_reaped) {
        const char *qcmd = "quit\n";
        ssize_t w = write(inpipe[1], qcmd, strlen(qcmd));
        (void)w;
    }
    close(inpipe[1]);

    if (!child_reaped) {
        for (int i = 0; i < 10; i++) {
            if (waitpid(pid, NULL, WNOHANG) == pid) { child_reaped = 1; break; }
            struct timespec ts = { 0, 30000000L };
            nanosleep(&ts, NULL);
        }
        if (!child_reaped) {
            kill(pid, SIGKILL);
            (void)waitpid(pid, NULL, 0);
        }
    }
    drain_fd_nb(outpipe[0], out, &used, cap, NULL, NULL, NULL);
    close(outpipe[0]);

    FILE *lf = fopen("/tmp/btaudio_pair.log", "w");
    if (lf) {
        fprintf(lf, "mac=%s need_scan=%d paired=%d connected=%d\n%s\n",
                mac, need_scan, paired_done, connected_ok, out ? out : "");
        fclose(lf);
    }
    return connected_ok;
}

static int cmp_dev(const void *a, const void *b) {
    const BtDevItem *da = (const BtDevItem *)a;
    const BtDevItem *db = (const BtDevItem *)b;
    if (da->connected != db->connected) return db->connected - da->connected;
    if (da->is_audio != db->is_audio) return db->is_audio - da->is_audio;
    if (da->trusted != db->trusted) return db->trusted - da->trusted;
    if (da->paired != db->paired) return db->paired - da->paired;
    return strcasecmp(da->name, db->name);
}

static void add_stock_saved_devices(BtDevItem *list, int *count) {
    FILE *f = fopen("/usr/trimui/bluetooth_devices", "rb");
    if (!f) return;
    char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    cJSON *arr = cJSON_Parse(buf);
    if (!arr || !cJSON_IsArray(arr)) {
        if (arr) cJSON_Delete(arr);
        return;
    }
    const cJSON *el = NULL;
    cJSON_ArrayForEach(el, arr) {
        const cJSON *ja = cJSON_GetObjectItemCaseSensitive(el, "addr");
        const cJSON *jn = cJSON_GetObjectItemCaseSensitive(el, "name");
        const cJSON *ji = cJSON_GetObjectItemCaseSensitive(el, "icon");
        if (!cJSON_IsString(ja) || !ja->valuestring || !is_valid_mac(ja->valuestring)) continue;
        int found = 0;
        for (int i = 0; i < *count; i++) {
            if (strcasecmp(list[i].mac, ja->valuestring) == 0) {
                if (cJSON_IsString(jn) && jn->valuestring && jn->valuestring[0]) {
                    snprintf(list[i].name, sizeof(list[i].name), "%s", jn->valuestring);
                }
                if (cJSON_IsString(ji) && ji->valuestring && strstr(ji->valuestring, "audio")) {
                    list[i].is_audio = 1;
                }
                found = 1;
                break;
            }
        }
        if (!found && *count < BT_MAX_DEVICES) {
            BtDevItem *it = &list[(*count)++];
            memset(it, 0, sizeof(*it));
            normalize_mac(ja->valuestring, it->mac, sizeof(it->mac));
            snprintf(it->name, sizeof(it->name), "%s",
                     (cJSON_IsString(jn) && jn->valuestring && jn->valuestring[0]) ? jn->valuestring : it->mac);
            it->trusted = 1;
            it->is_audio = (cJSON_IsString(ji) && ji->valuestring && strstr(ji->valuestring, "audio")) ? 1 : 0;
        }
    }
    cJSON_Delete(arr);
}

static void do_refresh_sync(void) {
    BtDevItem tmp[BT_MAX_DEVICES];
    int count = 0;
    char out[4096];

    char *argv_dev[] = { "bluetoothctl", "devices", NULL };
    if (run_btctl_timeout(argv_dev, out, sizeof(out), 2500) == 0) {
        char *line = out;
        while (line && *line && count < BT_MAX_DEVICES) {
            char *nl = strchr(line, '\n');
            if (nl) *nl = '\0';
            if (strncmp(line, "Device ", 7) == 0 && strlen(line) >= 24) {
                char mac[24];
                memcpy(mac, line + 7, 17);
                mac[17] = '\0';
                if (is_valid_mac(mac)) {
                    const char *name = (line[24] == ' ') ? (line + 25) : mac;
                    BtDevItem *it = &tmp[count++];
                    memset(it, 0, sizeof(*it));
                    normalize_mac(mac, it->mac, sizeof(it->mac));
                    snprintf(it->name, sizeof(it->name), "%s", name);
                    bt_trim_ws(it->name);
                }
            }
            line = nl ? (nl + 1) : NULL;
        }
    }

    add_stock_saved_devices(tmp, &count);

    for (int i = 0; i < count && !__atomic_load_n(&g_shutting_down, __ATOMIC_ACQUIRE); i++) {
        tmp[i].has_link_key = check_device_has_link_key(tmp[i].mac);
        char info[2048];
        char *argv_info[] = { "bluetoothctl", "info", tmp[i].mac, NULL };
        if (run_btctl_timeout(argv_info, info, sizeof(info), 800) == 0) {
            if (strstr(info, "Paired: yes"))    tmp[i].paired = 1;
            if (strstr(info, "Trusted: yes"))   tmp[i].trusted = 1;
            if (strstr(info, "Connected: yes")) tmp[i].connected = 1;
            if (strstr(info, "Audio Sink") || strstr(info, "audio-card") ||
                strstr(info, "audio-headset") || strstr(info, "audio-headphones")) {
                tmp[i].is_audio = 1;
            }
            char *ap = strstr(info, "Alias: ");
            if (ap) {
                ap += 7;
                char *nl = strchr(ap, '\n');
                if (nl) *nl = '\0';
                bt_trim_ws(ap);
                if (ap[0]) snprintf(tmp[i].name, sizeof(tmp[i].name), "%.63s", ap);
            }
        }
    }

    int kept = 0;
    for (int i = 0; i < count; i++) {
        int looks_raw_mac = 0;
        if (strlen(tmp[i].name) == 17 && (tmp[i].name[2] == '-' || tmp[i].name[2] == ':') &&
            (tmp[i].name[5] == '-' || tmp[i].name[5] == ':')) {
            looks_raw_mac = 1;
        }
        if (looks_raw_mac && !tmp[i].paired && !tmp[i].trusted && !tmp[i].connected && !tmp[i].is_audio) {
            continue;
        }
        if (kept != i) tmp[kept] = tmp[i];
        kept++;
    }
    count = kept;

    if (count > 1) qsort(tmp, (size_t)count, sizeof(BtDevItem), cmp_dev);

    pthread_mutex_lock(&g_mtx);
    memcpy(g_state.items, tmp, (size_t)count * sizeof(BtDevItem));
    g_state.count = count;
    pthread_mutex_unlock(&g_mtx);
}

static void *refresh_worker(void *arg) {
    (void)arg;
    pthread_mutex_lock(&g_mtx);
    g_active_workers++;
    pthread_mutex_unlock(&g_mtx);
    do_refresh_sync();
    pthread_mutex_lock(&g_mtx);
    g_state.busy = 0;
    if (g_active_workers > 0) g_active_workers--;
    pthread_mutex_unlock(&g_mtx);
    return NULL;
}

static int scan_should_continue(void) {
    if (__atomic_load_n(&g_shutting_down, __ATOMIC_ACQUIRE)) return 0;
    pthread_mutex_lock(&g_mtx);
    int cont = (g_scan_pid > 0);
    pthread_mutex_unlock(&g_mtx);
    return cont;
}

static void *discovery_worker(void *arg) {
    (void)arg;
    char out[512];
    char *argv_pwr[] = { "bluetoothctl", "power", "on", NULL };
    run_btctl_timeout(argv_pwr, out, sizeof(out), 1500);

    int inpipe[2];
    if (!__atomic_load_n(&g_shutting_down, __ATOMIC_ACQUIRE) && pipe(inpipe) == 0) {
        pid_t pid = fork();
        if (pid == 0) {
            (void)setpgid(0, 0);
            dup2(inpipe[0], STDIN_FILENO);
            close(inpipe[0]);
            close(inpipe[1]);
            int dn = open("/dev/null", O_WRONLY);
            if (dn >= 0) {
                dup2(dn, STDOUT_FILENO);
                dup2(dn, STDERR_FILENO);
                if (dn > 2) close(dn);
            }
            for (int fd = 3; fd < 256; fd++) close(fd);
            execl("/usr/bin/bluetoothctl", "bluetoothctl", (char *)NULL);
            _exit(127);
        }
        close(inpipe[0]);
        if (pid > 0) {
            pthread_mutex_lock(&g_mtx);
            g_scan_pid = pid;
            pthread_mutex_unlock(&g_mtx);
            const char *scmd = "scan on\n";
            ssize_t w = write(inpipe[1], scmd, strlen(scmd));
            (void)w;

            for (int sec = 0; sec < 6 && scan_should_continue(); sec++) {
                for (int sl = 0; sl < 20 && scan_should_continue(); sl++) {
                    struct timespec ts = { 0, 100000000L };
                    nanosleep(&ts, NULL);
                }
                if (!scan_should_continue()) break;
                do_refresh_sync();
            }

            const char *offcmd = "scan off\nquit\n";
            w = write(inpipe[1], offcmd, strlen(offcmd));
            (void)w;
            close(inpipe[1]);

            int reaped = 0;
            for (int i = 0; i < 12; i++) {
                if (waitpid(pid, NULL, WNOHANG) == pid) { reaped = 1; break; }
                struct timespec ts = { 0, 25000000L };
                nanosleep(&ts, NULL);
            }
            if (!reaped) {
                kill(-pid, SIGKILL);
                kill(pid, SIGKILL);
                (void)waitpid(pid, NULL, 0);
            }
            pthread_mutex_lock(&g_mtx);
            if (g_scan_pid == pid) g_scan_pid = -1;
            pthread_mutex_unlock(&g_mtx);
        } else {
            close(inpipe[1]);
        }
    }

    if (!__atomic_load_n(&g_shutting_down, __ATOMIC_ACQUIRE)) {
        do_refresh_sync();
    }
    pthread_mutex_lock(&g_mtx);
    g_state.scanning = 0;
    if (!g_state.busy) {
        snprintf(g_state.status_msg, sizeof(g_state.status_msg), "扫描完成 (共 %d 台设备)", g_state.count);
    }
    pthread_mutex_unlock(&g_mtx);
    return NULL;
}

typedef struct {
    int  action;
    char mac[24];
    char name[64];
} DevActionArg;

static void clear_bt_markers_if_matching(const char *mac) {
    FILE *f = fopen("/tmp/btdev_addr", "r");
    if (!f) return;
    char cur[32] = "";
    if (fgets(cur, sizeof(cur), f)) bt_trim_ws(cur);
    fclose(f);
    if (!cur[0] || strcasecmp(cur, mac) == 0) {
        unlink("/tmp/btdev_addr");
        unlink("/tmp/bt_alsa_volume_dev");
    }
}

static void *dev_action_worker(void *p) {
    DevActionArg *a = (DevActionArg *)p;
    char out[1024];

    pthread_mutex_lock(&g_mtx);
    g_active_workers++;
    pthread_mutex_unlock(&g_mtx);

    bt_scan_stop_discovery();
    for (int i = 0; i < 20; i++) {
        pthread_mutex_lock(&g_mtx);
        int sc = g_state.scanning;
        pthread_mutex_unlock(&g_mtx);
        if (!sc) break;
        struct timespec ts = { 0, 25000000L };
        nanosleep(&ts, NULL);
    }
    if (!__atomic_load_n(&g_shutting_down, __ATOMIC_ACQUIRE)) {
        ensure_discovery_stopped();
    }

    pthread_mutex_lock(&g_mtx);
    if (a->action == 0)      snprintf(g_state.status_msg, sizeof(g_state.status_msg), "正在连接 %.48s ...", a->name);
    else if (a->action == 1) snprintf(g_state.status_msg, sizeof(g_state.status_msg), "正在断开 %.48s ...", a->name);
    else                     snprintf(g_state.status_msg, sizeof(g_state.status_msg), "正在移除 %.48s ...", a->name);
    pthread_mutex_unlock(&g_mtx);

    int ok = 0;
    int missing_key_fail = 0;
    char err_reason[64] = "";
    if (a->action == 0) {
        ensure_hci0_bondable();
        int has_key = check_device_has_link_key(a->mac);

        if (has_key) {
            ok = connect_paired_a2dp_retry(a->mac, a->name, err_reason, sizeof(err_reason));
        } else {
            int need_scan = 0;
            char info_chk[1024];
            char *a_info[] = { "bluetoothctl", "info", a->mac, NULL };
            int known = (run_btctl_timeout(a_info, info_chk, sizeof(info_chk), 1500) == 0 &&
                         strstr(info_chk, "Device ") != NULL);
            if (!known) {
                need_scan = 1;
            } else if (strstr(info_chk, "Paired: yes")) {
                char *a_rem[] = { "bluetoothctl", "remove", a->mac, NULL };
                run_btctl_timeout(a_rem, out, sizeof(out), 2000);
                need_scan = 1;
            }
            pthread_mutex_lock(&g_mtx);
            snprintf(g_state.status_msg, sizeof(g_state.status_msg),
                     need_scan ? "正在发现并配对 %.40s ..." : "正在配对并绑定 %.40s ...", a->name);
            pthread_mutex_unlock(&g_mtx);
            char pout[4096];
            if (run_btctl_pair_and_connect(a->mac, need_scan, pout, sizeof(pout))) {
                ok = 1;
            } else {
                missing_key_fail = 1;
            }
        }
        if (ok) {
            char mbuf[32];
            int mn = snprintf(mbuf, sizeof(mbuf), "%s\n", a->mac);
            if (mn > 0) (void)bt_write_file_atomic("/tmp/btdev_addr", mbuf, (size_t)mn);
            (void)bt_last_mac_save_if_changed(BTAUDIO_DEFAULT_LAST_MAC_PATH, a->mac);
            (void)bt_write_file_atomic(BTAUDIO_RELOAD_PATH, "1\n", 2);
        }
    } else if (a->action == 1) {
        char *a_disc[] = { "bluetoothctl", "disconnect", a->mac, NULL };
        ok = (run_btctl_timeout(a_disc, out, sizeof(out), 4000) == 0);
        if (ok) clear_bt_markers_if_matching(a->mac);
    } else {
        char *a_rem[] = { "bluetoothctl", "remove", a->mac, NULL };
        ok = (run_btctl_timeout(a_rem, out, sizeof(out), 3000) == 0);
        if (ok) {
            clear_bt_markers_if_matching(a->mac);
            bt_last_mac_clear_if_matching(BTAUDIO_DEFAULT_LAST_MAC_PATH, a->mac);
        }
    }

    if (a->action == 0 && ok && !__atomic_load_n(&g_shutting_down, __ATOMIC_ACQUIRE)) {
        struct timespec settle = { 0, 600000000L };
        nanosleep(&settle, NULL);
    }

    if (!__atomic_load_n(&g_shutting_down, __ATOMIC_ACQUIRE)) {
        do_refresh_sync();
    }

    pthread_mutex_lock(&g_mtx);
    g_state.busy = 0;
    if (a->action == 0) g_state.connecting = 0;
    if (g_active_workers > 0) g_active_workers--;
    if (a->action == 0) {
        if (ok) {
            int saved_key = check_device_has_link_key(a->mac);
            snprintf(g_state.status_msg, sizeof(g_state.status_msg),
                     saved_key ? "已连接 %.32s (已绑定密钥)" : "已连接 %.48s", a->name);
        } else if (missing_key_fail) {
            snprintf(g_state.status_msg, sizeof(g_state.status_msg),
                     "旧配对无密钥 · 请耳机进配对模式后按 A 重配");
        } else {
            snprintf(g_state.status_msg, sizeof(g_state.status_msg),
                     "连接 %.24s 失败: %.48s", a->name,
                     err_reason[0] ? err_reason : "请确认耳机已开机");
        }
    } else if (a->action == 1) {
        snprintf(g_state.status_msg, sizeof(g_state.status_msg),
                 ok ? "已断开 %.48s" : "断开 %.48s 失败", a->name);
    } else {
        snprintf(g_state.status_msg, sizeof(g_state.status_msg),
                 ok ? "已移除 %.48s" : "移除 %.48s 失败", a->name);
    }
    pthread_mutex_unlock(&g_mtx);

    free(a);
    return NULL;
}

void bt_scan_init(void) {
    pthread_mutex_lock(&g_mtx);
    memset(&g_state, 0, sizeof(g_state));
    __atomic_store_n(&g_shutting_down, 0, __ATOMIC_RELEASE);
    g_scan_pid = -1;
    g_act_pid = -1;
    g_active_workers = 0;
    g_scan_thr_active = 0;
    snprintf(g_state.status_msg, sizeof(g_state.status_msg), "按 X 扫描附近设备 · 按 A 连接/断开");
    pthread_mutex_unlock(&g_mtx);
}

void bt_scan_stop_discovery(void) {
    pthread_mutex_lock(&g_mtx);
    pid_t p = g_scan_pid;
    g_scan_pid = -1;
    pthread_mutex_unlock(&g_mtx);
    if (p > 0) {
        kill(-p, SIGTERM);
        kill(p, SIGTERM);
    }
}

void bt_scan_shutdown(void) {
    __atomic_store_n(&g_shutting_down, 1, __ATOMIC_RELEASE);
    bt_scan_stop_discovery();
    pthread_mutex_lock(&g_mtx);
    pid_t ap = g_act_pid;
    int thr_on = g_scan_thr_active;
    g_scan_thr_active = 0;
    pthread_mutex_unlock(&g_mtx);
    if (ap > 0) {
        kill(-ap, SIGTERM);
        kill(ap, SIGTERM);
    }
    if (thr_on) {
        pthread_join(g_scan_thr, NULL);
    }
    for (int i = 0; i < 20; i++) {
        pthread_mutex_lock(&g_mtx);
        int rem = g_active_workers;
        pthread_mutex_unlock(&g_mtx);
        if (rem <= 0) break;
        struct timespec ts = { 0, 25000000L };
        nanosleep(&ts, NULL);
    }
}

void bt_scan_refresh_async(void) {
    pthread_mutex_lock(&g_mtx);
    if (g_state.busy) {
        pthread_mutex_unlock(&g_mtx);
        return;
    }
    g_state.busy = 1;
    pthread_mutex_unlock(&g_mtx);

    pthread_t t;
    if (pthread_create(&t, NULL, refresh_worker, NULL) == 0) {
        pthread_detach(t);
    } else {
        pthread_mutex_lock(&g_mtx);
        g_state.busy = 0;
        pthread_mutex_unlock(&g_mtx);
    }
}

void bt_scan_start_discovery(void) {
    pthread_mutex_lock(&g_mtx);
    if (g_state.scanning) {
        pthread_mutex_unlock(&g_mtx);
        return;
    }
    if (g_scan_thr_active) {
        pthread_detach(g_scan_thr);
        g_scan_thr_active = 0;
    }
    g_state.scanning = 1;
    snprintf(g_state.status_msg, sizeof(g_state.status_msg), "正在扫描附近蓝牙设备 (约 12 秒)...");
    if (pthread_create(&g_scan_thr, NULL, discovery_worker, NULL) == 0) {
        g_scan_thr_active = 1;
    } else {
        g_state.scanning = 0;
    }
    pthread_mutex_unlock(&g_mtx);
}

static void launch_dev_action(int action, const char *mac, const char *name) {
    if (!mac || !is_valid_mac(mac)) return;
    pthread_mutex_lock(&g_mtx);
    if (g_state.busy) {
        pthread_mutex_unlock(&g_mtx);
        return;
    }
    g_state.busy = 1;
    if (action == 0) g_state.connecting = 1;
    pthread_mutex_unlock(&g_mtx);

    DevActionArg *a = (DevActionArg *)calloc(1, sizeof(DevActionArg));
    if (!a) {
        pthread_mutex_lock(&g_mtx);
        g_state.busy = 0;
        if (action == 0) g_state.connecting = 0;
        pthread_mutex_unlock(&g_mtx);
        return;
    }
    a->action = action;
    normalize_mac(mac, a->mac, sizeof(a->mac));
    snprintf(a->name, sizeof(a->name), "%s", (name && name[0]) ? name : a->mac);
    pthread_t t;
    if (pthread_create(&t, NULL, dev_action_worker, a) == 0) {
        pthread_detach(t);
    } else {
        free(a);
        pthread_mutex_lock(&g_mtx);
        g_state.busy = 0;
        if (action == 0) g_state.connecting = 0;
        pthread_mutex_unlock(&g_mtx);
    }
}

void bt_scan_connect_async(const char *mac, const char *name)    { launch_dev_action(0, mac, name); }
void bt_scan_disconnect_async(const char *mac, const char *name) { launch_dev_action(1, mac, name); }
void bt_scan_remove_async(const char *mac, const char *name)     { launch_dev_action(2, mac, name); }

void bt_scan_get_state(BtScanState *out) {
    if (!out) return;
    pthread_mutex_lock(&g_mtx);
    *out = g_state;
    pthread_mutex_unlock(&g_mtx);
}
