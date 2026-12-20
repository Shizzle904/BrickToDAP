#define _POSIX_C_SOURCE 200809L

#include "wifi_mgr.h"
#include "brick_platform.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static uint64_t monotonic_ms_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static int run_cmd_capture(const char *const argv[], char *out, size_t out_sz) {
    if (out && out_sz > 0) out[0] = '\0';
    int pipefd[2];
    if (pipe(pipefd) != 0) return -1;

    pid_t pid = fork();
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        close(pipefd[1]);
        for (int fd = 3; fd < 256; fd++) close(fd);
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    close(pipefd[1]);
    size_t pos = 0;
    if (pid > 0) {
        int fl = fcntl(pipefd[0], F_GETFL, 0);
        if (fl >= 0) fcntl(pipefd[0], F_SETFL, fl | O_NONBLOCK);
        uint64_t deadline = monotonic_ms_now() + 8000ULL;
        int timed_out = 0;
        char buf[512];
        for (;;) {
            uint64_t now = monotonic_ms_now();
            if (now >= deadline) {
                timed_out = 1;
                break;
            }
            int wait_ms = (int)(deadline - now);
            if (wait_ms > 500) wait_ms = 500;
            struct pollfd pfd = { pipefd[0], POLLIN | POLLHUP | POLLERR, 0 };
            int pr = poll(&pfd, 1, wait_ms);
            if (pr < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (pr == 0) continue;
            ssize_t n;
            while ((n = read(pipefd[0], buf, sizeof(buf))) > 0) {
                if (out && pos + 1 < out_sz) {
                    size_t cp = (size_t)n;
                    if (pos + cp >= out_sz) cp = out_sz - 1 - pos;
                    memcpy(out + pos, buf, cp);
                    pos += cp;
                    out[pos] = '\0';
                }
            }
            if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                break;
            }
        }
        if (timed_out) {
            kill(pid, SIGKILL);
        }
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        close(pipefd[0]);
        if (timed_out) return -1;
        return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    }
    close(pipefd[0]);
    return -1;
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

static void ensure_dhcp_and_ssh(void) {
    const char *kd[] = { "killall", "-9", "udhcpc", NULL };
    (void)run_cmd_capture(kd, NULL, 0);
    const char *dhcp[] = { "/sbin/udhcpc", "-i", "wlan0", "-S", "-b", NULL };
    spawn_bg_cmd(dhcp);
    const char *ssh_cmd[] = {
        "/bin/sh", "-c",
        "pidof dropbear >/dev/null 2>&1 || ([ -f /mnt/SDCARD/System/starts/sshd_boot.sh ] && sh /mnt/SDCARD/System/starts/sshd_boot.sh)",
        NULL
    };
    spawn_bg_cmd(ssh_cmd);
}

