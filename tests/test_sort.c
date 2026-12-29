/* Sonata library sorting (browse_index.c) and the "added" column of the library cache. */
#define _GNU_SOURCE
#include "browse.h"
#include "library.h"
#include "i18n.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>

UiLang g_ui_lang = LANG_EN;
void artwork_cache_clear(void) {}

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void song(int i, const char *path, const char *title, const char *artist, const char *album, long long added) {
    Song *s = &g_songs[i];
    memset(s, 0, sizeof *s);
    snprintf(s->path, sizeof s->path, "%s", path);
    snprintf(s->title, sizeof s->title, "%s", title);
    snprintf(s->artist, sizeof s->artist, "%s", artist);
    snprintf(s->album, sizeof s->album, "%s", album);
    snprintf(s->albumartist, sizeof s->albumartist, "%s", artist);
    s->added = added;
}

static void order_songs(char *out) { *out = 0; for (int i = 0; i < g_nsongs; i++) strcat(out, g_songs[g_sorted[i]].title); }
static void order_albums(char *out) { *out = 0; for (int i = 0; i < g_nalbums; i++) strcat(out, g_albums[i].name); }
static void order_artists(char *out) { *out = 0; for (int i = 0; i < g_nartists; i++) strncat(out, g_artists[i].name, 1); }

/* Every artist must still point at their own albums after the album array moved. */
static void check_links(void) {
    for (int a = 0; a < g_nartists; a++)
        for (int j = 0; j < g_artists[a].nalb; j++)
            CHECK(!strcmp(g_albums[g_artists[a].albums[j]].artist, g_artists[a].name));
}

static void expect(SortList l, SortKey k, int rev, const char *want) {
    char got[128];
    browse_set_sort(l, k, rev);
    browse_apply_sort(l);
    if (l == SORT_LIST_SONGS) order_songs(got);
    else if (l == SORT_LIST_ALBUMS) order_albums(got);
    else order_artists(got);
    if (strcmp(got, want)) { printf("FAIL list %d key %d rev %d: got %s want %s\n", l, k, rev, got, want); fails++; }
    check_links();
}

static void folder_first(SortKey k, int rev, const char *want) {
    FolderEntry *e = NULL;
    browse_set_sort(SORT_LIST_FOLDERS, k, rev);
    int n = browse_list_dir("/m", "", &e);
    CHECK(n == 3);
    if (n > 0 && strcmp(e[0].name, want)) { printf("FAIL folders key %d rev %d: %s\n", k, rev, e[0].name); fails++; }
    free(e);
}

static void test_browse(void) {
    g_nsongs = 6;
    g_songs = malloc(6 * sizeof(Song));
    song(0, "/m/a/1.mp3", "d", "Zed", "P", 10);
    song(1, "/m/a/2.mp3", "c", "Zed", "P", 11);
    song(2, "/m/a/3.mp3", "e", "Zed", "P", 12);
    song(3, "/m/b/1.mp3", "a", "Amy", "R", 50);
    song(4, "/m/b/2.mp3", "f", "Amy", "Q", 5);
    song(5, "/m/c/1.mp3", "b", "Bob", "S", 30);
    browse_build();
    expect(SORT_LIST_SONGS, SORT_NAME, 0, "abcdef");
    expect(SORT_LIST_SONGS, SORT_NAME, 1, "fedcba");
    expect(SORT_LIST_SONGS, SORT_ARTIST, 0, "afbcde");
    expect(SORT_LIST_SONGS, SORT_ARTIST, 1, "cdebaf");   /* titles stay ascending inside an artist */
    expect(SORT_LIST_SONGS, SORT_ALBUM, 0, "dcefab");    /* track order inside album P */
    expect(SORT_LIST_SONGS, SORT_ALBUM, 1, "bafdce");
    expect(SORT_LIST_SONGS, SORT_ADDED, 0, "abecdf");
    expect(SORT_LIST_SONGS, SORT_PATH, 0, "dceafb");
    expect(SORT_LIST_ALBUMS, SORT_NAME, 0, "PQRS");
    expect(SORT_LIST_ALBUMS, SORT_ARTIST, 0, "QRSP");
    expect(SORT_LIST_ALBUMS, SORT_ADDED, 0, "RSPQ");
    expect(SORT_LIST_ALBUMS, SORT_ADDED, 1, "QPSR");
    expect(SORT_LIST_ALBUMS, SORT_AMOUNT, 0, "PQRS");
    expect(SORT_LIST_ARTISTS, SORT_NAME, 0, "ABZ");
    expect(SORT_LIST_ARTISTS, SORT_AMOUNT, 0, "ABZ");
    expect(SORT_LIST_ARTISTS, SORT_ADDED, 1, "ZBA");
    folder_first(SORT_NAME, 0, "a");
    folder_first(SORT_NAME, 1, "c");
    folder_first(SORT_ADDED, 0, "b");
    folder_first(SORT_AMOUNT, 0, "a");
    /* a key the list does not offer is ignored */
    browse_set_sort(SORT_LIST_ALBUMS, SORT_PATH, 0);
    CHECK(browse_get_sort(SORT_LIST_ALBUMS, NULL) == SORT_AMOUNT);
    /* the chosen order survives a rebuild (rescan) */
    browse_free();
    browse_set_sort(SORT_LIST_ALBUMS, SORT_ADDED, 0);
    browse_build();
    char got[64];
    order_albums(got);
    CHECK(!strcmp(got, "RSPQ"));
    check_links();
    browse_free();
    free(g_songs); g_songs = NULL; g_nsongs = 0;
}

