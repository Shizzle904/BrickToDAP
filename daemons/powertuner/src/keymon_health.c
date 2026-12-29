#define _GNU_SOURCE

#include "keymon_health.h"

#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static ssize_t read_proc(long pid, const char *name, char *buf, size_t n) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%ld/%s", pid, name);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t len = read(fd, buf, n - 1);
    close(fd);
    buf[len > 0 ? len : 0] = '\0';
    return len;
}

/* Parent of a running process; 0 when it is gone or a zombie */
static long live_parent(long pid) {
    char buf[256];
    if (read_proc(pid, "stat", buf, sizeof(buf)) <= 0) return 0;
    char *p = strrchr(buf, ')');
    if (!p || !p[1] || p[2] == 'Z' || !p[2]) return 0;
    return atol(p + 3);
}

static int cmdline_has(long pid, const char *what) {
    char buf[512];
    ssize_t len = read_proc(pid, "cmdline", buf, sizeof(buf));
    for (ssize_t i = 0; i < len; i++) {
        if (!buf[i]) buf[i] = ' ';
    }
    return len > 0 && strstr(buf, what) != NULL;
}

static long next_pid(DIR *d) {
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (isdigit((unsigned char)e->d_name[0])) return atol(e->d_name);
    }
    return 0;
}

long keymon_helper_child(long keymon_pid) {
    static const char *const HELPERS[] = { "amixer", "show_volume_msg.sh", "show_backlight_msg.sh" };
    DIR *d = opendir("/proc");
    if (!d) return 0;
    long pid, found = 0;
    while (!found && (pid = next_pid(d)) != 0) {
        if (live_parent(pid) != keymon_pid) continue;
        for (size_t i = 0; i < sizeof(HELPERS) / sizeof(HELPERS[0]); i++) {
            if (cmdline_has(pid, HELPERS[i])) {
                found = pid;
                break;
            }
        }
    }
    closedir(d);
    return found;
}

static void kill_tree(long pid, int depth) {
    DIR *d = depth < 3 ? opendir("/proc") : NULL;
    if (d) {
        long child;
        while ((child = next_pid(d)) != 0) {
            if (live_parent(child) == pid) kill_tree(child, depth + 1);
        }
        closedir(d);
    }
    (void)kill((pid_t)pid, SIGKILL);
}

void keymon_kill_helper(long pid) {
    if (pid > 1) kill_tree(pid, 0);
}

int keymon_deep_sleep_running(void) {
    DIR *d = opendir("/proc");
    if (!d) return 1;                   /* cannot tell: leave a stopped keymon alone */
    long pid;
    int found = 0;
    while (!found && (pid = next_pid(d)) != 0) {
        found = live_parent(pid) > 0 && cmdline_has(pid, "deep_sleep.sh");
    }
    closedir(d);
    return found;
}
