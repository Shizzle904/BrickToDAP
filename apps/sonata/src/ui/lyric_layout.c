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

int lyric_overflows(const char *s, int maxw, int max_lines, LyricMeasure measure, void *ctx) {
    char line[256];
    if (!s || !s[0] || max_lines <= 0) return 0;
    for (int ln = 0; ln < max_lines; ln++) {
        if (!*s) return 0;
        if (ln < max_lines - 1) {
            const char *rest = s;
            lyric_split(s, maxw, measure, ctx, line, sizeof(line), &rest);
            s = rest;
        } else {
            return measure(ctx, s) > maxw ? 1 : 0;
        }
    }
    return 0;
}

void lyric_compact_plan(const char *cur, const char *sub, int is_trans,
                        int maxw, int max_h, int fh_cur, int fh_sub, int gap, int max_cur_lines,
                        LyricMeasure measure, void *ctx,
                        int *out_cur_lines, int *out_sub_lines,
                        int *out_cur_marquee, int *out_sub_marquee) {
    if (fh_cur <= 0) fh_cur = 1;
    if (fh_sub <= 0) fh_sub = 1;
    if (max_cur_lines < 1) max_cur_lines = 1;
    int has_sub = (sub && sub[0] != '\0');
    int cur_lines = max_h / fh_cur;
    if (cur_lines > max_cur_lines) cur_lines = max_cur_lines;
    if (cur_lines < 1) cur_lines = 1;

    int cur_need = (cur && cur[0]) ? lyric_line_count(cur, maxw, cur_lines, measure, ctx) : 1;
    if (cur_need < cur_lines) cur_lines = cur_need;
    if (cur_lines < 1) cur_lines = 1;

    if (has_sub && is_trans) {
        while (cur_lines > 1 && cur_lines * fh_cur + gap + fh_sub > max_h) {
            cur_lines--;
        }
    }

    int left = max_h - cur_lines * fh_cur - gap;
    int sub_lines = 0;
    if (has_sub && left >= fh_sub) {
        sub_lines = (left >= 2 * fh_sub) ? 2 : 1;
        int sub_need = lyric_line_count(sub, maxw, sub_lines, measure, ctx);
        if (sub_need < sub_lines) sub_lines = sub_need;
    }

    if (out_cur_lines)   *out_cur_lines = cur_lines;
    if (out_sub_lines)   *out_sub_lines = sub_lines;
    if (out_cur_marquee) *out_cur_marquee = (cur && cur[0]) ? lyric_overflows(cur, maxw, cur_lines, measure, ctx) : 0;
    if (out_sub_marquee) *out_sub_marquee = (sub_lines > 0 && is_trans) ? lyric_overflows(sub, maxw, sub_lines, measure, ctx) : 0;
}
