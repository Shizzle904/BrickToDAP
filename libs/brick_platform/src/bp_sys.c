#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "bp_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static uint32_t g_bp_flags = 0;
static int      g_bp_inited = 0;

int bp_sysfs_read_raw(const char *path, char *out, size_t n) {
    if (!path || !out || n == 0) return 0;
    out[0] = '\0';
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t nr = read(fd, out, n - 1);
    close(fd);
    if (nr <= 0) {
        out[0] = '\0';
        return 0;
    }
    out[nr] = '\0';
    return 1;
}

int bp_sysfs_read(const char *path, char *out, size_t n) {
    if (!bp_sysfs_read_raw(path, out, n)) return 0;
    out[strcspn(out, "\r\n")] = '\0';
    return 1;
}

int bp_sysfs_read_int(const char *path, int *out) {
    char buf[64];
    if (!bp_sysfs_read(path, buf, sizeof(buf))) return -1;
    *out = atoi(buf);
    return 0;
}

int bp_sysfs_write(const char *path, const char *val) {
    if (!path || !val) return -1;
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    size_t len = strlen(val);
    ssize_t wr = write(fd, val, len);
    close(fd);
    return (wr == (ssize_t)len) ? 0 : -1;
}

void bp_sleep_ms(long ms) {
    if (ms <= 0) return;
    struct timespec ts;
    ts.tv_sec = ms / 1000L;
    ts.tv_nsec = (ms % 1000L) * 1000000L;
    nanosleep(&ts, NULL);
}

static void crash_signal_handler(int sig) {
    char msg[64] = "[BrickToDAP] Fatal signal: ";
    int pos = (int)strlen(msg);
    int v = sig;
    if (v < 0) { msg[pos++] = '-'; v = -v; }
    char digits[16];
    int d = 0;
    if (v == 0) digits[d++] = '0';
    while (v > 0 && d < 15) {
        digits[d++] = (char)('0' + (v % 10));
        v /= 10;
    }
    while (d > 0) msg[pos++] = digits[--d];
    msg[pos++] = '\n';
    ssize_t r = write(STDERR_FILENO, msg, (size_t)pos);
    (void)r;
    _exit(128 + (sig & 0x7f));
}

void bp_install_signal_handlers(void) {
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = crash_signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESETHAND;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
    sigaction(SIGBUS,  &sa, NULL);
    sigaction(SIGFPE,  &sa, NULL);
}

uint32_t bp_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL);
}

int bp_pid_is_alive(int pid, const char *expected_substr) {
    if (pid <= 1) return 0;
    if (kill((pid_t)pid, 0) != 0 && errno == ESRCH) return 0;
    if (!expected_substr || !expected_substr[0]) return 1;

    char p[64], cmd[256];
    snprintf(p, sizeof(p), "/proc/%d/cmdline", pid);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t nr = read(fd, cmd, sizeof(cmd) - 1);
    close(fd);
    if (nr <= 0) return 0;
    for (ssize_t i = 0; i < nr; i++) {
        if (cmd[i] == '\0') cmd[i] = ' ';
    }
    cmd[nr] = '\0';
    return strstr(cmd, expected_substr) != NULL;
}

int bp_wifi_is_connected(void) {
    static char s_wl_path[128] = "";
    static uint32_t s_last_glob_ms = 0;

    if (s_wl_path[0]) {
        char buf[32];
        if (bp_sysfs_read(s_wl_path, buf, sizeof(buf))) {
            return (strcmp(buf, "up") == 0) ? 1 : 0;
        }
        s_wl_path[0] = '\0';
    }

    uint32_t now = bp_now_ms();
    if (s_last_glob_ms != 0 && (uint32_t)(now - s_last_glob_ms) < 1000u) return 0;
    s_last_glob_ms = now;

    glob_t g;
    int up = 0;
    if (glob("/sys/class/net/wl*/operstate", 0, NULL, &g) == 0) {
        for (size_t i = 0; i < g.gl_pathc; i++) {
            if (!s_wl_path[0]) snprintf(s_wl_path, sizeof(s_wl_path), "%s", g.gl_pathv[i]);
            char buf[32];
            if (bp_sysfs_read(g.gl_pathv[i], buf, sizeof(buf)) && strcmp(buf, "up") == 0) {
                snprintf(s_wl_path, sizeof(s_wl_path), "%s", g.gl_pathv[i]);
                up = 1;
                break;
            }
        }
        globfree(&g);
    }
    return up;
}

static char s_rfkill_soft[160] = "";

