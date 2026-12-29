#ifndef SONATA_LYRICS_H
#define SONATA_LYRICS_H

#include "library.h"

typedef struct {
    double time_sec;
    char  *text;
    char  *trans;
} LyricLine;

typedef struct {
    LyricLine *lines;
    int        count;
    int        synced;       /* 1 = timestamped LRC, 0 = plain unsynced lyrics */
    char       source[24];   /* "LRC" or "TAG" */
} Lyrics;

void lyrics_free(Lyrics *l);
/* Decode raw lyrics bytes (UTF-8, UTF-8 BOM, UTF-16 LE/BE BOM, Shift-JIS, GBK, or Big5)
 * into a heap-allocated NUL-terminated UTF-8 string. Caller frees *out_buf. Returns 0 on success. */
int  lyrics_decode_to_utf8(const char *src, size_t len, char **out_buf, size_t *out_len);
int  lyrics_load_for_song(const char *audio_path, Lyrics *out);
int  lyrics_load_for_entry(const Song *song, Lyrics *out);
int  lyrics_find_index(const Lyrics *l, double t_sec);

/* Non-blocking background lyrics loader (single worker thread).
 * wake_fn is called from the worker thread when a request completes (may be NULL). */
void lyrics_async_start(void (*wake_fn)(void));
void lyrics_async_stop(void);
void lyrics_async_request(int song_idx, const Song *song);
void lyrics_async_cancel(void);
/* Moves completed lyrics matching latest generation & expected_song into *dst. Returns 1 if updated. */
int  lyrics_async_poll(int expected_song, Lyrics *dst);

#endif /* SONATA_LYRICS_H */
