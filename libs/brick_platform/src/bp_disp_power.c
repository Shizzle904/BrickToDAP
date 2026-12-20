#define _POSIX_C_SOURCE 200809L

#include "bp_internal.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Allwinner /dev/disp ioctl commands (NEVER write /sys/class/graphics/fb0/blank!) */
#define DISP_LCD_SET_BRIGHTNESS 0x102UL
#define DISP_LCD_GET_BRIGHTNESS 0x103UL

#define STAY_AWAKE_FILE "/tmp/stay_awake"
#define STAY_ALIVE_FILE "/tmp/stay_alive"
#define STAY_REF_DIR    "/tmp/stay_awake.d"
#define DIM_STATE_FILE  "/tmp/brick_dim.state"
#define MTP_ACTIVE_FLAG "/tmp/vibe.usb"
#define PT_CTL_FIFO     "/tmp/powertuner.ctl"
/* What stock sets at boot for its middle brightness step. Waking and restoring never go below it:
 * a level captured from a dimmed panel (1 or 2) would otherwise stick and look like a dead screen. */
#define WAKE_MIN_BL     4

static int      g_bl_orig = 128;
static int      g_bl_saved = -1;
static int      g_screenoff_bl_saved = -1;
static int      g_bl_default = 128;
static int      g_screen_off = 0;
static int      g_dim_mode = 0;
static int      g_dim_bl = 2;
static int      g_dim_alpha = 165;

static int             g_dim_cache_valid = 0;
static struct timespec g_dim_cache_mtim = {0};
static ino_t           g_dim_cache_ino = 0;
static off_t           g_dim_cache_size = -1;

static void dim_state_read(void) {
    struct stat st;
    if (stat(DIM_STATE_FILE, &st) != 0) {
        g_dim_cache_valid = 0;
        g_dim_mode = 0;
        g_bl_saved = -1;
        return;
    }
    if (g_dim_cache_valid &&
        st.st_ino == g_dim_cache_ino &&
        st.st_size == g_dim_cache_size &&
        st.st_mtim.tv_sec == g_dim_cache_mtim.tv_sec &&
        st.st_mtim.tv_nsec == g_dim_cache_mtim.tv_nsec) {
        return;
    }
    FILE *fp = fopen(DIM_STATE_FILE, "r");
    if (!fp) return;
    int en = 0, saved = -1, dbl = 2, alpha = 165;
    if (fscanf(fp, "%d %d %d %d", &en, &saved, &dbl, &alpha) == 4) {
        g_dim_mode = en ? 1 : 0;
        if (saved > 0 && saved <= 255) g_bl_saved = saved;
        else if (!g_dim_mode) g_bl_saved = -1;
        if (dbl > 0 && dbl <= 255) g_dim_bl = dbl;
        if (alpha >= 0 && alpha <= 255) g_dim_alpha = alpha;
        g_dim_cache_mtim = st.st_mtim;
        g_dim_cache_ino = st.st_ino;
        g_dim_cache_size = st.st_size;
        g_dim_cache_valid = 1;
    }
    fclose(fp);
}

static void dim_state_write(void) {
    char tmp[96];
    snprintf(tmp, sizeof(tmp), "%s.tmp.%d", DIM_STATE_FILE, (int)getpid());
    FILE *fp = fopen(tmp, "w");
    if (!fp) return;
    fprintf(fp, "%d %d %d %d\n", g_dim_mode ? 1 : 0, g_bl_saved, g_dim_bl, g_dim_alpha);
    fclose(fp);
    if (rename(tmp, DIM_STATE_FILE) != 0) unlink(tmp);
    g_dim_cache_valid = 0;
}

static int      g_pwr_fd = -1;
static int      g_pwr_down = 0;
static uint32_t g_pwr_down_ms = 0;
static int      g_pwr_long_fired = 0;
static int64_t  g_slept_ms = 0;
static uint32_t g_resume_until = 0;
static int      g_resuming = 0;

/* CLOCK_BOOTTIME counts time spent suspended and CLOCK_MONOTONIC does not, so their difference
 * only moves when the device has slept. */
static int64_t suspended_ms(void) {
    struct timespec b, m;
    if (clock_gettime(CLOCK_BOOTTIME, &b) != 0 || clock_gettime(CLOCK_MONOTONIC, &m) != 0) return 0;
    return (int64_t)(b.tv_sec - m.tv_sec) * 1000 + (b.tv_nsec - m.tv_nsec) / 1000000;
}

