#define _GNU_SOURCE
#include "btsink.h"
#include "brick_ipc.h"

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define CONF_PATH     "/mnt/SDCARD/System/bricktodap/btsink.conf"
#define LAST_MAC_PATH "/mnt/SDCARD/System/bricktodap/btsink_last_mac"
#define RECONN_FLAG   "/tmp/btsink_reconnecting"
#define CTL       "sh /mnt/SDCARD/System/bricktodap/daemons/btaudio/scripts/daemon.sh"
#define CLI       "LD_LIBRARY_PATH=/tmp/btaudio_rt/lib:/usr/lib /tmp/btaudio_rt/bluealsa-cli"
#define DBUS      "dbus-send --system --print-reply --reply-timeout=1500 --dest=org.bluez"

static pthread_mutex_t s_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_t       s_thr;
static int             s_running, s_quit, s_cmd = -1;
static BtSinkInfo      s_info;

static int valid_mac(const char *s) {
    if (!s) return 0;
    for (int i = 0; i < 17; i++) {
        if ((i % 3) == 2) {
            if (s[i] != ':') return 0;
        } else if (!isxdigit((unsigned char)s[i])) {
            return 0;
        }
    }
    return s[17] == '\0' || s[17] == '\n' || s[17] == '\r' || s[17] == ' ';
}

void btsink_config(BtSinkCfg *c) {
    c->buffer_ms = 200;
    c->idle_min = 10;
    c->auto_reconnect = 1;
    FILE *f = fopen(CONF_PATH, "r");
    if (!f) return;
    char line[128];
    int v;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "buffer_ms=%d", &v) == 1) c->buffer_ms = v < 60 ? 60 : v > 300 ? 300 : v;
        else if (sscanf(line, "idle_min=%d", &v) == 1) c->idle_min = v < 1 ? 1 : v;
        else if (sscanf(line, "auto_reconnect=%d", &v) == 1) c->auto_reconnect = v ? 1 : 0;
    }
    fclose(f);
}

void btsink_set_auto_reconnect(int on) {
    char out[1024];
    size_t len = 0;
    int replaced = 0;
    on = on ? 1 : 0;
    FILE *f = fopen(CONF_PATH, "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            if (strncmp(line, "auto_reconnect=", 15) == 0) {
                int w = snprintf(out + len, sizeof(out) - len, "auto_reconnect=%d\n", on);
                if (w > 0 && (size_t)w < sizeof(out) - len) len += (size_t)w;
                replaced = 1;
            } else {
                size_t l = strlen(line);
                if (l > 0 && len + l < sizeof(out) - 1) {
                    memcpy(out + len, line, l);
                    len += l;
                    if (line[l - 1] != '\n' && len < sizeof(out) - 1) out[len++] = '\n';
                }
            }
        }
        fclose(f);
    }
    if (!replaced && len < sizeof(out) - 24) {
        int w = snprintf(out + len, sizeof(out) - len, "auto_reconnect=%d\n", on);
        if (w > 0 && (size_t)w < sizeof(out) - len) len += (size_t)w;
    }
    out[len] = '\0';
    (void)bi_write_file_atomic(CONF_PATH, out, len);
}

int btsink_has_last_device(void) {
    char buf[32] = "";
    FILE *f = fopen(LAST_MAC_PATH, "r");
    if (!f) return 0;
    if (!fgets(buf, sizeof(buf), f)) buf[0] = '\0';
    fclose(f);
    return valid_mac(buf);
}

static int read_reconnecting(char *peer, size_t cap) {
    if (peer && cap) peer[0] = '\0';
    FILE *f = fopen(RECONN_FLAG, "r");
    if (!f) return 0;
    if (peer && cap && fgets(peer, (int)cap, f)) {
        size_t n = strcspn(peer, "\r\n");
        peer[n] = '\0';
    }
    fclose(f);
    return 1;
}

static void run_capture(const char *cmd, char *out, size_t cap) {
    out[0] = '\0';
    FILE *p = popen(cmd, "r");
    if (!p) return;
    size_t n = fread(out, 1, cap - 1, p);
    out[n] = '\0';
    pclose(p);
}

/* `mac` and `player` were validated by the parsers, so they are safe inside a command line. */
static void player_path(const char *mac, const char *player, char *out, size_t cap) {
    snprintf(out, cap, "/org/bluez/hci0/dev_%.2s_%.2s_%.2s_%.2s_%.2s_%.2s/%s",
             mac, mac + 3, mac + 6, mac + 9, mac + 12, mac + 15, player);
}

