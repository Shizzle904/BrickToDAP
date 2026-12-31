#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "brick_ipc.h"
#include "cJSON.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static void make_rt_path(char *out, size_t sz, const char *rel) {
    snprintf(out, sz, "%s/%s", bi_get_runtime_dir(), rel);
}

static uint64_t now_ms_monotonic(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

uint64_t bi_now_ms_monotonic(void) {
    return now_ms_monotonic();
}

static void sleep_ms_short(long ms) {
    struct timespec ts;
    ts.tv_sec = ms / 1000L;
    ts.tv_nsec = (ms % 1000L) * 1000000L;
    nanosleep(&ts, NULL);
}

static int pid_alive_in_proc(int pid, const char *substr) {
    if (pid <= 1) return 0;
    if (kill(pid, 0) != 0 && errno == ESRCH) return 0;
    char p[64], cmd[256];
    snprintf(p, sizeof(p), "/proc/%d/cmdline", pid);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t nr = read(fd, cmd, sizeof(cmd) - 1);
    close(fd);
    if (nr <= 0) return 0;
    cmd[nr] = '\0';
    if (!substr || !substr[0]) return 1;
    /* Match argv[0] basename so commands like 'tail -f /tmp/kikoeru.log' never match */
    const char *base = strrchr(cmd, '/');
    base = base ? (base + 1) : cmd;
    return strstr(base, substr) != NULL;
}

static int read_int_file(const char *path, int *out) {
    char buf[64];
    BiFileCache c = {0};
    if (bi_read_file_cached(path, &c, buf, sizeof(buf), NULL) < 0) return -1;
    *out = atoi(buf);
    return 0;
}

/* =========================================================================
 * Shell PID & Theme Hot-Reload IPC
 * ========================================================================= */

int bi_shell_write_pid(int pid) {
    char p1[BI_MAX_PATH], p2[BI_MAX_PATH], buf[32];
    make_rt_path(p1, sizeof(p1), "bricktodap.pid");
    make_rt_path(p2, sizeof(p2), "brick_shell.pid");
    int n = snprintf(buf, sizeof(buf), "%d\n", pid > 0 ? pid : (int)getpid());
    int rc = bi_write_file_atomic(p1, buf, (size_t)n);
    (void)bi_write_file_atomic(p2, buf, (size_t)n);
    return rc;
}

void bi_shell_clear_pid(void) {
    char p[BI_MAX_PATH];
    make_rt_path(p, sizeof(p), "bricktodap.pid");
    unlink(p);
    make_rt_path(p, sizeof(p), "brick_shell.pid");
    unlink(p);
}

int bi_is_shell_active(void) {
    char p[BI_MAX_PATH];
    int pid = 0;
    make_rt_path(p, sizeof(p), "bricktodap.pid");
    if (read_int_file(p, &pid) == 0 && pid_alive_in_proc(pid, "bricktodap")) {
        return 1;
    }
    make_rt_path(p, sizeof(p), "brick_shell.pid");
    if (read_int_file(p, &pid) == 0 && pid_alive_in_proc(pid, "brick")) {
        return 1;
    }
    return 0;
}

uint32_t bi_theme_bump_rev(void) {
    char p[BI_MAX_PATH], buf[32];
    make_rt_path(p, sizeof(p), "brick_theme_rev");
    uint32_t cur = bi_theme_read_rev();
    uint32_t nxt = (cur == 0) ? 1u : (cur + 1u);
    int n = snprintf(buf, sizeof(buf), "%u\n", (unsigned int)nxt);
    if (bi_write_file_atomic(p, buf, (size_t)n) == 0) return nxt;
    return cur;
}

uint32_t bi_theme_read_rev(void) {
    char p[BI_MAX_PATH], buf[32];
    make_rt_path(p, sizeof(p), "brick_theme_rev");
    static BiFileCache s_rev_cache = {0};
    static char s_rev_path[BI_MAX_PATH] = "";
    static uint32_t s_rev_val = 0;
    if (strcmp(p, s_rev_path) != 0) {
        memset(&s_rev_cache, 0, sizeof(s_rev_cache));
        snprintf(s_rev_path, sizeof(s_rev_path), "%s", p);
        s_rev_val = 0;
    }
    int rc = bi_read_file_cached(p, &s_rev_cache, buf, sizeof(buf), NULL);
    if (rc < 0) { s_rev_val = 0; return 0; }
    if (rc == 0) s_rev_val = (uint32_t)strtoul(buf, NULL, 10);
    return s_rev_val;
}

/* =========================================================================
 * Audio Route Arbitration (/tmp/audio_route)
 * ========================================================================= */

const char *bi_audio_route_name(BiAudioRoute r) {
    switch (r) {
    case BI_ROUTE_USB: return "usb";
    case BI_ROUTE_BT:  return "bt";
    default:           return "builtin";
    }
}

BiAudioRoute bi_audio_route_from_name(const char *s) {
    if (!s) return BI_ROUTE_BUILTIN;
    if (strcmp(s, "usb") == 0) return BI_ROUTE_USB;
    if (strcmp(s, "bt") == 0)  return BI_ROUTE_BT;
    return BI_ROUTE_BUILTIN;
}

int bi_audio_route_lock(void) {
    char p[BI_MAX_PATH];
    make_rt_path(p, sizeof(p), "audio_route.lock");
    int fd = open(p, O_CREAT | O_RDWR | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    uint64_t timeout_ms = 2000ULL;
    const char *env_to = getenv("BI_AUDIO_ROUTE_LOCK_TIMEOUT_MS");
    if (env_to && env_to[0]) {
        long v = strtol(env_to, NULL, 10);
        if (v >= 0 && v <= 60000L) timeout_ms = (uint64_t)v;
    }
    uint64_t start_ms = now_ms_monotonic();
    while (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        if (errno == EINTR) continue;
        if (errno != EWOULDBLOCK && errno != EAGAIN) {
            close(fd);
            return -1;
        }
        uint64_t elapsed = now_ms_monotonic() - start_ms;
        if (elapsed >= timeout_ms) {
            fprintf(stderr, "[brick_ipc] audio_route.lock busy timeout (%llu ms)\n",
                    (unsigned long long)elapsed);
            close(fd);
            return -1;
        }
        sleep_ms_short(10);
    }
    return fd;
}

void bi_audio_route_unlock(int lock_fd) {
    if (lock_fd >= 0) {
        flock(lock_fd, LOCK_UN);
        close(lock_fd);
    }
}

int bi_audio_route_read(BiAudioRouteState *out, BiFileCache *cache) {
    if (!out) return -1;
    char p[BI_MAX_PATH], buf[512];
    make_rt_path(p, sizeof(p), "audio_route");
    int rc = bi_read_file_cached(p, cache, buf, sizeof(buf), NULL);
    if (rc != 0) return rc;

    memset(out, 0, sizeof(*out));
    cJSON *root = cJSON_Parse(buf);
    if (root) {
        cJSON *eff = cJSON_GetObjectItemCaseSensitive(root, "effective");
        cJSON *ar  = cJSON_GetObjectItemCaseSensitive(root, "auto_route");
        cJSON *mo  = cJSON_GetObjectItemCaseSensitive(root, "manual_override");
        cJSON *mr  = cJSON_GetObjectItemCaseSensitive(root, "manual_route");
        cJSON *up  = cJSON_GetObjectItemCaseSensitive(root, "updated_ms");
        if (cJSON_IsString(eff)) out->effective = bi_audio_route_from_name(eff->valuestring);
        if (cJSON_IsString(ar))  out->auto_route = bi_audio_route_from_name(ar->valuestring);
        if (cJSON_IsBool(mo))    out->manual_override = cJSON_IsTrue(mo);
        else if (cJSON_IsNumber(mo)) out->manual_override = (mo->valueint != 0);
        if (cJSON_IsString(mr))  out->manual_route = bi_audio_route_from_name(mr->valuestring);
        if (cJSON_IsNumber(up))  out->updated_ms = (uint64_t)up->valuedouble;
        cJSON_Delete(root);
        return 0;
    }

    /* Plain single-word fallback */
    buf[strcspn(buf, " \t\r\n")] = '\0';
    out->effective = bi_audio_route_from_name(buf);
    out->auto_route = out->effective;
    return 0;
}

int bi_audio_route_write(const BiAudioRouteState *st) {
    if (!st) return -1;
    char p[BI_MAX_PATH], buf[384];
    make_rt_path(p, sizeof(p), "audio_route");
    uint64_t ts = st->updated_ms ? st->updated_ms : now_ms_monotonic();
    int n = snprintf(buf, sizeof(buf),
        "{\"effective\":\"%s\",\"auto_route\":\"%s\","
        "\"manual_override\":%s,\"manual_route\":\"%s\",\"updated_ms\":%llu}\n",
        bi_audio_route_name(st->effective),
        bi_audio_route_name(st->auto_route),
        st->manual_override ? "true" : "false",
        bi_audio_route_name(st->manual_route),
        (unsigned long long)ts);
    if (n <= 0 || (size_t)n >= sizeof(buf)) return -1;
    return bi_write_file_atomic(p, buf, (size_t)n);
}

/* =========================================================================
 * Unified Media Player State & Control
 * ========================================================================= */

static const char *player_state_rel(BiPlayerId id) {
    return (id == BI_PLAYER_KIKOERU) ? "kikoeru_state.json" : "vibe_state.json";
}

static const char *player_ctl_rel(BiPlayerId id) {
    return (id == BI_PLAYER_KIKOERU) ? "kikoeru.ctl" : "vibe.ctl";
}

static const char *play_status_str(BiPlayStatus s) {
    switch (s) {
    case BI_PLAY_PLAYING:   return "playing";
    case BI_PLAY_PAUSED:    return "paused";
    case BI_PLAY_BUFFERING: return "buffering";
    default:                return "stopped";
    }
}

static BiPlayStatus play_status_from_str(const char *s) {
    if (!s) return BI_PLAY_STOPPED;
    if (strcmp(s, "playing") == 0)   return BI_PLAY_PLAYING;
    if (strcmp(s, "paused") == 0)    return BI_PLAY_PAUSED;
    if (strcmp(s, "buffering") == 0) return BI_PLAY_BUFFERING;
    return BI_PLAY_STOPPED;
}

int bi_player_state_publish(BiStateThrottle *thr, const BiPlayerState *st,
                            uint64_t now_ms, int force) {
    if (!st) return -1;
    if (thr && !force) {
        int changed = (thr->last_status != st->status) ||
                      (thr->last_cover_rev != st->cover_rev) ||
                      (strncmp(thr->last_title, st->title, sizeof(thr->last_title)) != 0);
        if (!changed && thr->last_publish_ms != 0 && (now_ms - thr->last_publish_ms) < 1000ULL) {
            return 1; /* Throttled */
        }
    }

    char esc_title[400], esc_artist[280], esc_album[280], esc_fmt[80], esc_out[80];
    bi_json_escape(st->title,  esc_title,  sizeof(esc_title));
    bi_json_escape(st->artist, esc_artist, sizeof(esc_artist));
    bi_json_escape(st->album,  esc_album,  sizeof(esc_album));
    bi_json_escape(st->format, esc_fmt,    sizeof(esc_fmt));
    bi_json_escape(st->output, esc_out,    sizeof(esc_out));

    char json[1600];
    uint64_t upd = st->updated_ms ? st->updated_ms : now_ms;
    int n = snprintf(json, sizeof(json),
        "{\"player\":\"%s\",\"status\":\"%s\","
        "\"title\":\"%s\",\"artist\":\"%s\",\"album\":\"%s\","
        "\"format\":\"%s\",\"output\":\"%s\","
        "\"sample_rate\":%d,\"bit_depth\":%d,"
        "\"position_ms\":%llu,\"duration_ms\":%llu,\"updated_ms\":%llu,"
        "\"cover_rev\":%lu}\n",
        (st->player == BI_PLAYER_KIKOERU) ? "kikoeru" : "sonata",
        play_status_str(st->status),
        esc_title, esc_artist, esc_album, esc_fmt, esc_out,
        st->sample_rate, st->bit_depth,
        (unsigned long long)st->position_ms,
        (unsigned long long)st->duration_ms,
        (unsigned long long)upd,
        (unsigned long)st->cover_rev);
    if (n <= 0 || (size_t)n >= sizeof(json)) return -1;

    char p[BI_MAX_PATH];
    make_rt_path(p, sizeof(p), player_state_rel(st->player));
    int rc = bi_write_file_atomic(p, json, (size_t)n);
    if (rc == 0 && thr) {
        thr->last_publish_ms = now_ms;
        thr->last_status = st->status;
        thr->last_cover_rev = st->cover_rev;
        snprintf(thr->last_title, sizeof(thr->last_title), "%s", st->title);
    }
    return rc;
}

/* ---------------- Now-playing cover export ---------------- */

#define BI_COVER_MAGIC 0x31564342u /* "BCV1" little-endian */

static const char *player_cover_rel(BiPlayerId id) {
    return (id == BI_PLAYER_KIKOERU) ? "kikoeru_cover.rgba" : "vibe_cover.rgba";
}

uint32_t bi_cover_key(const char *stable_id) {
    uint32_t h = 2166136261u;
    if (stable_id) {
        for (const unsigned char *p = (const unsigned char *)stable_id; *p; p++) {
            h ^= *p;
            h *= 16777619u;
        }
    }
    return h ? h : 1u;
}

int bi_cover_publish(BiPlayerId id, uint32_t rev, const uint8_t *rgba, int w, int h) {
    if (!rgba || rev == 0 || w <= 0 || h <= 0 || w > BI_COVER_MAX_DIM || h > BI_COVER_MAX_DIM) return -1;
    size_t px = (size_t)w * (size_t)h * 4u;
    uint8_t *buf = (uint8_t *)malloc(16u + px);
    if (!buf) return -1;
    uint32_t hdr[4] = { BI_COVER_MAGIC, (uint32_t)w, (uint32_t)h, rev };
    memcpy(buf, hdr, sizeof(hdr));
    memcpy(buf + 16, rgba, px);
    char p[BI_MAX_PATH];
    make_rt_path(p, sizeof(p), player_cover_rel(id));
    int rc = bi_write_file_atomic(p, buf, 16u + px);
    free(buf);
    return rc;
}

void bi_cover_clear(BiPlayerId id) {
    char p[BI_MAX_PATH];
    make_rt_path(p, sizeof(p), player_cover_rel(id));
    unlink(p);
}

int bi_cover_read(BiPlayerId id, uint32_t want_rev, uint8_t **out_rgba, int *out_w, int *out_h) {
    if (!out_rgba || want_rev == 0) return -1;
    *out_rgba = NULL;
    char p[BI_MAX_PATH];
    make_rt_path(p, sizeof(p), player_cover_rel(id));
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    uint32_t hdr[4];
    ssize_t n = read(fd, hdr, sizeof(hdr));
    if (n != (ssize_t)sizeof(hdr) || hdr[0] != BI_COVER_MAGIC ||
        hdr[1] == 0 || hdr[2] == 0 || hdr[1] > BI_COVER_MAX_DIM || hdr[2] > BI_COVER_MAX_DIM) {
        close(fd);
        return -1;
    }
    if (hdr[3] != want_rev) {
        close(fd);
        return 1;
    }
    size_t px = (size_t)hdr[1] * (size_t)hdr[2] * 4u;
    uint8_t *buf = (uint8_t *)malloc(px);
    if (!buf) { close(fd); return -1; }
    size_t got = 0;
    while (got < px) {
        ssize_t r = read(fd, buf + got, px - got);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(fd);
    if (got != px) { free(buf); return -1; }
    *out_rgba = buf;
    if (out_w) *out_w = (int)hdr[1];
    if (out_h) *out_h = (int)hdr[2];
    return 0;
}

static void copy_json_str(const cJSON *obj, const char *key, char *dst, size_t dst_sz) {
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsString(it) && it->valuestring) {
        snprintf(dst, dst_sz, "%s", it->valuestring);
    }
}

int bi_player_state_read(BiPlayerId id, BiPlayerState *out, BiFileCache *cache) {
    if (!out) return -1;
    char p[BI_MAX_PATH], buf[2048];
    make_rt_path(p, sizeof(p), player_state_rel(id));
    int rc = bi_read_file_cached(p, cache, buf, sizeof(buf), NULL);
    if (rc != 0) return rc;

    cJSON *root = cJSON_Parse(buf);
    if (!root) return -1;

    memset(out, 0, sizeof(*out));
    out->player = id;
    const cJSON *st = cJSON_GetObjectItemCaseSensitive(root, "status");
    if (cJSON_IsString(st)) out->status = play_status_from_str(st->valuestring);
    copy_json_str(root, "title",  out->title,  sizeof(out->title));
    copy_json_str(root, "artist", out->artist, sizeof(out->artist));
    copy_json_str(root, "album",  out->album,  sizeof(out->album));
    copy_json_str(root, "format", out->format, sizeof(out->format));
    copy_json_str(root, "output", out->output, sizeof(out->output));

    const cJSON *sr = cJSON_GetObjectItemCaseSensitive(root, "sample_rate");
    const cJSON *bd = cJSON_GetObjectItemCaseSensitive(root, "bit_depth");
    const cJSON *pm = cJSON_GetObjectItemCaseSensitive(root, "position_ms");
    const cJSON *dm = cJSON_GetObjectItemCaseSensitive(root, "duration_ms");
    const cJSON *um = cJSON_GetObjectItemCaseSensitive(root, "updated_ms");
    if (cJSON_IsNumber(sr)) out->sample_rate = sr->valueint;
    if (cJSON_IsNumber(bd)) out->bit_depth   = bd->valueint;
    if (cJSON_IsNumber(pm)) out->position_ms = (uint64_t)pm->valuedouble;
    if (cJSON_IsNumber(dm)) out->duration_ms = (uint64_t)dm->valuedouble;
    if (cJSON_IsNumber(um)) out->updated_ms  = (uint64_t)um->valuedouble;
    const cJSON *cr = cJSON_GetObjectItemCaseSensitive(root, "cover_rev");
    if (cJSON_IsNumber(cr) && cr->valuedouble > 0) out->cover_rev = (uint32_t)cr->valuedouble;

    cJSON_Delete(root);
    return 0;
}

static int player_pid_alive(BiPlayerId id) {
    char pid_p[BI_MAX_PATH];
    make_rt_path(pid_p, sizeof(pid_p), (id == BI_PLAYER_KIKOERU) ? "kikoeru.pid" : "vibe.pid");
    FILE *f = fopen(pid_p, "r");
    /* If no pidfile exists (e.g., clean unit test harness or transient pre-pid init), trust state JSON;
     * if pidfile exists (including after crash/OOM), verify the process is still that player. */
    if (!f) return 1;
    int pid = 0;
    if (fscanf(f, "%d", &pid) != 1) pid = 0;
    fclose(f);
    return pid_alive_in_proc(pid, (id == BI_PLAYER_KIKOERU) ? "kikoeru" : "vibe");
}

int bi_player_get_active(BiPlayerState *out_state) {
    if (!out_state) return 0;
    BiPlayerState s1, s2;
    int ok1 = (bi_player_state_read(BI_PLAYER_SONATA,  &s1, NULL) == 0) && player_pid_alive(BI_PLAYER_SONATA);
    int ok2 = (bi_player_state_read(BI_PLAYER_KIKOERU, &s2, NULL) == 0) && player_pid_alive(BI_PLAYER_KIKOERU);

    if (ok1 && s1.status == BI_PLAY_PLAYING && (!ok2 || s2.status != BI_PLAY_PLAYING || s1.updated_ms >= s2.updated_ms)) {
        *out_state = s1;
        return 1;
    }
    if (ok2 && s2.status == BI_PLAY_PLAYING) {
        *out_state = s2;
        return 1;
    }
    if (ok1 && s1.status == BI_PLAY_PAUSED && (!ok2 || s2.status != BI_PLAY_PAUSED || s1.updated_ms >= s2.updated_ms)) {
        *out_state = s1;
        return 1;
    }
    if (ok2 && s2.status == BI_PLAY_PAUSED) {
        *out_state = s2;
        return 1;
    }
    return 0;
}

int bi_player_send_cmd(BiPlayerId id, const char *cmd) {
    char p[BI_MAX_PATH];
    make_rt_path(p, sizeof(p), player_ctl_rel(id));
    return bi_send_ctl_cmd(p, cmd);
}

int bi_fn_pause_apply(int on) {
    char flag[BI_MAX_PATH];
    make_rt_path(flag, sizeof(flag), "brick_fn_paused");
    if (on) {
        BiPlayerState ps;
        if (!bi_player_get_active(&ps) || ps.status != BI_PLAY_PLAYING) return 0;
        if (bi_player_send_cmd(ps.player, "pause") != 0) return 0;
        char buf[8];
        int n = snprintf(buf, sizeof(buf), "%d\n", (int)ps.player);
        (void)bi_write_file_atomic(flag, buf, (size_t)n);
        return 1;
    }
    FILE *f = fopen(flag, "r");
    if (!f) return 0;
    int id = -1;
    if (fscanf(f, "%d", &id) != 1) id = -1;
    fclose(f);
    unlink(flag);
    if (id != (int)BI_PLAYER_SONATA && id != (int)BI_PLAYER_KIKOERU) return 0;
    BiPlayerState ps;
    if (bi_player_state_read((BiPlayerId)id, &ps, NULL) != 0 || ps.status != BI_PLAY_PAUSED) return 0;
    return bi_player_send_cmd((BiPlayerId)id, "play") == 0;
}

int bi_player_preempt_others(BiPlayerId self) {
    static const struct {
        BiPlayerId  id;
        const char *pid_rel;
        const char *ui_rel;
        const char *state_rel;
        const char *proc_sub;
    } PEERS[2] = {
        { BI_PLAYER_SONATA,  "vibe.pid",    "vibe.ui",    "vibe_state.json",    "vibe"    },
        { BI_PLAYER_KIKOERU, "kikoeru.pid", "kikoeru.ui", "kikoeru_state.json", "kikoeru" }
    };

    int preempted = 0;
    for (int i = 0; i < 2; i++) {
        if (PEERS[i].id == self) continue;
        char pid_p[BI_MAX_PATH], ui_p[BI_MAX_PATH], st_p[BI_MAX_PATH];
        make_rt_path(pid_p, sizeof(pid_p), PEERS[i].pid_rel);
        make_rt_path(ui_p,  sizeof(ui_p),  PEERS[i].ui_rel);
        make_rt_path(st_p,  sizeof(st_p),  PEERS[i].state_rel);

        FILE *f = fopen(pid_p, "r");
        if (!f) continue;
        int pid = 0;
        if (fscanf(f, "%d", &pid) != 1) pid = 0;
        fclose(f);

        if (!pid_alive_in_proc(pid, PEERS[i].proc_sub)) {
            unlink(pid_p);
            unlink(ui_p);
            unlink(st_p);
            continue;
        }

        preempted++;
        if (access(ui_p, F_OK) == 0) {
            if (bi_player_send_cmd(PEERS[i].id, "pause") == 0) {
                int paused = 0;
                for (int w = 0; w < 10; w++) {
                    BiPlayerState ps;
                    if (bi_player_state_read(PEERS[i].id, &ps, NULL) != 0 || ps.status != BI_PLAY_PLAYING) {
                        paused = 1;
                        break;
                    }
                    sleep_ms_short(25);
                }
                if (paused) {
                    for (int w = 0; w < 14; w++) {
                        BiBtState bts;
                        if (bi_bt_state_read(&bts, NULL) != 0 || !bts.connected || !bts.stream_running) break;
                        sleep_ms_short(25);
                    }
                    continue;
                }
            }
            /* Stale .ui or unresponsive pause: fall through to quit */
        }

        (void)bi_player_send_cmd(PEERS[i].id, "quit");
        int max_wait = bi_usbdsd_is_locked() ? 28 : 16; /* up to 700ms if USB DSD lock active, 400ms otherwise */
        int dead = 0;
        for (int w = 0; w < max_wait; w++) {
            sleep_ms_short(25);
            if (!pid_alive_in_proc(pid, PEERS[i].proc_sub)) {
                dead = 1;
                break;
            }
        }
        if (!dead && pid > 1) {
            (void)kill((pid_t)pid, SIGTERM);
            for (int w = 0; w < 8; w++) { /* up to 200 ms grace */
                sleep_ms_short(25);
                if (!pid_alive_in_proc(pid, PEERS[i].proc_sub)) {
                    dead = 1;
                    break;
                }
            }
            if (!dead) {
                (void)kill((pid_t)pid, SIGKILL);
                for (int w = 0; w < 4; w++) {
                    sleep_ms_short(25);
                    if (!pid_alive_in_proc(pid, PEERS[i].proc_sub)) {
                        dead = 1;
                        break;
                    }
                }
            }
        }
        if (dead) {
            unlink(pid_p);
            unlink(ui_p);
            unlink(st_p);
            for (int w = 0; w < 14; w++) {
                BiBtState bts;
                if (bi_bt_state_read(&bts, NULL) != 0 || !bts.connected || !bts.stream_running) break;
                sleep_ms_short(25);
            }
            sleep_ms_short(60);
        }
    }
    return preempted;
}

/* =========================================================================
 * Bluetooth, USB Audio, EQ Shm, PowerTuner & Tailscale IPC
 * ========================================================================= */

static int json_get_bool_or_int(const cJSON *it) {
    if (!it) return 0;
    if (cJSON_IsBool(it)) return cJSON_IsTrue(it) ? 1 : 0;
    if (cJSON_IsNumber(it)) return it->valueint ? 1 : 0;
    return 0;
}

int bi_bt_state_read(BiBtState *out, BiFileCache *cache) {
    if (!out) return -1;
    char p[BI_MAX_PATH], buf[4096];
    make_rt_path(p, sizeof(p), "btaudio_state.json");
    int rc = bi_read_file_cached(p, cache, buf, sizeof(buf), NULL);
    if (rc != 0) return rc;

    cJSON *root = cJSON_Parse(buf);
    if (!root) return -1;

    memset(out, 0, sizeof(*out));
    const cJSON *dr = cJSON_GetObjectItemCaseSensitive(root, "daemon_running");
    const cJSON *cn = cJSON_GetObjectItemCaseSensitive(root, "connected");
    const cJSON *sr = cJSON_GetObjectItemCaseSensitive(root, "stream_running");
    const cJSON *rate = cJSON_GetObjectItemCaseSensitive(root, "sample_rate");
    const cJSON *vl = cJSON_GetObjectItemCaseSensitive(root, "vol_l");
    const cJSON *sv = cJSON_GetObjectItemCaseSensitive(root, "soft_volume");
    const cJSON *dt = cJSON_GetObjectItemCaseSensitive(root, "delay_tenth_ms");
    const cJSON *bp = cJSON_GetObjectItemCaseSensitive(root, "bat_pct");
    out->daemon_running = json_get_bool_or_int(dr);
    out->connected      = json_get_bool_or_int(cn);
    out->stream_running = json_get_bool_or_int(sr);
    if (cJSON_IsNumber(rate)) out->sample_rate = rate->valueint;
    if (cJSON_IsNumber(vl))   out->vol_pct = vl->valueint;
    out->soft_volume    = json_get_bool_or_int(sv);
    if (cJSON_IsNumber(dt) && dt->valueint > 0) out->delay_tenth_ms = dt->valueint;
    out->bat_pct        = (cJSON_IsNumber(bp) && bp->valueint >= 0 && bp->valueint <= 100) ? bp->valueint : -1;
    copy_json_str(root, "dev_mac", out->dev_mac, sizeof(out->dev_mac));
    copy_json_str(root, "dev_name", out->dev_name, sizeof(out->dev_name));
    copy_json_str(root, "pcm_path", out->pcm_path, sizeof(out->pcm_path));
    copy_json_str(root, "active_codec", out->active_codec, sizeof(out->active_codec));

    const cJSON *pd = cJSON_GetObjectItemCaseSensitive(root, "paired_devices");
    if (cJSON_IsArray(pd)) {
        const cJSON *item = NULL;
        cJSON_ArrayForEach(item, pd) {
            if (out->paired_count >= BI_BT_MAX_PAIRED) break;
            if (!cJSON_IsObject(item)) continue;
            BiBtPairedDev *dst = &out->paired[out->paired_count];
            copy_json_str(item, "mac", dst->mac, sizeof(dst->mac));
            copy_json_str(item, "name", dst->name, sizeof(dst->name));
            dst->connected = json_get_bool_or_int(cJSON_GetObjectItemCaseSensitive(item, "connected"));
            if (dst->mac[0]) out->paired_count++;
        }
    }

    cJSON_Delete(root);
    return 0;
}

int bi_bt_send_cmd(const char *cmd) {
    if (!cmd || !cmd[0]) return -1;
    char p[BI_MAX_PATH];
    make_rt_path(p, sizeof(p), "btaudio_cmd");
    struct stat st;
    if (stat(p, &st) == 0 && S_ISFIFO(st.st_mode)) {
        return bi_send_ctl_cmd(p, cmd);
    }
    char line[256];
    size_t clen = strlen(cmd);
    int has_nl = (clen > 0 && cmd[clen - 1] == '\n');
    int n = snprintf(line, sizeof(line), "%s%s", cmd, has_nl ? "" : "\n");
    if (n <= 0 || (size_t)n >= sizeof(line)) return -1;
    return bi_write_file_atomic(p, line, (size_t)n);
}

int bi_usbaudio_state_read(BiUsbAudioState *out, BiFileCache *cache) {
    if (!out) return -1;
    char p[BI_MAX_PATH], buf[2048];
    make_rt_path(p, sizeof(p), "usbaudio_state.json");
    int rc = bi_read_file_cached(p, cache, buf, sizeof(buf), NULL);
    if (rc != 0) return rc;

    cJSON *root = cJSON_Parse(buf);
    if (!root) return -1;

    memset(out, 0, sizeof(*out));
    const cJSON *dr  = cJSON_GetObjectItemCaseSensitive(root, "daemon_running");
    const cJSON *cn  = cJSON_GetObjectItemCaseSensitive(root, "connected");
    const cJSON *ci  = cJSON_GetObjectItemCaseSensitive(root, "card_index");
    const cJSON *sv  = cJSON_GetObjectItemCaseSensitive(root, "sys_vol");
    const cJSON *mu  = cJSON_GetObjectItemCaseSensitive(root, "muted");
    const cJSON *eq  = cJSON_GetObjectItemCaseSensitive(root, "eq_enabled");
    const cJSON *hp  = cJSON_GetObjectItemCaseSensitive(root, "hp_plugged");
    out->daemon_running = json_get_bool_or_int(dr);
    out->connected      = json_get_bool_or_int(cn);
    if (cJSON_IsNumber(ci)) out->card_index = ci->valueint;
    if (cJSON_IsNumber(sv)) out->sys_vol = sv->valueint;
    out->muted          = json_get_bool_or_int(mu);
    out->eq_enabled     = json_get_bool_or_int(eq);
    out->hp_plugged     = json_get_bool_or_int(hp);
    copy_json_str(root, "card_name", out->card_name, sizeof(out->card_name));
    out->usbdsd_locked = bi_usbdsd_is_locked();

    cJSON_Delete(root);
    return 0;
}

int bi_usbaudio_send_cmd(const char *cmd) {
    char p[BI_MAX_PATH];
    make_rt_path(p, sizeof(p), "usbaudio_cmd");
    return bi_send_ctl_cmd(p, cmd);
}

int bi_eq_shm_read(const char *shm_path, BiEqShm *out) {
    char def_path[BI_MAX_PATH];
    if (!shm_path || !shm_path[0]) {
        make_rt_path(def_path, sizeof(def_path), "usbeq_params.bin");
        shm_path = def_path;
    }
    if (!out) return -1;
    int fd = open(shm_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    BiEqShm tmp;
    ssize_t nr = -1;
    /* seqlock reader: retry while a writer is in the middle (odd) or finished one (changed).
     * After a few tries take what is there, so a writer that died mid-update can't wedge readers. */
    for (int attempt = 0; attempt < 8; attempt++) {
        uint32_t after = 0;
        nr = pread(fd, &tmp, sizeof(tmp), 0);
        if (nr != (ssize_t)sizeof(tmp)) break;
        if (!(tmp.version & 1u) &&
            pread(fd, &after, sizeof(after), offsetof(BiEqShm, version)) == (ssize_t)sizeof(after) &&
            after == tmp.version) break;
        usleep(100);
    }
    close(fd);
    if (nr != (ssize_t)sizeof(tmp)) return -1;
    if (tmp.magic != BI_USBEQ_MAGIC || tmp.abi_ver != BI_USBEQ_ABI_VER) return -1;
    *out = tmp;
    return 0;
}

int bi_eq_shm_write(const char *shm_path, const BiEqShm *in, int preserve_sw_vol) {
    char def_path[BI_MAX_PATH];
    if (!shm_path || !shm_path[0]) {
        make_rt_path(def_path, sizeof(def_path), "usbeq_params.bin");
        shm_path = def_path;
    }
    if (!in) return -1;

    int fd = open(shm_path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    (void)flock(fd, LOCK_EX);
    struct stat st;
    if (fstat(fd, &st) != 0 || (size_t)st.st_size != sizeof(BiEqShm)) {
        if (ftruncate(fd, (off_t)sizeof(BiEqShm)) != 0) {
            (void)flock(fd, LOCK_UN);
            close(fd);
            return -1;
        }
    }
    void *mapped = mmap(NULL, sizeof(BiEqShm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mapped == MAP_FAILED) {
        (void)flock(fd, LOCK_UN);
        close(fd);
        return -1;
    }

    BiEqShm *dst = (BiEqShm *)mapped;
    int have_cur = (dst->magic == BI_USBEQ_MAGIC && dst->abi_ver == BI_USBEQ_ABI_VER);
    uint32_t seq_v = have_cur ? dst->version : 0u;
    if (seq_v & 1u) seq_v++;
    uint32_t odd_v = seq_v + 1u;
    if (odd_v == 0u) odd_v = 1u;
    uint32_t even_v = odd_v + 1u;
    if (in->version > even_v) {
        even_v = (in->version & 1u) ? (in->version + 1u) : in->version;
        if (even_v == 0u) even_v = 2u;
    }

    int32_t sw_act  = (preserve_sw_vol && have_cur) ? dst->sw_vol_active : in->sw_vol_active;
    float   sw_gain = (preserve_sw_vol && have_cur) ? dst->sw_vol_gain   : in->sw_vol_gain;

    __atomic_store_n(&dst->version, odd_v, __ATOMIC_RELEASE);
    dst->magic = BI_USBEQ_MAGIC;
    dst->abi_ver = BI_USBEQ_ABI_VER;
    dst->enabled = in->enabled;
    dst->eq_mode = in->eq_mode;
    dst->auto_preamp = in->auto_preamp;
    dst->num_bands = in->num_bands;
    dst->preamp_db = in->preamp_db;
    memcpy(dst->bands, in->bands, sizeof(dst->bands));
    dst->sw_vol_active = sw_act;
    dst->sw_vol_gain = sw_gain;
    __atomic_store_n(&dst->version, even_v, __ATOMIC_RELEASE);

    munmap(dst, sizeof(BiEqShm));
    (void)flock(fd, LOCK_UN);
    close(fd);
    return 0;
}

int bi_usbdsd_lock_acquire(int owner_pid) {
    char p[BI_MAX_PATH], buf[32];
    make_rt_path(p, sizeof(p), "usbaudio_usbdsd.lock");
    int pid = owner_pid > 0 ? owner_pid : (int)getpid();
    int n = snprintf(buf, sizeof(buf), "%d\n", pid);
    return bi_write_file_atomic(p, buf, (size_t)n);
}

int bi_usbdsd_lock_release(int owner_pid) {
    char p[BI_MAX_PATH];
    make_rt_path(p, sizeof(p), "usbaudio_usbdsd.lock");
    int cur = 0;
    if (read_int_file(p, &cur) == 0 && owner_pid > 0 && cur != owner_pid) {
        return -1;
    }
    return unlink(p);
}

int bi_usbdsd_is_locked(void) {
    char p[BI_MAX_PATH];
    make_rt_path(p, sizeof(p), "usbaudio_usbdsd.lock");
    int pid = 0;
    if (read_int_file(p, &pid) != 0) return 0;
    if (pid <= 1) return 0;
    if (pid_alive_in_proc(pid, NULL)) return 1;
    /* Stale lock from dead process */
    unlink(p);
    return 0;
}

int bi_powertuner_send_cmd(const char *cmd) {
    char p[BI_MAX_PATH];
    make_rt_path(p, sizeof(p), "powertuner.ctl");
    return bi_send_ctl_cmd(p, cmd);
}

void bi_powertuner_audio_floor(int khz, int cores) {
    static int      s_khz = 0, s_cores = 0;
    static uint64_t s_sent_ms = 0;
    if (khz <= 0) khz = cores = 0;
    uint64_t now = now_ms_monotonic();
    if (khz == s_khz && cores == s_cores && (khz == 0 || now - s_sent_ms < 5000u)) return;
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "audio_floor %d %d %d", khz, cores, (int)getpid());
    if (bi_powertuner_send_cmd(cmd) != 0) return;
    s_khz = khz;
    s_cores = cores;
    s_sent_ms = now;
}

static void adapt_send(int khz, int cores, int fg, int steady) {
    static int      s_khz = 0, s_cores = 0, s_fg = 0;
    static uint64_t s_sent_ms = 0;
    if (khz <= 0) khz = cores = fg = 0;
    uint64_t now = now_ms_monotonic();
    if (khz == s_khz && cores == s_cores && fg == s_fg && (khz == 0 || now - s_sent_ms < 5000u)) return;
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "adapt %d %d %d %d%s", (int)getpid(), fg, khz, cores, steady ? " 1" : "");
    if (bi_powertuner_send_cmd(cmd) != 0) return;
    s_khz = khz;
    s_cores = cores;
    s_fg = fg;
    s_sent_ms = now;
}

void bi_powertuner_adapt(int khz, int cores, int fg) { adapt_send(khz, cores, fg, 0); }

void bi_powertuner_adapt_steady(int khz, int cores, int fg) { adapt_send(khz, cores, fg, 1); }

void bi_powertuner_adapt_xruns(unsigned total) {
    static unsigned s_sent = 0;
    static uint64_t s_sent_ms = 0;
    if (total <= s_sent) { s_sent = total; return; }   /* lower = the counter restarted */
    uint64_t now = now_ms_monotonic();
    if (s_sent_ms && now - s_sent_ms < 1000u) return;
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "adapt_xrun %d %u", (int)getpid(), total - s_sent);
    if (bi_powertuner_send_cmd(cmd) != 0) return;
    s_sent = total;
    s_sent_ms = now;
}

void bi_powertuner_adapt_boost(int khz, int ms) {
    static uint64_t s_sent_ms = 0;
    static int      s_khz = 0;
    uint64_t now = now_ms_monotonic();
    if (khz <= s_khz && s_sent_ms && now - s_sent_ms < 500u) return;
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "adapt_boost %d %d", khz, ms);
    if (bi_powertuner_send_cmd(cmd) != 0) return;
    s_khz = khz;
    s_sent_ms = now;
}

static int json_uint(const char *json, const char *key, int *out) {
    const char *p = strstr(json, key);
    if (!p) return -1;
    p += strlen(key);
    while (*p == ' ' || *p == '\t' || *p == ':') p++;
    if (*p < '0' || *p > '9') return -1;
    *out = atoi(p);
    return 0;
}

int bi_powertuner_state_read(int *preset, int *eco_mode) {
    char p[BI_MAX_PATH], buf[512];
    int pid = 0, tune = 0, eco = 0;
    make_rt_path(p, sizeof(p), "powertuner_daemon.pid");
    /* A state file left behind by a dead daemon no longer describes the hardware */
    if (read_int_file(p, &pid) != 0 || !pid_alive_in_proc(pid, "powertuner")) return -1;
    make_rt_path(p, sizeof(p), "powertuner_state.json");
    if (bi_read_file_cached(p, NULL, buf, sizeof(buf), NULL) != 0) return -1;
    if (json_uint(buf, "\"preset\"", &tune) != 0 || json_uint(buf, "\"eco_mode\"", &eco) != 0) return -1;
    if (preset) *preset = tune;
    if (eco_mode) *eco_mode = eco;
    return 0;
}

int bi_powertuner_adaptive_read(void) {
    char p[BI_MAX_PATH], buf[512];
    int pid = 0, on = 0;
    make_rt_path(p, sizeof(p), "powertuner_daemon.pid");
    if (read_int_file(p, &pid) != 0 || !pid_alive_in_proc(pid, "powertuner")) return -1;
    make_rt_path(p, sizeof(p), "powertuner_state.json");
    if (bi_read_file_cached(p, NULL, buf, sizeof(buf), NULL) != 0) return -1;
    if (json_uint(buf, "\"adaptive\"", &on) != 0) return -1; /* a daemon without the adaptive clock */
    return on != 0;
}

int bi_osd_toast_send(const char *id, const char *text, const char *bg_png_path, int duration_ms) {
    char p[BI_MAX_PATH];
    make_rt_path(p, sizeof(p), "trimui_osd/osd_toast_msg");

    char esc_id[128], esc_txt[512], esc_bg[512];
    bi_json_escape(id ? id : "bricktodap", esc_id, sizeof(esc_id));
    bi_json_escape(text ? text : "", esc_txt, sizeof(esc_txt));
    bi_json_escape(bg_png_path ? bg_png_path : "", esc_bg, sizeof(esc_bg));

    char json[1280];
    int n;
    if (bg_png_path && bg_png_path[0]) {
        n = snprintf(json, sizeof(json),
            "{\"id\":\"%s\",\"msg\":\"%s\",\"bg\":\"%s\",\"duration\":%d}\n",
            esc_id, esc_txt, esc_bg, duration_ms > 0 ? duration_ms : 1500);
    } else {
        n = snprintf(json, sizeof(json),
            "{\"id\":\"%s\",\"msg\":\"%s\",\"duration\":%d}\n",
            esc_id, esc_txt, duration_ms > 0 ? duration_ms : 1500);
    }
    if (n <= 0 || (size_t)n >= sizeof(json)) return -1;
    return bi_write_file_atomic(p, json, (size_t)n);
}

int bi_osd_device_toast_send(const char *dev_kind, const char *dev_name,
                             int connected, int duration_ms) {
    char p[BI_MAX_PATH];
    make_rt_path(p, sizeof(p), "trimui_osd/osd_toast_msg");

    const char *kind = (dev_kind && dev_kind[0]) ? dev_kind : "usb";
    const char *raw_name = (dev_name && dev_name[0]) ? dev_name : "";
    char msg[256];
    if (strcmp(kind, "jack") == 0 && !raw_name[0]) {
        snprintf(msg, sizeof(msg), "%s",
                 connected ? "\xE5\xB7\xB2\xE6\x8E\xA5\xE5\x85\xA5 \xC2\xB7 3.5mm \xE8\x80\xB3\xE6\x9C\xBA"
                           : "\xE5\xB7\xB2\xE6\x8B\x94\xE5\x87\xBA \xC2\xB7 3.5mm \xE8\x80\xB3\xE6\x9C\xBA");
    } else {
        const char *fallback = strcmp(kind, "bt") == 0 ? "\xE8\x93\x9D\xE7\x89\x99\xE9\x9F\xB3\xE9\xA2\x91"
                             : strcmp(kind, "usb") == 0 ? "USB DAC"
                             : "\xE9\x9F\xB3\xE9\xA2\x91\xE8\xAE\xBE\xE5\xA4\x87";
        snprintf(msg, sizeof(msg), "%s \xC2\xB7 %s",
                 connected ? "\xE5\xB7\xB2\xE6\x8E\xA5\xE5\x85\xA5" : "\xE5\xB7\xB2\xE6\x96\xAD\xE5\xBC\x80",
                 raw_name[0] ? raw_name : fallback);
    }

    char esc_kind[32], esc_name[256], esc_msg[512];
    bi_json_escape(kind, esc_kind, sizeof(esc_kind));
    bi_json_escape(raw_name, esc_name, sizeof(esc_name));
    bi_json_escape(msg, esc_msg, sizeof(esc_msg));

    char json[1024];
    int dur = duration_ms > 0 ? duration_ms : 2200;
    int n = snprintf(json, sizeof(json),
                     "{\"type\":\"%s\",\"id\":\"bricktodap.device\",\"dev\":\"%s\","
                     "\"name\":\"%s\",\"message\":\"%s\",\"duration\":%d}\n",
                     connected ? "dev_on" : "dev_off", esc_kind, esc_name, esc_msg, dur);
    if (n <= 0 || (size_t)n >= sizeof(json)) return -1;
    return bi_write_file_atomic(p, json, (size_t)n);
}

int bi_osd_wifi_toast_send(const char *state, const char *message, int duration_ms) {
    char p[BI_MAX_PATH];
    make_rt_path(p, sizeof(p), "trimui_osd/osd_toast_msg");

    const char *st = (state && state[0]) ? state : "connecting";
    const char *msg = (message && message[0]) ? message : "";
    char esc_st[32], esc_msg[512];
    bi_json_escape(st, esc_st, sizeof(esc_st));
    bi_json_escape(msg, esc_msg, sizeof(esc_msg));

    char json[768];
    int dur = duration_ms > 0 ? duration_ms : 2000;
    int n = snprintf(json, sizeof(json),
                     "{\"type\":\"wifi\",\"id\":\"bricktodap.wifi\",\"state\":\"%s\","
                     "\"message\":\"%s\",\"duration\":%d}\n",
                     esc_st, esc_msg, dur);
    if (n <= 0 || (size_t)n >= sizeof(json)) return -1;
    return bi_write_file_atomic(p, json, (size_t)n);
}

int bi_tailscale_state_read(BiTailscaleState *out, BiFileCache *cache) {
    if (!out) return -1;
    char p[BI_MAX_PATH], buf[1024];
    make_rt_path(p, sizeof(p), "tailscale_state.json");
    int rc = bi_read_file_cached(p, cache, buf, sizeof(buf), NULL);
    if (rc != 0) return rc;

    cJSON *root = cJSON_Parse(buf);
    if (!root) return -1;

    memset(out, 0, sizeof(*out));
    const cJSON *dr = cJSON_GetObjectItemCaseSensitive(root, "daemon_running");
    const cJSON *op = cJSON_GetObjectItemCaseSensitive(root, "online_peers");
    const cJSON *tp = cJSON_GetObjectItemCaseSensitive(root, "total_peers");
    out->daemon_running = json_get_bool_or_int(dr);
    if (cJSON_IsNumber(op)) out->online_peers = op->valueint;
    if (cJSON_IsNumber(tp)) out->total_peers = tp->valueint;
    copy_json_str(root, "backend_state", out->backend_state, sizeof(out->backend_state));
    copy_json_str(root, "self_ip", out->self_ip, sizeof(out->self_ip));
    copy_json_str(root, "self_host", out->self_host, sizeof(out->self_host));

    cJSON_Delete(root);
    return 0;
}

int bi_tailscale_state_write(const BiTailscaleState *in) {
    if (!in) return -1;
    char esc_bs[80], esc_ip[140], esc_host[280];
    bi_json_escape(in->backend_state, esc_bs, sizeof(esc_bs));
    bi_json_escape(in->self_ip, esc_ip, sizeof(esc_ip));
    bi_json_escape(in->self_host, esc_host, sizeof(esc_host));

    char json[768];
    int n = snprintf(json, sizeof(json),
        "{\"daemon_running\":%d,\"backend_state\":\"%s\","
        "\"self_ip\":\"%s\",\"self_host\":\"%s\","
        "\"online_peers\":%d,\"total_peers\":%d}\n",
        in->daemon_running, esc_bs, esc_ip, esc_host,
        in->online_peers, in->total_peers);
    if (n <= 0 || (size_t)n >= sizeof(json)) return -1;

    char p[BI_MAX_PATH];
    make_rt_path(p, sizeof(p), "tailscale_state.json");
    return bi_write_file_atomic(p, json, (size_t)n);
}

/* =========================================================================
 * Loosely Coupled Common-Module Helpers (EQ, BT, Route, SettingsUI)
 * Zero libbrick_audio / zero -lm dependency.
 * ========================================================================= */

static const float K_EQ_DEF_FREQS[BI_USBEQ_MAX_BANDS] = {
    31.0f, 62.0f, 125.0f, 250.0f, 500.0f,
    1000.0f, 2000.0f, 4000.0f, 8000.0f, 16000.0f
};

typedef struct {
    const char *id;
    const char *name_zh;
    const char *name_en;
    float       gains[BI_USBEQ_MAX_BANDS];
} BiBuiltinEqDef;

static const BiBuiltinEqDef K_BUILTIN_EQ_PRESETS[7] = {
    { "flat",   "平直原声 (Flat)",          "Flat",
      {  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f } },
    { "harman", "哈曼目标 (Harman IEM)",    "Harman IEM",
      {  4.5f,  5.5f,  2.5f, -2.0f, -0.5f,  0.5f,  3.0f,  4.0f,  1.0f,  2.5f } },
    { "bass",   "低频增强 (Bass Boost)",    "Bass Boost",
      {  7.5f,  8.5f,  5.5f,  1.5f, -1.5f, -2.0f, -0.5f,  0.5f,  1.5f,  1.5f } },
    { "vocal",  "人声清晰 (Vocal / ASMR)",  "Vocal / ASMR",
      { -4.5f, -4.0f, -2.5f,  0.0f,  2.0f,  4.5f,  5.5f,  3.0f, -3.5f,  2.0f } },
    { "retro",  "复古暖声 (Retro Warm)",    "Retro Warm",
      {  3.5f,  5.0f,  4.5f,  3.0f,  1.5f,  0.0f, -2.5f, -5.0f, -6.5f, -7.0f } },
    { "bright", "通透解析 (Bright Detail)", "Bright Detail",
      { -3.5f, -3.0f, -2.0f, -1.5f, -0.5f,  1.0f,  3.5f,  5.5f,  6.5f,  7.0f } },
    { "night",  "深夜轻听 (Late Night)",    "Late Night",
      {  5.5f,  6.0f,  3.0f,  1.0f, -0.5f, -1.0f, -2.5f, -3.5f, -1.5f, -2.5f } }
};

static const BiBtCodecPreset K_BT_CODEC_PRESETS[BI_BT_CODEC_PRESET_COUNT] = {
    { 0, "auto",     "自动最高清 (LDAC/aptX-HD)", "Auto HD (LDAC/aptX-HD)" },
    { 1, "ldac_hq",  "LDAC 高码率 (990k)",       "LDAC HQ (990k)" },
    { 2, "ldac_abr", "LDAC 自适应 (ABR)",        "LDAC Adaptive (ABR)" },
    { 3, "aptxhd",   "aptX-HD (576k)",           "aptX-HD (576k)" },
    { 4, "aac",      "AAC (通用)",               "AAC" },
    { 5, "sbcxq",    "SBC-XQ (551k)",            "SBC-XQ (551k)" }
};

static float bi_clamp_f(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void resolve_daemon_dir(const char *name, const char *legacy_name,
                               char *out, size_t sz) {
    const char *env = getenv("BRICK_CONFIG_DIR");
    if (env && env[0]) {
        snprintf(out, sz, "%s/daemons/%s", env, name);
        return;
    }
    char cand[BI_MAX_PATH];
    snprintf(cand, sizeof(cand), "/mnt/SDCARD/System/bricktodap/daemons/%s", name);
    struct stat st;
    if (stat(cand, &st) == 0 && S_ISDIR(st.st_mode)) {
        snprintf(out, sz, "%s", cand);
        return;
    }
    if (legacy_name && legacy_name[0]) {
        char leg[BI_MAX_PATH];
        snprintf(leg, sizeof(leg), "/mnt/SDCARD/Apps/%s", legacy_name);
        if (stat(leg, &st) == 0 && S_ISDIR(st.st_mode)) {
            snprintf(out, sz, "%s", leg);
            return;
        }
    }
    snprintf(out, sz, "%s", cand);
}

static void eq_shm_path_for_target(BiEqTarget tgt, char *out, size_t sz) {
    switch (tgt) {
    case BI_EQ_TGT_BUILTIN: make_rt_path(out, sz, "usbeq_builtin_params.bin"); break;
    case BI_EQ_TGT_BT:      make_rt_path(out, sz, "usbeq_bt_params.bin"); break;
    default:                make_rt_path(out, sz, "usbeq_params.bin"); break;
    }
}

static const char *eq_target_token(BiEqTarget tgt) {
    switch (tgt) {
    case BI_EQ_TGT_BUILTIN: return "builtin";
    case BI_EQ_TGT_BT:      return "bt";
    default:                return "usb";
    }
}

static cJSON *read_json_file_alloc(const char *path) {
    if (!path || !path[0]) return NULL;
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long sz = ftell(fp);
    if (sz <= 0 || sz > 1024L * 1024L) {
        fclose(fp);
        return NULL;
    }
    rewind(fp);
    char *buf = (char *)malloc((size_t)sz + 1u);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    size_t nr = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[nr] = '\0';
    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (root && !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

static int write_json_file_atomic(const char *path, cJSON *root) {
    if (!path || !path[0] || !root) return -1;
    char *out = cJSON_Print(root);
    if (!out) return -1;
    int rc = bi_write_file_atomic(path, out, strlen(out));
    free(out);
    return rc;
}

static void set_json_bool(cJSON *obj, const char *key, int val) {
    cJSON_DeleteItemFromObjectCaseSensitive(obj, key);
    cJSON_AddBoolToObject(obj, key, val ? 1 : 0);
}

static void set_json_num(cJSON *obj, const char *key, double val) {
    cJSON_DeleteItemFromObjectCaseSensitive(obj, key);
    cJSON_AddNumberToObject(obj, key, val);
}

static void set_json_str(cJSON *obj, const char *key, const char *val) {
    cJSON_DeleteItemFromObjectCaseSensitive(obj, key);
    cJSON_AddStringToObject(obj, key, val ? val : "");
}

static void set_json_item(cJSON *obj, const char *key, cJSON *item) {
    cJSON_DeleteItemFromObjectCaseSensitive(obj, key);
    cJSON_AddItemToObject(obj, key, item);
}

static cJSON *bands_array_from_struct(const BiEqBand *bands) {
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < BI_USBEQ_MAX_BANDS; i++) {
        cJSON *el = cJSON_CreateObject();
        cJSON_AddNumberToObject(el, "type", bands[i].type);
        cJSON_AddBoolToObject(el, "enabled", bands[i].enabled ? 1 : 0);
        cJSON_AddNumberToObject(el, "freq", (double)bands[i].freq_hz);
        cJSON_AddNumberToObject(el, "gain", (double)bands[i].gain_db);
        cJSON_AddNumberToObject(el, "q", (double)bands[i].q);
        cJSON_AddItemToArray(arr, el);
    }
    return arr;
}

static cJSON *create_default_bands_json(void) {
    BiEqBand def[BI_USBEQ_MAX_BANDS];
    for (int i = 0; i < BI_USBEQ_MAX_BANDS; i++) {
        def[i].type = 0;
        def[i].enabled = 1;
        def[i].freq_hz = K_EQ_DEF_FREQS[i];
        def[i].gain_db = 0.0f;
        def[i].q = 1.414f;
    }
    return bands_array_from_struct(def);
}

static cJSON *create_default_profile_json(int enabled_def) {
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddBoolToObject(obj, "eq_enabled", enabled_def ? 1 : 0);
    cJSON_AddStringToObject(obj, "active_preset_id", "flat");
    cJSON_AddNumberToObject(obj, "eq_mode", 0);
    cJSON_AddBoolToObject(obj, "auto_preamp", 1);
    cJSON_AddNumberToObject(obj, "preamp_db", 0.0);
    cJSON_AddItemToObject(obj, "bands", create_default_bands_json());
    return obj;
}

static cJSON *create_default_settings_json(void) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "vol_curve", 0);
    cJSON_AddBoolToObject(root, "eq_enabled", 1);
    cJSON_AddBoolToObject(root, "eq_install_on_boot", 1);
    cJSON_AddStringToObject(root, "active_preset_id", "flat");
    cJSON_AddNumberToObject(root, "eq_mode", 0);
    cJSON_AddBoolToObject(root, "auto_preamp", 1);
    cJSON_AddNumberToObject(root, "preamp_db", 0.0);
    cJSON_AddItemToObject(root, "bands", create_default_bands_json());
    cJSON_AddItemToObject(root, "builtin_eq", create_default_profile_json(0));
    cJSON_AddItemToObject(root, "bt_eq", create_default_profile_json(0));
    return root;
}

static cJSON *get_target_profile_ro(const cJSON *root, BiEqTarget tgt) {
    if (!root) return NULL;
    if (tgt == BI_EQ_TGT_BUILTIN) {
        cJSON *p = cJSON_GetObjectItemCaseSensitive(root, "builtin_eq");
        return cJSON_IsObject(p) ? p : NULL;
    }
    if (tgt == BI_EQ_TGT_BT) {
        cJSON *p = cJSON_GetObjectItemCaseSensitive(root, "bt_eq");
        return cJSON_IsObject(p) ? p : NULL;
    }
    return (cJSON *)root;
}

static cJSON *get_or_create_target_profile(cJSON *root, BiEqTarget tgt) {
    if (!root) return NULL;
    const char *key = (tgt == BI_EQ_TGT_BUILTIN) ? "builtin_eq"
                    : ((tgt == BI_EQ_TGT_BT) ? "bt_eq" : NULL);
    if (!key) return root;
    cJSON *p = cJSON_GetObjectItemCaseSensitive(root, key);
    if (!cJSON_IsObject(p)) {
        cJSON_DeleteItemFromObjectCaseSensitive(root, key);
        p = create_default_profile_json(0);
        cJSON_AddItemToObject(root, key, p);
    }
    return p;
}

static void init_default_shm(BiEqShm *shm, int enabled) {
    memset(shm, 0, sizeof(*shm));
    shm->magic = BI_USBEQ_MAGIC;
    shm->abi_ver = BI_USBEQ_ABI_VER;
    shm->enabled = enabled ? 1 : 0;
    shm->eq_mode = 0;
    shm->auto_preamp = 1;
    shm->num_bands = BI_USBEQ_MAX_BANDS;
    shm->preamp_db = 0.0f;
    for (int i = 0; i < BI_USBEQ_MAX_BANDS; i++) {
        shm->bands[i].type = 0;
        shm->bands[i].enabled = 1;
        shm->bands[i].freq_hz = K_EQ_DEF_FREQS[i];
        shm->bands[i].gain_db = 0.0f;
        shm->bands[i].q = 1.414f;
    }
    shm->sw_vol_active = 0;
    shm->sw_vol_gain = 1.0f;
}

static void bands_from_json_arr(const cJSON *arr, BiEqBand *bands) {
    if (!cJSON_IsArray(arr)) return;
    int n = cJSON_GetArraySize(arr);
    if (n > BI_USBEQ_MAX_BANDS) n = BI_USBEQ_MAX_BANDS;
    for (int i = 0; i < n; i++) {
        cJSON *el = cJSON_GetArrayItem(arr, i);
        if (!cJSON_IsObject(el)) continue;
        cJSON *t = cJSON_GetObjectItemCaseSensitive(el, "type");
        cJSON *en = cJSON_GetObjectItemCaseSensitive(el, "enabled");
        cJSON *f = cJSON_GetObjectItemCaseSensitive(el, "freq");
        cJSON *g = cJSON_GetObjectItemCaseSensitive(el, "gain");
        cJSON *q = cJSON_GetObjectItemCaseSensitive(el, "q");
        if (cJSON_IsNumber(t)) {
            int tp = t->valueint;
            if (tp < 0) tp = 0;
            if (tp > 2) tp = 2;
            bands[i].type = tp;
        }
        if (en) bands[i].enabled = json_get_bool_or_int(en);
        if (cJSON_IsNumber(f)) bands[i].freq_hz = bi_clamp_f((float)f->valuedouble, 20.0f, 20000.0f);
        if (cJSON_IsNumber(g)) bands[i].gain_db = bi_clamp_f((float)g->valuedouble, -12.0f, 12.0f);
        if (cJSON_IsNumber(q)) bands[i].q       = bi_clamp_f((float)q->valuedouble, 0.3f, 10.0f);
    }
}

static void profile_json_to_shm(const cJSON *prof, BiEqShm *shm, int default_enabled) {
    init_default_shm(shm, default_enabled);
    if (!prof) return;
    const cJSON *en = cJSON_GetObjectItemCaseSensitive(prof, "eq_enabled");
    const cJSON *md = cJSON_GetObjectItemCaseSensitive(prof, "eq_mode");
    const cJSON *ap = cJSON_GetObjectItemCaseSensitive(prof, "auto_preamp");
    const cJSON *pa = cJSON_GetObjectItemCaseSensitive(prof, "preamp_db");
    if (en) shm->enabled = json_get_bool_or_int(en);
    if (cJSON_IsNumber(md)) shm->eq_mode = md->valueint ? 1 : 0;
    if (ap) shm->auto_preamp = json_get_bool_or_int(ap);
    if (cJSON_IsNumber(pa)) shm->preamp_db = bi_clamp_f((float)pa->valuedouble, -15.0f, 6.0f);
    bands_from_json_arr(cJSON_GetObjectItemCaseSensitive(prof, "bands"), shm->bands);
}

typedef struct {
    char     id[32];
    char     name_zh[64];
    char     name_en[64];
    int      is_custom;
    int      eq_mode;
    int      auto_preamp;
    float    preamp_db;
    BiEqBand bands[BI_USBEQ_MAX_BANDS];
} BiResolvedPreset;

static int load_all_presets_internal(BiResolvedPreset *out, int max_n) {
    if (!out || max_n <= 0) return 0;
    int count = 0;

    for (int i = 0; i < 7 && count < max_n; i++) {
        BiResolvedPreset *p = &out[count++];
        memset(p, 0, sizeof(*p));
        snprintf(p->id, sizeof(p->id), "%s", K_BUILTIN_EQ_PRESETS[i].id);
        snprintf(p->name_zh, sizeof(p->name_zh), "%s", K_BUILTIN_EQ_PRESETS[i].name_zh);
        snprintf(p->name_en, sizeof(p->name_en), "%s", K_BUILTIN_EQ_PRESETS[i].name_en);
        p->is_custom = 0;
        p->eq_mode = 0;
        p->auto_preamp = 1;
        p->preamp_db = 0.0f;
        for (int b = 0; b < BI_USBEQ_MAX_BANDS; b++) {
            p->bands[b].type = 0;
            p->bands[b].enabled = 1;
            p->bands[b].freq_hz = K_EQ_DEF_FREQS[b];
            p->bands[b].gain_db = K_BUILTIN_EQ_PRESETS[i].gains[b];
            p->bands[b].q = 1.414f;
        }
    }

    int custom_start = count;
    for (int c = 0; c < 4 && count < max_n; c++) {
        BiResolvedPreset *p = &out[count++];
        memset(p, 0, sizeof(*p));
        snprintf(p->id, sizeof(p->id), "custom%d", c + 1);
        snprintf(p->name_zh, sizeof(p->name_zh), "自定义 %d", c + 1);
        snprintf(p->name_en, sizeof(p->name_en), "Custom %d", c + 1);
        p->is_custom = 1;
        p->eq_mode = 0;
        p->auto_preamp = 1;
        p->preamp_db = 0.0f;
        for (int b = 0; b < BI_USBEQ_MAX_BANDS; b++) {
            p->bands[b].type = 0;
            p->bands[b].enabled = 1;
            p->bands[b].freq_hz = K_EQ_DEF_FREQS[b];
            p->bands[b].gain_db = 0.0f;
            p->bands[b].q = 1.414f;
        }
    }

    char dir[BI_MAX_PATH], ppath[BI_MAX_PATH + 32];
    resolve_daemon_dir("usbaudio", "UsbAudio", dir, sizeof(dir));
    snprintf(ppath, sizeof(ppath), "%s/eq_presets.json", dir);
    cJSON *root = read_json_file_alloc(ppath);
    if (!root) return count;

    cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "custom_presets");
    if (cJSON_IsArray(arr)) {
        const cJSON *item = NULL;
        cJSON_ArrayForEach(item, arr) {
            if (!cJSON_IsObject(item)) continue;
            const cJSON *id = cJSON_GetObjectItemCaseSensitive(item, "id");
            if (!cJSON_IsString(id) || !id->valuestring) continue;
            for (int k = custom_start; k < count; k++) {
                if (strcmp(out[k].id, id->valuestring) == 0) {
                    const cJSON *nm = cJSON_GetObjectItemCaseSensitive(item, "name");
                    const cJSON *md = cJSON_GetObjectItemCaseSensitive(item, "eq_mode");
                    const cJSON *ap = cJSON_GetObjectItemCaseSensitive(item, "auto_preamp");
                    const cJSON *pa = cJSON_GetObjectItemCaseSensitive(item, "preamp_db");
                    if (cJSON_IsString(nm) && nm->valuestring && nm->valuestring[0]) {
                        char def_zh[32];
                        int slot_num = (k - custom_start) + 1;
                        snprintf(def_zh, sizeof(def_zh), "自定义 %d", slot_num);
                        if (strcmp(nm->valuestring, def_zh) != 0) {
                            snprintf(out[k].name_zh, sizeof(out[k].name_zh), "%s", nm->valuestring);
                            snprintf(out[k].name_en, sizeof(out[k].name_en), "%s", nm->valuestring);
                        }
                    }
                    if (cJSON_IsNumber(md)) out[k].eq_mode = md->valueint ? 1 : 0;
                    if (ap) out[k].auto_preamp = json_get_bool_or_int(ap);
                    if (cJSON_IsNumber(pa)) out[k].preamp_db = bi_clamp_f((float)pa->valuedouble, -15.0f, 6.0f);
                    bands_from_json_arr(cJSON_GetObjectItemCaseSensitive(item, "bands"), out[k].bands);
                    break;
                }
            }
        }
    }
    cJSON_Delete(root);
    return count;
}

