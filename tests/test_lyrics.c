#define _GNU_SOURCE
#include "lyrics.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void write_bin(const char *path, const void *data, size_t n) {
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    assert(fwrite(data, 1, n, f) == n);
    fclose(f);
}

static volatile int g_wake_count = 0;
static void on_wake(void) { __atomic_fetch_add(&g_wake_count, 1, __ATOMIC_RELAXED); }

static void test_decodings(void) {
    char *out = NULL;
    size_t len = 0;

    /* UTF-8 with BOM */
    const unsigned char utf8_bom[] = { 0xEF, 0xBB, 0xBF, 'H', 'i', ' ', 0xE6, 0xAD, 0x8C }; /* "Hi 歌" */
    assert(lyrics_decode_to_utf8((const char *)utf8_bom, sizeof(utf8_bom), &out, &len) == 0);
    assert(strcmp(out, "Hi \xE6\xAD\x8C") == 0 && len == 6);
    free(out);

    /* UTF-16 LE BOM: "AB" + U+6B4C (歌) */
    const unsigned char u16le[] = { 0xFF, 0xFE, 'A', 0x00, 'B', 0x00, 0x4C, 0x6B };
    assert(lyrics_decode_to_utf8((const char *)u16le, sizeof(u16le), &out, &len) == 0);
    assert(strcmp(out, "AB\xE6\xAD\x8C") == 0);
    free(out);

    /* UTF-16 BE BOM: "歌" */
    const unsigned char u16be[] = { 0xFE, 0xFF, 0x6B, 0x4C };
    assert(lyrics_decode_to_utf8((const char *)u16be, sizeof(u16be), &out, &len) == 0);
    assert(strcmp(out, "\xE6\xAD\x8C") == 0);
    free(out);

    /* GBK: "[00:01.00]你好世界" */
    const unsigned char gbk[] = {
        '[', '0', '0', ':', '0', '1', '.', '0', '0', ']',
        0xC4, 0xE3, 0xBA, 0xC3, 0xCA, 0xC0, 0xBD, 0xE7
    };
    assert(lyrics_decode_to_utf8((const char *)gbk, sizeof(gbk), &out, &len) == 0);
    assert(strcmp(out, "[00:01.00]\xE4\xBD\xA0\xE5\xA5\xBD\xE4\xB8\x96\xE7\x95\x8C") == 0);
    free(out);

    /* Shift-JIS: "[00:02.00]君の名は" (hiragana triggers SJIS preference) */
    const unsigned char sjis[] = {
        '[', '0', '0', ':', '0', '2', '.', '0', '0', ']',
        0x8C, 0x4E, 0x82, 0xCC, 0x96, 0xBC, 0x82, 0xCD
    };
    assert(lyrics_decode_to_utf8((const char *)sjis, sizeof(sjis), &out, &len) == 0);
    assert(strcmp(out, "[00:02.00]\xE5\x90\x9B\xE3\x81\xAE\xE5\x90\x8D\xE3\x81\xAF") == 0);
    free(out);

    /* Big5: "[00:03.00]繁體歌詞測試" */
    const unsigned char big5[] = {
        '[', '0', '0', ':', '0', '3', '.', '0', '0', ']',
        0xC1, 0x63, 0xC5, 0xE9, 0xBA, 0x71, 0xB5, 0xFC, 0xB4, 0xFA, 0xB8, 0xD5
    };
    assert(lyrics_decode_to_utf8((const char *)big5, sizeof(big5), &out, &len) == 0);
    assert(strcmp(out, "[00:03.00]\xE7\xB9\x81\xE9\xAB\x94\xE6\xAD\x8C\xE8\xA9\x9E\xE6\xB8\xAC\xE8\xA9\xA6") == 0);
    free(out);
}

static void test_lrc_and_async(void) {
    char dir[] = "/tmp/test_lrc_XXXXXX";
    assert(mkdtemp(dir) != NULL);

    char audio1[256], lrc1[256], audio2[256], lrc2[256];
    snprintf(audio1, sizeof(audio1), "%s/song1.flac", dir);
    snprintf(lrc1, sizeof(lrc1), "%s/song1.lrc", dir);
    snprintf(audio2, sizeof(audio2), "%s/song2.flac", dir);
    snprintf(lrc2, sizeof(lrc2), "%s/song2.lrc", dir);

    const char *bilingual =
        "[offset:+500]\n"
        "[00:02.00]Hello\n"
        "[00:02.00]\xE4\xBD\xA0\xE5\xA5\xBD\n"
        "[00:05.00]World\n";
    write_bin(lrc1, bilingual, strlen(bilingual));

    /* Big5 bilingual file for song2 */
    const unsigned char b5_lrc[] =
        "[00:01.00]\xC1\x63\xC5\xE9\n"
        "[00:04.00]\xBA\x71\xB5\xFC\n";
    write_bin(lrc2, b5_lrc, sizeof(b5_lrc) - 1);

    /* Sync load check + offset + bilingual merge */
    Lyrics l;
    memset(&l, 0, sizeof(l));
    assert(lyrics_load_for_song(audio1, &l) == 0);
    assert(l.synced == 1 && l.count == 2);
    assert(l.lines[0].time_sec > 1.49 && l.lines[0].time_sec < 1.51);
    assert(strcmp(l.lines[0].text, "Hello") == 0);
    assert(l.lines[0].trans && strcmp(l.lines[0].trans, "\xE4\xBD\xA0\xE5\xA5\xBD") == 0);
    assert(lyrics_find_index(&l, 2.0) == 0);
    assert(lyrics_find_index(&l, 4.6) == 1);
    lyrics_free(&l);

    /* Async load: request song1 then immediately supersede with song2 */
    Song s1, s2;
    memset(&s1, 0, sizeof(s1));
    memset(&s2, 0, sizeof(s2));
    snprintf(s1.path, sizeof(s1.path), "%s", audio1);
    snprintf(s2.path, sizeof(s2.path), "%s", audio2);

    g_wake_count = 0;
    lyrics_async_start(on_wake);
    lyrics_async_request(0, &s1);
    lyrics_async_request(1, &s2);

    int got = 0;
    for (int i = 0; i < 200 && !got; i++) {
        got = lyrics_async_poll(1, &l);
        if (!got) usleep(5000);
    }
    assert(got == 1);
    assert(l.count == 2 && strcmp(l.lines[0].text, "\xE7\xB9\x81\xE9\xAB\x94") == 0);
    assert(strcmp(l.lines[1].text, "\xE6\xAD\x8C\xE8\xA9\x9E") == 0);
    assert(g_wake_count >= 1);

    /* Cancel clears any pending request/result */
    lyrics_async_request(0, &s1);
    lyrics_async_cancel();
    usleep(20000);
    Lyrics l2;
    memset(&l2, 0, sizeof(l2));
    assert(lyrics_async_poll(0, &l2) == 0);

    lyrics_async_stop();
    lyrics_free(&l);
    lyrics_free(&l2);
    unlink(lrc1); unlink(lrc2); rmdir(dir);
}

int main(void) {
    test_decodings();
    test_lrc_and_async();
    puts("[PASS] test_lyrics");
    return 0;
}