int bp_wifi_is_blocked(void) {
    if (s_rfkill_soft[0]) {
        int v = 0;
        if (bp_sysfs_read_int(s_rfkill_soft, &v) == 0) {
            return (v != 0) ? 1 : 0;
        }
        s_rfkill_soft[0] = '\0';
    }

    glob_t g;
    int blocked = 0;
    if (glob("/sys/class/rfkill/rfkill*/type", 0, NULL, &g) == 0) {
        for (size_t i = 0; i < g.gl_pathc; i++) {
            char tp[32];
            if (!bp_sysfs_read(g.gl_pathv[i], tp, sizeof(tp)) || strcmp(tp, "wlan") != 0) continue;
            char sp[160];
            snprintf(sp, sizeof(sp), "%s", g.gl_pathv[i]);
            char *tail = strrchr(sp, '/');
            if (tail) {
                snprintf(tail + 1, sizeof(sp) - (size_t)(tail + 1 - sp), "soft");
                if (!s_rfkill_soft[0]) snprintf(s_rfkill_soft, sizeof(s_rfkill_soft), "%s", sp);
                int v = 0;
                if (bp_sysfs_read_int(sp, &v) == 0 && v != 0) {
                    blocked = 1;
                    break;
                }
            }
        }
        globfree(&g);
    }
    return blocked;
}

void bp_wifi_set_blocked(int blocked) {
    if (s_rfkill_soft[0]) {
        if (bp_sysfs_write(s_rfkill_soft, blocked ? "1" : "0") == 0) return;
        s_rfkill_soft[0] = '\0';
    }
    glob_t g;
    if (glob("/sys/class/rfkill/rfkill*/type", 0, NULL, &g) == 0) {
        for (size_t i = 0; i < g.gl_pathc; i++) {
            char tp[32];
            if (!bp_sysfs_read(g.gl_pathv[i], tp, sizeof(tp)) || strcmp(tp, "wlan") != 0) continue;
            char sp[160];
            snprintf(sp, sizeof(sp), "%s", g.gl_pathv[i]);
            char *tail = strrchr(sp, '/');
            if (tail) {
                snprintf(tail + 1, sizeof(sp) - (size_t)(tail + 1 - sp), "soft");
                if (bp_sysfs_write(sp, blocked ? "1" : "0") == 0 && !s_rfkill_soft[0]) {
                    snprintf(s_rfkill_soft, sizeof(s_rfkill_soft), "%s", sp);
                }
            }
        }
        globfree(&g);
    }
}

void bp_poll_sys_status(BpSysStatus *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));

    int cap = 0;
    if (bp_sysfs_read_int("/sys/class/power_supply/axp2202-battery/capacity", &cap) == 0) {
        if (cap < 0) cap = 0;
        if (cap > 100) cap = 100;
        out->bat_pct = cap;
    }
    char st[32] = "";
    if (bp_sysfs_read("/sys/class/power_supply/axp2202-battery/status", st, sizeof(st))) {
        out->charging = (strcmp(st, "Charging") == 0 || strcmp(st, "Full") == 0) ? 1 : 0;
    }
    int usb = 0;
    if (bp_sysfs_read_int("/sys/class/power_supply/axp2202-usb/online", &usb) == 0) {
        out->usb_online = (usb != 0);
    }

    out->wifi_up = bp_wifi_is_connected();
    out->wifi_blocked = bp_wifi_is_blocked();
    out->bt_up = (access("/sys/class/bluetooth/hci0", F_OK) == 0) ? 1 : 0;

    time_t now = time(NULL);
    struct tm tm_now;
    if (localtime_r(&now, &tm_now)) {
        snprintf(out->clock_str, sizeof(out->clock_str), "%02d:%02d",
                 tm_now.tm_hour, tm_now.tm_min);
    } else {
        snprintf(out->clock_str, sizeof(out->clock_str), "--:--");
    }
}

static void run_system_tool(const char *abs1, const char *abs2, const char *name) {
    pid_t pid = fork();
    if (pid == 0) {
        execl(abs1, name, (char *)NULL);
        execl(abs2, name, (char *)NULL);
        execlp(name, name, (char *)NULL);
        _exit(127);
    }
    if (pid > 0) {
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    }
}