static int usbaudio_daemon_alive_rt(void) {
    char p[BI_MAX_PATH];
    int pid = 0;
    make_rt_path(p, sizeof(p), "usbaudio_daemon.pid");
    if (read_int_file(p, &pid) == 0 && pid_alive_in_proc(pid, "usbaudio")) {
        return 1;
    }
    BiUsbAudioState ust;
    if (bi_usbaudio_state_read(&ust, NULL) == 0 && ust.daemon_running) {
        return 1;
    }
    return 0;
}

BiEqTarget bi_common_eq_active_target(void) {
    BiAudioRouteState rst;
    if (bi_audio_route_read(&rst, NULL) == 0) {
        if (rst.effective == BI_ROUTE_USB) return BI_EQ_TGT_USB;
        if (rst.effective == BI_ROUTE_BT)  return BI_EQ_TGT_BT;
        return BI_EQ_TGT_BUILTIN;
    }
    BiUsbAudioState ust;
    if (bi_usbaudio_state_read(&ust, NULL) == 0 && ust.daemon_running && (ust.connected || ust.usbdsd_locked)) {
        return BI_EQ_TGT_USB;
    }
    BiBtState bt;
    if (bi_bt_state_read(&bt, NULL) == 0 && bt.daemon_running && bt.connected) {
        return BI_EQ_TGT_BT;
    }
    return BI_EQ_TGT_BUILTIN;
}

