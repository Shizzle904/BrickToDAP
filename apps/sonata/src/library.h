#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

#define SONG_FLAG_CUE (1u << 0)

typedef struct {
    char      path[512];
    char      title[128];
    char      artist[128];
    char      album[128];
    char      albumartist[128];
    long long added;         /* when the file first showed up in the library (epoch seconds) */
    uint32_t  cue_start_ms;  /* CUE track start offset (ms); 0 for regular files */
    uint32_t  cue_end_ms;    /* CUE track end offset (ms); 0 = until physical EOF */
    uint16_t  cue_track;     /* 1..99 for CUE virtual tracks; 0 for regular files */
    uint16_t  flags;         /* SONG_FLAG_CUE, etc. */
} Song;

static inline int song_is_cue(const Song *s) {
    return s && ((s->flags & SONG_FLAG_CUE) != 0u || s->cue_track > 0u);
}

/* Stable key persisted in playlists.cfg and resume.cfg:
 * regular track -> "<path>", CUE virtual track -> "<path>#T03". */
static inline void song_stable_key(const Song *s, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!s) {
        out[0] = '\0';
        return;
    }
    if (song_is_cue(s) && s->cue_track > 0u) {
        snprintf(out, cap, "%s#T%02u", s->path, (unsigned)s->cue_track);
    } else {
        snprintf(out, cap, "%s", s->path);
    }
}

extern Song *g_songs;   /* sorted by natural path order */
extern int   g_nsongs;

typedef void (*ScanCB)(int count);

void lib_init(void);
/* Recursively scans root. Uses/updates a tab-separated metadata cache. */
int  lib_scan(const char *root, const char *cache_file, ScanCB cb);
/* Loads cached index into g_songs/g_nsongs without touching audio files on disk. */
int  lib_load_cached(const char *root, const char *cache_file);
/* Thread-safe background scan: builds a new song array without modifying g_songs/g_nsongs.
 * Returns song count (>= 0) on success, -1 on error or if *abort_flag becomes non-zero. */
int  lib_scan_build(const char *root, const char *cache_file, ScanCB cb,
                    volatile int *abort_flag, Song **out_songs, int *out_nsongs);
/* Number of .cue sheets served from cache during the most recent lib_scan/lib_scan_build. */
int  lib_scan_last_cue_cache_hits(void);

typedef struct { uint8_t *px; int size; } Img;
/* Extracts the song's own embedded art, center-cropped to size x size RGBA.
   Returns 0 on success. Caller frees out->px. Thread-safe. */
int  art_extract(const char *path, int size, Img *out);
void artwork_cache_clear(void);

/* ---- tag editing ---- */
typedef struct { char title[256], artist[256], album[256], albumartist[256], track[16], date[32], genre[128]; } Tags;
int tags_read(const char *path, Tags *t);                                    /* 0 on success */
/* Rewrites the file with new tags (audio is copied, not re-encoded). Returns 0 on success, else fills err. */
int tags_write(const char *path, const Tags *t, char *err, size_t errn);
/* U5: Updates the tab-separated library metadata cache after tag edit (atomic write). */
int lib_cache_update_song(const char *cache_file, int song_idx);
