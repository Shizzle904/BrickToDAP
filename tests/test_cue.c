/* Host-side unit tests for Sonata CUE sheet parsing, image deduplication, cache & gapless rules. */
#define _GNU_SOURCE
#include "browse.h"
#include "cue_parser.h"
#include "i18n.h"
#include "library.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

UiLang g_ui_lang = LANG_EN;
void artwork_cache_clear(void) {}

static void write_text(const char *path, const char *s) {
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    size_t n = strlen(s);
    assert(fwrite(s, 1, n, f) == n);
    assert(fclose(f) == 0);
}

static void test_time_ms(void) {
    uint32_t ms = 0;
    assert(cue_parse_time_ms("00:00:00", &ms) == 0 && ms == 0u);
    assert(cue_parse_time_ms("03:45:37", &ms) == 0 && ms >= 225493u && ms <= 225494u);
    assert(cue_parse_time_ms("72:10:74", &ms) == 0 && ms == 4330987u);
    assert(cue_parse_time_ms("01:60:00", &ms) != 0);
    assert(cue_parse_time_ms("01:10:75", &ms) != 0);
    assert(cue_parse_time_ms("-1:00:00", &ms) != 0);
    assert(cue_parse_time_ms("01:02", &ms) != 0);
}

static void test_parse_buffer(void) {
    static const char cue_sample[] =
        "\xEF\xBB\xBF"
        "REM GENRE Synthwave\r\n"
        "REM DATE 2026\r\n"
        "PERFORMER \"Demo Artist\"\r\n"
        "TITLE \"Demo Disc\"\r\n"
        "FILE \"D:\\Music\\DiscOne.wav\" WAVE\r\n"
        "  TRACK 01 AUDIO\r\n"
        "    TITLE \"Opening\"\r\n"
        "    INDEX 01 00:00:00\r\n"
        "  TRACK 02 AUDIO\r\n"
        "    TITLE \"Night Drive\"\r\n"
        "    PERFORMER \"Guest Duo\"\r\n"
        "    INDEX 00 03:00:00\r\n"
        "    INDEX 01 03:02:00\r\n"
        "  TRACK 03 MODE1/2352\r\n"
        "    TITLE \"Bonus Data\"\r\n"
        "    INDEX 01 06:00:00\r\n"
        "FILE \"DiscTwo.flac\" WAVE\r\n"
        "  TRACK 04 AUDIO\r\n"
        "    INDEX 01 00:00:00\r\n";

    CueSheet sh;
    int n = cue_parse_buffer(cue_sample, strlen(cue_sample), &sh);
    assert(n == 3);
    assert(strcmp(sh.title, "Demo Disc") == 0);
    assert(strcmp(sh.performer, "Demo Artist") == 0);
    assert(strcmp(sh.genre, "Synthwave") == 0);
    assert(strcmp(sh.date, "2026") == 0);

    /* Track 01 ends at Track 02 INDEX 00 (03:00:00) */
    assert(sh.tracks[0].track_no == 1);
    assert(strcmp(sh.tracks[0].file, "DiscOne.wav") == 0);
    assert(strcmp(sh.tracks[0].title, "Opening") == 0);
    assert(strcmp(sh.tracks[0].artist, "Demo Artist") == 0);
    assert(sh.tracks[0].start_ms == 0u && sh.tracks[0].end_ms == 180000u);

    /* Track 02 has custom performer and is last track in DiscOne.wav -> end_ms == 0 */
    assert(sh.tracks[1].track_no == 2);
    assert(strcmp(sh.tracks[1].artist, "Guest Duo") == 0);
    assert(sh.tracks[1].pregap_ms == 180000u && sh.tracks[1].start_ms == 182000u);
    assert(sh.tracks[1].end_ms == 0u);

    /* Track 04 (after skipping MODE1/2352) defaults title to "Track 04" */
    assert(sh.tracks[2].track_no == 4);
    assert(strcmp(sh.tracks[2].file, "DiscTwo.flac") == 0);
    assert(strcmp(sh.tracks[2].title, "Track 04") == 0);
    assert(sh.tracks[2].start_ms == 0u && sh.tracks[2].end_ms == 0u);

    /* Empty & oversized buffers rejected */
    assert(cue_parse_buffer("", 0, &sh) < 0);
    assert(cue_parse_buffer("TITLE \"X\"\n", CUE_MAX_FILE_BYTES + 1u, &sh) < 0);
}

