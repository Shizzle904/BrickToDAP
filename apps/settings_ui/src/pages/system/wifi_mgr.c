#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "wifi_mgr.h"
#if !defined(BT_WIFI_MOCK_SYS) || !BT_WIFI_MOCK_SYS
#include "brick_platform.h"
#endif

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef BT_WIFI_CTRL_DIR
#define BT_WIFI_CTRL_DIR "/etc/wifi/sockets"
#endif

#ifndef BT_WIFI_IFACE
#define BT_WIFI_IFACE "wlan0"
#endif

#ifndef BT_WIFI_MOCK_SYS
#define BT_WIFI_MOCK_SYS 0
#endif

#ifndef BT_WIFI_L2_TIMEOUT_MS
#define BT_WIFI_L2_TIMEOUT_MS 12000ULL
#endif

#ifndef BT_WIFI_DHCP_TIMEOUT_MS
#define BT_WIFI_DHCP_TIMEOUT_MS 10000ULL
#endif

#ifndef BT_WIFI_SCAN_TIMEOUT_MS
#define BT_WIFI_SCAN_TIMEOUT_MS 6000ULL
#endif

#ifndef BT_WIFI_CTRL_TIMEOUT_MS
#define BT_WIFI_CTRL_TIMEOUT_MS 800
#endif

/* =========================================================================
 * Internal types & state
 * ========================================================================= */

typedef enum {
    CMD_NONE = 0,
    CMD_REFRESH,
    CMD_SET_ENABLED,
    CMD_SCAN,
    CMD_CONNECT,
    CMD_FORGET,
    CMD_QUIT
} WifiCmdKind;

typedef struct {
    WifiCmdKind kind;
    int         enabled;
    int         saved_id;
    BtWifiSec   sec;
    int         pmf_required;
    char        ssid[64];
    char        psk[128];
} WifiCmd;

#define CMD_Q_CAP 16

typedef struct {
    int  fd;
    char local_path[108];
} WpaCtrl;

typedef struct {
    int  id;
    char ssid[64];
} SavedNet;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static BtWifiSnapshot  g_snap;
static WifiCmd         g_cmd_q[CMD_Q_CAP];
static int             g_cmd_head = 0;
static int             g_cmd_tail = 0;
static int             g_cmd_count = 0;
static int             g_wake_pipe[2] = { -1, -1 };
static pthread_t       g_thr;
static int             g_started = 0;
static int             g_stop_flag = 0;
static int             g_cancel_flag = 0;
static uint32_t        g_sock_seq = 0;

/* Worker-only state */
static WpaCtrl         g_ctrl_cmd = { -1, "" };
static WpaCtrl         g_ctrl_ev  = { -1, "" };
static int             g_ev_attached = 0;
static int             g_scan_pending = 0;
static uint64_t        g_scan_deadline_ms = 0;
static int             g_had_connected = 0;
static char            g_last_conn_ssid[64] = "";

/* =========================================================================
 * Small helpers
 * ========================================================================= */

static uint64_t mono_ms_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void sleep_ms(int ms) {
    if (ms <= 0) return;
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static void wake_worker(void) {
    if (g_wake_pipe[1] >= 0) {
        char b = 1;
        ssize_t r = write(g_wake_pipe[1], &b, 1);
        (void)r;
    }
}

static void drain_wake_pipe(void) {
    if (g_wake_pipe[0] < 0) return;
    char buf[64];
    while (read(g_wake_pipe[0], buf, sizeof(buf)) > 0) {}
}

static void unescape_wpa_ssid(const char *src, char *dst, size_t dst_sz) {
    size_t di = 0;
    for (size_t si = 0; src[si] && di + 1 < dst_sz; si++) {
        if (src[si] == '\\' && src[si + 1] == 'x' &&
            isxdigit((unsigned char)src[si + 2]) && isxdigit((unsigned char)src[si + 3])) {
            char hx[3] = { src[si + 2], src[si + 3], '\0' };
            unsigned int v = (unsigned int)strtoul(hx, NULL, 16);
            dst[di++] = (char)(v ? v : ' ');
            si += 3;
        } else if (src[si] == '\\' && src[si + 1]) {
            char nc = src[si + 1];
            if (nc == 't') { dst[di++] = '\t'; si++; }
            else if (nc == '"' || nc == '\\') { dst[di++] = nc; si++; }
            else dst[di++] = src[si];
        } else {
            dst[di++] = src[si];
        }
    }
    dst[di] = '\0';
}

static void format_wpa_hex_ssid(const char *s, char *out, size_t out_sz) {
    size_t pos = 0;
    for (size_t i = 0; s[i] && pos + 2 < out_sz; i++) {
        snprintf(out + pos, out_sz - pos, "%02x", (unsigned char)s[i]);
        pos += 2;
    }
    out[pos] = '\0';
}

static int format_wpa_psk(const char *s, char *out, size_t out_sz) {
    size_t len = strlen(s);
    if (len == 64) {
        int all_hex = 1;
        for (size_t i = 0; i < 64; i++) {
            if (!isxdigit((unsigned char)s[i])) { all_hex = 0; break; }
        }
        if (all_hex) {
            if (len >= out_sz) return -1;
            memcpy(out, s, 65);
            return 0;
        }
    }
    int need_printf = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20u || c == 0x7fu) return -1;
        if (c == '"' || c == '\\') need_printf = 1;
    }
    size_t pos = 0;
    if (out_sz < 5) return -1;
    if (need_printf) out[pos++] = 'P';
    out[pos++] = '"';
    for (size_t i = 0; i < len; i++) {
        if ((s[i] == '"' || s[i] == '\\') && pos + 2 >= out_sz) return -1;
        if (s[i] == '"' || s[i] == '\\') out[pos++] = '\\';
        if (pos + 2 >= out_sz) return -1;
        out[pos++] = s[i];
    }
    out[pos++] = '"';
    out[pos] = '\0';
    return 0;
}

/* =========================================================================
 * Security flag parsing (exported for unit tests)
 * ========================================================================= */