int bi_common_eq_get_summary(BiEqTarget tgt, int *out_enabled,
                             char *out_preset_id, size_t id_sz,
                             char *out_preset_name, size_t nm_sz, int is_zh) {
    if (tgt < BI_EQ_TGT_USB || tgt > BI_EQ_TGT_BT) return -1;
    if (out_enabled) *out_enabled = 0;
    if (out_preset_id && id_sz > 0) out_preset_id[0] = '\0';
    if (out_preset_name && nm_sz > 0) out_preset_name[0] = '\0';

    int enabled = (tgt == BI_EQ_TGT_USB) ? 1 : 0;
    int have_shm = 0;
    char shm_path[BI_MAX_PATH];
    eq_shm_path_for_target(tgt, shm_path, sizeof(shm_path));
    BiEqShm shm;
    if (bi_eq_shm_read(shm_path, &shm) == 0) {
        enabled = shm.enabled ? 1 : 0;
        have_shm = 1;
        if (!out_preset_id && !out_preset_name) {
            if (out_enabled) *out_enabled = enabled;
            return 0;
        }
    }

    char preset_id[32] = "flat";
    char dir[BI_MAX_PATH], spath[BI_MAX_PATH + 32];
    resolve_daemon_dir("usbaudio", "UsbAudio", dir, sizeof(dir));
    snprintf(spath, sizeof(spath), "%s/settings.json", dir);
    cJSON *root = read_json_file_alloc(spath);
    if (root) {
        cJSON *prof = get_target_profile_ro(root, tgt);
        if (prof) {
            if (!have_shm) {
                const cJSON *en = cJSON_GetObjectItemCaseSensitive(prof, "eq_enabled");
                if (en) enabled = json_get_bool_or_int(en);
            }
            copy_json_str(prof, "active_preset_id", preset_id, sizeof(preset_id));
            if (!preset_id[0]) snprintf(preset_id, sizeof(preset_id), "flat");
        }
        cJSON_Delete(root);
    }

    if (out_enabled) *out_enabled = enabled;
    if (out_preset_id && id_sz > 0) snprintf(out_preset_id, id_sz, "%s", preset_id);

    if (out_preset_name && nm_sz > 0) {
        if (strcmp(preset_id, "modified") == 0) {
            snprintf(out_preset_name, nm_sz, "%s", is_zh ? "已微调" : "Modified");
        } else {
            BiResolvedPreset presets[BI_EQ_MAX_PRESETS];
            int pc = load_all_presets_internal(presets, BI_EQ_MAX_PRESETS);
            int matched = 0;
            for (int i = 0; i < pc; i++) {
                if (strcmp(presets[i].id, preset_id) == 0) {
                    snprintf(out_preset_name, nm_sz, "%s",
                             is_zh ? presets[i].name_zh : presets[i].name_en);
                    matched = 1;
                    break;
                }
            }
            if (!matched) {
                snprintf(out_preset_name, nm_sz, "%s", preset_id);
            }
        }
    }
    return 0;
}