static void run_power_action(const char *abs1, const char *abs2, const char *name) {
    static const char k_script[] =
        "p=\"$1\"; a1=\"$2\"; a2=\"$3\"; nm=\"$4\"\n"
        "i=0\n"
        "while [ \"$i\" -lt 15 ] && kill -0 \"$p\" 2>/dev/null; do\n"
        "    sleep 0.1 2>/dev/null || sleep 1\n"
        "    i=$((i + 1))\n"
        "done\n"
        "killall -TERM bricktodap powertuner_daemon usbaudio_daemon btaudio_daemon brick_osd brick_idle tailscaled 2>/dev/null || true\n"
        "i=0\n"
        "while [ \"$i\" -lt 10 ]; do\n"
        "    pidof bricktodap powertuner_daemon usbaudio_daemon btaudio_daemon brick_osd brick_idle tailscaled >/dev/null 2>&1 || break\n"
        "    sleep 0.1 2>/dev/null || sleep 1\n"
        "    i=$((i + 1))\n"
        "done\n"
        "killall -KILL bricktodap powertuner_daemon usbaudio_daemon btaudio_daemon brick_osd brick_idle tailscaled 2>/dev/null || true\n"
        "sync\n"
        "umount /mnt/SDCARD 2>/dev/null || mount -o remount,ro /mnt/SDCARD 2>/dev/null || true\n"
        "[ -x \"$a1\" ] && exec \"$a1\"\n"
        "[ -x \"$a2\" ] && exec \"$a2\"\n"
        "exec \"$nm\"\n";

    bp_shutdown();
    int flag_fd = open("/tmp/bricktodap_shutting_down", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (flag_fd >= 0) close(flag_fd);
    sync();

    char pid_str[32];
    snprintf(pid_str, sizeof(pid_str), "%ld", (long)getpid());

    pid_t pid = fork();
    if (pid < 0) {
        run_system_tool(abs1, abs2, name);
        return;
    }
    if (pid == 0) {
        (void)setsid();
        pid_t gpid = fork();
        if (gpid == 0) {
            for (int fd = 3; fd <= 64; fd++) close(fd);
            int rc = chdir("/");
            (void)rc;
            execl("/bin/sh", "sh", "-c", k_script, "sh", pid_str, abs1, abs2, name, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
}

void bp_system_poweroff(void) {
    run_power_action("/sbin/poweroff", "/bin/poweroff", "poweroff");
}

void bp_system_reboot(void) {
    run_power_action("/sbin/reboot", "/bin/reboot", "reboot");
}

int bp_system_deep_sleep(void) {
    uint8_t zero_leds[BP_RGB_LED_COUNT] = {0};
    bp_led_write_frame_14(zero_leds, zero_leds, zero_leds);
    (void)bp_pmic_set_chgled(BP_CHGLED_AUTO);
    unlink(BP_SLEEP_CANCEL_FILE);
    FILE *pending = fopen(BP_SLEEP_PENDING_FILE, "w");
    if (pending) {
        fprintf(pending, "%d\n", (int)getpid());
        fclose(pending);
    }
    bp_screen_off(NULL);
    bp_powerkey_drain();

    const char *cfg_dir = getenv("BRICK_CONFIG_DIR");
    char script_path[512];
    if (cfg_dir && cfg_dir[0]) {
        snprintf(script_path, sizeof(script_path), "%s/scripts/deep_sleep.sh", cfg_dir);
    } else {
        snprintf(script_path, sizeof(script_path), "/mnt/SDCARD/System/bricktodap/scripts/deep_sleep.sh");
    }
    if (access(script_path, F_OK) != 0) {
        snprintf(script_path, sizeof(script_path), "/mnt/SDCARD/System/bricktodap/scripts/deep_sleep.sh");
    }

    int st = -1;
    pid_t pid = fork();
    if (pid == 0) {
        execl("/bin/sh", "sh", script_path, (char *)NULL);
        _exit(127);
    }
    if (pid > 0) {
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    }

    bp_powerkey_drain();
    bp_sleep_ms(150);
    bp_powerkey_drain();
    bp_js0_drain();
    bp_screen_wake();
    unlink(BP_SLEEP_PENDING_FILE);

    return (pid > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
}

int bp_init(uint32_t flags) {
    if (g_bp_inited) return 0;
    g_bp_flags = flags;
    if (flags & BP_INIT_SIGNALS) bp_install_signal_handlers();
    if (flags & BP_INIT_DISPLAY) bp_disp_internal_init();
    if (flags & BP_INIT_PMIC)    bp_pmic_internal_init();
    if (flags & BP_INIT_LED)     bp_led_internal_init();
    if (flags & BP_INIT_INPUT)   bp_input_internal_init();
    if (flags & BP_INIT_POWERKEY) (void)bp_powerkey_grab_start();
    g_bp_inited = 1;
    return 0;
}

void bp_shutdown(void) {
    if (!g_bp_inited) return;
    g_bp_inited = 0;
    if (g_bp_flags & BP_INIT_POWERKEY) bp_powerkey_grab_stop();
    if (g_bp_flags & BP_INIT_INPUT)    bp_input_internal_shutdown();
    if (g_bp_flags & BP_INIT_LED)      bp_led_internal_shutdown();
    if (g_bp_flags & BP_INIT_PMIC)     bp_pmic_internal_shutdown();
    if (g_bp_flags & BP_INIT_DISPLAY)  bp_disp_internal_shutdown();
    g_bp_flags = 0;
}

void bp_fg_enter(void) {
    bp_disp_internal_fg_enter();
    if (g_bp_flags & BP_INIT_INPUT) {
        bp_js0_open();
        bp_input_aux_close_or_drain(1);
    }
    if (g_bp_flags & BP_INIT_POWERKEY) (void)bp_powerkey_grab_start();
}

void bp_fg_leave(void) {
    if (bp_is_screen_off()) bp_screen_wake();
    bp_disp_internal_fg_leave();
    bp_powerkey_grab_stop();
    bp_overlay_grab_stop();
    bp_input_aux_close_or_drain(0);
    bp_js0_close();
}
