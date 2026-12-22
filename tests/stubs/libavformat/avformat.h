/* Just enough of libavformat to build library_scan.c for host tests: no file ever has tags. */
#pragma once
#include <stddef.h>
typedef struct AVDictionary AVDictionary;
typedef struct { char *key, *value; } AVDictionaryEntry;
typedef struct { AVDictionary *metadata; } AVStream;
typedef struct { AVDictionary *metadata; unsigned nb_streams; AVStream **streams; } AVFormatContext;
static inline int avformat_open_input(AVFormatContext **c, const char *p, void *f, void *o) { (void)c; (void)p; (void)f; (void)o; return -1; }
static inline void avformat_close_input(AVFormatContext **c) { (void)c; }
