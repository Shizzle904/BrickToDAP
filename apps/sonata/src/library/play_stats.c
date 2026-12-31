#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "play_stats.h"
#include "brick_file.h"
#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define PS_KEY_MAX     560
#define PS_STEP_MAX    5000u       /* a longer gap between ticks is a stall or a sleep, not listening */
#define PS_VALID_WALL  1577836800LL /* 2020-01-01T00:00:00Z; below this, clock has not synced yet */

typedef struct { char *key; uint32_t plays; long long last; } Stat;

static Stat  *s_st;           /* sorted by key */
static int    s_n, s_cap, s_dirty, s_saved_once;
static char   s_file[512];
static char   s_cur[PS_KEY_MAX];
static uint32_t s_heard_ms, s_prev_ms, s_saved_ms;
static double s_prev_elapsed;
static int    s_counted, s_was_playing;

/* Index of key, or ~insert_position when it is not there. */
static int find(const char *key) {
    int lo = 0, hi = s_n;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        int c = strcmp(s_st[mid].key, key);
        if (c == 0) return mid;
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return ~lo;
}

static Stat *upsert(const char *key) {
    int i = find(key);
    if (i >= 0) return &s_st[i];
    if (s_n == s_cap) {
        int cap = s_cap ? s_cap * 2 : 128;
        Stat *p = realloc(s_st, (size_t)cap * sizeof *p);
        if (!p) return NULL;
        s_st = p;
        s_cap = cap;
    }
    char *k = strdup(key);
    if (!k) return NULL;
    i = ~i;
    memmove(&s_st[i + 1], &s_st[i], (size_t)(s_n - i) * sizeof *s_st);
    s_n++;
    s_st[i].key = k;
    s_st[i].plays = 0;
    s_st[i].last = 0;
    return &s_st[i];
}

void ps_free(void) {
    for (int i = 0; i < s_n; i++) free(s_st[i].key);
    free(s_st);
    s_st = NULL;
    s_n = s_cap = s_dirty = s_saved_once = 0;
    s_cur[0] = '\0';
    s_heard_ms = 0;
    s_counted = s_was_playing = 0;
}

void ps_load(const char *file) {
    ps_free();
    snprintf(s_file, sizeof s_file, "%s", file);
    FILE *f = fopen(file, "r");
    if (!f) return;
    char line[PS_KEY_MAX + 64];
    while (fgets(line, sizeof line, f)) {
        char *tab = strchr(line, '\t');
        if (!tab || tab == line) continue;
        *tab = '\0';
        char *end = NULL;
        if (!isdigit((unsigned char)tab[1])) continue;
        unsigned long plays = strtoul(tab + 1, &end, 10);
        if (!end || *end != '\t' || plays == 0 || plays > UINT32_MAX) continue;
        Stat *st = upsert(line);
        if (!st) break;
        st->plays = (uint32_t)plays;
        st->last = strtoll(end + 1, NULL, 10);
    }
    fclose(f);
}

void ps_flush(int force, uint32_t now_ms) {
    if (!s_dirty || !s_file[0]) return;
    if (!force && s_saved_once && now_ms - s_saved_ms < PS_SAVE_GAP_MS) return;
    char tmp[sizeof s_file + 8];
    snprintf(tmp, sizeof tmp, "%s.tmp", s_file);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    for (int i = 0; i < s_n; i++)
        fprintf(f, "%s\t%u\t%lld\n", s_st[i].key, (unsigned)s_st[i].plays, s_st[i].last);
    s_saved_ms = now_ms;          /* a failing card is retried after the gap, not every tick */
    s_saved_once = 1;
    if (bi_file_commit(f, tmp, s_file) == 0) s_dirty = 0;
}

void ps_tick(const char *key, int playing, double elapsed, uint32_t now_ms, long long wall) {
    if (!key || strpbrk(key, "\t\r\n")) key = "";
    int changed = strcmp(key, s_cur) != 0;
    int restarted = !changed && elapsed < 3.0 && s_prev_elapsed > elapsed + 5.0;   /* repeat one */

    /* The time since the last tick belongs to the song that was playing then. */
    if (s_was_playing && s_cur[0] && !s_counted) {
        uint32_t step = now_ms - s_prev_ms;
        if (step <= PS_STEP_MAX) s_heard_ms += step;
        if (s_heard_ms >= PS_MIN_LISTEN_MS) {
            Stat *st = upsert(s_cur);
            if (st) {
                st->plays++;
                if (wall >= PS_VALID_WALL && wall > st->last) st->last = wall;
                s_dirty = 1;
                s_counted = 1;
            }
        }
    }
    if (changed || restarted) {
        snprintf(s_cur, sizeof s_cur, "%s", key);
        s_heard_ms = 0;
        s_counted = 0;
    }
    if (changed || restarted || (s_was_playing && !playing)) ps_flush(0, now_ms);

    s_was_playing = playing;
    s_prev_ms = now_ms;
    s_prev_elapsed = elapsed;
}

int ps_get(const char *key, uint32_t *plays, long long *last) {
    int i = find(key);
    if (i < 0) return 0;
    if (plays) *plays = s_st[i].plays;
    if (last) *last = s_st[i].last;
    return 1;
}

typedef struct { int song; uint32_t plays; long long when; } Row;

static int by_plays(const void *a, const void *b) {
    const Row *x = a, *y = b;
    if (x->plays != y->plays) return x->plays > y->plays ? -1 : 1;
    if (x->when != y->when) return x->when > y->when ? -1 : 1;
    return x->song - y->song;
}

static int by_oldest(const void *a, const void *b) {
    const Row *x = a, *y = b;
    if (x->when != y->when) return x->when < y->when ? -1 : 1;
    return x->song - y->song;
}

static int by_newest(const void *a, const void *b) {
    const Row *x = a, *y = b;
    if (x->when != y->when) return x->when > y->when ? -1 : 1;
    return x->song - y->song;
}

int ps_build_list(PsList kind, const Song *songs, int nsongs, long long wall, int *out, int max) {
    if (!songs || nsongs <= 0 || !out || max <= 0) return 0;
    Row *rows = malloc((size_t)nsongs * sizeof *rows);
    if (!rows) return 0;
    int n = 0;
    for (int i = 0; i < nsongs; i++) {
        Row r = { i, 0, 0 };
        if (kind == PS_LIST_NEW) {
            r.when = songs[i].added;
        } else {
            char key[PS_KEY_MAX];
            song_stable_key(&songs[i], key, sizeof key);
            if (!ps_get(key, &r.plays, &r.when)) continue;
            if (wall < PS_VALID_WALL) {
                if (kind == PS_LIST_FORGOTTEN) continue;
            } else {
                int recent = wall - r.when <= PS_RECENT_SECS;
                if (recent != (kind == PS_LIST_RECENT)) continue;
            }
        }
        rows[n++] = r;
    }
    qsort(rows, (size_t)n, sizeof *rows,
          kind == PS_LIST_RECENT ? by_plays : kind == PS_LIST_FORGOTTEN ? by_oldest : by_newest);
    if (n > max) n = max;
    for (int i = 0; i < n; i++) out[i] = rows[i].song;
    free(rows);
    return n;
}
