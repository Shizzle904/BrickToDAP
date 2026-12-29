#include "idle_policy.h"

#include <string.h>

#define MS_PER_MIN 60000

static int64_t later(int64_t a, int64_t b) {
    return a > b ? a : b;
}

int idle_is_video(const char *comm, const char *parent_comm) {
    if (!strcmp(comm, "ffplay") || !strcmp(comm, "mplayer")) return 1;
    if (strcmp(comm, "ffmpeg")) return 0;
    return strcmp(parent_comm, "kikoeru") && strcmp(parent_comm, "vibe");
}

void idle_init(IdleState *s, int64_t now_ms) {
    s->active_ms = s->dim_hold_ms = s->sleep_hold_ms = now_ms;
    s->dimmed = 0;
}

IdleAction idle_activity(IdleState *s, int64_t now_ms) {
    s->active_ms = now_ms;
    if (!s->dimmed) return IDLE_NONE;
    s->dimmed = 0;
    return IDLE_UNDIM;
}

void idle_touch(IdleState *s, int64_t now_ms) {
    s->active_ms = now_ms;
}

IdleAction idle_tick(IdleState *s, int dim_min, int sleep_min, int hold_dim, int hold_sleep, int64_t now_ms) {
    if (hold_dim) s->dim_hold_ms = now_ms;
    if (hold_sleep) s->sleep_hold_ms = now_ms;
    if (s->dimmed && (hold_dim || dim_min <= 0)) {
        s->dimmed = 0;
        return IDLE_UNDIM;
    }
    if (sleep_min > 0 && !hold_sleep) {
        int64_t base = later(s->active_ms, s->sleep_hold_ms);
        if (now_ms - base >= (int64_t)((dim_min > 0 ? dim_min : 0) + sleep_min) * MS_PER_MIN) return IDLE_SLEEP;
    }
    if (dim_min > 0 && !s->dimmed && !hold_dim &&
        now_ms - later(s->active_ms, s->dim_hold_ms) >= (int64_t)dim_min * MS_PER_MIN) {
        s->dimmed = 1;
        return IDLE_DIM;
    }
    return IDLE_NONE;
}

int64_t idle_due_in(const IdleState *s, int dim_min, int sleep_min, int64_t now_ms) {
    int64_t due = -1;
    if (dim_min > 0 && !s->dimmed) {
        int64_t d = later(s->active_ms, s->dim_hold_ms) + (int64_t)dim_min * MS_PER_MIN - now_ms;
        due = d > 0 ? d : 0;
    }
    if (sleep_min > 0) {
        int64_t d = later(s->active_ms, s->sleep_hold_ms) +
                    (int64_t)((dim_min > 0 ? dim_min : 0) + sleep_min) * MS_PER_MIN - now_ms;
        if (d < 0) d = 0;
        if (due < 0 || d < due) due = d;
    }
    return due;
}

void keymon_wd_init(KeymonWatchdog *w) {
    w->last_launch_ms = -1;
    w->next_retry_ms = 0;
    w->fail_streak = 0;
    w->restarts = 0;
}

int keymon_wd_tick(KeymonWatchdog *w, int alive, int paused, int64_t now_ms) {
    static const int64_t BACKOFF_MS[] = { 2000, 5000, 15000, 30000 };
    if (paused) return 0;
    if (alive) {
        if (w->last_launch_ms >= 0 && now_ms - w->last_launch_ms >= 10000) {
            w->fail_streak = 0;
        }
        return 0;
    }
    if (w->last_launch_ms >= 0 && now_ms < w->next_retry_ms) return 0;
    int idx = w->fail_streak < 0 ? 0 : (w->fail_streak > 3 ? 3 : w->fail_streak);
    w->last_launch_ms = now_ms;
    w->next_retry_ms = now_ms + BACKOFF_MS[idx];
    if (w->fail_streak < 4) w->fail_streak++;
    w->restarts++;
    return 1;
}

int keymon_stall_tick(KeymonStall *s, long pid, int64_t now_ms, int64_t limit_ms) {
    if (pid <= 0 || pid != s->pid) {
        s->pid = pid > 0 ? pid : 0;
        s->since_ms = now_ms;
        return 0;
    }
    if (now_ms - s->since_ms < limit_ms) return 0;
    s->since_ms = now_ms;
    return 1;
}