static void test_resolve_and_gapless(void) {
    char dir[] = "/tmp/test_cue_res_XXXXXX";
    assert(mkdtemp(dir) != NULL);

    char flac[160], cue[160], out[512];
    snprintf(flac, sizeof(flac), "%s/AlbumImage.flac", dir);
    snprintf(cue, sizeof(cue), "%s/AlbumImage.cue", dir);
    write_text(flac, "fakeflac");
    write_text(cue, "TITLE \"A\"\n");

    /* Exact match */
    assert(cue_resolve_audio_path(cue, "AlbumImage.flac", out, sizeof(out)) == 0);
    assert(strcmp(out, flac) == 0);
    /* Extension fallback (.wav -> .flac) */
    assert(cue_resolve_audio_path(cue, "AlbumImage.wav", out, sizeof(out)) == 0);
    assert(strcmp(out, flac) == 0);
    /* Traversal rejected (falls back to cue stem) */
    assert(cue_resolve_audio_path(cue, "../../etc/passwd", out, sizeof(out)) == 0);
    assert(strcmp(out, flac) == 0);

    /* Duration & gapless helpers */
    Song a, b;
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    snprintf(a.path, sizeof(a.path), "%s", flac);
    snprintf(b.path, sizeof(b.path), "%s", flac);
    a.flags = b.flags = SONG_FLAG_CUE;
    a.cue_track = 1; a.cue_start_ms = 0;      a.cue_end_ms = 120000;
    b.cue_track = 2; b.cue_start_ms = 120000; b.cue_end_ms = 0;

    assert(fabs(cue_track_duration(&a, 300.0) - 120.0) < 0.001);
    assert(fabs(cue_track_duration(&b, 300.0) - 180.0) < 0.001);
    assert(cue_can_gapless_continue(&a, &b, 0, 0) == 1);
    assert(cue_can_gapless_continue(&a, &b, 2, 0) == 0); /* repeat-one blocks gapless advance */
    assert(cue_can_gapless_continue(&a, &b, 0, 1) == 0); /* sleep stop blocks advance */
    b.cue_start_ms = 122000;                             /* 2s pregap -> seek/reopen instead */
    assert(cue_can_gapless_continue(&a, &b, 0, 0) == 0);
    b.cue_start_ms = 120000;
    snprintf(b.path, sizeof(b.path), "%s/Other.flac", dir);
    assert(cue_can_gapless_continue(&a, &b, 0, 0) == 0);

    /* Stable key formatting */
    char key[560];
    song_stable_key(&a, key, sizeof(key));
    assert(strstr(key, "#T01") != NULL);
    a.flags = 0; a.cue_track = 0;
    song_stable_key(&a, key, sizeof(key));
    assert(strcmp(key, flac) == 0);

    unlink(flac); unlink(cue); rmdir(dir);
}