int bi_common_eq_set_enabled(BiEqTarget tgt, int enabled) {
    if (tgt < BI_EQ_TGT_USB || tgt > BI_EQ_TGT_BT) return -1;
    int en = enabled ? 1 : 0;

    char dir[BI_MAX_PATH], spath[BI_MAX_PATH + 32];
    resolve_daemon_dir("usbaudio", "UsbAudio", dir, sizeof(dir));
    snprintf(spath, sizeof(spath), "%s/settings.json", dir);

    char shm_path[BI_MAX_PATH];
    eq_shm_path_for_target(tgt, shm_path, sizeof(shm_path));
    BiEqShm shm;
    if (bi_eq_shm_read(shm_path, &shm) != 0) {
        cJSON *root = read_json_file_alloc(spath);
        cJSON *prof = root ? get_target_profile_ro(root, tgt) : NULL;
        profile_json_to_shm(prof, &shm, (tgt == BI_EQ_TGT_USB) ? 1 : 0);
        if (root) cJSON_Delete(root);
    }
    shm.enabled = en;
    int shm_rc = bi_eq_shm_write(shm_path, &shm, (tgt == BI_EQ_TGT_USB) ? 1 : 0);

    int sent_to_daemon = 0;
    if (usbaudio_daemon_alive_rt()) {
        char cmd[64];
        snprintf(cmd, sizeof(cmd), "eq_set %s %d", eq_target_token(tgt), en);
        if (bi_usbaudio_send_cmd(cmd) == 0) {
            sent_to_daemon = 1;
        }
    }

    if (!sent_to_daemon) {
        struct stat st;
        int existed = (stat(spath, &st) == 0);
        cJSON *root = read_json_file_alloc(spath);
        if (!root && existed) return -1; /* Avoid clobbering settings.json on transient read/parse failure */
        if (!root) root = create_default_settings_json();
        if (!root) return -1;
        cJSON *prof = get_or_create_target_profile(root, tgt);
        set_json_bool(prof, "eq_enabled", en);
        int wrc = write_json_file_atomic(spath, root);
        cJSON_Delete(root);
        if (wrc != 0) return -1;
    }

    return shm_rc;
}

