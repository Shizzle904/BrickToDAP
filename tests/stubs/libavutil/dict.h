#pragma once
#include "libavformat/avformat.h"
static inline AVDictionaryEntry *av_dict_get(AVDictionary *d, const char *k, void *p, int f) { (void)d; (void)k; (void)p; (void)f; return NULL; }
