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

/* Returns 1 if s overflows max_lines at width maxw (would be truncated without scrolling). */
int lyric_overflows(const char *s, int maxw, int max_lines, LyricMeasure measure, void *ctx);

/* Computes line budget and marquee needs for a compact two-part lyric slot (current + trans/next).
 * Guarantees at least 1 row for a translation when max_h fits both single lines. */
void lyric_compact_plan(const char *cur, const char *sub, int is_trans,
                        int maxw, int max_h, int fh_cur, int fh_sub, int gap, int max_cur_lines,
                        LyricMeasure measure, void *ctx,
                        int *out_cur_lines, int *out_sub_lines,
                        int *out_cur_marquee, int *out_sub_marquee);

#endif