static int run_wpa_cli(const char *a1, const char *a2, const char *a3, const char *a4,
                       char *out, size_t out_sz) {
    const char *argv[12];
    int k = 0;
    argv[k++] = "/usr/sbin/wpa_cli";
    argv[k++] = "-p";
    argv[k++] = "/etc/wifi/sockets";
    argv[k++] = "-i";
    argv[k++] = "wlan0";
    if (a1) argv[k++] = a1;
    if (a2) argv[k++] = a2;
    if (a3) argv[k++] = a3;
    if (a4) argv[k++] = a4;
    argv[k] = NULL;
    return run_cmd_capture(argv, out, out_sz);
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

static void wifi_ensure_daemons(void) {
    bp_wifi_set_blocked(0);
    const char *up[] = { "/sbin/ifconfig", "wlan0", "up", NULL };
    (void)run_cmd_capture(up, NULL, 0);
    mkdir("/etc/wifi", 0755);
    mkdir("/etc/wifi/sockets", 0750);

    if (access("/etc/wifi/sockets/wlan0", F_OK) != 0) {
        const char *wpa[] = {
            "/usr/sbin/wpa_supplicant", "-B", "-D", "nl80211",
            "-iwlan0", "-c", "/etc/wifi/wpa_supplicant.conf",
            "-O", "/etc/wifi/sockets", NULL
        };
        (void)run_cmd_capture(wpa, NULL, 0);
        for (int i = 0; i < 10 && access("/etc/wifi/sockets/wlan0", F_OK) != 0; i++) {
            struct timespec ts = { 0, 100000000L };
            nanosleep(&ts, NULL);
        }
    }
}

void wifi_get_status(BtWifiStatus *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->enabled = !bp_wifi_is_blocked();

    char buf[1024] = "";
    if (run_wpa_cli("status", NULL, NULL, NULL, buf, sizeof(buf)) != 0) {
        snprintf(out->state, sizeof(out->state), "OFF");
        return;
    }

    char *save = NULL;
    for (char *ln = strtok_r(buf, "\r\n", &save); ln; ln = strtok_r(NULL, "\r\n", &save)) {
        if (strncmp(ln, "ssid=", 5) == 0) {
            unescape_wpa_ssid(ln + 5, out->ssid, sizeof(out->ssid));
        } else if (strncmp(ln, "ip_address=", 11) == 0) {
            snprintf(out->ip, sizeof(out->ip), "%s", ln + 11);
        } else if (strncmp(ln, "wpa_state=", 10) == 0) {
            snprintf(out->state, sizeof(out->state), "%s", ln + 10);
        }
    }
    if (strcmp(out->state, "COMPLETED") == 0) {
        out->connected = 1;
        out->enabled = 1;
    }
}

int wifi_set_enabled(int enabled) {
    if (enabled) {
        wifi_ensure_daemons();
        (void)run_wpa_cli("reconnect", NULL, NULL, NULL, NULL, 0);
        ensure_dhcp_and_ssh();
    } else {
        const char *kw[] = { "killall", "-15", "wpa_supplicant", NULL };
        const char *kd[] = { "killall", "-9", "udhcpc", NULL };
        const char *dn[] = { "/sbin/ifconfig", "wlan0", "down", NULL };
        (void)run_cmd_capture(kw, NULL, 0);
        for (int i = 0; i < 6 && access("/etc/wifi/sockets/wlan0", F_OK) == 0; i++) {
            struct timespec ts = { 0, 80000000L };
            nanosleep(&ts, NULL);
        }
        unlink("/etc/wifi/sockets/wlan0");
        (void)run_cmd_capture(kd, NULL, 0);
        (void)run_cmd_capture(dn, NULL, 0);
        bp_wifi_set_blocked(1);
    }
    return 0;
}

static int cmp_ap_rssi(const void *a, const void *b) {
    const BtWifiAp *pa = (const BtWifiAp *)a;
    const BtWifiAp *pb = (const BtWifiAp *)b;
    return pb->rssi - pa->rssi;
}

int wifi_scan(BtWifiAp *out, int max_n) {
    if (!out || max_n <= 0) return 0;
    wifi_ensure_daemons();
    char buf[8192] = "";
    (void)run_wpa_cli("scan", NULL, NULL, NULL, buf, sizeof(buf));
    struct timespec ts = { 0, 900000000L };
    nanosleep(&ts, NULL);

    if (run_wpa_cli("scan_results", NULL, NULL, NULL, buf, sizeof(buf)) != 0) {
        return 0;
    }

    int count = 0;
    char *save = NULL;
    for (char *ln = strtok_r(buf, "\r\n", &save); ln; ln = strtok_r(NULL, "\r\n", &save)) {
        if (strncmp(ln, "bssid", 5) == 0) continue;
        /* bssid \t freq \t signal \t flags \t ssid */
        char *t1 = strchr(ln, '\t');
        if (!t1) continue;
        char *t2 = strchr(t1 + 1, '\t');
        if (!t2) continue;
        char *t3 = strchr(t2 + 1, '\t');
        if (!t3) continue;
        char *t4 = strchr(t3 + 1, '\t');
        if (!t4) continue;

        int rssi = atoi(t2 + 1);
        *t4 = '\0';
        const char *flags = t3 + 1;
        const char *raw_ssid = t4 + 1;
        if (!raw_ssid[0]) continue;

        char ssid[64];
        unescape_wpa_ssid(raw_ssid, ssid, sizeof(ssid));
        if (!ssid[0]) continue;

        int secured = (strstr(flags, "WPA") != NULL || strstr(flags, "WEP") != NULL ||
                       strstr(flags, "RSN") != NULL);

        int dup = -1;
        for (int i = 0; i < count; i++) {
            if (strcmp(out[i].ssid, ssid) == 0) { dup = i; break; }
        }
        if (dup >= 0) {
            if (rssi > out[dup].rssi) {
                out[dup].rssi = rssi;
                out[dup].secured = secured;
            }
        } else if (count < max_n) {
            snprintf(out[count].ssid, sizeof(out[count].ssid), "%s", ssid);
            out[count].rssi = rssi;
            out[count].secured = secured;
            count++;
        }
    }
    if (count > 1) qsort(out, (size_t)count, sizeof(out[0]), cmp_ap_rssi);
    return count;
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

static long find_existing_network_id(const char *target_ssid) {
    char list_buf[4096] = "";
    if (run_wpa_cli("list_networks", NULL, NULL, NULL, list_buf, sizeof(list_buf)) != 0) {
        return -1;
    }
    char *save = NULL;
    int first = 1;
    for (char *ln = strtok_r(list_buf, "\r\n", &save); ln; ln = strtok_r(NULL, "\r\n", &save)) {
        if (first) { first = 0; if (strncmp(ln, "network id", 10) == 0) continue; }
        char *t1 = strchr(ln, '\t');
        if (!t1) continue;
        *t1 = '\0';
        char *ssid_tok = t1 + 1;
        char *t2 = strchr(ssid_tok, '\t');
        if (t2) *t2 = '\0';
        char unesc[128];
        unescape_wpa_ssid(ssid_tok, unesc, sizeof(unesc));
        if (strcmp(unesc, target_ssid) == 0 || strcmp(ssid_tok, target_ssid) == 0) {
            char *ep = NULL;
            long id = strtol(ln, &ep, 10);
            if (ep != ln && id >= 0) return id;
        }
    }
    return -1;
}

int wifi_connect(const char *ssid, const char *psk) {
    if (!ssid || !ssid[0]) return -1;
    wifi_ensure_daemons();

    char resp[128] = "";
    int reused = 0;
    long net_id = find_existing_network_id(ssid);
    if (net_id >= 0) {
        reused = 1;
    } else {
        if (run_wpa_cli("add_network", NULL, NULL, NULL, resp, sizeof(resp)) != 0) return -1;
        char *endp = NULL;
        net_id = strtol(resp, &endp, 10);
        if (endp == resp || net_id < 0) return -1;
    }

    char nid[24], hex_ssid[140], q_psk[160];
    snprintf(nid, sizeof(nid), "%ld", net_id);
    format_wpa_hex_ssid(ssid, hex_ssid, sizeof(hex_ssid));

    if (run_wpa_cli("set_network", nid, "ssid", hex_ssid, resp, sizeof(resp)) != 0 ||
        strstr(resp, "OK") == NULL) {
        if (!reused) (void)run_wpa_cli("remove_network", nid, NULL, NULL, NULL, 0);
        return -1;
    }

    if (psk && psk[0]) {
        if (format_wpa_psk(psk, q_psk, sizeof(q_psk)) != 0 ||
            run_wpa_cli("set_network", nid, "psk", q_psk, resp, sizeof(resp)) != 0 ||
            strstr(resp, "OK") == NULL) {
            if (!reused) (void)run_wpa_cli("remove_network", nid, NULL, NULL, NULL, 0);
            return -1;
        }
    } else {
        (void)run_wpa_cli("set_network", nid, "key_mgmt", "NONE", resp, sizeof(resp));
    }

    (void)run_wpa_cli("enable_network", nid, NULL, NULL, NULL, 0);
    (void)run_wpa_cli("select_network", nid, NULL, NULL, NULL, 0);
    (void)run_wpa_cli("save_config", NULL, NULL, NULL, NULL, 0);

    ensure_dhcp_and_ssh();
    return 0;
}
