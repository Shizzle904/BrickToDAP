/* Host test: play counting, throttled save/load, and the three smart lists. */
#define _GNU_SOURCE   /* mkstemp */
#include "play_stats.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int fails;
#define CHECK(c, msg) do { if (!(c)) { printf("FAIL: %s\n", msg); fails++; } } while (0)

static uint32_t ms;
static double pos;

/* Plays (or pauses on) a song for secs seconds in half-second ticks. */
static void run(const char *key, int playing, int secs, long long wall) {
    for (int i = 0; i < secs * 2; i++) {
        ms += 500;
        if (playing) pos += 0.5;
        ps_tick(key, playing, pos, ms, wall);
    }
}

static void start(const char *key, long long wall) {
    pos = 0.0;
    ms += 500;
    ps_tick(key, 1, pos, ms, wall);
}

static uint32_t plays(const char *key) {
    uint32_t n = 0;
    ps_get(key, &n, NULL);
    return n;
}

int main(void) {
    char file[] = "/tmp/test_play_stats_XXXXXX";
    int fd = mkstemp(file);
    if (fd < 0) { puts("FAIL: mkstemp"); return 1; }
    close(fd);
    const long long now = 2000000000LL, old = now - PS_RECENT_SECS - 100;

    ps_load(file);
    start("a", now);
    run("a", 1, 29, now);
    CHECK(plays("a") == 0, "29 s is not a play");
    run("a", 1, 2, now);
    CHECK(plays("a") == 1, "30 s counts one play");
    run("a", 1, 60, now);
    CHECK(plays("a") == 1, "the same play is not counted twice");

    start("a", now);                         /* position jumps back: repeat one */
    run("a", 1, 31, now);
    CHECK(plays("a") == 2, "a repeat counts again");

    start("b", now);
    run("b", 1, 20, now);
    run("b", 0, 60, now);
    CHECK(plays("b") == 0, "paused time is not listening");
    run("b", 1, 11, now);
    CHECK(plays("b") == 1, "listening adds up across a pause");

    start("c", old);
    ms += 600000;                            /* asleep for ten minutes */
    ps_tick("c", 1, 1.0, ms, old);
    CHECK(plays("c") == 0, "a long gap does not count as listening");
    run("c", 1, 26, old);
    ms += 600000;
    ps_tick("c", 1, 27.0, ms, old);
    CHECK(plays("c") == 0, "a stall gap does not add 5 free seconds");
    run("c", 1, 5, old);
    CHECK(plays("c") == 1, "old play recorded");

    /* Unsynced 1970 clock must increment plays without clobbering last timestamp */
    long long before_last = 0;
    CHECK(ps_get("a", NULL, &before_last) && before_last == now, "a has 2033 timestamp");
    start("a", 100LL);
    run("a", 1, 31, 100LL);
    long long after_last = 0;
    CHECK(plays("a") == 3 && ps_get("a", NULL, &after_last) && after_last == now, "1970 clock does not overwrite last");

    ps_flush(1, ms);
    /* Inject malformed/overflow TSV rows */
    FILE *mf = fopen(file, "a");
    if (mf) {
        fprintf(mf, "bad_neg\t-1\t%lld\nbad_big\t4294967296\t%lld\nbad_tab\t1\t%lld\n", now, now, now);
        fclose(mf);
    }
    ps_load(file);
    CHECK(plays("a") == 3 && plays("b") == 1 && plays("c") == 1, "counts survive a reload");
    CHECK(plays("bad_neg") == 0 && plays("bad_big") == 0, "malformed/overflow counts rejected");

    Song songs[4];
    memset(songs, 0, sizeof songs);
    const char *names[4] = { "a", "b", "c", "d" };
    for (int i = 0; i < 4; i++) {
        snprintf(songs[i].path, sizeof songs[i].path, "%s", names[i]);
        songs[i].added = 100 + i;
    }
    int out[4];
    int n = ps_build_list(PS_LIST_RECENT, songs, 4, now, out, 4);
    CHECK(n == 2 && out[0] == 0 && out[1] == 1, "recent: most plays first, old ones left out");
    n = ps_build_list(PS_LIST_FORGOTTEN, songs, 4, now, out, 4);
    CHECK(n == 1 && out[0] == 2, "forgotten: only songs not played for 30 days");
    n = ps_build_list(PS_LIST_FORGOTTEN, songs, 4, 100LL, out, 4);
    CHECK(n == 0, "unsynced clock leaves forgotten empty");
    n = ps_build_list(PS_LIST_NEW, songs, 4, now, out, 2);
    CHECK(n == 2 && out[0] == 3 && out[1] == 2, "new: newest first, limited to max");

    ps_free();
    unlink(file);
    printf(fails ? "test_play_stats: %d failure(s)\n" : "test_play_stats: all tests passed\n", fails);
    return fails ? 1 : 0;
}
