#define _POSIX_C_SOURCE 200809L

#include "art_cache.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

typedef struct {
    char   name[64];
    time_t mt;
    size_t sz;
} ArtThbFile;

static int cmp_thb_mt(const void *a, const void *b) {
    const ArtThbFile *x = (const ArtThbFile *)a, *y = (const ArtThbFile *)b;
    return (x->mt > y->mt) - (x->mt < y->mt);
}

uint64_t art_cache_fnv_update(uint64_t h, const void *data, size_t n) {
    const unsigned char *p = (const unsigned char *)data;
    for (size_t i = 0; i < n; i++) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

uint64_t art_cache_sampled_hash(const uint8_t *px, int size) {
    if (!px || size <= 0) return 0;
    uint64_t h = 14695981039346656037ULL;
    h = art_cache_fnv_update(h, &size, sizeof(size));
    size_t total = (size_t)size * (size_t)size * 4u;
    size_t stride = total > 4096u ? (total / 1024u) : 16u;
    if (stride < 4u) stride = 4u;
    for (size_t i = 0; i < total; i += stride) {
        size_t chunk = (i + 4u <= total) ? 4u : (total - i);
        h = art_cache_fnv_update(h, px + i, chunk);
    }
    return h ? h : 1ULL;
}

int art_cache_thumb_key(const char *song_path, const char *album, int size,
                        const char *dir, char *out_path, size_t out_n) {
    if (!song_path || !song_path[0] || !out_path || out_n == 0 || size <= 0) return 0;
    const char *base_dir = (dir && dir[0]) ? dir : ART_THB_DIR;
    uint64_t h = 14695981039346656037ULL;
    const char *sl = strrchr(song_path, '/');
    if (album && album[0] && sl && sl > song_path) {
        /* Deduplicate thumbnails across all tracks sharing the same (parent dir, album, size). */
        h = art_cache_fnv_update(h, "ALB1", 4);
        h = art_cache_fnv_update(h, song_path, (size_t)(sl - song_path));
        h = art_cache_fnv_update(h, "\0", 1);
        h = art_cache_fnv_update(h, album, strlen(album));
        uint64_t szv = (uint64_t)size;
        h = art_cache_fnv_update(h, &szv, sizeof(szv));
    } else {
        struct stat st;
        if (stat(song_path, &st) != 0) return 0;
        h = art_cache_fnv_update(h, song_path, strlen(song_path));
        uint64_t meta[3] = { (uint64_t)st.st_mtime, (uint64_t)st.st_size, (uint64_t)size };
        h = art_cache_fnv_update(h, meta, sizeof(meta));
    }
    int n = snprintf(out_path, out_n, "%s/%016llx.thb", base_dir, (unsigned long long)h);
    return (n > 0 && (size_t)n < out_n) ? 1 : 0;
}

int art_cache_load(const char *thb_path, int size, uint8_t **out_px) {
    if (!thb_path || !out_px || size <= 0) return -1;
    *out_px = NULL;
    FILE *f = fopen(thb_path, "rb");
    if (!f) return -1;
    uint32_t hdr[3];
    if (fread(hdr, sizeof(uint32_t), 3, f) != 3 || hdr[0] != ART_THB_MAGIC || (int)hdr[1] != size) {
        fclose(f);
        return -1;
    }
    size_t raw_bytes = (size_t)size * (size_t)size * 4u;
    uint32_t zlen = hdr[2];
    if (zlen == 0 || (size_t)zlen > raw_bytes + 4096u) {
        fclose(f);
        return -1;
    }
    uint8_t *zbuf = (uint8_t *)malloc(zlen);
    uint8_t *px = (uint8_t *)malloc(raw_bytes);
    if (!zbuf || !px) {
        free(zbuf);
        free(px);
        fclose(f);
        return -1;
    }
    int ok = (fread(zbuf, 1, zlen, f) == zlen);
    fclose(f);
    if (ok) {
        uLongf dlen = (uLongf)raw_bytes;
        if (uncompress(px, &dlen, zbuf, (uLong)zlen) == Z_OK && dlen == (uLongf)raw_bytes) {
            free(zbuf);
            *out_px = px;
            return 0;
        }
    }
    free(zbuf);
    free(px);
    return -1;
}

int art_cache_save_raw(const char *thb_path, const uint8_t *px, int size) {
    if (!thb_path || !thb_path[0] || !px || size <= 0) return -1;
    size_t raw_bytes = (size_t)size * (size_t)size * 4u;
    uLongf zbound = compressBound((uLong)raw_bytes);
    uint8_t *zbuf = (uint8_t *)malloc((size_t)zbound);
    if (!zbuf) return -1;
    uLongf zlen = zbound;
    if (compress2(zbuf, &zlen, px, (uLong)raw_bytes, Z_BEST_SPEED) != Z_OK) {
        free(zbuf);
        return -1;
    }
    char tmp[320];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", thb_path) >= (int)sizeof(tmp)) {
        free(zbuf);
        return -1;
    }
    int saved = 0;
    FILE *f = fopen(tmp, "wb");
    if (f) {
        uint32_t hdr[3] = { ART_THB_MAGIC, (uint32_t)size, (uint32_t)zlen };
        int ok = (fwrite(hdr, sizeof(uint32_t), 3, f) == 3 &&
                  fwrite(zbuf, 1, (size_t)zlen, f) == (size_t)zlen);
        if (fclose(f) != 0) ok = 0;
        if (ok && rename(tmp, thb_path) == 0) saved = 1;
        else unlink(tmp);
    }
    free(zbuf);
    return saved ? 0 : -1;
}

int art_cache_prune_dir(const char *dir, unsigned long long max_bytes,
                        unsigned long long trim_bytes) {
    DIR *dp = opendir(dir);
    if (!dp) return 0;
    ArtThbFile *arr = NULL;
    int n = 0, cap = 0, removed = 0;
    unsigned long long total = 0;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char full[512];
        if (snprintf(full, sizeof(full), "%s/%s", dir, de->d_name) >= (int)sizeof(full)) continue;
        struct stat st;
        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        total += (unsigned long long)st.st_size;
        if (n == cap) {
            int nc = cap ? cap * 2 : 256;
            ArtThbFile *na = (ArtThbFile *)realloc(arr, (size_t)nc * sizeof(ArtThbFile));
            if (!na) break;
            arr = na;
            cap = nc;
        }
        size_t dlen = strlen(de->d_name);
        if (dlen >= sizeof(arr[n].name)) continue;
        memcpy(arr[n].name, de->d_name, dlen + 1);
        arr[n].mt = st.st_mtime;
        arr[n].sz = (size_t)st.st_size;
        n++;
    }
    closedir(dp);
    if (total > max_bytes && n > 0) {
        qsort(arr, (size_t)n, sizeof(ArtThbFile), cmp_thb_mt);
        for (int i = 0; i < n && total > trim_bytes; i++) {
            char full[512];
            snprintf(full, sizeof(full), "%s/%s", dir, arr[i].name);
            if (unlink(full) == 0) {
                removed++;
                total = (total > (unsigned long long)arr[i].sz)
                            ? (total - (unsigned long long)arr[i].sz)
                            : 0;
            }
        }
    }
    free(arr);
    return removed;
}