void wifi_parse_ap_flags(const char *flags, BtWifiSec *out_sec,
                         int *out_pmf_req, int *out_secured) {
    if (!flags) flags = "";
    int has_sae = (strstr(flags, "SAE") != NULL || strstr(flags, "WPA3") != NULL);
    int has_psk = (strstr(flags, "WPA2-PSK") != NULL ||
                   strstr(flags, "WPA-PSK") != NULL ||
                   strstr(flags, "PSK+SAE") != NULL ||
                   strstr(flags, "PSK-") != NULL);
    int has_unk_wpa2 = (strstr(flags, "WPA2--") != NULL || strstr(flags, "RSN--") != NULL);
    int has_eap = (strstr(flags, "EAP") != NULL);
    int has_wep = (strstr(flags, "WEP") != NULL);
    int pmf_req = (strstr(flags, "MFPR") != NULL || strstr(flags, "PMF-REQUIRED") != NULL);

    BtWifiSec sec;
    if (has_sae && has_psk)           sec = BT_WIFI_SEC_WPA2_WPA3;
    else if (has_sae && !has_psk)     sec = BT_WIFI_SEC_WPA3_ONLY;
    else if (has_psk)                 sec = BT_WIFI_SEC_WPA2;
    else if (has_eap)                 sec = BT_WIFI_SEC_EAP;
    else if (has_unk_wpa2)            sec = BT_WIFI_SEC_WPA3_ONLY; /* wpa_supplicant 2.6 hides SAE/OWE AKM */
    else if (has_wep)                 sec = BT_WIFI_SEC_WEP;
    else                              sec = BT_WIFI_SEC_OPEN;

    if (out_sec)     *out_sec = sec;
    if (out_pmf_req) *out_pmf_req = pmf_req;
    if (out_secured) *out_secured = (sec != BT_WIFI_SEC_OPEN);
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int wifi_parse_rsn_ie(const char *ie_hex, BtWifiSec *out_sec,
                      int *out_pmf_req, int *out_secured) {
    if (!ie_hex || !ie_hex[0]) return 0;
    unsigned char raw[1024];
    size_t len = 0;
    for (size_t i = 0; ie_hex[i] && ie_hex[i + 1] && len < sizeof(raw); i += 2) {
        int hi = hex_nibble(ie_hex[i]);
        int lo = hex_nibble(ie_hex[i + 1]);
        if (hi < 0 || lo < 0) break;
        raw[len++] = (unsigned char)((hi << 4) | lo);
    }

    size_t pos = 0;
    while (pos + 2 <= len) {
        unsigned char eid = raw[pos];
        size_t elen = raw[pos + 1];
        size_t pay = pos + 2;
        if (pay + elen > len) break;
        if (eid == 0x30u && elen >= 8) {
            size_t p = pay;
            size_t end = pay + elen;
            /* Version (2B) + Group Cipher Suite (4B) */
            p += 6;
            if (p + 2 > end) return 0;
            size_t pw_cnt = (size_t)raw[p] | ((size_t)raw[p + 1] << 8);
            p += 2;
            if (p + pw_cnt * 4u > end) return 0;
            p += pw_cnt * 4u;
            if (p + 2 > end) return 0;
            size_t akm_cnt = (size_t)raw[p] | ((size_t)raw[p + 1] << 8);
            p += 2;
            if (p + akm_cnt * 4u > end) return 0;

            int has_psk = 0, has_sae = 0, has_eap = 0;
            for (size_t k = 0; k < akm_cnt; k++) {
                const unsigned char *s = raw + p + k * 4u;
                if (s[0] == 0x00u && s[1] == 0x0fu && s[2] == 0xacu) {
                    unsigned char t = s[3];
                    if (t == 2 || t == 4 || t == 6) has_psk = 1;
                    else if (t == 8 || t == 9 || t == 18 || t == 24 || t == 25) has_sae = 1;
                    else if (t == 1 || t == 3 || t == 5 || t == 11 || t == 12 || t == 13) has_eap = 1;
                }
            }
            p += akm_cnt * 4u;

            int pmf_req = 0;
            if (p + 2 <= end) {
                unsigned int caps = (unsigned int)raw[p] | ((unsigned int)raw[p + 1] << 8);
                pmf_req = (caps & 0x0040u) ? 1 : 0; /* bit 6 = MFPR */
            }

            BtWifiSec sec;
            if (has_sae && has_psk)                                 sec = BT_WIFI_SEC_WPA2_WPA3;
            else if (has_sae || (!has_psk && !has_eap && akm_cnt > 0)) sec = BT_WIFI_SEC_WPA3_ONLY;
            else if (has_psk)                                       sec = BT_WIFI_SEC_WPA2;
            else if (has_eap)                                       sec = BT_WIFI_SEC_EAP;
            else                                                    sec = BT_WIFI_SEC_OPEN;

            if (out_sec)     *out_sec = sec;
            if (out_pmf_req) *out_pmf_req = pmf_req;
            if (out_secured) *out_secured = (sec != BT_WIFI_SEC_OPEN);
            return 1;
        }
        pos = pay + elen;
    }
    return 0;
}

static int ap_is_compatible(const BtWifiAp *ap) {
    if (!ap) return 0;
    if (ap->sec == BT_WIFI_SEC_WPA3_ONLY || ap->sec == BT_WIFI_SEC_EAP) return 0;
    if (ap->pmf_required && ap->sec != BT_WIFI_SEC_OPEN) return 0;
    return 1;
}

/* =========================================================================
 * Snapshot helpers
 * ========================================================================= */

static void emit_event_locked(BtWifiEventKind kind, BtWifiErr err,
                              const char *ssid, const char *ip) {
    g_snap.event_kind = kind;
    g_snap.event_err  = err;
    snprintf(g_snap.event_ssid, sizeof(g_snap.event_ssid), "%s", ssid ? ssid : "");
    snprintf(g_snap.event_ip,   sizeof(g_snap.event_ip),   "%s", ip ? ip : "");
    g_snap.event_seq++;
    g_snap.state_seq++;
}

static void set_phase(BtWifiPhase phase, BtWifiErr err, const char *target_ssid) {
    pthread_mutex_lock(&g_mu);
    int changed = (g_snap.phase != phase || g_snap.last_err != err ||
                   (target_ssid && strcmp(g_snap.target_ssid, target_ssid) != 0));
    g_snap.phase = phase;
    g_snap.last_err = err;
    if (target_ssid) {
        snprintf(g_snap.target_ssid, sizeof(g_snap.target_ssid), "%s", target_ssid);
    }
    if (changed) g_snap.state_seq++;
    pthread_mutex_unlock(&g_mu);
}

static void set_scanning(int scanning) {
    pthread_mutex_lock(&g_mu);
    if (g_snap.scanning != scanning) {
        g_snap.scanning = scanning;
        g_snap.state_seq++;
    }
    pthread_mutex_unlock(&g_mu);
}

static int is_cancelled_or_stopping(void) {
    return __atomic_load_n(&g_cancel_flag, __ATOMIC_ACQUIRE) ||
           __atomic_load_n(&g_stop_flag, __ATOMIC_ACQUIRE);
}

static int is_stopping(void) {
    return __atomic_load_n(&g_stop_flag, __ATOMIC_ACQUIRE);
}

/* =========================================================================
 * Minimal system helpers (zero-fork ioctl preferred on device)
 * ========================================================================= */

#if !BT_WIFI_MOCK_SYS
static int run_cmd_timeout(const char *const argv[], int timeout_ms) {
    pid_t pid = fork();
    if (pid == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDOUT_FILENO);
            dup2(dn, STDERR_FILENO);
            if (dn > 2) close(dn);
        }
        for (int fd = 3; fd < 256; fd++) close(fd);
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    if (pid < 0) return -1;
    uint64_t deadline = mono_ms_now() + (uint64_t)timeout_ms;
    int st = 0;
    for (;;) {
        pid_t w = waitpid(pid, &st, WNOHANG);
        if (w == pid) return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        if (w < 0 && errno != EINTR) return -1;
        if (mono_ms_now() >= deadline) {
            kill(pid, SIGKILL);
            while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
            return -1;
        }
        sleep_ms(20);
    }
}

static void spawn_bg_cmd(const char *const argv[]) {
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
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
}

static int iface_set_up(int up) {
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd >= 0) {
        struct ifreq ifr;
        memset(&ifr, 0, sizeof(ifr));
        snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", BT_WIFI_IFACE);
        if (ioctl(fd, SIOCGIFFLAGS, &ifr) == 0) {
            if (up) ifr.ifr_flags |= IFF_UP;
            else    ifr.ifr_flags &= (short)~IFF_UP;
            int rc = ioctl(fd, SIOCSIFFLAGS, &ifr);
            close(fd);
            if (rc == 0) return 0;
        } else {
            close(fd);
        }
    }
    const char *argv[] = { "/sbin/ifconfig", BT_WIFI_IFACE, up ? "up" : "down", NULL };
    return run_cmd_timeout(argv, 2000);
}

static void iface_clear_ipv4(void) {
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd >= 0) {
        struct ifreq ifr;
        memset(&ifr, 0, sizeof(ifr));
        snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", BT_WIFI_IFACE);
        struct sockaddr_in *sin = (struct sockaddr_in *)&ifr.ifr_addr;
        sin->sin_family = AF_INET;
        sin->sin_addr.s_addr = 0;
        int rc = ioctl(fd, SIOCSIFADDR, &ifr);
        close(fd);
        if (rc == 0) return;
    }
    const char *argv[] = { "/sbin/ifconfig", BT_WIFI_IFACE, "0.0.0.0", NULL };
    (void)run_cmd_timeout(argv, 1500);
}

static int iface_get_ipv4(char *out, size_t out_sz) {
    if (!out || out_sz == 0) return -1;
    out[0] = '\0';
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", BT_WIFI_IFACE);
    int rc = ioctl(fd, SIOCGIFADDR, &ifr);
    close(fd);
    if (rc != 0) return -1;
    struct sockaddr_in *sin = (struct sockaddr_in *)&ifr.ifr_addr;
    if (sin->sin_addr.s_addr == 0) return -1;
    if (!inet_ntop(AF_INET, &sin->sin_addr, out, (socklen_t)out_sz)) return -1;
    if (!out[0] || strcmp(out, "0.0.0.0") == 0) {
        out[0] = '\0';
        return -1;
    }
    return 0;
}

