/*
 * Local play counts behind the smart playlists. One line per song in a TSV file:
 *   <stable key> TAB <plays> TAB <last play, epoch seconds>
 * A play counts once the song has been heard for PS_MIN_LISTEN_MS. The file is only
 * written on song change, pause and exit, to keep wear on the SD card low.
 * Main thread only.
 */
#pragma once
#include <stdint.h>
#include "library.h"

#define PS_MIN_LISTEN_MS  30000u
#define PS_SAVE_GAP_MS    60000u
#define PS_RECENT_SECS    (30LL * 24 * 3600)

typedef enum {
    PS_LIST_RECENT = 0,   /* played in the last 30 days, most plays first */
    PS_LIST_FORGOTTEN,    /* played before, but not in the last 30 days; longest ago first */
    PS_LIST_NEW,          /* newest in the library first */
} PsList;

void ps_load(const char *file);
void ps_free(void);

/* Call once per main loop pass. key is NULL when nothing is loaded. */
void ps_tick(const char *key, int playing, double elapsed, uint32_t now_ms, long long wall);

/* Writes pending counts. Without force, at most once per PS_SAVE_GAP_MS. */
void ps_flush(int force, uint32_t now_ms);

/* Returns 1 and fills plays/last if the song has been played. */
int  ps_get(const char *key, uint32_t *plays, long long *last);

/* Writes up to max song indices into out and returns how many. */
int  ps_build_list(PsList kind, const Song *songs, int nsongs, long long wall, int *out, int max);