int bi_common_eq_compose(BiEqTarget tgt, int force_on, const char *preset_id, BiEqShm *out) {
    if (tgt < BI_EQ_TGT_USB || tgt > BI_EQ_TGT_BT || !out) return -1;

    char shm_path[BI_MAX_PATH];
    eq_shm_path_for_target(tgt, shm_path, sizeof(shm_path));
    if (bi_eq_shm_read(shm_path, out) != 0) {
        char dir[BI_MAX_PATH], spath[BI_MAX_PATH + 32];
        resolve_daemon_dir("usbaudio", "UsbAudio", dir, sizeof(dir));
        snprintf(spath, sizeof(spath), "%s/settings.json", dir);
        cJSON *root = read_json_file_alloc(spath);
        cJSON *prof = root ? get_target_profile_ro(root, tgt) : NULL;
        profile_json_to_shm(prof, out, (tgt == BI_EQ_TGT_USB) ? 1 : 0);
        if (root) cJSON_Delete(root);
    }
    if (preset_id && preset_id[0]) {
        BiResolvedPreset presets[BI_EQ_MAX_PRESETS];
        int pc = load_all_presets_internal(presets, BI_EQ_MAX_PRESETS), k = 0;
        while (k < pc && strcmp(presets[k].id, preset_id) != 0) k++;
        if (k >= pc) return -1;
        out->eq_mode = presets[k].eq_mode;
        out->auto_preamp = presets[k].auto_preamp;
        out->preamp_db = presets[k].preamp_db;
        out->num_bands = BI_USBEQ_MAX_BANDS;
        memcpy(out->bands, presets[k].bands, sizeof(out->bands));
    }
    if (force_on >= 0) out->enabled = force_on ? 1 : 0;
    out->sw_vol_active = 0;          /* the volume always comes from the shared block */
    out->sw_vol_gain = 1.0f;
    return 0;
}

