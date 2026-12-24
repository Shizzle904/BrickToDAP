/* Breadcrumbs for a start-up that never finishes: each step is logged to app.log, and if the
 * player is still not ready after a while, a watcher records where every thread is blocked.
 * It only observes; nothing is cancelled or retried. */
#include "startup_trace.h"

#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const char  *s_step = "start";
static int          s_done;
static unsigned     s_t0;

static unsigned mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static void dump_file(const char *tid, const char *name) {
    char path[96], buf[768];
    snprintf(path, sizeof path, "/proc/self/task/%s/%s", tid, name);
    FILE *f = fopen(path, "r");
    if (!f) return;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    while (n && buf[n - 1] == '\n') n--;
    buf[n] = 0;
    fprintf(stderr, "[start]   %s %s: %s\n", tid, name, buf);
}

static void dump_threads(void) {
    fprintf(stderr, "[start] STUCK after %ums at step '%s'\n",
            mono_ms() - s_t0, __atomic_load_n(&s_step, __ATOMIC_ACQUIRE));
    DIR *d = opendir("/proc/self/task");
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        dump_file(e->d_name, "stat");
        dump_file(e->d_name, "wchan");
        dump_file(e->d_name, "syscall");
        dump_file(e->d_name, "stack");
    }
    closedir(d);
}

static void *watch(void *arg) {
    (void)arg;
    /* A first scan of a large card is slow but legitimate: report twice, then stop. */
    for (unsigned tick = 1; tick <= 600; tick++) {
        usleep(100000);
        if (__atomic_load_n(&s_done, __ATOMIC_ACQUIRE)) return NULL;
        if (tick == 150 || tick == 600) dump_threads();
    }
    return NULL;
}

void startup_trace_begin(void) {
    pthread_t thr;
    s_t0 = mono_ms();
    if (pthread_create(&thr, NULL, watch, NULL) == 0) pthread_detach(thr);
}

void startup_trace_step(const char *step) {
    __atomic_store_n(&s_step, step, __ATOMIC_RELEASE);
    fprintf(stderr, "[start] +%ums %s\n", mono_ms() - s_t0, step);
}

void startup_trace_done(void) {
    startup_trace_step("ready");
    __atomic_store_n(&s_done, 1, __ATOMIC_RELEASE);
}