static int find_pid_by_comm_substr(const char *substr) {
    DIR *d = opendir("/proc");
    if (!d) return -1;
    struct dirent *e;
    int found = -1;
    while ((e = readdir(d)) != NULL) {
        if (!isdigit((unsigned char)e->d_name[0])) continue;
        int pid = atoi(e->d_name);
        if (pid <= 1) continue;
        char p[64], cmd[256];
        snprintf(p, sizeof(p), "/proc/%d/cmdline", pid);
        int fd = open(p, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t n = read(fd, cmd, sizeof(cmd) - 1);
        close(fd);
        if (n <= 0) continue;
        for (ssize_t i = 0; i < n; i++) if (cmd[i] == '\0') cmd[i] = ' ';
        cmd[n] = '\0';
        if (strstr(cmd, substr) != NULL) {
            found = pid;
            break;
        }
    }
    closedir(d);
    return found;
}

static void kill_all_by_name(const char *name, int sig) {
    DIR *d = opendir("/proc");
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!isdigit((unsigned char)e->d_name[0])) continue;
        int pid = atoi(e->d_name);
        if (pid <= 1) continue;
        char p[64], comm[64];
        snprintf(p, sizeof(p), "/proc/%d/comm", pid);
        int fd = open(p, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t n = read(fd, comm, sizeof(comm) - 1);
        close(fd);
        if (n <= 0) continue;
        comm[n] = '\0';
        comm[strcspn(comm, "\r\n")] = '\0';
        if (strcmp(comm, name) == 0) (void)kill((pid_t)pid, sig);
    }
    closedir(d);
}

static void trigger_dhcp_and_ssh(void) {
    int dhcp_pid = find_pid_by_comm_substr("udhcpc");
    if (dhcp_pid > 1) {
        /* Renew immediately with zero fork overhead */
        if (kill((pid_t)dhcp_pid, SIGUSR1) != 0) {
            dhcp_pid = -1;
        }
    }
    if (dhcp_pid <= 1) {
        const char *dhcp[] = {
            "/sbin/udhcpc", "-i", BT_WIFI_IFACE, "-S", "-t", "4", "-T", "2", "-A", "2", "-b", NULL
        };
        spawn_bg_cmd(dhcp);
    }
    if (find_pid_by_comm_substr("dropbear") <= 1 &&
        access("/mnt/SDCARD/System/starts/sshd_boot.sh", F_OK) == 0) {
        const char *ssh_cmd[] = {
            "/bin/sh", "/mnt/SDCARD/System/starts/sshd_boot.sh", NULL
        };
        spawn_bg_cmd(ssh_cmd);
    }
}

static int sys_wifi_is_blocked(void) {
    return bp_wifi_is_blocked();
}

static void sys_wifi_set_blocked(int blocked) {
    bp_wifi_set_blocked(blocked);
}

#else /* BT_WIFI_MOCK_SYS */

static void iface_clear_ipv4(void) {}
static int iface_get_ipv4(char *out, size_t out_sz) {
    if (out && out_sz > 0) out[0] = '\0';
    return -1;
}
static void trigger_dhcp_and_ssh(void) {}
static int sys_wifi_is_blocked(void) { return 0; }

#endif /* BT_WIFI_MOCK_SYS */

/* =========================================================================
 * Direct AF_UNIX SOCK_DGRAM wpa_ctrl client
 * ========================================================================= */

static void wpa_close(WpaCtrl *c) {
    if (!c) return;
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    if (c->local_path[0]) {
        unlink(c->local_path);
        c->local_path[0] = '\0';
    }
}

static int wpa_open(WpaCtrl *c, char tag) {
    wpa_close(c);
    char dest_path[108];
    int dn = snprintf(dest_path, sizeof(dest_path), "%s/%s", BT_WIFI_CTRL_DIR, BT_WIFI_IFACE);
    if (dn <= 0 || (size_t)dn >= sizeof(dest_path)) return -1;

    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;

    uint32_t seq = __atomic_add_fetch(&g_sock_seq, 1u, __ATOMIC_RELAXED);
    struct sockaddr_un local;
    memset(&local, 0, sizeof(local));
    local.sun_family = AF_UNIX;
    snprintf(local.sun_path, sizeof(local.sun_path),
             "/tmp/btd_wpa_%c_%ld_%u.sock", tag, (long)getpid(), (unsigned)seq);
    unlink(local.sun_path);

    if (bind(fd, (struct sockaddr *)&local, sizeof(local)) < 0) {
        close(fd);
        return -1;
    }
    (void)chmod(local.sun_path, 0660);

    struct sockaddr_un dest;
    memset(&dest, 0, sizeof(dest));
    dest.sun_family = AF_UNIX;
    snprintf(dest.sun_path, sizeof(dest.sun_path), "%s", dest_path);

    if (connect(fd, (struct sockaddr *)&dest, sizeof(dest)) < 0) {
        close(fd);
        unlink(local.sun_path);
        return -1;
    }

    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);

    c->fd = fd;
    snprintf(c->local_path, sizeof(c->local_path), "%s", local.sun_path);
    return 0;
}