int bi_common_eq_set_preset(BiEqTarget tgt, const char *preset_id) {
    if (tgt < BI_EQ_TGT_USB || tgt > BI_EQ_TGT_BT || !preset_id || !preset_id[0]) return -1;

    if (strcmp(preset_id, "off") == 0 || strcmp(preset_id, "bypass") == 0) {
        return bi_common_eq_set_enabled(tgt, 0);
    }

    BiResolvedPreset presets[BI_EQ_MAX_PRESETS];
    int pc = load_all_presets_internal(presets, BI_EQ_MAX_PRESETS);
    const BiResolvedPreset *found = NULL;
    for (int i = 0; i < pc; i++) {
        if (strcmp(presets[i].id, preset_id) == 0) {
            found = &presets[i];
            break;
        }
    }
    if (!found) return -1;

    char shm_path[BI_MAX_PATH];
    eq_shm_path_for_target(tgt, shm_path, sizeof(shm_path));
    BiEqShm shm;
    init_default_shm(&shm, 1);
    shm.enabled = 1;
    shm.eq_mode = found->eq_mode;
    shm.auto_preamp = found->auto_preamp;
    shm.preamp_db = found->preamp_db;
    memcpy(shm.bands, found->bands, sizeof(shm.bands));
    int shm_rc = bi_eq_shm_write(shm_path, &shm, (tgt == BI_EQ_TGT_USB) ? 1 : 0);

    /* settings.json is where the panels read the preset's name from, so it is written here and now.
     * The daemon only re-reads it: leaving the write to the daemon showed the previous name while the
     * new preset was already playing, and the next left/right stepped from that stale one. */
    char dir[BI_MAX_PATH], spath[BI_MAX_PATH + 32];
    resolve_daemon_dir("usbaudio", "UsbAudio", dir, sizeof(dir));
    snprintf(spath, sizeof(spath), "%s/settings.json", dir);
    struct stat st;
    int existed = (stat(spath, &st) == 0);
    int wrc = -1;
    cJSON *root = read_json_file_alloc(spath);
    if (!root && !existed) root = create_default_settings_json();
    if (root) { /* NULL with a file present: unreadable just now, do not overwrite it */
        cJSON *prof = get_or_create_target_profile(root, tgt);
        set_json_bool(prof, "eq_enabled", 1);
        set_json_str(prof, "active_preset_id", found->id);
        set_json_num(prof, "eq_mode", found->eq_mode);
        set_json_bool(prof, "auto_preamp", found->auto_preamp);
        set_json_num(prof, "preamp_db", (double)found->preamp_db);
        set_json_item(prof, "bands", bands_array_from_struct(found->bands));
        wrc = write_json_file_atomic(spath, root);
        cJSON_Delete(root);
    }

    if (usbaudio_daemon_alive_rt()) {
        char cmd[96];
        if (wrc == 0) snprintf(cmd, sizeof(cmd), "reload");
        else snprintf(cmd, sizeof(cmd), "eq_preset %s %s", eq_target_token(tgt), found->id);
        if (bi_usbaudio_send_cmd(cmd) == 0 && wrc != 0) wrc = 0; /* the daemon will write it */
    }
    if (wrc != 0) return -1;
    return shm_rc;
}

