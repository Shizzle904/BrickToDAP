#ifndef BRICK_JSON_FILE_H
#define BRICK_JSON_FILE_H

#include "brick_file.h"
#include "cJSON.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/*
 * Bounded JSON file loader with corruption quarantine (<path>.bad).
 * Returns:
 *   1  = loaded successfully (*out_root is owned by caller)
 *   0  = file does not exist (*out_root = NULL)
 *  -1  = oversized, unreadable, or malformed JSON (quarantined to <path>.bad when possible)
 *
 * The includer needs _POSIX_C_SOURCE / _GNU_SOURCE (fileno, fsync via brick_file.h).
 */
static inline void bi_json_file_quarantine(const char *path, int *out_quarantined) {
    char bad[640];
    if (out_quarantined) *out_quarantined = 0;
    if (!path || !path[0]) return;
    if (snprintf(bad, sizeof(bad), "%s.bad", path) >= (int)sizeof(bad)) return;
    if (rename(path, bad) == 0 && out_quarantined) *out_quarantined = 1;
}

static inline int bi_json_file_load_checked(const char *path, size_t max_bytes,
                                            cJSON **out_root, int *out_quarantined) {
    if (out_root) *out_root = NULL;
    if (out_quarantined) *out_quarantined = 0;
    if (!path || !path[0] || !out_root || max_bytes == 0) return -1;

    struct stat st;
    if (stat(path, &st) != 0) {
        if (errno == ENOENT) return 0;
        return -1;
    }
    if (!S_ISREG(st.st_mode) || st.st_size <= 0 || (size_t)st.st_size > max_bytes) {
        bi_json_file_quarantine(path, out_quarantined);
        return -1;
    }

    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;
    size_t sz = (size_t)st.st_size;
    char *buf = (char *)malloc(sz + 1u);
    if (!buf) {
        fclose(fp);
        return -1;
    }
    size_t nr = fread(buf, 1, sz, fp);
    fclose(fp);
    if (nr != sz) {
        free(buf);
        bi_json_file_quarantine(path, out_quarantined);
        return -1;
    }
    buf[nr] = '\0';

    /* Strip optional UTF-8 BOM */
    const char *p = buf;
    if (nr >= 3 &&
        (unsigned char)p[0] == 0xEF &&
        (unsigned char)p[1] == 0xBB &&
        (unsigned char)p[2] == 0xBF) {
        p += 3;
    }

    cJSON *root = cJSON_Parse(p);
    free(buf);
    if (!root) {
        bi_json_file_quarantine(path, out_quarantined);
        return -1;
    }
    *out_root = root;
    return 1;
}

/*
 * Atomically persist a cJSON document to <path> via <path>.tmp + bi_file_commit().
 * Returns 0 on success, -1 on failure (previous file stays intact on disk error).
 */
static inline int bi_json_file_save_atomic(const char *path, const cJSON *root) {
    char tmp[640];
    if (!path || !path[0] || !root) return -1;
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) return -1;

    char *text = cJSON_PrintUnformatted(root);
    if (!text) return -1;

    FILE *fp = fopen(tmp, "wb");
    if (!fp) {
        free(text);
        return -1;
    }
    size_t len = strlen(text);
    int wok = (fwrite(text, 1, len, fp) == len) && (fputc('\n', fp) == '\n');
    free(text);
    if (!wok) {
        fclose(fp);
        unlink(tmp);
        return -1;
    }
    return bi_file_commit(fp, tmp, path);
}

#endif /* BRICK_JSON_FILE_H */
