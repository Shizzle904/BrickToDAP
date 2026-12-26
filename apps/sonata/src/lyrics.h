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
int  lyrics_load_for_song(const char *audio_path, Lyrics *out);
int  lyrics_load_for_entry(const Song *song, Lyrics *out);
int  lyrics_find_index(const Lyrics *l, double t_sec);

#endif /* SONATA_LYRICS_H */
