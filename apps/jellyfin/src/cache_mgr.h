#ifndef JF_CACHE_MGR_H
#define JF_CACHE_MGR_H

#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    int      poster_files;
    uint64_t poster_bytes;
    int      offline_files;
    uint64_t offline_bytes;
    int      temp_files;
    uint64_t temp_bytes;
} JfCacheStats;

static inline void jf_cache_fmt_size(uint64_t bytes, char *out, size_t sz) {
    if (!out || sz == 0) return;
    if (bytes < 1024ULL) {
        snprintf(out, sz, "%llu B", (unsigned long long)bytes);
    } else if (bytes < 1024ULL * 1024ULL) {
        snprintf(out, sz, "%.1f KB", (double)bytes / 1024.0);
    } else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
        snprintf(out, sz, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    } else {
        snprintf(out, sz, "%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    }
}

static inline int jf_cache_is_temp_name(const char *name) {
    if (!name || !name[0]) return 0;
    size_t len = strlen(name);
    if (len >= 5 && strcasecmp(name + len - 5, ".part") == 0) return 1;
    if (len >= 4 && strcasecmp(name + len - 4, ".tmp") == 0) return 1;
    if (strstr(name, ".tmp.") != NULL) return 1;
    return 0;
}

static inline void jf_cache_walk_stats(const char *dir, int is_poster, int depth, JfCacheStats *out) {
    if (!dir || !dir[0] || !out || depth > 6) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    char path[768];
    while ((de = readdir(d)) != NULL) {
        const char *nm = de->d_name;
        if (nm[0] == '.' && (nm[1] == '\0' || (nm[1] == '.' && nm[2] == '\0'))) continue;
        int n = snprintf(path, sizeof(path), "%s/%s", dir, nm);
        if (n <= 0 || (size_t)n >= sizeof(path)) continue;
        struct stat st;
        if (lstat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            jf_cache_walk_stats(path, is_poster, depth + 1, out);
        } else if (S_ISREG(st.st_mode)) {
            uint64_t sz = (st.st_size > 0) ? (uint64_t)st.st_size : 0ULL;
            if (is_poster) {
                if (jf_cache_is_temp_name(nm)) {
                    out->temp_files++;
                    out->temp_bytes += sz;
                } else {
                    out->poster_files++;
                    out->poster_bytes += sz;
                }
            } else if (jf_cache_is_temp_name(nm)) {
                out->temp_files++;
                out->temp_bytes += sz;
            } else {
                out->offline_files++;
                out->offline_bytes += sz;
            }
        }
    }
    closedir(d);
}

static inline void jf_cache_scan_stats(const char *poster_dir, const char *dl_dir, JfCacheStats *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (poster_dir && poster_dir[0]) jf_cache_walk_stats(poster_dir, 1, 0, out);
    if (dl_dir && dl_dir[0]) jf_cache_walk_stats(dl_dir, 0, 0, out);
}

static inline int jf_cache_clear_posters(const char *poster_dir, uint64_t *out_freed_bytes) {
    if (out_freed_bytes) *out_freed_bytes = 0;
    if (!poster_dir || !poster_dir[0]) return 0;
    DIR *d = opendir(poster_dir);
    if (!d) return 0;
    int removed = 0;
    uint64_t freed = 0;
    struct dirent *de;
    char path[768];
    while ((de = readdir(d)) != NULL) {
        const char *nm = de->d_name;
        if (nm[0] == '.' && (nm[1] == '\0' || (nm[1] == '.' && nm[2] == '\0'))) continue;
        int n = snprintf(path, sizeof(path), "%s/%s", poster_dir, nm);
        if (n <= 0 || (size_t)n >= sizeof(path)) continue;
        struct stat st;
        if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        uint64_t sz = (st.st_size > 0) ? (uint64_t)st.st_size : 0ULL;
        if (unlink(path) == 0) {
            removed++;
            freed += sz;
        }
    }
    closedir(d);
    if (out_freed_bytes) *out_freed_bytes = freed;
    return removed;
}

static inline int jf_cache_clear_temps_walk(const char *dir, int depth, uint64_t *out_freed) {
    if (!dir || !dir[0] || depth > 6) return 0;
    DIR *d = opendir(dir);
    if (!d) return 0;
    int removed = 0;
    struct dirent *de;
    char path[768];
    while ((de = readdir(d)) != NULL) {
        const char *nm = de->d_name;
        if (nm[0] == '.' && (nm[1] == '\0' || (nm[1] == '.' && nm[2] == '\0'))) continue;
        int n = snprintf(path, sizeof(path), "%s/%s", dir, nm);
        if (n <= 0 || (size_t)n >= sizeof(path)) continue;
        struct stat st;
        if (lstat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            removed += jf_cache_clear_temps_walk(path, depth + 1, out_freed);
        } else if (S_ISREG(st.st_mode) && jf_cache_is_temp_name(nm)) {
            uint64_t sz = (st.st_size > 0) ? (uint64_t)st.st_size : 0ULL;
            if (unlink(path) == 0) {
                removed++;
                if (out_freed) *out_freed += sz;
            }
        }
    }
    closedir(d);
    return removed;
}

static inline int jf_cache_clear_temps(const char *dl_dir, uint64_t *out_freed_bytes) {
    if (out_freed_bytes) *out_freed_bytes = 0;
    if (!dl_dir || !dl_dir[0]) return 0;
    return jf_cache_clear_temps_walk(dl_dir, 0, out_freed_bytes);
}

#endif