static void put(const char *p, const char *s) { FILE *f = fopen(p, "w"); if (f) { fputs(s, f); fclose(f); } }

static void test_cache(void) {
    char dir[] = "/tmp/test_sort_XXXXXX", a[80], b[80], cache[80], line[400];
    CHECK(mkdtemp(dir) != NULL);
    snprintf(a, sizeof a, "%s/a.mp3", dir);
    snprintf(b, sizeof b, "%s/b.mp3", dir);
    snprintf(cache, sizeof cache, "%s/lib.tsv", dir);
    put(a, "1"); put(b, "22");
    struct utimbuf old = { 1000, 1000 };
    utime(a, &old);
    struct stat st;
    stat(a, &st);
    /* a 7-column cache from an older version: tags are kept, the date is filled in from ctime */
    snprintf(line, sizeof line, "%s\t1000\t1\tTitle\tArtist\tAlbum\t\n", a);
    put(cache, line);
    CHECK(lib_scan(dir, cache, NULL) == 2);
    CHECK(!strcmp(g_songs[0].title, "Title"));
    CHECK(g_songs[0].added == (long long)st.st_ctime && g_songs[1].added > 1000);
    /* a remembered date survives a change of the file */
    snprintf(line, sizeof line, "%s\t1000\t1\tTitle\tArtist\tAlbum\tAA\t777\n", a);
    put(cache, line);
    put(a, "edited");
    CHECK(lib_scan(dir, cache, NULL) == 2);
    CHECK(g_songs[0].added == 777);
    CHECK(lib_cache_update_song(cache, 0) == 0);
    CHECK(lib_scan(dir, cache, NULL) == 2);
    CHECK(g_songs[0].added == 777);
    unlink(a); unlink(b); unlink(cache); rmdir(dir);
}

static void test_cjk_bucket(void) {
    CHECK(browse_letter_bucket("hello") == 'H');
    CHECK(browse_letter_bucket("  \"World\"") == 'W');
    CHECK(browse_letter_bucket("123 Track") == '#');
    CHECK(browse_letter_bucket("ＡＢＣ") == 'A');          /* full-width Latin */
    CHECK(browse_letter_bucket("爱如潮水") == 'A');        /* Simplified Hanzi */
    CHECK(browse_letter_bucket("《周杰伦》") == 'Z');      /* leading CJK punct + Hanzi */
    CHECK(browse_letter_bucket("張學友") == 'Z');          /* Traditional Hanzi */
    CHECK(browse_letter_bucket("陳奕迅") == 'C');          /* Traditional Hanzi */
    CHECK(browse_letter_bucket("あいうえお") == 'A');      /* Hiragana */
    CHECK(browse_letter_bucket("カタカナ") == 'K');        /* Katakana */
    CHECK(browse_letter_bucket("ｻﾝﾌﾟﾙ") == 'S');           /* Half-width katakana */

    g_nsongs = 4;
    g_songs = malloc(4 * sizeof(Song));
    song(0, "/m/1.mp3", "周杰伦", "Z", "A", 1);
    song(1, "/m/2.mp3", "Alpha", "A", "A", 2);
    song(2, "/m/3.mp3", "01 Intro", "0", "A", 3);
    song(3, "/m/4.mp3", "爱", "A", "A", 4);
    browse_build();
    browse_set_sort(SORT_LIST_SONGS, SORT_NAME, 0);
    browse_apply_sort(SORT_LIST_SONGS);
    CHECK(browse_letter_bucket(g_songs[g_sorted[0]].title) == '#');
    CHECK(browse_letter_bucket(g_songs[g_sorted[1]].title) == 'A');
    CHECK(browse_letter_bucket(g_songs[g_sorted[2]].title) == 'A');
    CHECK(browse_letter_bucket(g_songs[g_sorted[3]].title) == 'Z');
    browse_free();
    free(g_songs); g_songs = NULL; g_nsongs = 0;
}

int main(void) {
    test_browse();
    test_cjk_bucket();
    test_cache();
    printf(fails ? "test_sort: %d FAILED\n" : "test_sort: OK\n", fails);
    return fails != 0;
}
