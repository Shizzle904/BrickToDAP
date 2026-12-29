#pragma once
#include "libavformat/avformat.h"
#ifndef AV_DICT_IGNORE_SUFFIX
#define AV_DICT_IGNORE_SUFFIX 2
#endif
static inline AVDictionaryEntry *av_dict_get(AVDictionary *d, const char *k, void *p, int f) { (void)d; (void)k; (void)p; (void)f; return NULL; }