int bi_common_eq_list_presets(BiEqPresetSummary *out, int max_n, int is_zh) {
    (void)is_zh;
    if (!out || max_n <= 0) return 0;
    BiResolvedPreset all[BI_EQ_MAX_PRESETS];
    int n = load_all_presets_internal(all, BI_EQ_MAX_PRESETS);
    if (n > max_n) n = max_n;
    for (int i = 0; i < n; i++) {
        memset(&out[i], 0, sizeof(out[i]));
        snprintf(out[i].id, sizeof(out[i].id), "%.31s", all[i].id);
        snprintf(out[i].name_zh, sizeof(out[i].name_zh), "%.63s", all[i].name_zh);
        snprintf(out[i].name_en, sizeof(out[i].name_en), "%.63s", all[i].name_en);
        out[i].is_custom = all[i].is_custom;
    }
    return n;
}

int bi_common_bt_codec_presets(BiBtCodecPreset *out, int max_n) {
    if (!out || max_n <= 0) return 0;
    int n = BI_BT_CODEC_PRESET_COUNT;
    if (n > max_n) n = max_n;
    for (int i = 0; i < n; i++) {
        out[i] = K_BT_CODEC_PRESETS[i];
    }
    return n;
}

int bi_common_bt_set_codec(int idx) {
    if (idx < 0 || idx >= BI_BT_CODEC_PRESET_COUNT) return -1;
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "codec_preset %s", K_BT_CODEC_PRESETS[idx].token);
    return bi_bt_send_cmd(cmd);
}