static void *poll_thread(void *arg) {
    (void)arg;
    static char buf[8192];
    char cmd[320], path[160], player[16] = "", saved_mac[18] = "";
    int tick = 0;
    for (;;) {
        pthread_mutex_lock(&s_mu);
        int quit = s_quit, want = s_cmd;
        BtSinkInfo now = s_info;
        s_cmd = -1;
        pthread_mutex_unlock(&s_mu);
        if (quit) break;

        if (want == BTSINK_RECONNECT) {
            int rc = system(CTL " sink_reconnect >/dev/null 2>&1");
            (void)rc;
            tick = 0;
        } else if (want >= 0 && now.mac[0] && player[0]) {
            const char *verb = want == BTSINK_NEXT ? "Next" : want == BTSINK_PREV ? "Previous"
                             : strcmp(now.track.status, "playing") == 0 ? "Pause" : "Play";
            player_path(now.mac, player, path, sizeof(path));
            snprintf(cmd, sizeof(cmd), DBUS " %s org.bluez.MediaPlayer1.%s >/dev/null 2>&1", path, verb);
            int rc = system(cmd);
            (void)rc;
            tick = 0;           /* show the new state at once */
        }
        if (tick++ % 10 == 0) { /* once a second */
            BtSinkInfo next;
            memset(&next, 0, sizeof(next));
            next.reconnecting = read_reconnecting(next.reconn_peer, sizeof(next.reconn_peer));
            run_capture(CLI " list-pcms 2>/dev/null", buf, sizeof(buf));
            if (bt_parse_sink_pcm(buf, path, sizeof(path), next.mac)) {
                snprintf(cmd, sizeof(cmd), CLI " info '%s' 2>/dev/null", path);
                run_capture(cmd, buf, sizeof(buf));
                next.rate = bt_parse_pcm_info(buf, next.codec, sizeof(next.codec));
                player_path(next.mac, "", path, sizeof(path));
                path[strlen(path) - 1] = '\0';
                /* A phone can have several players: take the one it is addressing. */
                snprintf(cmd, sizeof(cmd), DBUS " %s org.freedesktop.DBus.Properties.Get string:org.bluez.MediaControl1 string:Player 2>/dev/null", path);
                run_capture(cmd, buf, sizeof(buf));
                int found = bt_parse_addressed_player(buf, player, sizeof(player));
                if (found) {
                    player_path(next.mac, player, path, sizeof(path));
                    snprintf(cmd, sizeof(cmd), DBUS " %s org.freedesktop.DBus.Properties.GetAll string:org.bluez.MediaPlayer1 2>/dev/null", path);
                    run_capture(cmd, buf, sizeof(buf));
                    bt_parse_player(buf, &next.track);
                } else {
                    /* Fallback when MediaControl1.Player is absent: inspect all playerN nodes
                     * and prefer an active playing node or one that exposes track metadata. */
                    char nodes[8][16];
                    snprintf(cmd, sizeof(cmd), DBUS " %s org.freedesktop.DBus.Introspectable.Introspect 2>/dev/null", path);
                    run_capture(cmd, buf, sizeof(buf));
                    int nn = bt_parse_player_nodes(buf, nodes, 8);
                    int best_score = -1;
                    player[0] = '\0';
                    for (int i = 0; i < nn; i++) {
                        BtTrack cand;
                        player_path(next.mac, nodes[i], path, sizeof(path));
                        snprintf(cmd, sizeof(cmd), DBUS " %s org.freedesktop.DBus.Properties.GetAll string:org.bluez.MediaPlayer1 2>/dev/null", path);
                        run_capture(cmd, buf, sizeof(buf));
                        bt_parse_player(buf, &cand);
                        int score = 0;
                        if (strcmp(cand.status, "playing") == 0) score += 4;
                        else if (cand.status[0]) score += 1;
                        if (cand.title[0]) score += 2;
                        if (score > best_score) {
                            best_score = score;
                            next.track = cand;
                            snprintf(player, sizeof(player), "%s", nodes[i]);
                        }
                        if (best_score >= 6) break;
                    }
                }
            }
            if (next.mac[0] && valid_mac(next.mac) && strcmp(next.mac, saved_mac) != 0) {
                char mbuf[24];
                int mn = snprintf(mbuf, sizeof(mbuf), "%s\n", next.mac);
                if (mn > 0 && bi_write_file_atomic(LAST_MAC_PATH, mbuf, (size_t)mn) == 0)
                    snprintf(saved_mac, sizeof(saved_mac), "%s", next.mac);
            }
            pthread_mutex_lock(&s_mu);
            s_info = next;
            pthread_mutex_unlock(&s_mu);
        } else if ((tick % 2) == 0) {
            char peer[64];
            int rec = read_reconnecting(peer, sizeof(peer));
            pthread_mutex_lock(&s_mu);
            s_info.reconnecting = rec;
            snprintf(s_info.reconn_peer, sizeof(s_info.reconn_peer), "%s", rec ? peer : "");
            pthread_mutex_unlock(&s_mu);
        }
        usleep(100000);
    }
    return NULL;
}

int btsink_start(void) {
    if (s_running) return 0;
    int rc = system(CTL " role sink >/tmp/btsink.log 2>&1");
    if (!WIFEXITED(rc) || WEXITSTATUS(rc) != 0) return WIFEXITED(rc) ? WEXITSTATUS(rc) : 99;
    memset(&s_info, 0, sizeof(s_info));
    s_quit = 0;
    s_cmd = -1;
    s_running = pthread_create(&s_thr, NULL, poll_thread, NULL) == 0;
    return s_running ? 0 : 99;
}

void btsink_stop(void) {
    if (s_running) {
        pthread_mutex_lock(&s_mu);
        s_quit = 1;
        pthread_mutex_unlock(&s_mu);
        pthread_join(s_thr, NULL);
        s_running = 0;
        memset(&s_info, 0, sizeof(s_info));
    }
    int rc = system(CTL " role source >>/tmp/btsink.log 2>&1");
    (void)rc;
}

void btsink_info(BtSinkInfo *out) {
    pthread_mutex_lock(&s_mu);
    *out = s_info;
    pthread_mutex_unlock(&s_mu);
}

void btsink_command(BtSinkCmd cmd) {
    pthread_mutex_lock(&s_mu);
    s_cmd = (int)cmd;
    pthread_mutex_unlock(&s_mu);
}