static void test_encodings(void) {
    /* GBK (CP936): PERFORMER "星海乐团", TITLE "夜航辑", FILE "星海.wav", TRACK 01 TITLE "晨光序曲" */
    static const unsigned char gbk_raw[] = {
        0x50, 0x45, 0x52, 0x46, 0x4F, 0x52, 0x4D, 0x45, 0x52, 0x20, 0x22,
        0xD0, 0xC7, 0xBA, 0xA3, 0xC0, 0xD6, 0xCD, 0xC5, 0x22, 0x0D, 0x0A,
        0x54, 0x49, 0x54, 0x4C, 0x45, 0x20, 0x22, 0xD2, 0xB9, 0xBA, 0xBD,
        0xBC, 0xAD, 0x22, 0x0D, 0x0A,
        0x46, 0x49, 0x4C, 0x45, 0x20, 0x22, 0xD0, 0xC7, 0xBA, 0xA3, 0x2E,
        0x77, 0x61, 0x76, 0x22, 0x20, 0x57, 0x41, 0x56, 0x45, 0x0D, 0x0A,
        0x20, 0x20, 0x54, 0x52, 0x41, 0x43, 0x4B, 0x20, 0x30, 0x31, 0x20,
        0x41, 0x55, 0x44, 0x49, 0x4F, 0x0D, 0x0A,
        0x20, 0x20, 0x20, 0x20, 0x54, 0x49, 0x54, 0x4C, 0x45, 0x20, 0x22,
        0xB3, 0xBF, 0xB9, 0xE2, 0xD0, 0xF2, 0xC7, 0xFA, 0x22, 0x0D, 0x0A,
        0x20, 0x20, 0x20, 0x20, 0x49, 0x4E, 0x44, 0x45, 0x58, 0x20, 0x30,
        0x31, 0x20, 0x30, 0x30, 0x3A, 0x30, 0x30, 0x3A, 0x30, 0x30, 0x0D, 0x0A
    };
    CueSheet sh;
    assert(cue_parse_buffer((const char *)gbk_raw, sizeof(gbk_raw), &sh) == 1);
    assert(strcmp(sh.performer, "星海乐团") == 0);
    assert(strcmp(sh.title, "夜航辑") == 0);
    assert(strcmp(sh.tracks[0].file, "星海.wav") == 0);
    assert(strcmp(sh.tracks[0].title, "晨光序曲") == 0);

    /* Shift-JIS (CP932): PERFORMER "さくら楽団", TITLE "春の旅", FILE "春の旅.wav", TRACK 01 TITLE "はじめの歌" */
    static const unsigned char sjis_raw[] = {
        0x50, 0x45, 0x52, 0x46, 0x4F, 0x52, 0x4D, 0x45, 0x52, 0x20, 0x22,
        0x82, 0xB3, 0x82, 0xAD, 0x82, 0xE7, 0x8A, 0x79, 0x92, 0x63, 0x22, 0x0D, 0x0A,
        0x54, 0x49, 0x54, 0x4C, 0x45, 0x20, 0x22, 0x8F, 0x74, 0x82, 0xCC,
        0x97, 0xB7, 0x22, 0x0D, 0x0A,
        0x46, 0x49, 0x4C, 0x45, 0x20, 0x22, 0x8F, 0x74, 0x82, 0xCC, 0x97,
        0xB7, 0x2E, 0x77, 0x61, 0x76, 0x22, 0x20, 0x57, 0x41, 0x56, 0x45, 0x0D, 0x0A,
        0x20, 0x20, 0x54, 0x52, 0x41, 0x43, 0x4B, 0x20, 0x30, 0x31, 0x20,
        0x41, 0x55, 0x44, 0x49, 0x4F, 0x0D, 0x0A,
        0x20, 0x20, 0x20, 0x20, 0x54, 0x49, 0x54, 0x4C, 0x45, 0x20, 0x22,
        0x82, 0xCD, 0x82, 0xB6, 0x82, 0xDF, 0x82, 0xCC, 0x89, 0xCC, 0x22, 0x0D, 0x0A,
        0x20, 0x20, 0x20, 0x20, 0x49, 0x4E, 0x44, 0x45, 0x58, 0x20, 0x30,
        0x31, 0x20, 0x30, 0x30, 0x3A, 0x30, 0x30, 0x3A, 0x30, 0x30, 0x0D, 0x0A
    };
    assert(cue_parse_buffer((const char *)sjis_raw, sizeof(sjis_raw), &sh) == 1);
    assert(strcmp(sh.performer, "さくら楽団") == 0);
    assert(strcmp(sh.title, "春の旅") == 0);
    assert(strcmp(sh.tracks[0].file, "春の旅.wav") == 0);
    assert(strcmp(sh.tracks[0].title, "はじめの歌") == 0);

    /* UTF-16 LE BOM: PERFORMER "Demo", TITLE "音轨辑", FILE "Disc.wav", TRACK 01 TITLE "夜曲" */
    static const unsigned char u16le_raw[] = {
        0xFF, 0xFE, 0x50, 0x00, 0x45, 0x00, 0x52, 0x00, 0x46, 0x00, 0x4F, 0x00,
        0x52, 0x00, 0x4D, 0x00, 0x45, 0x00, 0x52, 0x00, 0x20, 0x00, 0x22, 0x00,
        0x44, 0x00, 0x65, 0x00, 0x6D, 0x00, 0x6F, 0x00, 0x22, 0x00, 0x0D, 0x00,
        0x0A, 0x00, 0x54, 0x00, 0x49, 0x00, 0x54, 0x00, 0x4C, 0x00, 0x45, 0x00,
        0x20, 0x00, 0x22, 0x00, 0xF3, 0x97, 0x68, 0x8F, 0x91, 0x8F, 0x22, 0x00,
        0x0D, 0x00, 0x0A, 0x00, 0x46, 0x00, 0x49, 0x00, 0x4C, 0x00, 0x45, 0x00,
        0x20, 0x00, 0x22, 0x00, 0x44, 0x00, 0x69, 0x00, 0x73, 0x00, 0x63, 0x00,
        0x2E, 0x00, 0x77, 0x00, 0x61, 0x00, 0x76, 0x00, 0x22, 0x00, 0x20, 0x00,
        0x57, 0x00, 0x41, 0x00, 0x56, 0x00, 0x45, 0x00, 0x0D, 0x00, 0x0A, 0x00,
        0x20, 0x00, 0x20, 0x00, 0x54, 0x00, 0x52, 0x00, 0x41, 0x00, 0x43, 0x00,
        0x4B, 0x00, 0x20, 0x00, 0x30, 0x00, 0x31, 0x00, 0x20, 0x00, 0x41, 0x00,
        0x55, 0x00, 0x44, 0x00, 0x49, 0x00, 0x4F, 0x00, 0x0D, 0x00, 0x0A, 0x00,
        0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x54, 0x00, 0x49, 0x00,
        0x54, 0x00, 0x4C, 0x00, 0x45, 0x00, 0x20, 0x00, 0x22, 0x00, 0x1C, 0x59,
        0xF2, 0x66, 0x22, 0x00, 0x0D, 0x00, 0x0A, 0x00, 0x20, 0x00, 0x20, 0x00,
        0x20, 0x00, 0x20, 0x00, 0x49, 0x00, 0x4E, 0x00, 0x44, 0x00, 0x45, 0x00,
        0x58, 0x00, 0x20, 0x00, 0x30, 0x00, 0x31, 0x00, 0x20, 0x00, 0x30, 0x00,
        0x30, 0x00, 0x3A, 0x00, 0x30, 0x00, 0x30, 0x00, 0x3A, 0x00, 0x30, 0x00,
        0x30, 0x00, 0x0D, 0x00, 0x0A, 0x00
    };
    assert(cue_parse_buffer((const char *)u16le_raw, sizeof(u16le_raw), &sh) == 1);
    assert(strcmp(sh.performer, "Demo") == 0);
    assert(strcmp(sh.title, "音轨辑") == 0);
    assert(strcmp(sh.tracks[0].title, "夜曲") == 0);

    /* Direct cue_decode_to_utf8 check */
    char *u8 = NULL;
    size_t u8_len = 0;
    assert(cue_decode_to_utf8((const char *)gbk_raw, sizeof(gbk_raw), &u8, &u8_len) == 0);
    assert(u8 != NULL && u8_len > 0 && strstr(u8, "星海乐团") != NULL);
    free(u8);
}

