/*
 * brick_idle: replaces the stock idle timer.
 *
 * keymon normally dims, blanks and suspends on its own schedule. It skips all of that while
 * /tmp/stay_awake exists, so this daemon holds that flag and runs its own countdown:
 * dim after X minutes without input, BrickToDAP deep sleep Y minutes later. The power key
 * keeps its stock behaviour (keymon only checks /tmp/stay_alive for that, which is not held).
 */
#define _DEFAULT_SOURCE

#include "brick_ipc.h"
#include "brick_platform.h"
#include "idle_policy.h"
#include "keymon_health.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PID_PATH       "/tmp/brick_idle.pid"
#define STATUS_PATH    "/tmp/brick_idle.status"   /* what "idle.sh status" prints */
#define STAY_PATH      "/tmp/stay_awake"
#define STAY_REF_DIR   "/tmp/stay_awake.d"
#define OWNS_PATH      "/tmp/brick_idle.owns"     /* this daemon created STAY_PATH */
#define MTP_FLAG       "/tmp/vibe.usb"

#define MAX_INPUTS     16
#define CHECK_MS       5000                       /* settings, panel state */
#define DIMMED_CHECK_MS 1000
#define HOLD_CHECK_MS  10000                      /* playback / video / transfer */
#define DIM_BACKLIGHT  2
#define DIM_OVERLAY    165

static volatile sig_atomic_t g_quit;

static void on_quit(int sig) {
    (void)sig;
    g_quit = 1;
}

