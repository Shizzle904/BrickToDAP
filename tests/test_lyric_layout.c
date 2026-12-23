/* Lyric line breaking with a fake measure: ASCII 10px, other characters 20px. */
#include "lyric_layout.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int measure(void *ctx, const char *s) {
    int w = 0;
    (void)ctx;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x80) w += 10;
        else if ((c & 0xC0) != 0x80) w += 20;
    }
    return w;
}

static void split(const char *s, int w, const char *want_line, const char *want_rest) {
    char line[256];
    const char *rest;
    lyric_split(s, w, measure, NULL, line, sizeof(line), &rest);
    assert(strcmp(line, want_line) == 0);
    assert(strcmp(rest, want_rest) == 0);
}

int main(void) {
    split("", 100, "", "");
    split("short", 100, "short", "");
    split("one two three", 100, "one two", "three");       /* breaks on the space */
    split("abcdefghijkl", 100, "abcdefghij", "kl");        /* no space: inside the word */
    split("夜空中最亮的星", 100, "夜空中最亮", "的星");      /* fills the line, whole characters only */
    split("夜空", 10, "夜", "空");                          /* narrower than one character */

    /* longer than the line buffer: still cut between characters */
    char big[1201], line[256];
    const char *rest;
    for (int i = 0; i < 400; i++) memcpy(big + i * 3, "星", 3);
    big[1200] = 0;
    lyric_split(big, 100000, measure, NULL, line, sizeof(line), &rest);
    assert(strlen(line) % 3 == 0 && strlen(line) == 255);
    assert(rest == big + 255);

    assert(lyric_line_count("short", 100, 2, measure, NULL) == 1);
    assert(lyric_line_count("one two three", 100, 2, measure, NULL) == 2);
    assert(lyric_line_count("one two three four five six", 100, 2, measure, NULL) == 2);
    assert(lyric_line_count("one two three", 100, 1, measure, NULL) == 1);
    assert(lyric_line_count("", 100, 2, measure, NULL) == 1);
    assert(lyric_line_count(NULL, 100, 2, measure, NULL) == 1);

    printf("[PASS] test_lyric_layout\n");
    return 0;
}