static int touch_if_absent(const char *path);

/* Is some process (brick_idle) putting the device to sleep right now? */
static int sleep_pending(void) {
    FILE *fp = fopen(BP_SLEEP_PENDING_FILE, "r");
    if (!fp) return 0;
    int pid = 0;
    int ok = fscanf(fp, "%d", &pid) == 1;
    fclose(fp);
    return ok && pid > 1 && kill((pid_t)pid, 0) == 0;
}

static int      g_stay_refs = 0;
static int      g_stay_awake_owned = 0;
static int      g_stay_alive_owned = 0;

/* Tell powertuner_daemon the panel state just flipped so it can idle instead of polling /dev/disp
 * quickly. Non-blocking: fails with ENXIO when no daemon is reading the FIFO. */
static void notify_powertuner_screen(void) {
    int fd = open(PT_CTL_FIFO, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return;
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISFIFO(st.st_mode)) {
        ssize_t w = write(fd, "check_screen\n", 13);
        (void)w;
    }
    close(fd);
}

int bp_disp_get_brightness(void) {
    int fd = open("/dev/disp", O_RDWR | O_CLOEXEC);
    if (fd < 0) return -1;
    unsigned long args[4] = { 0, 0, 0, 0 };
    int v = ioctl(fd, DISP_LCD_GET_BRIGHTNESS, args);
    close(fd);
    return (v >= 0 && v <= 255) ? v : -1;
}

int bp_disp_set_brightness(int val) {
    if (val < 0) val = 0;
    if (val > 255) val = 255;
    dim_state_read();
    int fd = open("/dev/disp", O_RDWR | O_CLOEXEC);
    if (fd < 0) return -1;
    unsigned long args[4] = { 0, (unsigned long)val, 0, 0 };
    int rc = ioctl(fd, DISP_LCD_SET_BRIGHTNESS, args);
    close(fd);
    if (rc == 0 && val > 0 && !g_screen_off) {
        if (g_dim_mode && val > g_dim_bl + 4) {
            /* User raised brightness explicitly: exit Night Dim cleanly across all processes */
            g_dim_mode = 0;
            g_bl_saved = -1;
            dim_state_write();
        }
        if (!g_dim_mode) g_bl_default = val;
    }
    return rc;
}

/* -------- user brightness levels -------- */

#define BL_USER_FILE "/tmp/brick_bl_user"   /* last level the user chose */
#define BL_DIR_FILE  "/tmp/brick_bl_dir"    /* which way the brightness key is going */

static const int k_bl_levels[BP_BL_LEVELS] = { 1, 2, 4, 8, 14, 22, 32, 46, 64, 88, 118, 155, 200, 255 };

int bp_bl_level_value(int level) {
    if (level < 0) level = 0;
    if (level >= BP_BL_LEVELS) level = BP_BL_LEVELS - 1;
    return k_bl_levels[level];
}

int bp_bl_level_index(int raw) {
    int best = 0;
    for (int i = 1; i < BP_BL_LEVELS; i++) {
        if (abs(k_bl_levels[i] - raw) < abs(k_bl_levels[best] - raw)) best = i;
    }
    return best;
}

static int read_int_file(const char *path, int fallback) {
    FILE *fp = fopen(path, "r");
    if (!fp) return fallback;
    int v = fallback;
    if (fscanf(fp, "%d", &v) != 1) v = fallback;
    fclose(fp);
    return v;
}

static void write_int_file(const char *path, int v) {
    FILE *fp = fopen(path, "w");
    if (!fp) return;
    fprintf(fp, "%d\n", v);
    fclose(fp);
}

/* Lowest level a wake-up may restore: the safety floor, unless the user chose to go lower */
static int wake_floor(void) {
    int v = read_int_file(BL_USER_FILE, WAKE_MIN_BL);
    return (v > 0 && v < WAKE_MIN_BL) ? v : WAKE_MIN_BL;
}

int bp_disp_set_user_brightness(int raw) {
    if (raw < 1) raw = 1;
    write_int_file(BL_USER_FILE, raw);
    return bp_disp_set_brightness(raw);
}

