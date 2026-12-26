#ifndef SONATA_CUE_PARSER_H
#define SONATA_CUE_PARSER_H

#include "library.h"
#include <stddef.h>
#include <stdint.h>

#define CUE_MAX_TRACKS     99
#define CUE_MAX_FILE_BYTES (256 * 1024)
#define CUE_NO_TIME        0xFFFFFFFFu

typedef struct {
    uint16_t track_no;         /* 1..99 */
    uint32_t start_ms;         /* INDEX 01 in ms */
    uint32_t end_ms;           /* next track INDEX 00/01 in same FILE; 0 = until EOF */
    uint32_t pregap_ms;        /* INDEX 00 in ms if present, else CUE_NO_TIME */
    char     file[256];        /* normalized basename from FILE directive */
    char     title[128];
    char     artist[128];
    char     album[128];
    char     albumartist[128];
} CueTrack;

typedef struct {
    char     title[128];
    char     performer[128];
    char     date[32];
    char     genre[64];
    CueTrack tracks[CUE_MAX_TRACKS];
    int      ntracks;
} CueSheet;

/* Parse "MM:SS:FF" (75 CD frames/sec) into milliseconds. Returns 0 on success, -1 on error. */
int    cue_parse_time_ms(const char *ts, uint32_t *out_ms);

/* Convert raw CUE bytes (UTF-8, UTF-16 LE/BE with BOM, GBK/CP936, or Shift-JIS/CP932)
 * into a newly allocated NUL-terminated UTF-8 buffer (caller must free *out_buf).
 * Returns 0 on success, -1 on error. */
int    cue_decode_to_utf8(const char *src, size_t len, char **out_buf, size_t *out_len);

/* Parse a CUE sheet text buffer. Returns number of valid audio tracks (>= 0), or -1 on error. */
int    cue_parse_buffer(const char *buf, size_t len, CueSheet *out);

/* Read and parse a .cue file (rejects files > CUE_MAX_FILE_BYTES). Returns ntracks or -1. */
int    cue_parse_file(const char *cue_path, CueSheet *out);

/* Resolve a FILE entry relative to cue_path's directory:
 * 1) exact match, 2) case-insensitive match in directory, 3) same stem with common audio extension.
 * Returns 0 on success, -1 if no regular audio file is found. */
int    cue_resolve_audio_path(const char *cue_path, const char *cue_file_field,
                              char *out_path, size_t out_sz);

/* Logical duration of a song in seconds (accounts for CUE start/end bounds). */
double cue_track_duration(const Song *s, double file_dur_s);

/* Returns 1 when cur -> next can continue decoding the same physical file without reopening. */
int    cue_can_gapless_continue(const Song *cur, const Song *next,
                                int repeat_mode, int stop_after_active);

#endif /* SONATA_CUE_PARSER_H */
