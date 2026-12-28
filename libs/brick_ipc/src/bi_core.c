#define _POSIX_C_SOURCE 200809L

#include "brick_ipc.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char g_runtime_dir[BI_MAX_PATH] = "/tmp";

void bi_set_runtime_dir(const char *dir) {
    if (!dir || !dir[0]) {
        snprintf(g_runtime_dir, sizeof(g_runtime_dir), "/tmp");
        return;
    }
    size_t len = strlen(dir);
    while (len > 1 && dir[len - 1] == '/') len--;
    if (len >= sizeof(g_runtime_dir)) len = sizeof(g_runtime_dir) - 1;
    memcpy(g_runtime_dir, dir, len);
    g_runtime_dir[len] = '\0';
}

const char *bi_get_runtime_dir(void) {
    return g_runtime_dir;
}

static int path_exists_readable(const char *p) {
    return (p && p[0] && access(p, R_OK) == 0);
}

static int dir_exists_readable(const char *p) {
    struct stat st;
    return (p && p[0] && stat(p, &st) == 0 && S_ISDIR(st.st_mode));
}

int bi_resolve_asset_path(BiAssetKind kind, const char *local_fallback,
                          char *out_path, size_t out_sz) {
    if (!out_path || out_sz == 0) return -1;
    out_path[0] = '\0';

    char cand[BI_MAX_PATH];
    const char *env_val = NULL;

    switch (kind) {
    case BI_ASSET_FONT_PRIMARY:
        env_val = getenv("BRICK_FONT_DIR");
        if (env_val && env_val[0]) {
            snprintf(cand, sizeof(cand), "%s/font.otf", env_val);
            if (path_exists_readable(cand)) {
                snprintf(out_path, out_sz, "%s", cand);
                return 0;
            }
            snprintf(cand, sizeof(cand), "%s/full.ttf", env_val);
            if (path_exists_readable(cand)) {
                snprintf(out_path, out_sz, "%s", cand);
                return 0;
            }
        }
        if (path_exists_readable("/mnt/SDCARD/System/fonts/font.otf")) {
            snprintf(out_path, out_sz, "/mnt/SDCARD/System/fonts/font.otf");
            return 0;
        }
        if (path_exists_readable("/usr/trimui/res/full.ttf")) {
            snprintf(out_path, out_sz, "/usr/trimui/res/full.ttf");
            return 0;
        }
        if (local_fallback && path_exists_readable(local_fallback)) {
            snprintf(out_path, out_sz, "%s", local_fallback);
            return 0;
        }
        break;

    case BI_ASSET_FONT_DIR:
        env_val = getenv("BRICK_FONT_DIR");
        if (env_val && dir_exists_readable(env_val)) {
            snprintf(out_path, out_sz, "%s", env_val);
            return 0;
        }
        if (dir_exists_readable("/mnt/SDCARD/System/fonts")) {
            snprintf(out_path, out_sz, "/mnt/SDCARD/System/fonts");
            return 0;
        }
        if (local_fallback && dir_exists_readable(local_fallback)) {
            snprintf(out_path, out_sz, "%s", local_fallback);
            return 0;
        }
        break;

    case BI_ASSET_CACERT:
        env_val = getenv("SSL_CERT_FILE");
        if (env_val && path_exists_readable(env_val)) {
            snprintf(out_path, out_sz, "%s", env_val);
            return 0;
        }
        if (path_exists_readable("/mnt/SDCARD/System/certs/cacert.pem")) {
            snprintf(out_path, out_sz, "/mnt/SDCARD/System/certs/cacert.pem");
            return 0;
        }
        if (local_fallback && path_exists_readable(local_fallback)) {
            snprintf(out_path, out_sz, "%s", local_fallback);
            return 0;
        }
        break;

    case BI_ASSET_THEME_DIR:
        env_val = getenv("BRICK_THEME_DIR");
        if (env_val && dir_exists_readable(env_val)) {
            snprintf(out_path, out_sz, "%s", env_val);
            return 0;
        }
        if (dir_exists_readable("/mnt/SDCARD/System/bricktodap/themes")) {
            snprintf(out_path, out_sz, "/mnt/SDCARD/System/bricktodap/themes");
            return 0;
        }
        if (local_fallback && dir_exists_readable(local_fallback)) {
            snprintf(out_path, out_sz, "%s", local_fallback);
            return 0;
        }
        if (dir_exists_readable("shared/themes")) {
            snprintf(out_path, out_sz, "shared/themes");
            return 0;
        }
        if (dir_exists_readable("themes")) {
            snprintf(out_path, out_sz, "themes");
            return 0;
        }
        break;

    case BI_ASSET_CONFIG_DIR:
        env_val = getenv("BRICK_CONFIG_DIR");
        if (env_val && env_val[0]) {
            snprintf(out_path, out_sz, "%s", env_val);
            return 0;
        }
        if (dir_exists_readable("/mnt/SDCARD/System/bricktodap")) {
            snprintf(out_path, out_sz, "/mnt/SDCARD/System/bricktodap");
            return 0;
        }
        if (local_fallback && local_fallback[0]) {
            snprintf(out_path, out_sz, "%s", local_fallback);
            return 0;
        }
        break;
    }

    if (local_fallback && local_fallback[0]) {
        snprintf(out_path, out_sz, "%s", local_fallback);
        return path_exists_readable(local_fallback) || dir_exists_readable(local_fallback) ? 0 : -1;
    }
    return -1;
}

