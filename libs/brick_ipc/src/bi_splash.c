/* App-launch transition, asking side. brick_osd draws it (daemons/powertuner/src/osd_splash_ctl.c);
 * without that daemon every call here returns at once and apps start the way they always did. */
#define _POSIX_C_SOURCE 200809L

#include "brick_ipc.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define FACE_ENV      "BRICK_SPLASH_FACE"   /* "glyph\ntitle" of whatever the desktop launched */
#define WAIT_MAX_MS   450
#define WAIT_STEP_MS  3

static int g_pending;            /* a request was written and may still need the screen */
static int g_broken;             /* the daemon failed to answer once: never make the user wait again */
static int g_armed;              /* 1 = uncover on the next frame, 2 = shrink back to g_back */
static BiSplashFrom g_back;

static void rt_path(char *out, size_t n, const char *name) {
    snprintf(out, n, "%s/%s", bi_get_runtime_dir(), name);
}

static int daemon_alive(void) {
    char p[BI_MAX_PATH + 32], buf[24] = "";
    rt_path(p, sizeof(p), "brick_osd.pid");
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    int pid = atoi(buf);
    return pid > 0 && kill((pid_t)pid, 0) == 0;
}

int bi_splash_is_active(void) {
    char p[BI_MAX_PATH + 32];
    rt_path(p, sizeof(p), "brick_splash.active");
    return access(p, F_OK) == 0;
}

static int send_req(const char *verb, const BiSplashFrom *f, int hold_ms, const char *glyph, const char *title) {
    static const BiSplashFrom none = { 0, 0, 0, 0, 0, 0, 0, 0 };
    char p[BI_MAX_PATH + 32], buf[320];
    if (!f) f = &none;
    int n = snprintf(buf, sizeof(buf), "%s %d %d %d %d %d %d %d %d %d\n%.7s\n%.95s\n", verb,
                     f->x, f->y, f->w, f->h, f->radius, f->icon_x, f->icon_y, f->icon_size, hold_ms,
                     glyph ? glyph : "", title ? title : "");
    if (n <= 0 || (size_t)n >= sizeof(buf)) return -1;
    rt_path(p, sizeof(p), "trimui_osd/brick_splash");
    return bi_write_file_atomic(p, buf, (size_t)n);
}

void bi_splash_set_face(const char *glyph, const char *title) {
    char face[128];
    snprintf(face, sizeof(face), "%.7s\n%.95s", glyph ? glyph : "", title ? title : "");
    setenv(FACE_ENV, face, 1);
}

void bi_splash_open(const BiSplashFrom *from, const char *glyph, const char *title, int hold_ms) {
    if (g_broken || !daemon_alive()) return;
    g_pending = send_req("open", from, hold_ms, glyph, title) == 0;
}

void bi_splash_cover(const char *glyph, const char *title, int hold_ms) {
    char face[128] = "";
    if (g_broken) return;
    if (!title) {
        const char *env = getenv(FACE_ENV);
        if (!env || !env[0]) return;             /* not started by our desktop */
        snprintf(face, sizeof(face), "%s", env);
        char *nl = strchr(face, '\n');
        if (!nl) return;
        *nl = '\0';
        glyph = face;
        title = nl + 1;
    }
    /* Only the desktop, or an app started from it, takes the cover down again */
    if (!daemon_alive() || !bi_is_shell_active()) return;
    g_pending = send_req("cover", NULL, hold_ms, glyph, title) == 0;
}

void bi_splash_wait(void) {
    if (!g_pending) return;
    g_pending = 0;
    char p[BI_MAX_PATH + 32];
    rt_path(p, sizeof(p), "trimui_osd/brick_splash");
    for (int ms = 0; ms < WAIT_MAX_MS; ms += WAIT_STEP_MS) {
        if (access(p, F_OK) != 0) return;
        struct timespec ts = { 0, WAIT_STEP_MS * 1000000L };
        nanosleep(&ts, NULL);
    }
    unlink(p);
    g_broken = 1;
}

void bi_splash_arm_ready(void) { g_armed = 1; }

void bi_splash_arm_close(const BiSplashFrom *to) {
    if (!to) {
        g_armed = 1;
        return;
    }
    g_back = *to;
    g_armed = 2;
}

void bi_splash_frame_done(void) {
    if (!g_armed) return;
    int how = g_armed;
    g_armed = 0;
    /* nothing up, nor about to be: leave the daemon asleep */
    if (!g_pending && !bi_splash_is_active()) return;
    g_pending = 0;
    if (how == 2) (void)send_req("close", &g_back, 0, NULL, NULL);
    else (void)send_req("ready", NULL, 0, NULL, NULL);
}