static void test_lib_scan_integration(void) {
    char dir[] = "/tmp/test_cue_lib_XXXXXX";
    assert(mkdtemp(dir) != NULL);

    char img[160], cue[160], dup_cue[160], mp3[160], bad_cue[160], bad_img[160], cache[160];
    snprintf(img, sizeof(img), "%s/CDImage.flac", dir);
    snprintf(cue, sizeof(cue), "%s/CDImage.cue", dir);
    snprintf(dup_cue, sizeof(dup_cue), "%s/CDImage_alt.cue", dir);
    snprintf(mp3, sizeof(mp3), "%s/Single.mp3", dir);
    snprintf(bad_img, sizeof(bad_img), "%s/Broken.wav", dir);
    snprintf(bad_cue, sizeof(bad_cue), "%s/Broken.cue", dir);
    snprintf(cache, sizeof(cache), "%s/library.tsv", dir);

    write_text(img, "imgbytes");
    write_text(mp3, "mp3bytes");
    write_text(bad_img, "wavbytes");
    write_text(bad_cue, "NOT A VALID CUE SHEET\n");
    write_text(cue,
        "PERFORMER \"Studio\"\n"
        "TITLE \"Demo Suite\"\n"
        "FILE \"CDImage.wav\" WAVE\n"
        "  TRACK 01 AUDIO\n"
        "    TITLE \"Part I\"\n"
        "    INDEX 01 00:00:00\n"
        "  TRACK 02 AUDIO\n"
        "    TITLE \"Part II\"\n"
        "    INDEX 01 02:00:00\n");
    /* Duplicate CUE referencing the same physical CDImage.flac must NOT duplicate tracks */
    write_text(dup_cue,
        "PERFORMER \"Studio Alt\"\n"
        "TITLE \"Demo Suite Alt\"\n"
        "FILE \"CDImage.flac\" WAVE\n"
        "  TRACK 01 AUDIO\n"
        "    TITLE \"Alt Part I\"\n"
        "    INDEX 01 00:00:00\n"
        "  TRACK 02 AUDIO\n"
        "    TITLE \"Alt Part II\"\n"
        "    INDEX 01 02:00:00\n");

    /* Expected: 2 CUE tracks (hiding CDImage.flac and ignoring dup_cue) + Broken.wav + Single.mp3 = 4 */
    int n = lib_scan(dir, cache, NULL);
    assert(n == 4);

    browse_free();
    browse_build();

    char k1[560], k2[560];
    snprintf(k1, sizeof(k1), "%s#T01", img);
    snprintf(k2, sizeof(k2), "%s#T02", img);
    int i1 = browse_find_song_by_path(k1);
    int i2 = browse_find_song_by_path(k2);
    assert(i1 >= 0 && i2 >= 0 && i1 < i2);
    assert(song_is_cue(&g_songs[i1]) && g_songs[i1].cue_track == 1 && strcmp(g_songs[i1].title, "Part I") == 0);
    assert(song_is_cue(&g_songs[i2]) && g_songs[i2].cue_track == 2 && strcmp(g_songs[i2].title, "Part II") == 0);
    assert(browse_find_song_by_path(bad_img) >= 0);
    assert(browse_find_song_by_path(mp3) >= 0);

    long long added_t1 = g_songs[i1].added;
    /* Re-scan hits 12-column cache and keeps added timestamp */
    n = lib_scan(dir, cache, NULL);
    assert(n == 4);
    browse_free();
    browse_build();
    i1 = browse_find_song_by_path(k1);
    assert(i1 >= 0 && g_songs[i1].added == added_t1 && g_songs[i1].cue_end_ms == 120000u);

    /* Corrupt earlier CUE must NOT block valid later CUE for the same disc */
    char first_bad[160];
    snprintf(first_bad, sizeof(first_bad), "%s/00_BadFirst.cue", dir);
    write_text(first_bad, "INVALID CUE\n");
    unlink(cue);
    n = lib_scan(dir, cache, NULL);
    assert(n == 4);
    browse_free();
    browse_build();
    i1 = browse_find_song_by_path(k1);
    assert(i1 >= 0 && strcmp(g_songs[i1].title, "Alt Part I") == 0);

    browse_free();
    free(g_songs); g_songs = NULL; g_nsongs = 0;
    unlink(img); unlink(dup_cue); unlink(first_bad); unlink(mp3); unlink(bad_img); unlink(bad_cue); unlink(cache); rmdir(dir);
}