size_t bi_json_escape(const char *src, char *dst, size_t dst_sz) {
    if (!dst || dst_sz == 0) return 0;
    if (!src) {
        dst[0] = '\0';
        return 0;
    }
    size_t pos = 0;
    const unsigned char *p = (const unsigned char *)src;
    while (*p && pos + 7 < dst_sz) {
        unsigned char c = *p++;
        switch (c) {
        case '\"': dst[pos++] = '\\'; dst[pos++] = '\"'; break;
        case '\\': dst[pos++] = '\\'; dst[pos++] = '\\'; break;
        case '\b': dst[pos++] = '\\'; dst[pos++] = 'b';  break;
        case '\f': dst[pos++] = '\\'; dst[pos++] = 'f';  break;
        case '\n': dst[pos++] = '\\'; dst[pos++] = 'n';  break;
        case '\r': dst[pos++] = '\\'; dst[pos++] = 'r';  break;
        case '\t': dst[pos++] = '\\'; dst[pos++] = 't';  break;
        default:
            if (c < 0x20u) {
                int w = snprintf(dst + pos, dst_sz - pos, "\\u%04x", (unsigned int)c);
                if (w > 0) pos += (size_t)w;
            } else {
                dst[pos++] = (char)c;
            }
            break;
        }
    }
    dst[pos] = '\0';
    return pos;
}

static void ensure_parent_dir(const char *path) {
    char buf[BI_MAX_PATH];
    snprintf(buf, sizeof(buf), "%s", path);
    char *slash = strrchr(buf, '/');
    if (!slash || slash == buf) return;
    *slash = '\0';
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(buf, 0755);
            *p = '/';
        }
    }
    mkdir(buf, 0755);
}

int bi_write_file_atomic(const char *path, const void *data, size_t len) {
    if (!path || !path[0]) return -1;
    ensure_parent_dir(path);

    char tmp[BI_MAX_PATH + 48];
    static unsigned s_atomic_seq = 0;
    unsigned seq = __sync_fetch_and_add(&s_atomic_seq, 1u);
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp.%ld.%u", path, (long)getpid(), seq);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return -1;

    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;

    const uint8_t *buf = (const uint8_t *)data;
    size_t written = 0;
    while (written < len) {
        ssize_t w = write(fd, buf + written, len - written);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(tmp);
            return -1;
        }
        written += (size_t)w;
    }
    if (strncmp(path, "/tmp/", 5) != 0 && fsync(fd) != 0) {
        close(fd);
        unlink(tmp);
        return -1;
    }
    if (close(fd) != 0) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

int bi_read_file_cached(const char *path, BiFileCache *cache,
                        char *out_buf, size_t buf_sz, size_t *out_len) {
    if (!path || !out_buf || buf_sz == 0) return -1;

    struct stat st;
    if (stat(path, &st) != 0) {
        if (cache) cache->valid = 0;
        return -1;
    }

    int64_t sec = (int64_t)st.st_mtime;
    int64_t nsec = 0;
#if defined(__linux__) || defined(_POSIX_C_SOURCE)
    nsec = (int64_t)st.st_mtim.tv_nsec;
#endif
    size_t fsz = (size_t)st.st_size;

    if (cache && cache->valid &&
        cache->mtime_sec == sec &&
        cache->mtime_nsec == nsec &&
        cache->size == fsz &&
        cache->ino == st.st_ino) {
        return 1; /* Unchanged */
    }

    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;

    size_t pos = 0;
    while (pos + 1 < buf_sz) {
        ssize_t r = read(fd, out_buf + pos, buf_sz - 1 - pos);
        if (r < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            close(fd);
            return -1;
        }
        if (r == 0) break;
        pos += (size_t)r;
    }
    close(fd);
    out_buf[pos] = '\0';
    if (out_len) *out_len = pos;

    if (cache) {
        cache->mtime_sec = sec;
        cache->mtime_nsec = nsec;
        cache->size = fsz;
        cache->ino = st.st_ino;
        cache->valid = 1;
    }
    return 0;
}

int bi_send_ctl_cmd(const char *ctl_path, const char *cmd_line) {
    if (!ctl_path || !cmd_line || !cmd_line[0]) return -1;
    struct stat st;
    if (stat(ctl_path, &st) != 0) return -1;

    char line[256];
    size_t clen = strlen(cmd_line);
    int has_nl = (clen > 0 && cmd_line[clen - 1] == '\n');
    int n = snprintf(line, sizeof(line), "%s%s", cmd_line, has_nl ? "" : "\n");
    if (n <= 0 || (size_t)n >= sizeof(line)) return -1;

    if (S_ISFIFO(st.st_mode)) {
        struct sigaction old_sa;
        if (sigaction(SIGPIPE, NULL, &old_sa) == 0 && old_sa.sa_handler == SIG_DFL) {
            signal(SIGPIPE, SIG_IGN);
        }
        int fd = open(ctl_path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) return -1;
        size_t pos = 0;
        while (pos < (size_t)n) {
            ssize_t w = write(fd, line + pos, (size_t)n - pos);
            if (w < 0) {
                if (errno == EINTR) continue;
                close(fd);
                return -1;
            }
            if (w == 0) break;
            pos += (size_t)w;
        }
        close(fd);
        return (pos == (size_t)n) ? 0 : -1;
    }

    /* Regular control file fallback */
    return bi_write_file_atomic(ctl_path, line, (size_t)n);
}
