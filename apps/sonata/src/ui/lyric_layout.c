#include "lyric_layout.h"

#include <string.h>

static int is_cont(char c) { return ((unsigned char)c & 0xC0) == 0x80; }

static size_t char_floor(const char *s, size_t i) {
    while (i > 0 && is_cont(s[i])) i--;
    return i;
}

static size_t char_next(const char *s, size_t i) {
    i++;
    while (is_cont(s[i])) i++;
    return i;
}

void lyric_split(const char *s, int maxw, LyricMeasure measure, void *ctx,
                 char *line, size_t n, const char **rest) {
    size_t len = strlen(s);
    if (len == 0 || (len < n && measure(ctx, s) <= maxw)) {
        size_t keep = len < n ? len : n - 1;
        memcpy(line, s, keep);
        line[keep] = 0;
        *rest = s + len;
        return;
    }
    size_t lo = 0, hi = len < n ? len : char_floor(s, n - 1);
    while (lo < hi) {
        size_t mid = char_floor(s, (lo + hi + 1) / 2);
        if (mid <= lo) mid = char_next(s, lo);
        if (mid > hi) break;
        memcpy(line, s, mid);
        line[mid] = 0;
        if (measure(ctx, line) <= maxw) lo = mid;
        else hi = char_floor(s, mid - 1);
    }
    size_t cut = lo;
    for (size_t k = lo; k > lo / 2 && k > 0; k--)
        if (s[k] == ' ') { cut = k; break; }
    if (cut == 0) cut = char_next(s, 0);
    if (cut >= n) cut = char_floor(s, n - 1);
    memcpy(line, s, cut);
    line[cut] = 0;
    const char *r = s + cut;
    while (*r == ' ') r++;
    *rest = r;
}

int lyric_line_count(const char *s, int maxw, int max_lines, LyricMeasure measure, void *ctx) {
    char line[256];
    int n = 1;
    if (!s) return n;
    while (n < max_lines && *s) {
        const char *rest;
        lyric_split(s, maxw, measure, ctx, line, sizeof(line), &rest);
        if (!*rest) break;
        s = rest;
        n++;
    }
    return n;
}