/* Sonata has no APE / WavPack decoder: such images must not turn into unplayable CUE tracks. */
static void test_unsupported_image(void) {
    char dir[] = "/tmp/test_cue_ape_XXXXXX";
    assert(mkdtemp(dir) != NULL);

    char ape[160], ape_cue[160], wv[160], wv_cue[160], both_ape[160], both_m4a[160], both_cue[160], cache[160];
    snprintf(ape, sizeof(ape), "%s/Monkey.ape", dir);
    snprintf(ape_cue, sizeof(ape_cue), "%s/Monkey.cue", dir);
    snprintf(wv, sizeof(wv), "%s/Pack.wv", dir);
    snprintf(wv_cue, sizeof(wv_cue), "%s/Pack.cue", dir);
    snprintf(both_ape, sizeof(both_ape), "%s/Both.ape", dir);
    snprintf(both_m4a, sizeof(both_m4a), "%s/Both.m4a", dir);
    snprintf(both_cue, sizeof(both_cue), "%s/Both.cue", dir);
    snprintf(cache, sizeof(cache), "%s/library.tsv", dir);

#define TWO_TRACKS(file) "FILE \"" file "\" WAVE\n" \
    "  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n" \
    "  TRACK 02 AUDIO\n    INDEX 01 02:00:00\n"
    write_text(ape, "apebytes");
    write_text(ape_cue, TWO_TRACKS("Monkey.ape"));
    write_text(wv, "wvbytes");
    write_text(wv_cue, TWO_TRACKS("Pack.wav"));        /* stem fallback must not pick .wv */
    write_text(both_ape, "apebytes");
    write_text(both_m4a, "m4abytes");
    write_text(both_cue, TWO_TRACKS("Both.wav"));      /* fallback skips .ape, takes .m4a */
#undef TWO_TRACKS

    /* Only the two tracks of Both.m4a; APE / WV stay invisible, as before CUE support. */
    assert(lib_scan(dir, cache, NULL) == 2);
    browse_free();
    browse_build();
    char k[560];
    snprintf(k, sizeof(k), "%s#T02", both_m4a);
    assert(browse_find_song_by_path(k) >= 0);

    browse_free();
    free(g_songs); g_songs = NULL; g_nsongs = 0;
    unlink(ape); unlink(ape_cue); unlink(wv); unlink(wv_cue);
    unlink(both_ape); unlink(both_m4a); unlink(both_cue); unlink(cache); rmdir(dir);
}