static int wpa_req_on(WpaCtrl *c, const char *cmd, char *reply, size_t reply_sz) {
    if (reply && reply_sz > 0) reply[0] = '\0';
    if (!c || c->fd < 0 || !cmd) return -1;

    /* Flush any stale unread replies */
    char drain[512];
    while (recv(c->fd, drain, sizeof(drain), MSG_DONTWAIT) > 0) {}

    size_t clen = strlen(cmd);
    if (send(c->fd, cmd, clen, MSG_NOSIGNAL) < 0) {
        return -1;
    }

    uint64_t deadline = mono_ms_now() + (uint64_t)BT_WIFI_CTRL_TIMEOUT_MS;
    char buf[8192];
    for (;;) {
        uint64_t now = mono_ms_now();
        if (now >= deadline) return -1;
        int wait_ms = (int)(deadline - now);
        struct pollfd pfd = { c->fd, POLLIN, 0 };
        int pr = poll(&pfd, 1, wait_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (pr == 0) return -1;
        ssize_t n = recv(c->fd, buf, sizeof(buf) - 1, 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
            return -1;
        }
        buf[n] = '\0';
        /* Skip unsolicited event messages prefixed with '<N>' */
        if (buf[0] == '<' && isdigit((unsigned char)buf[1])) {
            continue;
        }
        if (reply && reply_sz > 0) {
            size_t cp = (size_t)n;
            if (cp >= reply_sz) cp = reply_sz - 1;
            memcpy(reply, buf, cp);
            reply[cp] = '\0';
        }
        return 0;
    }
}

static void wpa_close_both(void) {
    if (g_ctrl_ev.fd >= 0 && g_ev_attached) {
        char rep[32];
        (void)wpa_req_on(&g_ctrl_ev, "DETACH", rep, sizeof(rep));
    }
    g_ev_attached = 0;
    wpa_close(&g_ctrl_ev);
    wpa_close(&g_ctrl_cmd);
}

static int wpa_ensure_connected(void) {
    if (g_ctrl_cmd.fd >= 0) {
        char rep[64];
        if (wpa_req_on(&g_ctrl_cmd, "PING", rep, sizeof(rep)) == 0 &&
            strstr(rep, "PONG") != NULL) {
            if (g_ctrl_ev.fd < 0) {
                if (wpa_open(&g_ctrl_ev, 'e') == 0) {
                    char r2[32];
                    if (wpa_req_on(&g_ctrl_ev, "ATTACH", r2, sizeof(r2)) == 0 &&
                        strstr(r2, "OK") != NULL) {
                        g_ev_attached = 1;
                    } else {
                        wpa_close(&g_ctrl_ev);
                    }
                }
            }
            return 0;
        }
        wpa_close_both();
    }

    if (wpa_open(&g_ctrl_cmd, 'c') != 0) return -1;
    char rep[64];
    if (wpa_req_on(&g_ctrl_cmd, "PING", rep, sizeof(rep)) != 0 ||
        strstr(rep, "PONG") == NULL) {
        wpa_close(&g_ctrl_cmd);
        return -1;
    }
    if (wpa_open(&g_ctrl_ev, 'e') == 0) {
        char r2[32];
        if (wpa_req_on(&g_ctrl_ev, "ATTACH", r2, sizeof(r2)) == 0 &&
            strstr(r2, "OK") != NULL) {
            g_ev_attached = 1;
        } else {
            wpa_close(&g_ctrl_ev);
        }
    }
    return 0;
}

static int wpa_cmd(const char *cmd, char *reply, size_t reply_sz) {
    if (wpa_ensure_connected() != 0) return -1;
    if (wpa_req_on(&g_ctrl_cmd, cmd, reply, reply_sz) == 0) return 0;
    wpa_close_both();
    if (wpa_ensure_connected() != 0) return -1;
    return wpa_req_on(&g_ctrl_cmd, cmd, reply, reply_sz);
}

static int ensure_daemons(void) {
    /* Zero-fork fast path */
    if (wpa_ensure_connected() == 0) {
        return 0;
    }
#if BT_WIFI_MOCK_SYS
    return -1;
#else
    sys_wifi_set_blocked(0);
    (void)iface_set_up(1);
    mkdir("/etc/wifi", 0755);
    mkdir(BT_WIFI_CTRL_DIR, 0750);

    char sock_path[128];
    snprintf(sock_path, sizeof(sock_path), "%s/%s", BT_WIFI_CTRL_DIR, BT_WIFI_IFACE);
    if (access(sock_path, F_OK) != 0 || find_pid_by_comm_substr("wpa_supplicant") <= 1) {
        const char *wpa[] = {
            "/usr/sbin/wpa_supplicant", "-B", "-D", "nl80211",
            "-i" BT_WIFI_IFACE, "-c", "/etc/wifi/wpa_supplicant.conf",
            "-O", BT_WIFI_CTRL_DIR, NULL
        };
        (void)run_cmd_timeout(wpa, 4000);
    }

    for (int i = 0; i < 60 && !is_stopping(); i++) {
        if (wpa_ensure_connected() == 0) return 0;
        sleep_ms(25);
    }
    return -1;
#endif
}

/* =========================================================================
 * Query & parsing helpers
 * ========================================================================= */

static int query_status(BtWifiStatus *out) {
    memset(out, 0, sizeof(*out));
    out->enabled = !sys_wifi_is_blocked();

    char buf[1536];
    if (wpa_ensure_connected() != 0 || wpa_req_on(&g_ctrl_cmd, "STATUS", buf, sizeof(buf)) != 0) {
        snprintf(out->state, sizeof(out->state), "OFF");
        return -1;
    }
    out->enabled = 1;

    char *save = NULL;
    for (char *ln = strtok_r(buf, "\r\n", &save); ln; ln = strtok_r(NULL, "\r\n", &save)) {
        if (strncmp(ln, "ssid=", 5) == 0) {
            unescape_wpa_ssid(ln + 5, out->ssid, sizeof(out->ssid));
        } else if (strncmp(ln, "ip_address=", 11) == 0) {
            snprintf(out->ip, sizeof(out->ip), "%s", ln + 11);
        } else if (strncmp(ln, "wpa_state=", 10) == 0) {
            snprintf(out->state, sizeof(out->state), "%s", ln + 10);
        } else if (strncmp(ln, "freq=", 5) == 0) {
            out->freq = atoi(ln + 5);
        }
    }

    if (!out->ip[0] || strcmp(out->ip, "0.0.0.0") == 0) {
        char ip_tmp[32];
        if (iface_get_ipv4(ip_tmp, sizeof(ip_tmp)) == 0) {
            snprintf(out->ip, sizeof(out->ip), "%s", ip_tmp);
        }
    }

    if (strcmp(out->state, "COMPLETED") == 0) {
        out->connected = 1;
        char sig_buf[256];
        if (wpa_req_on(&g_ctrl_cmd, "SIGNAL_POLL", sig_buf, sizeof(sig_buf)) == 0) {
            char *s2 = NULL;
            for (char *ln = strtok_r(sig_buf, "\r\n", &s2); ln; ln = strtok_r(NULL, "\r\n", &s2)) {
                if (strncmp(ln, "RSSI=", 5) == 0) out->rssi = atoi(ln + 5);
                else if (strncmp(ln, "FREQUENCY=", 10) == 0 && !out->freq) out->freq = atoi(ln + 10);
            }
        }
    }
    return 0;
}

static int load_saved_networks(SavedNet *out, int max_n) {
    if (!out || max_n <= 0) return 0;
    char buf[4096];
    if (wpa_cmd("LIST_NETWORKS", buf, sizeof(buf)) != 0) return 0;

    int count = 0;
    char *save = NULL;
    int first = 1;
    for (char *ln = strtok_r(buf, "\r\n", &save); ln && count < max_n; ln = strtok_r(NULL, "\r\n", &save)) {
        if (first) {
            first = 0;
            if (strncmp(ln, "network id", 10) == 0) continue;
        }
        char *t1 = strchr(ln, '\t');
        if (!t1) continue;
        *t1 = '\0';
        char *ssid_tok = t1 + 1;
        char *t2 = strchr(ssid_tok, '\t');
        if (t2) *t2 = '\0';

        char *ep = NULL;
        long id = strtol(ln, &ep, 10);
        if (ep == ln || id < 0) continue;

        unescape_wpa_ssid(ssid_tok, out[count].ssid, sizeof(out[count].ssid));
        if (!out[count].ssid[0]) continue;
        out[count].id = (int)id;
        count++;
    }
    return count;
}

static int find_saved_id_by_ssid(const char *ssid) {
    SavedNet nets[64];
    int n = load_saved_networks(nets, 64);
    for (int i = 0; i < n; i++) {
        if (strcmp(nets[i].ssid, ssid) == 0) return nets[i].id;
    }
    return -1;
}

static int cmp_ap(const void *a, const void *b) {
    const BtWifiAp *pa = (const BtWifiAp *)a;
    const BtWifiAp *pb = (const BtWifiAp *)b;
    if (pa->connected != pb->connected) return pb->connected - pa->connected;
    if (pa->saved != pb->saved)         return pb->saved - pa->saved;
    return pb->rssi - pa->rssi;
}

static int refresh_ap_list(void) {
    char buf[8192];
    if (wpa_cmd("SCAN_RESULTS", buf, sizeof(buf)) != 0) return 0;

    SavedNet saved[64];
    int saved_n = load_saved_networks(saved, 64);

    char cur_ssid[64] = "";
    int  cur_conn = 0;
    pthread_mutex_lock(&g_mu);
    cur_conn = g_snap.status.connected;
    snprintf(cur_ssid, sizeof(cur_ssid), "%s", g_snap.status.ssid);
    pthread_mutex_unlock(&g_mu);

    BtWifiAp list[BT_MAX_WIFI_APS];
    memset(list, 0, sizeof(list));
    int count = 0;

    char *save = NULL;
    for (char *ln = strtok_r(buf, "\r\n", &save); ln; ln = strtok_r(NULL, "\r\n", &save)) {
        if (strncmp(ln, "bssid", 5) == 0) continue;
        /* bssid \t freq \t signal \t flags \t ssid */
        char *t1 = strchr(ln, '\t'); if (!t1) continue;
        *t1 = '\0';
        const char *bssid = ln;
        char *t2 = strchr(t1 + 1, '\t'); if (!t2) continue;
        char *t3 = strchr(t2 + 1, '\t'); if (!t3) continue;
        char *t4 = strchr(t3 + 1, '\t'); if (!t4) continue;

        int freq = atoi(t1 + 1);
        int rssi = atoi(t2 + 1);
        *t4 = '\0';
        const char *flags = t3 + 1;
        const char *raw_ssid = t4 + 1;
        if (!raw_ssid[0]) continue;

        char ssid[64];
        unescape_wpa_ssid(raw_ssid, ssid, sizeof(ssid));
        if (!ssid[0]) continue;

        BtWifiAp cand;
        memset(&cand, 0, sizeof(cand));
        snprintf(cand.ssid, sizeof(cand.ssid), "%s", ssid);
        cand.rssi = rssi;
        cand.freq = freq;
        wifi_parse_ap_flags(flags, &cand.sec, &cand.pmf_required, &cand.secured);
        if (bssid[0] && (strstr(flags, "WPA2") != NULL || strstr(flags, "RSN") != NULL)) {
            char bcmd[64], bbuf[4096];
            snprintf(bcmd, sizeof(bcmd), "BSS %s", bssid);
            if (wpa_cmd(bcmd, bbuf, sizeof(bbuf)) == 0) {
                char *ie_ln = strstr(bbuf, "\nie=");
                if (!ie_ln && strncmp(bbuf, "ie=", 3) == 0) ie_ln = bbuf;
                else if (ie_ln) ie_ln++;
                if (ie_ln) {
                    char *ie_val = ie_ln + 3;
                    ie_val[strcspn(ie_val, "\r\n")] = '\0';
                    (void)wifi_parse_rsn_ie(ie_val, &cand.sec, &cand.pmf_required, &cand.secured);
                }
            }
        }
        cand.saved_id = -1;
        for (int s = 0; s < saved_n; s++) {
            if (strcmp(saved[s].ssid, ssid) == 0) {
                cand.saved = 1;
                cand.saved_id = saved[s].id;
                break;
            }
        }
        if (cur_conn && cur_ssid[0] && strcmp(cur_ssid, ssid) == 0) {
            cand.connected = 1;
        }

        int dup = -1;
        for (int i = 0; i < count; i++) {
            if (strcmp(list[i].ssid, ssid) == 0) { dup = i; break; }
        }
        if (dup >= 0) {
            int old_ok = ap_is_compatible(&list[dup]);
            int new_ok = ap_is_compatible(&cand);
            /* Prefer compatible BSSID over incompatible; otherwise stronger RSSI */
            if ((!old_ok && new_ok) || (old_ok == new_ok && cand.rssi > list[dup].rssi)) {
                list[dup] = cand;
            }
        } else if (count < BT_MAX_WIFI_APS) {
            list[count++] = cand;
        }
    }

    if (count > 1) qsort(list, (size_t)count, sizeof(list[0]), cmp_ap);

    pthread_mutex_lock(&g_mu);
    memcpy(g_snap.aps, list, (size_t)count * sizeof(list[0]));
    g_snap.ap_count = count;
    g_snap.state_seq++;
    pthread_mutex_unlock(&g_mu);
    return count;
}

static void refresh_status_and_detect_change(int emit_changes) {
    BtWifiStatus st;
    (void)query_status(&st);

    pthread_mutex_lock(&g_mu);
    int was_conn = g_had_connected;
    char prev_ssid[64];
    snprintf(prev_ssid, sizeof(prev_ssid), "%s", g_last_conn_ssid);

    int changed = (memcmp(&g_snap.status, &st, sizeof(st)) != 0);
    g_snap.status = st;

    if (st.connected) {
        g_had_connected = 1;
        snprintf(g_last_conn_ssid, sizeof(g_last_conn_ssid), "%s", st.ssid);
        if (emit_changes && (!was_conn || strcmp(prev_ssid, st.ssid) != 0) &&
            g_snap.phase != BT_WIFI_CONNECTING &&
            g_snap.phase != BT_WIFI_AUTHENTICATING &&
            g_snap.phase != BT_WIFI_OBTAINING_IP) {
            g_snap.phase = BT_WIFI_CONNECTED;
            g_snap.last_err = BT_WIFI_ERR_NONE;
            emit_event_locked(BT_WIFI_EV_CONNECTED, BT_WIFI_ERR_NONE, st.ssid, st.ip);
        }
    } else {
        g_had_connected = 0;
        g_last_conn_ssid[0] = '\0';
        if (emit_changes && was_conn &&
            g_snap.phase != BT_WIFI_DISABLING &&
            g_snap.phase != BT_WIFI_CONNECTING &&
            g_snap.phase != BT_WIFI_AUTHENTICATING &&
            g_snap.phase != BT_WIFI_OBTAINING_IP) {
            g_snap.phase = BT_WIFI_IDLE;
            emit_event_locked(BT_WIFI_EV_DISCONNECTED, BT_WIFI_ERR_NONE, prev_ssid, "");
        }
    }

    if (changed) g_snap.state_seq++;
    pthread_mutex_unlock(&g_mu);
}

/* =========================================================================
 * Event socket draining
 * ========================================================================= */

static int poll_ev_msg(char *buf, size_t buf_sz) {
    if (g_ctrl_ev.fd < 0 || !buf || buf_sz < 2) return 0;
    ssize_t n = recv(g_ctrl_ev.fd, buf, buf_sz - 1, MSG_DONTWAIT);
    if (n <= 0) return 0;
    buf[n] = '\0';
    return 1;
}

static void handle_idle_event(const char *msg) {
    if (strstr(msg, "CTRL-EVENT-SCAN-RESULTS") != NULL) {
        g_scan_pending = 0;
        (void)refresh_ap_list();
        set_scanning(0);
        pthread_mutex_lock(&g_mu);
        emit_event_locked(BT_WIFI_EV_SCAN_DONE, BT_WIFI_ERR_NONE, "", "");
        pthread_mutex_unlock(&g_mu);
    } else if (strstr(msg, "CTRL-EVENT-CONNECTED") != NULL ||
               strstr(msg, "CTRL-EVENT-DISCONNECTED") != NULL) {
        refresh_status_and_detect_change(1);
    }
}

static void drain_idle_events(void) {
    char ev[512];
    while (poll_ev_msg(ev, sizeof(ev))) {
        handle_idle_event(ev);
    }
}

/* =========================================================================
 * Operations executed by worker thread
 * ========================================================================= */

static void do_set_enabled(int enabled) {
    if (enabled) {
        set_phase(BT_WIFI_ENABLING, BT_WIFI_ERR_NONE, "");
        if (ensure_daemons() != 0) {
            set_phase(BT_WIFI_FAILED, BT_WIFI_ERR_DAEMON, "");
            pthread_mutex_lock(&g_mu);
            emit_event_locked(BT_WIFI_EV_FAILED, BT_WIFI_ERR_DAEMON, "", "");
            pthread_mutex_unlock(&g_mu);
            return;
        }
        char rep[64];
        (void)wpa_cmd("RECONNECT", rep, sizeof(rep));
        refresh_status_and_detect_change(0);
        if (g_snap.status.connected) trigger_dhcp_and_ssh();
        set_phase(g_snap.status.connected ? BT_WIFI_CONNECTED : BT_WIFI_IDLE, BT_WIFI_ERR_NONE, "");
        pthread_mutex_lock(&g_mu);
        emit_event_locked(BT_WIFI_EV_ENABLED, BT_WIFI_ERR_NONE, "", "");
        pthread_mutex_unlock(&g_mu);
    } else {
        set_phase(BT_WIFI_DISABLING, BT_WIFI_ERR_NONE, "");
        g_scan_pending = 0;
        set_scanning(0);
        wpa_close_both();
#if !BT_WIFI_MOCK_SYS
        kill_all_by_name("wpa_supplicant", SIGTERM);
        char sock_path[128];
        snprintf(sock_path, sizeof(sock_path), "%s/%s", BT_WIFI_CTRL_DIR, BT_WIFI_IFACE);
        for (int i = 0; i < 8 && access(sock_path, F_OK) == 0; i++) {
            sleep_ms(60);
        }
        unlink(sock_path);
        kill_all_by_name("udhcpc", SIGKILL);
        (void)iface_set_up(0);
        sys_wifi_set_blocked(1);
#endif
        pthread_mutex_lock(&g_mu);
        memset(&g_snap.status, 0, sizeof(g_snap.status));
        g_snap.status.enabled = 0;
        snprintf(g_snap.status.state, sizeof(g_snap.status.state), "OFF");
        g_snap.ap_count = 0;
        g_had_connected = 0;
        g_last_conn_ssid[0] = '\0';
        g_snap.phase = BT_WIFI_IDLE;
        g_snap.last_err = BT_WIFI_ERR_NONE;
        emit_event_locked(BT_WIFI_EV_DISABLED, BT_WIFI_ERR_NONE, "", "");
        pthread_mutex_unlock(&g_mu);
    }
}

static void discard_stale_scan_events(void) {
    char ev[512];
    while (poll_ev_msg(ev, sizeof(ev))) {
        if (strstr(ev, "CTRL-EVENT-CONNECTED") != NULL ||
            strstr(ev, "CTRL-EVENT-DISCONNECTED") != NULL) {
            refresh_status_and_detect_change(1);
        }
    }
}

static void do_scan(void) {
    set_scanning(1);
    if (ensure_daemons() != 0) {
        set_scanning(0);
        pthread_mutex_lock(&g_mu);
        emit_event_locked(BT_WIFI_EV_FAILED, BT_WIFI_ERR_DAEMON, "", "");
        pthread_mutex_unlock(&g_mu);
        return;
    }

    char rep[64];
    /* Flush cached BSS entries (stale flags/IEs after router security change; current AP is kept) */
    (void)wpa_cmd("BSS_FLUSH 0", rep, sizeof(rep));
    /* Discard any stale CTRL-EVENT-SCAN-RESULTS already queued on the event socket */
    discard_stale_scan_events();

    int started = 0;
    for (int attempt = 0; attempt < 5 && !is_stopping(); attempt++) {
        if (wpa_cmd("SCAN", rep, sizeof(rep)) == 0 && strstr(rep, "OK") != NULL) {
            started = 1;
            break;
        }
        if (strstr(rep, "FAIL-BUSY") != NULL) {
            sleep_ms(300);
            continue;
        }
        break;
    }

    if (started) {
        g_scan_pending = 1;
        g_scan_deadline_ms = mono_ms_now() + (uint64_t)BT_WIFI_SCAN_TIMEOUT_MS;
    } else {
        /* All retries failed: refresh whatever results are currently available */
        g_scan_pending = 0;
        (void)refresh_ap_list();
        set_scanning(0);
        pthread_mutex_lock(&g_mu);
        emit_event_locked(BT_WIFI_EV_SCAN_DONE, BT_WIFI_ERR_NONE, "", "");
        pthread_mutex_unlock(&g_mu);
    }
}

static void do_forget(int saved_id, const char *ssid) {
    if (ensure_daemons() != 0) return;
    int id = saved_id;
    if (id < 0 && ssid && ssid[0]) id = find_saved_id_by_ssid(ssid);
    if (id < 0) return;

    char cmd[64], rep[64];
    snprintf(cmd, sizeof(cmd), "REMOVE_NETWORK %d", id);
    if (wpa_cmd(cmd, rep, sizeof(rep)) == 0 && strstr(rep, "OK") != NULL) {
        (void)wpa_cmd("SAVE_CONFIG", rep, sizeof(rep));
        refresh_status_and_detect_change(0);
        (void)refresh_ap_list();
        pthread_mutex_lock(&g_mu);
        emit_event_locked(BT_WIFI_EV_FORGOT, BT_WIFI_ERR_NONE, ssid, "");
        pthread_mutex_unlock(&g_mu);
    }
}

static void fail_connect(BtWifiErr err, const char *ssid, int created_new, int net_id) {
    char cmd[64], rep[64];
    if (created_new && net_id >= 0) {
        snprintf(cmd, sizeof(cmd), "REMOVE_NETWORK %d", net_id);
        (void)wpa_cmd(cmd, rep, sizeof(rep));
    }
    set_phase(err == BT_WIFI_ERR_CANCELLED ? BT_WIFI_IDLE : BT_WIFI_FAILED, err, ssid);
    refresh_status_and_detect_change(0);
    if (err != BT_WIFI_ERR_CANCELLED) {
        pthread_mutex_lock(&g_mu);
        emit_event_locked(BT_WIFI_EV_FAILED, err, ssid, "");
        pthread_mutex_unlock(&g_mu);
    }
}

static void do_connect(const WifiCmd *req) {
    const char *ssid = req->ssid;
    const char *psk  = req->psk;

    if (!ssid || !ssid[0]) return;

    /* Pre-flight Wi-Fi 7 / WPA3 / PMF / EAP rejection */
    if (req->sec == BT_WIFI_SEC_WPA3_ONLY) {
        fail_connect(BT_WIFI_ERR_UNSUPPORTED_WPA3, ssid, 0, -1);
        return;
    }
    if (req->sec == BT_WIFI_SEC_EAP) {
        fail_connect(BT_WIFI_ERR_UNSUPPORTED_EAP, ssid, 0, -1);
        return;
    }
    if (req->pmf_required && req->sec != BT_WIFI_SEC_OPEN) {
        fail_connect(BT_WIFI_ERR_PMF_REQUIRED, ssid, 0, -1);
        return;
    }

    __atomic_store_n(&g_cancel_flag, 0, __ATOMIC_RELEASE);
    set_phase(BT_WIFI_CONNECTING, BT_WIFI_ERR_NONE, ssid);

    if (ensure_daemons() != 0) {
        fail_connect(BT_WIFI_ERR_DAEMON, ssid, 0, -1);
        return;
    }

    /* Flush stale scan events before initiating connection */
    discard_stale_scan_events();

    /* Clear previous IPv4 when switching networks so stale IP cannot fake success */
    char cur_ssid[64] = "";
    int cur_conn = 0;
    pthread_mutex_lock(&g_mu);
    cur_conn = g_snap.status.connected;
    snprintf(cur_ssid, sizeof(cur_ssid), "%s", g_snap.status.ssid);
    pthread_mutex_unlock(&g_mu);
    if (!cur_conn || strcmp(cur_ssid, ssid) != 0) {
        iface_clear_ipv4();
    }

    char cmd[320], rep[256];
    int net_id = -1;
    int created_new = 0;
    int use_saved_direct = (req->saved_id >= 0 && (!psk || !psk[0]));

    if (use_saved_direct) {
        net_id = req->saved_id;
    } else {
        net_id = find_saved_id_by_ssid(ssid);
        if (net_id < 0) {
            if (wpa_cmd("ADD_NETWORK", rep, sizeof(rep)) != 0) {
                fail_connect(BT_WIFI_ERR_DAEMON, ssid, 0, -1);
                return;
            }
            char *ep = NULL;
            long id = strtol(rep, &ep, 10);
            if (ep == rep || id < 0) {
                fail_connect(BT_WIFI_ERR_DAEMON, ssid, 0, -1);
                return;
            }
            net_id = (int)id;
            created_new = 1;
        }

        char hex_ssid[140];
        format_wpa_hex_ssid(ssid, hex_ssid, sizeof(hex_ssid));
        snprintf(cmd, sizeof(cmd), "SET_NETWORK %d ssid %s", net_id, hex_ssid);
        if (wpa_cmd(cmd, rep, sizeof(rep)) != 0 || strstr(rep, "OK") == NULL) {
            fail_connect(BT_WIFI_ERR_DAEMON, ssid, created_new, net_id);
            return;
        }

        snprintf(cmd, sizeof(cmd), "SET_NETWORK %d scan_ssid 1", net_id);
        (void)wpa_cmd(cmd, rep, sizeof(rep));

        if (psk && psk[0]) {
            char q_psk[160];
            if (format_wpa_psk(psk, q_psk, sizeof(q_psk)) != 0) {
                fail_connect(BT_WIFI_ERR_WRONG_PASSWORD, ssid, created_new, net_id);
                return;
            }
            snprintf(cmd, sizeof(cmd), "SET_NETWORK %d key_mgmt WPA-PSK", net_id);
            (void)wpa_cmd(cmd, rep, sizeof(rep));
            snprintf(cmd, sizeof(cmd), "SET_NETWORK %d proto RSN WPA", net_id);
            (void)wpa_cmd(cmd, rep, sizeof(rep));
            snprintf(cmd, sizeof(cmd), "SET_NETWORK %d pairwise CCMP TKIP", net_id);
            (void)wpa_cmd(cmd, rep, sizeof(rep));
            snprintf(cmd, sizeof(cmd), "SET_NETWORK %d group CCMP TKIP", net_id);
            (void)wpa_cmd(cmd, rep, sizeof(rep));
            /* Best-effort disable PMF (older wpa_supplicant v2.6 may return FAIL, ignore) */
            snprintf(cmd, sizeof(cmd), "SET_NETWORK %d ieee80211w 0", net_id);
            (void)wpa_cmd(cmd, rep, sizeof(rep));

            snprintf(cmd, sizeof(cmd), "SET_NETWORK %d psk %s", net_id, q_psk);
            if (wpa_cmd(cmd, rep, sizeof(rep)) != 0 || strstr(rep, "OK") == NULL) {
                fail_connect(BT_WIFI_ERR_WRONG_PASSWORD, ssid, created_new, net_id);
                return;
            }
        } else {
            snprintf(cmd, sizeof(cmd), "SET_NETWORK %d key_mgmt NONE", net_id);
            (void)wpa_cmd(cmd, rep, sizeof(rep));
        }
    }

    snprintf(cmd, sizeof(cmd), "ENABLE_NETWORK %d", net_id);
    (void)wpa_cmd(cmd, rep, sizeof(rep));
    snprintf(cmd, sizeof(cmd), "SELECT_NETWORK %d", net_id);
    if (wpa_cmd(cmd, rep, sizeof(rep)) != 0 || strstr(rep, "OK") == NULL) {
        fail_connect(BT_WIFI_ERR_DAEMON, ssid, created_new, net_id);
        return;
    }
    (void)wpa_cmd("RECONNECT", rep, sizeof(rep));

    /* ---- Stage 1: Verify L2 association & authentication ---- */
    uint64_t l2_start = mono_ms_now();
    uint64_t l2_deadline = l2_start + (uint64_t)BT_WIFI_L2_TIMEOUT_MS;
    uint64_t next_status_ms = l2_start + 150ULL;
    int saw_4way = 0;
    int disc_after_4way = 0;
    int l2_ok = 0;
    char initial_ip[32] = "";

    for (;;) {
        if (is_cancelled_or_stopping()) {
            fail_connect(BT_WIFI_ERR_CANCELLED, ssid, created_new, net_id);
            return;
        }
        uint64_t now = mono_ms_now();
        if (now >= l2_deadline) {
            fail_connect(BT_WIFI_ERR_TIMEOUT, ssid, created_new, net_id);
            return;
        }

        char ev[512];
        while (poll_ev_msg(ev, sizeof(ev))) {
            if (strstr(ev, "CTRL-EVENT-SSID-TEMP-DISABLED") != NULL) {
                if (strstr(ev, "WRONG_KEY") != NULL || strstr(ev, "AUTH_FAILED") != NULL) {
                    fail_connect(BT_WIFI_ERR_WRONG_PASSWORD, ssid, created_new, net_id);
                    return;
                }
            } else if (strstr(ev, "CTRL-EVENT-ASSOC-REJECT") != NULL ||
                       strstr(ev, "CTRL-EVENT-AUTH-REJECT") != NULL) {
                fail_connect(BT_WIFI_ERR_ASSOC_REJECTED, ssid, created_new, net_id);
                return;
            } else if (strstr(ev, "CTRL-EVENT-NETWORK-NOT-FOUND") != NULL) {
                if (now - l2_start >= 4000ULL) {
                    fail_connect(BT_WIFI_ERR_NOT_FOUND, ssid, created_new, net_id);
                    return;
                }
            } else if (strstr(ev, "CTRL-EVENT-DISCONNECTED") != NULL) {
                if (saw_4way && (strstr(ev, "reason=15") != NULL || strstr(ev, "reason=2") != NULL)) {
                    disc_after_4way++;
                    if (disc_after_4way >= 2) {
                        fail_connect(BT_WIFI_ERR_WRONG_PASSWORD, ssid, created_new, net_id);
                        return;
                    }
                }
            } else if (strstr(ev, "CTRL-EVENT-CONNECTED") != NULL) {
                BtWifiStatus st;
                if (query_status(&st) == 0 && st.connected &&
                    (!st.ssid[0] || strcmp(st.ssid, ssid) == 0)) {
                    snprintf(initial_ip, sizeof(initial_ip), "%s", st.ip);
                    l2_ok = 1;
                    break;
                }
            }
        }
        if (l2_ok) break;

        if (now >= next_status_ms) {
            next_status_ms = now + 250ULL;
            BtWifiStatus st;
            if (query_status(&st) == 0) {
                if (strcmp(st.state, "4WAY_HANDSHAKE") == 0 ||
                    strcmp(st.state, "GROUP_HANDSHAKE") == 0) {
                    saw_4way = 1;
                    set_phase(BT_WIFI_AUTHENTICATING, BT_WIFI_ERR_NONE, ssid);
                } else if (strcmp(st.state, "ASSOCIATING") == 0 ||
                           strcmp(st.state, "ASSOCIATED") == 0) {
                    set_phase(BT_WIFI_AUTHENTICATING, BT_WIFI_ERR_NONE, ssid);
                } else if (st.connected && strcmp(st.ssid, ssid) == 0) {
                    snprintf(initial_ip, sizeof(initial_ip), "%s", st.ip);
                    l2_ok = 1;
                    break;
                }
            }
        }

        /* Sleep up to 150ms, waking early on cancel or wpa_ctrl event */
        struct pollfd pfds[2];
        nfds_t nf = 0;
        if (g_wake_pipe[0] >= 0) { pfds[nf].fd = g_wake_pipe[0]; pfds[nf].events = POLLIN; pfds[nf].revents = 0; nf++; }
        if (g_ctrl_ev.fd >= 0)   { pfds[nf].fd = g_ctrl_ev.fd;   pfds[nf].events = POLLIN; pfds[nf].revents = 0; nf++; }
        if (nf > 0) (void)poll(pfds, nf, 150);
        else sleep_ms(150);
        drain_wake_pipe();
    }

    /* ---- Stage 2: Trigger DHCP now that L2 is COMPLETED and verify IPv4 ---- */
    set_phase(BT_WIFI_OBTAINING_IP, BT_WIFI_ERR_NONE, ssid);
    if (!initial_ip[0] || strcmp(initial_ip, "0.0.0.0") == 0) {
        trigger_dhcp_and_ssh();
    }

    uint64_t dhcp_deadline = mono_ms_now() + (uint64_t)BT_WIFI_DHCP_TIMEOUT_MS;
    char final_ip[32] = "";
    if (initial_ip[0] && strcmp(initial_ip, "0.0.0.0") != 0) {
        snprintf(final_ip, sizeof(final_ip), "%s", initial_ip);
    }

    while (!final_ip[0]) {
        if (is_cancelled_or_stopping()) {
            fail_connect(BT_WIFI_ERR_CANCELLED, ssid, created_new, net_id);
            return;
        }
        if (mono_ms_now() >= dhcp_deadline) {
            fail_connect(BT_WIFI_ERR_DHCP_TIMEOUT, ssid, created_new, net_id);
            return;
        }

        char ev[512];
        while (poll_ev_msg(ev, sizeof(ev))) {
            if (strstr(ev, "CTRL-EVENT-DISCONNECTED") != NULL) {
                fail_connect(BT_WIFI_ERR_ASSOC_REJECTED, ssid, created_new, net_id);
                return;
            }
        }

        if (iface_get_ipv4(final_ip, sizeof(final_ip)) != 0) {
            BtWifiStatus st;
            if (query_status(&st) == 0 && st.ip[0] && strcmp(st.ip, "0.0.0.0") != 0) {
                snprintf(final_ip, sizeof(final_ip), "%s", st.ip);
            }
        }
        if (final_ip[0]) break;

        struct pollfd pfds[2];
        nfds_t nf = 0;
        if (g_wake_pipe[0] >= 0) { pfds[nf].fd = g_wake_pipe[0]; pfds[nf].events = POLLIN; pfds[nf].revents = 0; nf++; }
        if (g_ctrl_ev.fd >= 0)   { pfds[nf].fd = g_ctrl_ev.fd;   pfds[nf].events = POLLIN; pfds[nf].revents = 0; nf++; }
        if (nf > 0) (void)poll(pfds, nf, 150);
        else sleep_ms(150);
        drain_wake_pipe();
    }

    /* ---- Stage 3: Verified success — persist config now ---- */
    (void)wpa_cmd("SAVE_CONFIG", rep, sizeof(rep));
    refresh_status_and_detect_change(0);

    pthread_mutex_lock(&g_mu);
    if (!g_snap.status.ip[0]) snprintf(g_snap.status.ip, sizeof(g_snap.status.ip), "%s", final_ip);
    if (!g_snap.status.ssid[0]) snprintf(g_snap.status.ssid, sizeof(g_snap.status.ssid), "%s", ssid);
    g_snap.status.connected = 1;
    g_snap.status.enabled = 1;
    g_had_connected = 1;
    snprintf(g_last_conn_ssid, sizeof(g_last_conn_ssid), "%s", ssid);
    g_snap.phase = BT_WIFI_CONNECTED;
    g_snap.last_err = BT_WIFI_ERR_NONE;
    emit_event_locked(BT_WIFI_EV_CONNECTED, BT_WIFI_ERR_NONE, ssid, g_snap.status.ip);
    pthread_mutex_unlock(&g_mu);

    (void)refresh_ap_list();
}

/* =========================================================================
 * Worker thread & command queue
 * ========================================================================= */

static int pop_cmd(WifiCmd *out) {
    pthread_mutex_lock(&g_mu);
    if (g_cmd_count == 0) {
        pthread_mutex_unlock(&g_mu);
        return 0;
    }
    *out = g_cmd_q[g_cmd_head];
    g_cmd_head = (g_cmd_head + 1) % CMD_Q_CAP;
    g_cmd_count--;
    pthread_mutex_unlock(&g_mu);
    return 1;
}

static void push_cmd(const WifiCmd *cmd) {
    pthread_mutex_lock(&g_mu);
    if (g_cmd_count == CMD_Q_CAP) {
        /* Drop oldest non-quit command to keep queue responsive */
        g_cmd_head = (g_cmd_head + 1) % CMD_Q_CAP;
        g_cmd_count--;
    }
    g_cmd_q[g_cmd_tail] = *cmd;
    g_cmd_tail = (g_cmd_tail + 1) % CMD_Q_CAP;
    g_cmd_count++;
    pthread_mutex_unlock(&g_mu);
    wake_worker();
}

static void *worker_main(void *arg) {
    (void)arg;
    /* Initial non-blocking status read */
    refresh_status_and_detect_change(0);

    while (!is_stopping()) {
        WifiCmd cmd;
        while (pop_cmd(&cmd)) {
            if (cmd.kind == CMD_QUIT) {
                goto out;
            } else if (cmd.kind == CMD_REFRESH) {
                refresh_status_and_detect_change(1);
            } else if (cmd.kind == CMD_SET_ENABLED) {
                do_set_enabled(cmd.enabled);
            } else if (cmd.kind == CMD_SCAN) {
                do_scan();
            } else if (cmd.kind == CMD_CONNECT) {
                do_connect(&cmd);
            } else if (cmd.kind == CMD_FORGET) {
                do_forget(cmd.saved_id, cmd.ssid);
            }
        }

        if (is_stopping()) break;

        if (g_scan_pending && mono_ms_now() >= g_scan_deadline_ms) {
            g_scan_pending = 0;
            (void)refresh_ap_list();
            set_scanning(0);
            pthread_mutex_lock(&g_mu);
            emit_event_locked(BT_WIFI_EV_SCAN_DONE, BT_WIFI_ERR_NONE, "", "");
            pthread_mutex_unlock(&g_mu);
        }

        int wait_ms = -1;
        if (g_scan_pending) {
            uint64_t now = mono_ms_now();
            wait_ms = (now >= g_scan_deadline_ms) ? 0 : (int)(g_scan_deadline_ms - now);
            if (wait_ms > 250) wait_ms = 250;
        }

        struct pollfd pfds[2];
        nfds_t nf = 0;
        if (g_wake_pipe[0] >= 0) { pfds[nf].fd = g_wake_pipe[0]; pfds[nf].events = POLLIN; pfds[nf].revents = 0; nf++; }
        if (g_ctrl_ev.fd >= 0)   { pfds[nf].fd = g_ctrl_ev.fd;   pfds[nf].events = POLLIN; pfds[nf].revents = 0; nf++; }

        if (nf > 0) {
            int pr = poll(pfds, nf, wait_ms);
            if (pr > 0) {
                drain_wake_pipe();
                drain_idle_events();
            }
        } else {
            sleep_ms(wait_ms < 0 ? 100 : wait_ms);
        }
    }

out:
    wpa_close_both();
    return NULL;
}

/* =========================================================================
 * Public API
 * ========================================================================= */

void wifi_mgr_init(void) {
    pthread_mutex_lock(&g_mu);
    if (g_started) {
        pthread_mutex_unlock(&g_mu);
        return;
    }
    memset(&g_snap, 0, sizeof(g_snap));
    g_cmd_head = g_cmd_tail = g_cmd_count = 0;
    g_stop_flag = 0;
    g_cancel_flag = 0;
    g_scan_pending = 0;
    g_had_connected = 0;
    g_last_conn_ssid[0] = '\0';

    if (pipe(g_wake_pipe) == 0) {
        int fl0 = fcntl(g_wake_pipe[0], F_GETFL, 0);
        if (fl0 >= 0) fcntl(g_wake_pipe[0], F_SETFL, fl0 | O_NONBLOCK | O_CLOEXEC);
        int fl1 = fcntl(g_wake_pipe[1], F_GETFL, 0);
        if (fl1 >= 0) fcntl(g_wake_pipe[1], F_SETFL, fl1 | O_NONBLOCK | O_CLOEXEC);
    }
    g_started = (pthread_create(&g_thr, NULL, worker_main, NULL) == 0);
    pthread_mutex_unlock(&g_mu);
}

void wifi_mgr_shutdown(void) {
    pthread_mutex_lock(&g_mu);
    if (!g_started) {
        pthread_mutex_unlock(&g_mu);
        return;
    }
    g_started = 0;
    __atomic_store_n(&g_stop_flag, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_cancel_flag, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_mu);

    WifiCmd q;
    memset(&q, 0, sizeof(q));
    q.kind = CMD_QUIT;
    push_cmd(&q);

    (void)pthread_join(g_thr, NULL);

    if (g_wake_pipe[0] >= 0) { close(g_wake_pipe[0]); g_wake_pipe[0] = -1; }
    if (g_wake_pipe[1] >= 0) { close(g_wake_pipe[1]); g_wake_pipe[1] = -1; }
}

void wifi_mgr_get_snapshot(BtWifiSnapshot *out) {
    if (!out) return;
    pthread_mutex_lock(&g_mu);
    *out = g_snap;
    pthread_mutex_unlock(&g_mu);
}

void wifi_mgr_refresh_async(void) {
    WifiCmd c;
    memset(&c, 0, sizeof(c));
    c.kind = CMD_REFRESH;
    push_cmd(&c);
}

void wifi_mgr_set_enabled_async(int enabled) {
    __atomic_store_n(&g_cancel_flag, 1, __ATOMIC_RELEASE);
    WifiCmd c;
    memset(&c, 0, sizeof(c));
    c.kind = CMD_SET_ENABLED;
    c.enabled = enabled ? 1 : 0;
    push_cmd(&c);
}

void wifi_mgr_scan_async(void) {
    WifiCmd c;
    memset(&c, 0, sizeof(c));
    c.kind = CMD_SCAN;
    push_cmd(&c);
}

void wifi_mgr_connect_async(const char *ssid, const char *psk, int saved_id,
                            BtWifiSec sec, int pmf_required) {
    if (!ssid || !ssid[0]) return;
    WifiCmd c;
    memset(&c, 0, sizeof(c));
    c.kind = CMD_CONNECT;
    c.saved_id = saved_id;
    c.sec = sec;
    c.pmf_required = pmf_required;
    snprintf(c.ssid, sizeof(c.ssid), "%s", ssid);
    if (psk && psk[0]) {
        snprintf(c.psk, sizeof(c.psk), "%s", psk);
    }
    push_cmd(&c);
}

void wifi_mgr_forget_async(int saved_id, const char *ssid) {
    WifiCmd c;
    memset(&c, 0, sizeof(c));
    c.kind = CMD_FORGET;
    c.saved_id = saved_id;
    if (ssid && ssid[0]) {
        snprintf(c.ssid, sizeof(c.ssid), "%s", ssid);
    }
    push_cmd(&c);
}

void wifi_mgr_cancel_async(void) {
    __atomic_store_n(&g_cancel_flag, 1, __ATOMIC_RELEASE);
    wake_worker();
}

void wifi_get_status(BtWifiStatus *out) {
    if (!out) return;
    pthread_mutex_lock(&g_mu);
    *out = g_snap.status;
    pthread_mutex_unlock(&g_mu);
}
