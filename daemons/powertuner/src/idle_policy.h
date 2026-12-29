/* When to dim and when to deep sleep: no I/O, so tests/test_idle_policy.c can drive it. */
#ifndef BRICK_IDLE_POLICY_H
#define BRICK_IDLE_POLICY_H

#include <stdint.h>

typedef enum {
    IDLE_NONE = 0,
    IDLE_DIM,
    IDLE_UNDIM,
    IDLE_SLEEP
} IdleAction;

typedef struct {
    int64_t active_ms;       /* last input, screen on/off or resume */
    int64_t dim_hold_ms;     /* last time something forbade dimming (video) */
    int64_t sleep_hold_ms;   /* last time something forbade sleeping (playback, transfer) */
    int     dimmed;
} IdleState;

void       idle_init(IdleState *s, int64_t now_ms);

/* User input: restarts the countdown; IDLE_UNDIM when the screen was dimmed. */
IdleAction idle_activity(IdleState *s, int64_t now_ms);

/* Restarts the countdown but leaves a dimmed screen dimmed (the panel was turned off). */
void       idle_touch(IdleState *s, int64_t now_ms);

/* dim_min / sleep_min: 0 = never; sleep counts from the moment the screen would have dimmed. */
IdleAction idle_tick(IdleState *s, int dim_min, int sleep_min, int hold_dim, int hold_sleep, int64_t now_ms);

/* Milliseconds until the next dim or sleep deadline, -1 when there is none. */
int64_t    idle_due_in(const IdleState *s, int dim_min, int sleep_min, int64_t now_ms);

/* Is this process a picture on screen? A music player's ffmpeg only decodes audio. */
int        idle_is_video(const char *comm, const char *parent_comm);

/* Watchdog for stock keymon (it exits on hot-unplug race in /dev/input). */
typedef struct {
    int64_t last_launch_ms;
    int64_t next_retry_ms;
    int     fail_streak;
    int     restarts;
} KeymonWatchdog;

void       keymon_wd_init(KeymonWatchdog *w);
int        keymon_wd_tick(KeymonWatchdog *w, int alive, int paused, int64_t now_ms);

/* Something that should be short-lived (a helper keymon waits on, keymon being stopped). */
typedef struct {
    long    pid;
    int64_t since_ms;
} KeymonStall;

/* 1 once the same pid has been passed for limit_ms (and again after another limit_ms);
 * pid 0 forgets it. */
int        keymon_stall_tick(KeymonStall *s, long pid, int64_t now_ms, int64_t limit_ms);

#endif