static void test_bg_scan_and_cue_cache(void) {
    char dir[] = "/tmp/test_cue_cache_XXXXXX";
    assert(mkdtemp(dir) != NULL);

    char img[160], cue[160], mp3[160], cache[160];
    snprintf(img, sizeof(img), "%s/Disc.flac", dir);
    snprintf(cue, sizeof(cue), "%s/Disc.cue", dir);
    snprintf(mp3, sizeof(mp3), "%s/Extra.mp3", dir);
    snprintf(cache, sizeof(cache), "%s/library2.tsv", dir);

    write_text(img, "flacdata");
    write_text(mp3, "mp3data");
    write_text(cue,
        "PERFORMER \"ArtistA\"\n"
        "TITLE \"AlbumA\"\n"
        "FILE \"Disc.flac\" WAVE\n"
        "  TRACK 01 AUDIO\n"
        "    TITLE \"Track One\"\n"
        "    INDEX 01 00:00:00\n"
        "  TRACK 02 AUDIO\n"
        "    TITLE \"Track Two\"\n"
        "    INDEX 01 01:30:00\n");

    /* Cold scan: 0 cache hits, writes #CUE metadata rows */
    Song *s1 = NULL;
    int n1 = 0;
    assert(lib_scan_build(dir, cache, NULL, NULL, &s1, &n1) == 3);
    assert(n1 == 3 && s1 != NULL);
    assert(lib_scan_last_cue_cache_hits() == 0);
    /* lib_scan_build must not mutate global g_songs/g_nsongs */
    assert(g_songs == NULL && g_nsongs == 0);

    /* lib_load_cached loads all 3 tracks without scanning audio files */
    assert(lib_load_cached(dir, cache) == 3);
    assert(g_nsongs == 3 && g_songs != NULL);

    /* Warm lib_scan_build must hit the .cue (path, mtime, size) cache */
    Song *s2 = NULL;
    int n2 = 0;
    assert(lib_scan_build(dir, cache, NULL, NULL, &s2, &n2) == 3);
    assert(n2 == 3 && s2 != NULL);
    assert(lib_scan_last_cue_cache_hits() == 1);

    /* Modifying .cue content/size must invalidate the .cue cache entry */
    write_text(cue,
        "PERFORMER \"ArtistA\"\n"
        "TITLE \"AlbumA\"\n"
        "FILE \"Disc.flac\" WAVE\n"
        "  TRACK 01 AUDIO\n"
        "    TITLE \"Track One Renamed\"\n"
        "    INDEX 01 00:00:00\n"
        "  TRACK 02 AUDIO\n"
        "    TITLE \"Track Two\"\n"
        "    INDEX 01 01:30:00\n");
    Song *s3 = NULL;
    int n3 = 0;
    assert(lib_scan_build(dir, cache, NULL, NULL, &s3, &n3) == 3);
    assert(n3 == 3 && lib_scan_last_cue_cache_hits() == 0);
    int found_renamed = 0;
    for (int i = 0; i < n3; i++) {
        if (strcmp(s3[i].title, "Track One Renamed") == 0) found_renamed = 1;
    }
    assert(found_renamed == 1);

    /* Pre-set abort_flag must return -1 without touching out_songs or g_songs */
    volatile int abort_now = 1;
    Song *s4 = NULL;
    int n4 = 99;
    assert(lib_scan_build(dir, cache, NULL, &abort_now, &s4, &n4) == -1);
    assert(s4 == NULL && n4 == 0 && g_nsongs == 3);

    free(s1); free(s2); free(s3);
    free(g_songs); g_songs = NULL; g_nsongs = 0;
    unlink(img); unlink(cue); unlink(mp3); unlink(cache); rmdir(dir);
}

int main(void) {
    test_time_ms();
    test_parse_buffer();
    test_encodings();
    test_resolve_and_gapless();
    test_lib_scan_integration();
    test_unsupported_image();
    test_bg_scan_and_cue_cache();
    puts("test_cue: OK");
    return 0;
}
