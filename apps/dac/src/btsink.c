#define _GNU_SOURCE
#include "btsink.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define CONF_PATH "/mnt/SDCARD/System/bricktodap/btsink.conf"
#define CTL       "sh /mnt/SDCARD/System/bricktodap/daemons/btaudio/scripts/daemon.sh"
#define CLI       "LD_LIBRARY_PATH=/tmp/btaudio_rt/lib:/usr/lib /tmp/btaudio_rt/bluealsa-cli"
#define DBUS      "dbus-send --system --print-reply --reply-timeout=1500 --dest=org.bluez"

static pthread_mutex_t s_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_t       s_thr;
static int             s_running, s_quit, s_cmd = -1;
static BtSinkInfo      s_info;

void btsink_config(BtSinkCfg *c) {
    c->buffer_ms = 200;
    c->idle_min = 10;
    FILE *f = fopen(CONF_PATH, "r");
    if (!f) return;
    char line[128];
    int v;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "buffer_ms=%d", &v) == 1) c->buffer_ms = v < 60 ? 60 : v > 300 ? 300 : v;
        else if (sscanf(line, "idle_min=%d", &v) == 1) c->idle_min = v < 1 ? 1 : v;
    }
    fclose(f);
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
    char cmd[320], path[160], player[16] = "";
    int tick = 0;
    for (;;) {
        pthread_mutex_lock(&s_mu);
        int quit = s_quit, want = s_cmd;
        BtSinkInfo now = s_info;
        s_cmd = -1;
        pthread_mutex_unlock(&s_mu);
        if (quit) break;

        if (want >= 0 && now.mac[0] && player[0]) {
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
            pthread_mutex_lock(&s_mu);
            s_info = next;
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
