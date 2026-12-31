/* Host test: the storage manager counts and removes only what it is meant to. */
#define _GNU_SOURCE
#include "storage.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>

static void rm_tree(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (d) {
            struct dirent *de;
            char sub[768];
            while ((de = readdir(d)) != NULL) {
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
                snprintf(sub, sizeof sub, "%s/%s", path, de->d_name);
                rm_tree(sub);
            }
            closedir(d);
        }
        rmdir(path);
    } else {
        unlink(path);
    }
}

static int fails;
#define CHECK(c, msg) do { if (!(c)) { printf("FAIL: %s\n", msg); fails++; } } while (0)

static char root[] = "/tmp/test_storage_scan_XXXXXX";

static const char *full(const char *rel) {
    static char p[4][512];
    static int i;
    i = (i + 1) & 3;
    snprintf(p[i], sizeof p[i], "%s/%s", root, rel);
    return p[i];
}

/* Creates a 10 byte file, with parents, dated age seconds ago. */
static void put(const char *rel, time_t age) {
    char path[512];
    snprintf(path, sizeof path, "%s", full(rel));
    for (char *s = path + strlen(root) + 1; (s = strchr(s, '/')) != NULL; s++) {
        *s = '\0';
        mkdir(path, 0755);
        *s = '/';
    }
    FILE *f = fopen(path, "w");
    if (!f) { CHECK(0, "create file"); return; }
    fputs("0123456789", f);
    fclose(f);
    struct utimbuf t = { time(NULL) - age, time(NULL) - age };
    utime(path, &t);
}

static int exists(const char *rel) { return access(full(rel), F_OK) == 0; }

int main(void) {
    if (!mkdtemp(root)) { puts("FAIL: mkdtemp"); return 1; }
    static const char *const keep[] = {
        "Music/song.flac", "Apps/Kikoeru/downloads/1/track.mp3", "Apps/Kikoeru/kikoeru.cfg",
        "Apps/SonataBrick/cache/library2.tsv", "Apps/SonataBrick/play_stats.tsv",
        "Apps/SonataBrick/playlists.cfg", "System/bricktodap/led.conf",
        "Apps/Jellyfin/downloads/a.bak-1", "Apps/SonataBrick/cache/dl_tmp/active.part",
    };
    for (size_t i = 0; i < sizeof keep / sizeof keep[0]; i++) put(keep[i], 0);
    put("Apps/SonataBrick/cache/thumbs/a.thb", 0);
    put("Apps/SonataBrick/cache/covers/b.thb", 0);
    put("Apps/Kikoeru/cache/covers/1_main.img", 0);
    put("Apps/Jellyfin/cache/posters/x.img", 0);
    put("Apps/SonataBrick/cache/dl_tmp/old.part", 3600);
    put("Apps/Jellyfin/app.log", 0);
    put("Apps/SonataBrick/audio.log.old", 0);
    put("System/bricktodap/install.log.1", 0);
    put("Apps/SonataBrick/vibe.bak-20260101", 0);
    put("System/bricktodap/scripts.bak-20260101/a.sh", 0);
    /* a link inside a cache must not lead the cleaner out of it */
    if (symlink(full("Music"), full("Apps/Kikoeru/cache/covers/link")) != 0) CHECK(0, "symlink");

    StUsage u[ST_COUNT];
    st_scan(root, time(NULL), u);
    CHECK(u[ST_SONATA_COVERS].files == 2 && u[ST_SONATA_COVERS].bytes == 20, "sonata covers");
    CHECK(u[ST_KIKOERU_COVERS].files == 1, "kikoeru covers, link ignored");
    CHECK(u[ST_JELLYFIN_POSTERS].files == 1, "jellyfin posters");
    CHECK(u[ST_DOWNLOAD_TEMP].files == 1, "only the old temp file");
    CHECK(u[ST_LOGS].files == 3, "logs");
    CHECK(u[ST_BACKUPS].files == 2, "backups, file and directory");
    CHECK(exists("Apps/SonataBrick/cache/thumbs/a.thb"), "scanning removes nothing");

    for (int c = 0; c < ST_COUNT; c++) {
        StUsage got = st_clean(root, time(NULL), (StCategory)c);
        CHECK(got.files == u[c].files && got.bytes == u[c].bytes, "removes what was reported");
    }
    st_scan(root, time(NULL), u);
    for (int c = 0; c < ST_COUNT; c++) CHECK(u[c].files == 0, "nothing left to clean");
    for (size_t i = 0; i < sizeof keep / sizeof keep[0]; i++) CHECK(exists(keep[i]), keep[i]);
    CHECK(!exists("System/bricktodap/scripts.bak-20260101"), "backup directory removed");

    rm_tree(root);
    printf(fails ? "test_storage_scan: %d failure(s)\n" : "test_storage_scan: all tests passed\n", fails);
    return fails ? 1 : 0;
}
