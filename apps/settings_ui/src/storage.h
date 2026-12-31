/*
 * Storage manager: sizes of the caches, logs and backups BrickToDAP leaves on the SD card,
 * and per-category cleaning. Only the directories listed in storage.c are ever opened, so
 * the music library, offline downloads and settings are out of reach. Links are not followed.
 */
#pragma once
#include <stdint.h>
#include <time.h>

typedef enum {
    ST_SONATA_COVERS = 0,   /* thumbnails and generated covers */
    ST_KIKOERU_COVERS,
    ST_JELLYFIN_POSTERS,
    ST_DOWNLOAD_TEMP,       /* yt-dlp scratch files; ones touched in the last 10 min are kept */
    ST_LOGS,
    ST_BACKUPS,             /* *.bak-* left by updates */
    ST_COUNT
} StCategory;

typedef struct { int files; uint64_t bytes; } StUsage;

/* sdroot is "/mnt/SDCARD" on the device. */
void    st_scan(const char *sdroot, time_t now, StUsage out[ST_COUNT]);
StUsage st_clean(const char *sdroot, time_t now, StCategory cat);   /* what was removed */