static int is_valid_bt_mac_str(const char *s) {
    if (!s || strlen(s) != 17) return 0;
    for (int i = 0; i < 17; i++) {
        if ((i % 3) == 2) {
            if (s[i] != ':') return 0;
        } else if (!isxdigit((unsigned char)s[i])) {
            return 0;
        }
    }
    return 1;
}

int bi_common_bt_switch_mac(const char *mac) {
    if (!is_valid_bt_mac_str(mac)) return -1;
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "switch %s", mac);
    return bi_bt_send_cmd(cmd);
}

int bi_common_bt_toggle_connect(void) {
    BiBtState st;
    if (bi_bt_state_read(&st, NULL) == 0 && st.connected) {
        return bi_bt_send_cmd("disconnect");
    }
    return bi_bt_send_cmd("connect");
}

int bi_common_route_set(int manual_override, BiAudioRoute manual_route) {
    int lfd = bi_audio_route_lock();
    if (lfd < 0) return -1;
    BiAudioRouteState st;
    memset(&st, 0, sizeof(st));
    if (bi_audio_route_read(&st, NULL) != 0) {
        BiUsbAudioState ust;
        BiBtState bt;
        int usb_avail = (bi_usbaudio_state_read(&ust, NULL) == 0 && ust.daemon_running &&
                         (ust.connected || ust.usbdsd_locked));
        int bt_avail = (bi_bt_state_read(&bt, NULL) == 0 && bt.daemon_running && bt.connected);
        st.auto_route = usb_avail ? BI_ROUTE_USB : (bt_avail ? BI_ROUTE_BT : BI_ROUTE_BUILTIN);
        st.effective = st.auto_route;
    }

    if (manual_override) {
        st.manual_override = 1;
        st.manual_route = manual_route;
        st.effective = manual_route;
    } else {
        st.manual_override = 0;
        st.manual_route = BI_ROUTE_BUILTIN;
        st.effective = st.auto_route;
    }
    st.updated_ms = now_ms_monotonic();
    int rc = bi_audio_route_write(&st);
    bi_audio_route_unlock(lfd);
    return rc;
}

int bi_settings_ui_launch_path(char *out_path, size_t out_sz) {
    if (out_path && out_sz > 0) out_path[0] = '\0';
    const char *apps_dir = getenv("BRICK_APPS_DIR");
    if (apps_dir && apps_dir[0]) {
        char sh_p[BI_MAX_PATH], bin_p[BI_MAX_PATH];
        snprintf(sh_p, sizeof(sh_p), "%s/SettingsUI/launch.sh", apps_dir);
        snprintf(bin_p, sizeof(bin_p), "%s/SettingsUI/settings_ui", apps_dir);
        if (access(sh_p, F_OK) == 0 && access(bin_p, F_OK) == 0) {
            if (out_path && out_sz > 0) snprintf(out_path, out_sz, "%s", sh_p);
            return 0;
        }
    }
    static const char *const DEF_SH  = "/mnt/SDCARD/Apps/SettingsUI/launch.sh";
    static const char *const DEF_BIN = "/mnt/SDCARD/Apps/SettingsUI/settings_ui";
    if (access(DEF_SH, F_OK) == 0 && access(DEF_BIN, F_OK) == 0) {
        if (out_path && out_sz > 0) snprintf(out_path, out_sz, "%s", DEF_SH);
        return 0;
    }
    return -1;
}

int bi_settings_ui_available(void) {
    return (bi_settings_ui_launch_path(NULL, 0) == 0) ? 1 : 0;
}
