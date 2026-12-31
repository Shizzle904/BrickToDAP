#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "storage.h"
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define TEMP_KEEP_SECS 600
#define MAX_DEPTH      6

/* Where logs and backups may sit; their subdirectories are not searched. */
static const char *const k_app_dirs[] = {
    "Apps/BrickToDAP", "Apps/SonataBrick", "Apps/Kikoeru", "Apps/Jellyfin", "Apps/SettingsUI",
    "Apps/BrickDAC", "Apps/BrickGamepad", "Apps/BrickBT", "Apps/BrickBootBoost",
    "Apps/Tailscale", "Apps/UsbAudio", "Apps/BtAudio", "System/bricktodap",
};

typedef enum { PICK_ALL, PICK_LOGS, PICK_BACKUPS } Pick;

typedef struct {
    StUsage u;
    time_t  now;
    int     remove;
    long    min_age;
} Walk;

static int is_log(const char *n) {
    size_t len = strlen(n);
    if (len > 4 && strcmp(n + len - 4, ".log") == 0) return 1;
    if (strstr(n, ".log.old")) return 1;
    return strncmp(n, "install.log.", 12) == 0;
}

static void take_file(Walk *w, const char *path, const struct stat *st) {
    if (w->min_age && w->now - st->st_mtime < w->min_age) return;
    if (w->remove && unlink(path) != 0) return;
    w->u.files++;
    w->u.bytes += st->st_size > 0 ? (uint64_t)st->st_size : 0u;
}

static void walk(Walk *w, const char *dir, Pick pick, int depth) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    char path[1024];
    while ((de = readdir(d)) != NULL) {
        const char *n = de->d_name;
        if (strcmp(n, ".") == 0 || strcmp(n, "..") == 0) continue;
        if (snprintf(path, sizeof path, "%s/%s", dir, n) >= (int)sizeof path) continue;
        struct stat st;
        if (lstat(path, &st) != 0) continue;
        if (pick == PICK_BACKUPS && strstr(n, ".bak-")) {
            if (S_ISREG(st.st_mode)) take_file(w, path, &st);
            else if (S_ISDIR(st.st_mode) && depth < MAX_DEPTH) {
                walk(w, path, PICK_ALL, depth + 1);
                if (w->remove) rmdir(path);
            }
        } else if (S_ISDIR(st.st_mode)) {
            if (pick == PICK_ALL && depth < MAX_DEPTH) {
                walk(w, path, pick, depth + 1);
                if (w->remove) rmdir(path);        /* only succeeds once empty */
            }
        } else if (S_ISREG(st.st_mode) && (pick == PICK_ALL || (pick == PICK_LOGS && is_log(n)))) {
            take_file(w, path, &st);
        }
    }
    closedir(d);
}

static void walk_rel(Walk *w, const char *root, const char *rel, Pick pick) {
    char path[512];
    struct stat st;
    if (snprintf(path, sizeof path, "%s/%s", root, rel) >= (int)sizeof path) return;
    if (lstat(path, &st) == 0 && S_ISDIR(st.st_mode)) walk(w, path, pick, 0);
}

static StUsage run(const char *root, time_t now, StCategory cat, int remove) {
    Walk w = { { 0, 0 }, now, remove, 0 };
    if (!root || !root[0]) return w.u;
    switch (cat) {
    case ST_SONATA_COVERS:
        walk_rel(&w, root, "Apps/SonataBrick/cache/thumbs", PICK_ALL);
        walk_rel(&w, root, "Apps/SonataBrick/cache/covers", PICK_ALL);
        break;
    case ST_KIKOERU_COVERS:
        walk_rel(&w, root, "Apps/Kikoeru/cache/covers", PICK_ALL);
        break;
    case ST_JELLYFIN_POSTERS:
        walk_rel(&w, root, "Apps/Jellyfin/cache/posters", PICK_ALL);
        break;
    case ST_DOWNLOAD_TEMP:
        w.min_age = TEMP_KEEP_SECS;
        walk_rel(&w, root, "Apps/SonataBrick/cache/dl_tmp", PICK_ALL);
        walk_rel(&w, root, "Apps/SonataBrick/cache/yt-dlp", PICK_ALL);
        break;
    case ST_LOGS:
    case ST_BACKUPS:
        for (size_t i = 0; i < sizeof k_app_dirs / sizeof k_app_dirs[0]; i++)
            walk_rel(&w, root, k_app_dirs[i], cat == ST_LOGS ? PICK_LOGS : PICK_BACKUPS);
        break;
    default:
        break;
    }
    return w.u;
}

void st_scan(const char *sdroot, time_t now, StUsage out[ST_COUNT]) {
    for (int c = 0; c < ST_COUNT; c++) out[c] = run(sdroot, now, (StCategory)c, 0);
}

StUsage st_clean(const char *sdroot, time_t now, StCategory cat) {
    return run(sdroot, now, cat, 1);
}
