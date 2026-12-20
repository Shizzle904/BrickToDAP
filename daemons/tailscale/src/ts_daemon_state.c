#define _POSIX_C_SOURCE 200809L

/*
 * Lightweight Tailscale daemon state publisher for BrickToDAP (/tmp/tailscale_state.json).
 * Zero SDL2, zero libasound. Invoked by tailscale daemon.sh or on-demand.
 */

#include "brick_ipc.h"
#include "cJSON.h"

#include <errno.h>
#include <libgen.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int is_tailscaled_running(void) {
    FILE *fp = fopen("/tmp/tailscaled.pid", "r");
    if (!fp) return 0;
    int pid = 0;
    if (fscanf(fp, "%d", &pid) != 1) pid = 0;
    fclose(fp);
    if (pid <= 1 || kill((pid_t)pid, 0) != 0) return 0;
    char cpath[64], buf[256];
    snprintf(cpath, sizeof(cpath), "/proc/%d/cmdline", pid);
    fp = fopen(cpath, "rb");
    if (!fp) return 0;
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    for (size_t i = 0; i < n; i++) {
        if (buf[i] == '\0') buf[i] = ' ';
    }
    buf[n] = '\0';
    return (strstr(buf, "tailscaled") != NULL) ? 1 : 0;
}

static void resolve_ts_cli(const char *argv0, char *out, size_t n) {
    if (argv0 && argv0[0]) {
        char copy[PATH_MAX];
        snprintf(copy, sizeof(copy), "%s", argv0);
        char *dir = dirname(copy);
        if (dir) {
            snprintf(out, n, "%s/tailscale", dir);
            if (access(out, X_OK) == 0) return;
        }
    }
    const char *cands[] = {
        "/mnt/SDCARD/System/bricktodap/daemons/tailscale/bin/tailscale",
        "/mnt/SDCARD/Apps/Tailscale/bin/tailscale",
        "/usr/bin/tailscale",
        NULL
    };
    for (int i = 0; cands[i]; i++) {
        if (access(cands[i], X_OK) == 0) {
            snprintf(out, n, "%s", cands[i]);
            return;
        }
    }
    out[0] = '\0';
}

int main(int argc, char **argv) {
    (void)argc;
    BiTailscaleState st;
    memset(&st, 0, sizeof(st));
    st.daemon_running = is_tailscaled_running();
    snprintf(st.backend_state, sizeof(st.backend_state), "%s",
             st.daemon_running ? "Stopped" : "Offline");

    char ts_bin[PATH_MAX] = "";
    resolve_ts_cli(argv[0], ts_bin, sizeof(ts_bin));

    struct stat sb;
    int use_stdin = (argc >= 2 && strcmp(argv[1], "--stdin") == 0);
    if (use_stdin) {
        size_t cap = 262144;
        char *buf = (char *)malloc(cap);
        if (buf) {
            size_t len = 0;
            while (len + 1 < cap) {
                size_t n = fread(buf + len, 1, cap - 1 - len, stdin);
                if (n == 0) break;
                len += n;
            }
            buf[len] = '\0';
            cJSON *root = (len > 2) ? cJSON_Parse(buf) : NULL;
            if (root) {
                cJSON *bs = cJSON_GetObjectItemCaseSensitive(root, "BackendState");
                if (cJSON_IsString(bs) && bs->valuestring) {
                    snprintf(st.backend_state, sizeof(st.backend_state), "%s", bs->valuestring);
                }
                cJSON *self = cJSON_GetObjectItemCaseSensitive(root, "Self");
                if (cJSON_IsObject(self)) {
                    cJSON *hn = cJSON_GetObjectItemCaseSensitive(self, "HostName");
                    if (cJSON_IsString(hn) && hn->valuestring) {
                        snprintf(st.self_host, sizeof(st.self_host), "%s", hn->valuestring);
                    }
                    cJSON *ips = cJSON_GetObjectItemCaseSensitive(self, "TailscaleIPs");
                    if (cJSON_IsArray(ips)) {
                        cJSON *ip0 = cJSON_GetArrayItem(ips, 0);
                        if (cJSON_IsString(ip0) && ip0->valuestring) {
                            snprintf(st.self_ip, sizeof(st.self_ip), "%s", ip0->valuestring);
                        }
                    }
                }
                cJSON *peers = cJSON_GetObjectItemCaseSensitive(root, "Peer");
                if (cJSON_IsObject(peers)) {
                    cJSON *peer = NULL;
                    cJSON_ArrayForEach(peer, peers) {
                        st.total_peers++;
                        cJSON *on = cJSON_GetObjectItemCaseSensitive(peer, "Online");
                        if (cJSON_IsTrue(on)) st.online_peers++;
                    }
                }
                cJSON_Delete(root);
            }
            free(buf);
        }
    } else if (st.daemon_running && stat("/tmp/tailscaled.sock", &sb) == 0 && ts_bin[0]) {
        char cmd[PATH_MAX + 64];
        snprintf(cmd, sizeof(cmd), "'%s' --socket=/tmp/tailscaled.sock status --json 2>/dev/null", ts_bin);
        FILE *p = popen(cmd, "r");
        if (p) {
            size_t cap = 262144;
            char *buf = (char *)malloc(cap);
            if (buf) {
                size_t len = 0;
                while (len + 1 < cap) {
                    size_t n = fread(buf + len, 1, cap - 1 - len, p);
                    if (n == 0) break;
                    len += n;
                }
                buf[len] = '\0';
                cJSON *root = (len > 2) ? cJSON_Parse(buf) : NULL;
                if (root) {
                    cJSON *bs = cJSON_GetObjectItemCaseSensitive(root, "BackendState");
                    if (cJSON_IsString(bs) && bs->valuestring) {
                        snprintf(st.backend_state, sizeof(st.backend_state), "%s", bs->valuestring);
                    }
                    cJSON *self = cJSON_GetObjectItemCaseSensitive(root, "Self");
                    if (cJSON_IsObject(self)) {
                        cJSON *hn = cJSON_GetObjectItemCaseSensitive(self, "HostName");
                        if (cJSON_IsString(hn) && hn->valuestring) {
                            snprintf(st.self_host, sizeof(st.self_host), "%s", hn->valuestring);
                        }
                        cJSON *ips = cJSON_GetObjectItemCaseSensitive(self, "TailscaleIPs");
                        if (cJSON_IsArray(ips)) {
                            cJSON *ip0 = cJSON_GetArrayItem(ips, 0);
                            if (cJSON_IsString(ip0) && ip0->valuestring) {
                                snprintf(st.self_ip, sizeof(st.self_ip), "%s", ip0->valuestring);
                            }
                        }
                    }
                    cJSON *peers = cJSON_GetObjectItemCaseSensitive(root, "Peer");
                    if (cJSON_IsObject(peers)) {
                        cJSON *peer = NULL;
                        cJSON_ArrayForEach(peer, peers) {
                            st.total_peers++;
                            cJSON *on = cJSON_GetObjectItemCaseSensitive(peer, "Online");
                            if (cJSON_IsTrue(on)) st.online_peers++;
                        }
                    }
                    cJSON_Delete(root);
                }
                free(buf);
            }
            pclose(p);
        }
    }

    return bi_tailscale_state_write(&st) == 0 ? 0 : 1;
}
