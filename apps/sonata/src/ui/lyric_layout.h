/* Line breaking for lyrics. No SDL: the caller supplies the width measure, so it runs on the host. */
#ifndef SONATA_LYRIC_LAYOUT_H
#define SONATA_LYRIC_LAYOUT_H

#include <stddef.h>

/* Pixel width of a UTF-8 string */
typedef int (*LyricMeasure)(void *ctx, const char *s);

/* Copy into line the longest prefix of s that fits maxw (breaking on a space when one is close
 * enough, never inside a UTF-8 character, at least one character). *rest is what is left. */
void lyric_split(const char *s, int maxw, LyricMeasure measure, void *ctx,
                 char *line, size_t n, const char **rest);

/* Lines s takes at width maxw, between 1 and max_lines (the last one gets truncated on screen) */
int lyric_line_count(const char *s, int maxw, int max_lines, LyricMeasure measure, void *ctx);

#endif