/* The system pop-up (brick_osd, or the stock trimui_osdd) draws the bar */
static void osd_brightness(int raw) {
    const char *tmp = "/tmp/trimui_osd/.bp_toast_tmp";
    FILE *fp = fopen(tmp, "w");
    if (!fp) return;
    fprintf(fp, "{\"type\":\"backlight\",\"message\":\"%d / %d\",\"duration\":1200}\n",
            bp_bl_level_index(raw) + 1, BP_BL_LEVELS);
    fclose(fp);
    if (rename(tmp, "/tmp/trimui_osd/osd_toast_msg") != 0) unlink(tmp);
}

int bp_disp_cycle_brightness(void) {
    if (g_screen_off) {
        bp_screen_wake();
        int cur_woken = bp_disp_get_brightness();
        return (cur_woken > 0) ? cur_woken : g_bl_default;
    }
    if (bp_dim_is_active()) {        /* the first press only leaves the dim mode */
        bp_dim_set(0, 0, -1);
        int restored = bp_disp_get_brightness();
        osd_brightness(restored);
        return restored;
    }

    int cur = bp_disp_get_brightness();
    if (cur < 0) cur = g_bl_default;

    int dir = read_int_file(BL_DIR_FILE, 1) < 0 ? -1 : 1;
    if (cur >= k_bl_levels[BP_BL_LEVELS - 1]) dir = -1;
    if (cur <= k_bl_levels[0]) dir = 1;
    int i = dir > 0 ? 0 : BP_BL_LEVELS - 1;
    while (i >= 0 && i < BP_BL_LEVELS && (dir > 0 ? k_bl_levels[i] <= cur : k_bl_levels[i] >= cur)) i += dir;
    int next = bp_bl_level_value(i);
    write_int_file(BL_DIR_FILE, dir);
    (void)bp_disp_set_user_brightness(next);
    osd_brightness(next);
    return next;
}

void bp_screen_off(struct SDL_Renderer *ren_nullable) {
    (void)ren_nullable; /* Zero SDL dependency in libbrick_platform; callers clear frame via bu_screen_off() */
    if (g_screen_off) return;
    dim_state_read();
    if (!g_dim_mode) {
        int cur = bp_disp_get_brightness();
        g_screenoff_bl_saved = (cur > 0) ? cur : g_bl_default;
    } else {
        g_screenoff_bl_saved = g_dim_bl;
    }
    g_screen_off = 1;
    (void)bp_disp_set_brightness(0);
    notify_powertuner_screen();
}

void bp_screen_wake(void) {
    if (!g_screen_off) return;
    dim_state_read();
    g_screen_off = 0;
    int target = g_dim_mode ? g_dim_bl
                            : (g_screenoff_bl_saved > 0 ? g_screenoff_bl_saved
                                                        : (g_bl_saved > 0 ? g_bl_saved : g_bl_default));
    g_screenoff_bl_saved = -1;
    if (!g_dim_mode && target < wake_floor()) target = wake_floor();
    (void)bp_disp_set_brightness(target);
    notify_powertuner_screen();
}

int bp_is_screen_off(void) {
    return g_screen_off;
}

void bp_dim_set(int enabled, int dim_brightness, int overlay_alpha) {
    dim_state_read();
    int want = (enabled != 0);
    int prev_bl = g_dim_bl;
    int prev_alpha = g_dim_alpha;
    if (dim_brightness > 0 && dim_brightness <= 255) g_dim_bl = dim_brightness;
    if (overlay_alpha >= 0 && overlay_alpha <= 255) g_dim_alpha = overlay_alpha;

    if (want == g_dim_mode) {
        if (want && (g_dim_bl != prev_bl || g_dim_alpha != prev_alpha)) {
            dim_state_write();
            if (!g_screen_off) (void)bp_disp_set_brightness(g_dim_bl);
        }
        return;
    }
    if (want) {
        if (!g_screen_off && g_bl_saved <= 0) {
            int cur = bp_disp_get_brightness();
            g_bl_saved = (cur > 0) ? cur : g_bl_default;
        }
        g_dim_mode = 1;
        dim_state_write();
        if (!g_screen_off) (void)bp_disp_set_brightness(g_dim_bl);
    } else {
        int restore_bl = (g_bl_saved > 0) ? g_bl_saved : g_bl_default;
        g_dim_mode = 0;
        g_bl_saved = -1;
        dim_state_write();
        if (!g_screen_off) (void)bp_disp_set_brightness(restore_bl);
    }
}

int bp_dim_is_active(void) {
    dim_state_read();
    return g_dim_mode;
}