static int64_t clock_ms(clockid_t id) {
    struct timespec ts;
    clock_gettime(id, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static char g_why[96];                  /* what forbade dimming or sleep at the last check */
static char g_last_input[96] = "none yet";
static KeymonWatchdog g_km_wd;

static void say(const char *fmt, ...) {
    time_t t = time(NULL);
    struct tm tm;
    char when[24] = "";
    if (localtime_r(&t, &tm)) strftime(when, sizeof(when), "%m-%d %H:%M:%S", &tm);
    fprintf(stderr, "[brick_idle] %s ", when);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

/* ---------------- Processes ---------------- */

/* comm and state of a process; 0 when it is gone */
static int proc_info(long pid, char *comm, size_t n, char *state, long *ppid) {
    char path[64], buf[256];
    snprintf(path, sizeof(path), "/proc/%ld/stat", pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t len = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (len <= 0) return 0;
    buf[len] = '\0';
    char *open_p = strchr(buf, '('), *close_p = strrchr(buf, ')');
    if (!open_p || !close_p || close_p < open_p) return 0;
    *close_p = '\0';
    snprintf(comm, n, "%s", open_p + 1);
    *state = close_p[1] ? close_p[2] : '?';
    if (ppid) *ppid = close_p[1] && close_p[2] ? atol(close_p + 3) : 0;
    return 1;
}

static int panel_lit(void);

static long g_video_pid = 0;

static int video_running(char *why, size_t n) {
    if (!panel_lit()) return 0;
    if (g_video_pid > 0) {
        char comm[32], state, parent[32] = "", pstate;
        long ppid = 0;
        if (proc_info(g_video_pid, comm, sizeof(comm), &state, &ppid) && state != 'T' && state != 'Z' &&
            idle_is_video(comm, "")) {
            if (ppid > 1) (void)proc_info(ppid, parent, sizeof(parent), &pstate, NULL);
            if (idle_is_video(comm, parent)) {
                snprintf(why, n, "video (%s from %s)", comm, parent);
                return 1;
            }
        }
        g_video_pid = 0;
    }
    DIR *d = opendir("/proc");
    if (!d) return 0;
    struct dirent *e;
    int found = 0;
    while (!found && (e = readdir(d)) != NULL) {
        if (!isdigit((unsigned char)e->d_name[0])) continue;
        long pid = atol(e->d_name);
        char comm[32], state, parent[32] = "", pstate;
        long ppid = 0;
        if (!proc_info(pid, comm, sizeof(comm), &state, &ppid) || state == 'T' || state == 'Z') continue;
        if (!idle_is_video(comm, "")) continue;                         /* not a decoder at all */
        if (ppid > 1) (void)proc_info(ppid, parent, sizeof(parent), &pstate, NULL);
        found = idle_is_video(comm, parent);
        if (found) {
            g_video_pid = pid;
            snprintf(why, n, "video (%s from %s)", comm, parent);
        }
    }
    closedir(d);
    return found;
}

/* Live /tmp/stay_awake.d holders. The music players hold one for as long as they run, so they
 * are judged by their playback state instead. */
static int keep_awake_refs(int count_players, char *why, size_t n) {
    DIR *d = opendir(STAY_REF_DIR);
    if (!d) return 0;
    struct dirent *e;
    int live = 0;
    while ((e = readdir(d)) != NULL) {
        if (!isdigit((unsigned char)e->d_name[0])) continue;
        char comm[32], state;
        if (!proc_info(atol(e->d_name), comm, sizeof(comm), &state, NULL) || state == 'Z') continue;
        if (!count_players && (!strcmp(comm, "vibe") || !strcmp(comm, "kikoeru"))) continue;
        live++;
        if (why) snprintf(why, n, "keep-awake from %s", comm);
    }
    closedir(d);
    return live;
}

static int audio_playing(void) {
    BiPlayerState ps;
    return bi_player_get_active(&ps) == 1 && (ps.status == BI_PLAY_PLAYING || ps.status == BI_PLAY_BUFFERING);
}

/* ---------------- keymon watchdog ---------------- */

static long g_keymon_pid = 0;

static int keymon_alive(void) {
    if (g_keymon_pid > 0) {
        char comm[32], state;
        if (proc_info(g_keymon_pid, comm, sizeof(comm), &state, NULL) && state != 'Z' &&
            strcmp(comm, "keymon") == 0) {
            return 1;
        }
        g_keymon_pid = 0;
    }
    DIR *d = opendir("/proc");
    if (!d) return 1;                   /* never spawn blindly if /proc cannot be read */
    struct dirent *e;
    int found = 0;
    while (!found && (e = readdir(d)) != NULL) {
        if (!isdigit((unsigned char)e->d_name[0])) continue;
        long pid = atol(e->d_name);
        char comm[32], state;
        if (!proc_info(pid, comm, sizeof(comm), &state, NULL) || state == 'Z') continue;
        if (strcmp(comm, "keymon") == 0) {
            g_keymon_pid = pid;
            found = 1;
        }
    }
    closedir(d);
    return found;
}

static int keymon_paused(void) {
    return access("/tmp/brick_deepsleep.env", F_OK) == 0 ||
           access("/tmp/.try_upgrade_file", F_OK) == 0 ||
           access("/tmp/bricktodap_stock_mode", F_OK) == 0;
}

static const char *keymon_path(int *from_sd) {
    static const char SD_PATH[] = "/mnt/SDCARD/trimui/app/keymon";
    static const char STOCK_PATH[] = "/usr/trimui/bin/keymon";
    if (access(SD_PATH, X_OK) == 0) {
        if (from_sd) *from_sd = 1;
        return SD_PATH;
    }
    if (from_sd) *from_sd = 0;
    return STOCK_PATH;
}

static int keymon_spawn(void) {
    int from_sd = 0;
    const char *path = keymon_path(&from_sd);
    if (access(path, X_OK) != 0) {
        say("keymon missing and %s is not executable", path);
        return -1;
    }
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        (void)setsid();
        pid_t grand = fork();
        if (grand < 0) _exit(127);
        if (grand > 0) _exit(0);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        for (int fd = 3; fd <= 64; fd++) close(fd);
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        const char *old_ld = getenv("LD_LIBRARY_PATH");
        char ld_buf[512];
        if (from_sd) {
            if (old_ld && old_ld[0])
                snprintf(ld_buf, sizeof(ld_buf), "/mnt/SDCARD/trimui/lib:/usr/trimui/lib:%s", old_ld);
            else
                snprintf(ld_buf, sizeof(ld_buf), "/mnt/SDCARD/trimui/lib:/usr/trimui/lib");
        } else {
            if (old_ld && old_ld[0])
                snprintf(ld_buf, sizeof(ld_buf), "/usr/trimui/lib:%s", old_ld);
            else
                snprintf(ld_buf, sizeof(ld_buf), "/usr/trimui/lib");
        }
        setenv("LD_LIBRARY_PATH", ld_buf, 1);
        char *argv[] = { (char *)path, NULL };
        execv(path, argv);
        _exit(127);
    }
    int st = 0;
    (void)waitpid(pid, &st, 0);
    return 0;
}

#define KEYMON_HELPER_MS  8000          /* normally well under a second */
#define KEYMON_STOPPED_MS 10000

/* keymon alive but deaf to the keys: stuck waiting on a helper, or left stopped. */
static void keymon_unstick(int64_t now) {
    static KeymonStall helper, stopped;
    char comm[32], state = 0;
    int usable = g_keymon_pid > 0 && proc_info(g_keymon_pid, comm, sizeof(comm), &state, NULL) &&
                 access("/tmp/.try_upgrade_file", F_OK) != 0 && access("/tmp/bricktodap_stock_mode", F_OK) != 0;
    /* A killed deep_sleep.sh leaves its state file behind, so ask for the script itself */
    int is_stopped = usable && state == 'T' && !keymon_deep_sleep_running();
    if (keymon_stall_tick(&stopped, is_stopped ? g_keymon_pid : 0, now, KEYMON_STOPPED_MS)) {
        say("keymon was left stopped: continuing it");
        (void)kill((pid_t)g_keymon_pid, SIGCONT);
    }
    long child = (usable && state != 'T') ? keymon_helper_child(g_keymon_pid) : 0;
    if (keymon_stall_tick(&helper, child, now, KEYMON_HELPER_MS)) {
        say("keymon stuck on helper pid %ld: killing it", child);
        keymon_kill_helper(child);
    }
}

static int keymon_check(int64_t now) {
    int alive = keymon_alive();
    if (alive) keymon_unstick(now);
    if (!keymon_wd_tick(&g_km_wd, alive, keymon_paused(), now)) return 0;
    if (keymon_spawn() == 0) {
        say("keymon missing: respawned (count=%d)", g_km_wd.restarts);
    }
    return 1;
}

/* ---------------- keymon's idle timer ---------------- */

static void hold_stock_timer(void) {
    if (access(STAY_PATH, F_OK) == 0) return;
    int fd = open(STAY_PATH, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return;
    close(fd);
    fd = open(OWNS_PATH, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    if (fd >= 0) close(fd);
}

static void release_stock_timer(void) {
    if (access(OWNS_PATH, F_OK) != 0) return;
    if (keep_awake_refs(1, NULL, 0) == 0 && access(MTP_FLAG, F_OK) != 0) unlink(STAY_PATH);
    unlink(OWNS_PATH);
}

/* ---------------- Input ---------------- */

typedef struct {
    int fd;
    char name[64];
    int last[ABS_CNT];
    int threshold[ABS_CNT];
} Input;

static Input g_in[MAX_INPUTS];
static int   g_in_n;

static void inputs_close(void) {
    for (int i = 0; i < g_in_n; i++) close(g_in[i].fd);
    g_in_n = 0;
}

static void inputs_open(void) {
    inputs_close();
    for (int i = 0; i < 32 && g_in_n < MAX_INPUTS; i++) {
        char path[32];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        Input *in = &g_in[g_in_n++];
        memset(in, 0, sizeof(*in));
        in->fd = fd;
        char dev[48] = "";
        (void)ioctl(fd, EVIOCGNAME(sizeof(dev) - 1), dev);
        snprintf(in->name, sizeof(in->name), "event%d %s", i, dev);
        for (int c = 0; c < ABS_CNT; c++) {
            struct input_absinfo ai;
            if (ioctl(fd, EVIOCGABS(c), &ai) != 0) continue;
            in->last[c] = ai.value;
            in->threshold[c] = (ai.maximum - ai.minimum) / 8;   /* 0 for the d-pad hat */
        }
    }
}

/* Drains one device; returns 1 if the user did something. */
static int input_drain(Input *in, int *lost) {
    struct input_event ev[32];
    int active = 0;
    for (;;) {
        ssize_t n = read(in->fd, ev, sizeof(ev));
        if (n < (ssize_t)sizeof(ev[0])) {
            if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) *lost = 1;
            return active;
        }
        for (size_t i = 0; i < (size_t)n / sizeof(ev[0]); i++) {
            if (ev[i].type == EV_KEY || ev[i].type == EV_SW || ev[i].type == EV_REL) {
                active = 1;
            } else if (ev[i].type == EV_ABS && ev[i].code < ABS_CNT) {
                if (abs(ev[i].value - in->last[ev[i].code]) > in->threshold[ev[i].code]) {
                    in->last[ev[i].code] = ev[i].value;         /* stick drift stays below this */
                    active = 1;
                }
            }
        }
    }
}

/* Why each minute passes or not, for whoever wonders why the device is still awake. */
static void write_status(const BpIdleConfig *cfg, const IdleState *s, int64_t now) {
    FILE *f = fopen(STATUS_PATH, "w");
    if (!f) return;
    int64_t due = idle_due_in(s, cfg->dim_min, cfg->sleep_min, now);
    fprintf(f, "takeover=%d dim_min=%d sleep_min=%d\n", cfg->takeover, cfg->dim_min, cfg->sleep_min);
    fprintf(f, "quiet=%llds dimmed=%d next_step_in=%llds\n", (long long)((now - s->active_ms) / 1000),
            s->dimmed, (long long)(due < 0 ? -1 : due / 1000));
    fprintf(f, "held_by=%s\n", g_why[0] ? g_why : "nothing");
    fprintf(f, "last_input=%s\n", g_last_input);
    fprintf(f, "keymon_restarts=%d\n", g_km_wd.restarts);
    fclose(f);
}

/* ---------------- Actions ---------------- */

static IdleState g_idle;
static int g_dim_owned;      /* we switched dim mode on */
static int g_undim_pending;  /* panel was off: restore once it is lit again */

static int panel_lit(void) {
    return bp_disp_get_brightness() > 0;
}

static void dim_screen(void) {
    if (!panel_lit() || bp_dim_is_active()) return;   /* already dark, or the user's night dim */
    int cur = bp_disp_get_brightness();               /* never dim upwards */
    bp_dim_set(1, cur < DIM_BACKLIGHT ? cur : DIM_BACKLIGHT, DIM_OVERLAY);
    g_dim_owned = 1;
}

static void undim_screen(void) {
    if (!g_dim_owned) return;
    if (!panel_lit()) {                               /* never light a panel someone turned off */
        g_undim_pending = 1;
        return;
    }
    if (bp_dim_is_active()) bp_dim_set(0, DIM_BACKLIGHT, DIM_OVERLAY);
    g_dim_owned = g_undim_pending = 0;
}

static void deep_sleep(void) {
    /* Restore first: bp_system_deep_sleep saves the level it has to come back to, and the
     * daemons it stops clear the dim state on their way out. */
    undim_screen();
    say("idle: entering deep sleep");
    int rc = bp_system_deep_sleep();
    say("woke (rc=%d)", rc);
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "--release") == 0) {
        release_stock_timer();
        return 0;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_quit;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);

    int dev_watch = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (dev_watch < 0) {
        fprintf(stderr, "[brick_idle] inotify unavailable: %s\n", strerror(errno));
        return 1;
    }
    (void)inotify_add_watch(dev_watch, "/dev/input", IN_CREATE | IN_DELETE | IN_ATTRIB);
    FILE *pf = fopen(PID_PATH, "w");
    if (pf) {
        fprintf(pf, "%d\n", (int)getpid());
        fclose(pf);
    }
    inputs_open();

    char cfg_path[512];
    const char *cfg_dir = getenv("BRICK_CONFIG_DIR");
    if (!cfg_dir || !cfg_dir[0]) cfg_dir = "/mnt/SDCARD/System/bricktodap";
    snprintf(cfg_path, sizeof(cfg_path), "%s/idle.conf", cfg_dir);
    int cfg_exists = -1;
    time_t cfg_mtime = 0;
    off_t cfg_size = -1;
    {
        struct stat cst;
        if (stat(cfg_path, &cst) == 0) {
            cfg_exists = 1; cfg_mtime = cst.st_mtime; cfg_size = cst.st_size;
        } else {
            cfg_exists = 0;
        }
    }

    BpIdleConfig cfg;
    bp_idle_config_load(&cfg);
    int64_t now = clock_ms(CLOCK_MONOTONIC);
    idle_init(&g_idle, now);
    keymon_wd_init(&g_km_wd);
    int64_t suspended = clock_ms(CLOCK_BOOTTIME) - now;
    int64_t next_check = now, next_hold = now, next_km_check = now;
    int lit = panel_lit();
    say("start: takeover=%d dim_min=%d sleep_min=%d", cfg.takeover, cfg.dim_min, cfg.sleep_min);

    while (!g_quit) {
        if (cfg.takeover) hold_stock_timer();

        struct pollfd p[MAX_INPUTS + 1];
        int n = 0;
        for (int i = 0; i < g_in_n; i++) p[n++] = (struct pollfd){ g_in[i].fd, POLLIN, 0 };
        p[n++] = (struct pollfd){ dev_watch, POLLIN, 0 };

        now = clock_ms(CLOCK_MONOTONIC);
        int64_t wait = next_check - now;
        if (next_km_check >= 0 && next_km_check - now < wait) wait = next_km_check - now;
        if (cfg.takeover) {
            int64_t due = idle_due_in(&g_idle, cfg.dim_min, cfg.sleep_min, now);
            if (due >= 0 && due < wait) wait = due;
        }
        if (wait < 100) wait = 100;
        int ready = poll(p, (nfds_t)n, (int)wait);
        if (g_quit) break;
        now = clock_ms(CLOCK_MONOTONIC);

        int active = 0, rescan = 0;
        if (ready > 0) {
            for (int i = 0; i < g_in_n; i++) {
                if (p[i].revents && input_drain(&g_in[i], &rescan)) {
                    active = 1;
                    if (now - g_idle.active_ms >= 60000) say("input after a quiet minute: %s", g_in[i].name);
                    snprintf(g_last_input, sizeof(g_last_input), "%s", g_in[i].name);
                }
            }
            char ev[2048] __attribute__((aligned(__alignof__(struct inotify_event))));
            while (read(dev_watch, ev, sizeof(ev)) > 0) rescan = 1;
        }
        if (rescan) {
            inputs_open();
            if (next_km_check < 0 || now + 500 < next_km_check) next_km_check = now + 500;
        }

        /* A suspend by anyone (power key, menu, us) counts as activity on the way out. */
        int64_t gap = clock_ms(CLOCK_BOOTTIME) - now;
        if (gap > suspended + 2000) active = 1;
        suspended = gap;

        if (active && idle_activity(&g_idle, now) == IDLE_UNDIM) undim_screen();

        int km_checked = 0;
        if (next_km_check >= 0 && now >= next_km_check) {
            next_km_check = -1;
            km_checked = 1;
            if (keymon_check(now)) write_status(&cfg, &g_idle, now);
        }

        if (now >= next_check) {
            if (!km_checked) (void)keymon_check(now);
            struct stat cst;
            int cur_exists = (stat(cfg_path, &cst) == 0);
            if (cur_exists != cfg_exists ||
                (cur_exists && (cst.st_mtime != cfg_mtime || cst.st_size != cfg_size))) {
                cfg_exists = cur_exists;
                cfg_mtime = cur_exists ? cst.st_mtime : 0;
                cfg_size = cur_exists ? cst.st_size : -1;
                BpIdleConfig was = cfg;
                bp_idle_config_load(&cfg);
                if (was.takeover != cfg.takeover || was.dim_min != cfg.dim_min || was.sleep_min != cfg.sleep_min) {
                    say("settings: takeover=%d dim_min=%d sleep_min=%d", cfg.takeover, cfg.dim_min, cfg.sleep_min);
                }
            }
            int cur = panel_lit();
            if (cur != lit) {
                /* an app turned the panel off or back on: its power-key press never reaches us */
                if (cur) {
                    if (idle_activity(&g_idle, now) == IDLE_UNDIM || g_undim_pending) undim_screen();
                } else {
                    idle_touch(&g_idle, now);
                }
                lit = cur;
            }
            if (cur && g_undim_pending) undim_screen();
            next_check = now + (g_dim_owned ? DIMMED_CHECK_MS : CHECK_MS);
            write_status(&cfg, &g_idle, now);
        }

        if (!cfg.takeover) {
            release_stock_timer();
            if (idle_activity(&g_idle, now) == IDLE_UNDIM) undim_screen();
            continue;
        }

        int due = idle_due_in(&g_idle, cfg.dim_min, cfg.sleep_min, now) == 0;
        if (!due && now < next_hold) continue;
        next_hold = now + HOLD_CHECK_MS;
        char why[sizeof(g_why)] = "";
        int video = video_running(why, sizeof(why));
        int busy = video;
        if (!busy && audio_playing()) busy = snprintf(why, sizeof(why), "playback") > 0;
        if (!busy && access(MTP_FLAG, F_OK) == 0) busy = snprintf(why, sizeof(why), "usb transfer") > 0;
        if (!busy) busy = keep_awake_refs(0, why, sizeof(why)) > 0;
        if (strcmp(why, g_why)) {
            say("%s%s", why[0] ? "held awake by " : "no longer held awake", why);
            snprintf(g_why, sizeof(g_why), "%s", why);
        }
        switch (idle_tick(&g_idle, cfg.dim_min, cfg.sleep_min, video, busy, now)) {
        case IDLE_DIM:
            say("idle: dim (brightness %d)", bp_disp_get_brightness());
            dim_screen();
            next_check = now;
            break;
        case IDLE_UNDIM:
            undim_screen();
            break;
        case IDLE_SLEEP:
            deep_sleep();
            now = clock_ms(CLOCK_MONOTONIC);
            (void)idle_activity(&g_idle, now);
            suspended = clock_ms(CLOCK_BOOTTIME) - now;
            lit = panel_lit();
            break;
        default:
            break;
        }
    }

    if (g_dim_owned && panel_lit() && bp_dim_is_active()) bp_dim_set(0, DIM_BACKLIGHT, DIM_OVERLAY);
    release_stock_timer();
    inputs_close();
    unlink(PID_PATH);
    return 0;
}
