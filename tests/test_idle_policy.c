/* Host test: idle countdown and the settings file. */
#define _DEFAULT_SOURCE
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "brick_platform.h"
#include "idle_policy.h"

#define MIN(n) ((int64_t)(n) * 60000)

int main(void) {
    IdleState s;

    /* dim after 5, sleep 10 minutes later */
    idle_init(&s, 0);
    assert(idle_tick(&s, 5, 10, 0, 0, MIN(5) - 1) == IDLE_NONE);
    assert(idle_due_in(&s, 5, 10, MIN(4)) == MIN(1));
    assert(idle_tick(&s, 5, 10, 0, 0, MIN(5)) == IDLE_DIM);
    assert(idle_tick(&s, 5, 10, 0, 0, MIN(14)) == IDLE_NONE);
    assert(idle_tick(&s, 5, 10, 0, 0, MIN(15)) == IDLE_SLEEP);
    assert(idle_activity(&s, MIN(16)) == IDLE_UNDIM);
    assert(idle_activity(&s, MIN(16) + 1) == IDLE_NONE);
    assert(idle_tick(&s, 5, 10, 0, 0, MIN(20)) == IDLE_NONE);

    /* never sleep */
    idle_init(&s, 0);
    assert(idle_tick(&s, 1, 0, 0, 0, MIN(1)) == IDLE_DIM);
    assert(idle_tick(&s, 1, 0, 0, 0, MIN(600)) == IDLE_NONE);
    assert(idle_due_in(&s, 1, 0, MIN(600)) == -1);

    /* never dim: sleep counts from the last input */
    idle_init(&s, 0);
    assert(idle_tick(&s, 0, 3, 0, 0, MIN(2)) == IDLE_NONE);
    assert(idle_tick(&s, 0, 3, 0, 0, MIN(3)) == IDLE_SLEEP);

    /* both never */
    idle_init(&s, 0);
    assert(idle_tick(&s, 0, 0, 0, 0, MIN(999)) == IDLE_NONE);
    assert(idle_due_in(&s, 0, 0, MIN(999)) == -1);

    /* playback: the screen still dims, sleep waits and then needs the full interval */
    idle_init(&s, 0);
    assert(idle_tick(&s, 5, 10, 0, 1, MIN(5)) == IDLE_DIM);
    assert(idle_tick(&s, 5, 10, 0, 1, MIN(60)) == IDLE_NONE);
    assert(idle_tick(&s, 5, 10, 0, 0, MIN(74)) == IDLE_NONE);
    assert(idle_tick(&s, 5, 10, 0, 0, MIN(75)) == IDLE_SLEEP);

    /* video: no dim, no sleep; a video starting on a dimmed screen lights it up */
    idle_init(&s, 0);
    assert(idle_tick(&s, 5, 10, 1, 1, MIN(30)) == IDLE_NONE);
    assert(idle_tick(&s, 5, 10, 0, 0, MIN(34)) == IDLE_NONE);
    assert(idle_tick(&s, 5, 10, 0, 0, MIN(35)) == IDLE_DIM);
    assert(idle_tick(&s, 5, 10, 1, 1, MIN(36)) == IDLE_UNDIM);

    /* panel turned off while dimmed: countdown restarts, stays marked dimmed */
    idle_init(&s, 0);
    assert(idle_tick(&s, 1, 1, 0, 0, MIN(1)) == IDLE_DIM);
    idle_touch(&s, MIN(1) + 500);
    assert(s.dimmed);
    assert(idle_tick(&s, 1, 1, 0, 0, MIN(2)) == IDLE_NONE);
    assert(idle_tick(&s, 1, 1, 0, 0, MIN(3) + 500) == IDLE_SLEEP);

    /* a paused Kikoeru keeps its ffmpeg alive: that is not a video */
    assert(idle_is_video("ffmpeg", "jellyfin"));
    assert(idle_is_video("ffplay", "sh"));
    assert(!idle_is_video("ffmpeg", "kikoeru"));
    assert(!idle_is_video("sh", "jellyfin"));

    /* settings file round trip */
    setenv("BRICK_CONFIG_DIR", "out/tests", 1);
    remove("out/tests/idle.conf");
    BpIdleConfig c;
    bp_idle_config_load(&c);
    assert(c.takeover == 1 && c.dim_min == BP_IDLE_DEFAULT_DIM_MIN && c.sleep_min == BP_IDLE_DEFAULT_SLEEP_MIN);
    c.takeover = 0;
    c.dim_min = 0;
    c.sleep_min = 30;
    assert(bp_idle_config_save(&c) == 0);
    BpIdleConfig r;
    bp_idle_config_load(&r);
    assert(r.takeover == 0 && r.dim_min == 0 && r.sleep_min == 30);
    remove("out/tests/idle.conf");

    /* keymon watchdog: alive / paused / backoff / reset after stable run */
    KeymonWatchdog w;
    keymon_wd_init(&w);
    assert(keymon_wd_tick(&w, 1, 0, 1000) == 0 && w.restarts == 0);
    assert(keymon_wd_tick(&w, 0, 1, 2000) == 0 && w.restarts == 0);
    assert(keymon_wd_tick(&w, 0, 0, 3000) == 1 && w.restarts == 1);      /* backoff 2s -> 5000 */
    assert(keymon_wd_tick(&w, 0, 0, 4999) == 0 && w.restarts == 1);
    assert(keymon_wd_tick(&w, 0, 0, 5000) == 1 && w.restarts == 2);      /* backoff 5s -> 10000 */
    assert(keymon_wd_tick(&w, 0, 0, 9999) == 0);
    assert(keymon_wd_tick(&w, 0, 0, 10000) == 1 && w.restarts == 3);     /* backoff 15s -> 25000 */
    assert(keymon_wd_tick(&w, 0, 0, 24999) == 0);
    assert(keymon_wd_tick(&w, 0, 0, 25000) == 1 && w.restarts == 4);     /* backoff 30s -> 55000 */
    assert(keymon_wd_tick(&w, 0, 0, 54999) == 0);
    assert(keymon_wd_tick(&w, 0, 0, 55000) == 1 && w.restarts == 5);     /* capped backoff 30s -> 85000 */
    assert(keymon_wd_tick(&w, 1, 0, 64999) == 0 && w.fail_streak == 4);  /* < 10s alive */
    assert(keymon_wd_tick(&w, 1, 0, 65000) == 0 && w.fail_streak == 0);  /* >= 10s alive resets streak */
    assert(keymon_wd_tick(&w, 0, 0, 85000) == 1 && w.restarts == 6);     /* reset -> 2s backoff again */
    assert(w.next_retry_ms == 87000);

    puts("test_idle_policy: OK");
    return 0;
}