int bp_dim_overlay_alpha(void) {
    dim_state_read();
    return g_dim_mode ? g_dim_alpha : 0;
}

void bp_disp_restore_brightness(void) {
    dim_state_read();
    if (g_screen_off) {
        g_dim_mode = 0;
        g_bl_saved = -1;
        dim_state_write();
        bp_screen_wake();
    } else if (bp_disp_get_brightness() == 0) {
        return;   /* another process blanked the panel (deep sleep): do not light it up */
    } else if (g_dim_mode) {
        bp_dim_set(0, g_dim_bl, g_dim_alpha);
    } else if (g_bl_orig > 0) {
        (void)bp_disp_set_brightness(g_bl_orig < wake_floor() ? wake_floor() : g_bl_orig);
    }
}

static int open_powerkey_evdev(void) {
    for (int i = 0; i < 8; i++) {
        char path[64], name[128] = "";
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        if (ioctl(fd, EVIOCGNAME(sizeof(name)), name) >= 0) {
            if (strstr(name, "pek") || strstr(name, "power") || strstr(name, "Power")) {
                if (ioctl(fd, EVIOCGRAB, 1) == 0) {
                    struct input_event ev;
                    while (read(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {}
                    return fd;
                }
            }
        }
        close(fd);
    }
    return -1;
}

int bp_powerkey_grab_start(void) {
    if (g_pwr_fd >= 0) return 0;
    g_pwr_fd = open_powerkey_evdev();
    g_pwr_down = 0;
    g_pwr_long_fired = 0;
    g_slept_ms = suspended_ms();
    g_resuming = 0;
    return (g_pwr_fd >= 0) ? 0 : -1;
}

void bp_powerkey_grab_stop(void) {
    if (g_pwr_fd >= 0) {
        ioctl(g_pwr_fd, EVIOCGRAB, 0);
        close(g_pwr_fd);
        g_pwr_fd = -1;
    }
    g_pwr_down = 0;
    g_pwr_long_fired = 0;
}

int bp_powerkey_is_grabbed(void) {
    return g_pwr_fd >= 0;
}

int bp_powerkey_get_fd(void) {
    return g_pwr_fd;
}

int bp_powerkey_is_down(void) {
    return (g_pwr_fd >= 0 && g_pwr_down && !g_pwr_long_fired) ? 1 : 0;
}

BpPowerKeyEvent bp_powerkey_poll(uint32_t now_ms) {
    if (g_pwr_fd < 0) return BP_PWRKEY_NONE;
    BpPowerKeyEvent ret = BP_PWRKEY_NONE;
    struct input_event ev;
    int64_t slept = suspended_ms();
    if (slept - g_slept_ms > 200) {          /* just resumed, possibly from someone else's suspend */
        g_resuming = 1;
        g_resume_until = now_ms + 2000;
        g_pwr_down = 0;
    }
    g_slept_ms = slept;
    if (g_resuming && (int32_t)(now_ms - g_resume_until) >= 0) g_resuming = 0;
    for (;;) {
        ssize_t nr = read(g_pwr_fd, &ev, sizeof(ev));
        if (nr < 0) {
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                bp_powerkey_grab_stop();
            }
            break;
        }
        if (nr != (ssize_t)sizeof(ev)) break;
        if (ev.type == EV_KEY && ev.code == KEY_POWER) {
            if (ev.value == 1) {
                g_pwr_down = 1;
                g_pwr_down_ms = now_ms;
                g_pwr_long_fired = 0;
            } else if (ev.value == 0 && g_pwr_down) {
                g_pwr_down = 0;
                if (!g_pwr_long_fired) ret = BP_PWRKEY_SHORT_PRESS;
            }
        }
    }
    if (ret == BP_PWRKEY_NONE && g_pwr_down && !g_pwr_long_fired &&
        (int32_t)(now_ms - g_pwr_down_ms) >= 1500) {
        g_pwr_long_fired = 1;
        ret = BP_PWRKEY_LONG_PRESS;
    }
    if (ret == BP_PWRKEY_NONE) return ret;
    if (ret == BP_PWRKEY_SHORT_PRESS && !g_screen_off) {
        /* Someone else blanked the panel: this press asks for the screen back. Treating it as
         * "screen off" would leave a black frame behind for after the wake-up. */
        int pending = sleep_pending();
        int dark = bp_disp_get_brightness() == 0;
        if (pending || dark) {
            if (pending) (void)touch_if_absent(BP_SLEEP_CANCEL_FILE);
            if (dark) (void)bp_disp_set_brightness(g_bl_default < wake_floor() ? wake_floor() : g_bl_default);
            fprintf(stderr, "[pwr] press while %s: screen kept on\n",
                    pending ? "falling asleep" : "blanked elsewhere");
            return BP_PWRKEY_NONE;
        }
    }
    /* The press that woke the device may wake our screen, never blank it */
    int ignored = g_resuming && !(g_screen_off && ret == BP_PWRKEY_SHORT_PRESS);
    fprintf(stderr, "[pwr] %s press, screen_off=%d resuming=%d%s\n",
            ret == BP_PWRKEY_SHORT_PRESS ? "short" : "long", g_screen_off, g_resuming,
            ignored ? " (ignored: wake press)" : "");
    return ignored ? BP_PWRKEY_NONE : ret;
}

void bp_powerkey_drain(void) {
    if (g_pwr_fd >= 0) {
        struct input_event ev;
        while (read(g_pwr_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {}
    }
    g_pwr_down = 0;
    g_pwr_long_fired = 0;
}

static int touch_if_absent(const char *path) {
    if (access(path, F_OK) == 0) return 0;
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd >= 0) {
        close(fd);
        return 1;
    }
    return 0;
}

static int stay_count_other_live_pids(pid_t self_pid) {
    DIR *d = opendir(STAY_REF_DIR);
    if (!d) return 0;
    int live = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        long p = strtol(de->d_name, NULL, 10);
        if (p <= 1 || p == (long)self_pid) continue;
        if (kill((pid_t)p, 0) == 0 || errno != ESRCH) {
            live++;
        } else {
            char stale[320];
            snprintf(stale, sizeof(stale), "%s/%s", STAY_REF_DIR, de->d_name);
            unlink(stale);
        }
    }
    closedir(d);
    return live;
}

void bp_keep_awake_acquire(const char *owner_tag) {
    (void)owner_tag;
    g_stay_refs++;
    if (g_stay_refs == 1) {
        mkdir(STAY_REF_DIR, 0755);
        char marker[96];
        snprintf(marker, sizeof(marker), "%s/%ld", STAY_REF_DIR, (long)getpid());
        int mfd = open(marker, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (mfd >= 0) close(mfd);
        g_stay_awake_owned = touch_if_absent(STAY_AWAKE_FILE);
        g_stay_alive_owned = touch_if_absent(STAY_ALIVE_FILE);
    }
}

void bp_keep_awake_release(const char *owner_tag) {
    (void)owner_tag;
    if (g_stay_refs > 0) g_stay_refs--;
    if (g_stay_refs == 0) {
        char marker[96];
        snprintf(marker, sizeof(marker), "%s/%ld", STAY_REF_DIR, (long)getpid());
        unlink(marker);
        if (stay_count_other_live_pids(getpid()) == 0) {
            /* usbmusic.sh holds stay_awake for the whole MTP session: never drop it mid-transfer */
            if (access(MTP_ACTIVE_FLAG, F_OK) != 0) unlink(STAY_AWAKE_FILE);
            unlink(STAY_ALIVE_FILE);
        }
        g_stay_awake_owned = 0;
        g_stay_alive_owned = 0;
    }
}

int bp_keep_awake_is_active(void) {
    return g_stay_refs > 0 || (access(STAY_AWAKE_FILE, F_OK) == 0);
}

void bp_disp_internal_init(void) {
    int cur = bp_disp_get_brightness();
    if (cur > 0) {
        g_bl_orig = cur;
        g_bl_default = cur;
    }
}

void bp_disp_internal_shutdown(void) {
    bp_disp_restore_brightness();
    bp_powerkey_grab_stop();
    /* Only a process that actually holds a reference may drop the shared flags: SettingsUI or
     * powertuner_daemon exiting must not cancel keep-awake on behalf of somebody else. */
    if (g_stay_refs > 0) {
        g_stay_refs = 1;
        bp_keep_awake_release(NULL);
    }
}

void bp_disp_internal_fg_enter(void) {
    int cur = bp_disp_get_brightness();
    if (cur > 0) g_bl_default = cur;
}

void bp_disp_internal_fg_leave(void) {
    if (g_screen_off) bp_screen_wake();
}
