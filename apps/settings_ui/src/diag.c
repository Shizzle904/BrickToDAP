#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "diag.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define LINE_MAX_LEN 1024
#define TAIL_BYTES   (32 * 1024)

/* A line that names one of these and then assigns something is cut after the '=' or ':'. */
static const char *const k_secret_keys[] = {
    "password", "passwd", "psk", "token", "api_key", "apikey", "api-key", "secret",
    "authorization", "cookie", "authkey", "auth_key", "accesskey", "tskey",
    "nodekey", "privkey", "discokey",
    "username", "user_name", "userid", "user_id", "ssid", "server", "email",
    "pw", "user",
};

static int word_char(char c) { return isalnum((unsigned char)c) || c == '_' || c == '-'; }

static int is_short_key(const char *k) { return strcmp(k, "pw") == 0 || strcmp(k, "user") == 0; }

/* Where the value starts if `p` (just past a key word) assigns one, else NULL. */
static const char *value_after_key(const char *p, int exact_end) {
    if (!exact_end) {
        while (word_char(*p) || *p == '"' || *p == '\'') p++;
    } else {
        while (*p == '"' || *p == '\'') p++;
    }
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '=' && *p != ':') return NULL;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    return *p ? p : NULL;
}

static int put(char *out, size_t n, size_t *o, const char *s, size_t len) {
    if (*o + len + 1 > n) len = n - *o - 1;
    memcpy(out + *o, s, len);
    *o += len;
    out[*o] = '\0';
    return (int)len;
}

static void put_tag(char *out, size_t n, size_t *o, const char *tag) { put(out, n, o, tag, strlen(tag)); }

/* Length of a dotted IPv4 address at s, or 0. */
static size_t ipv4_at(const char *s) {
    const char *p = s;
    for (int part = 0; part < 4; part++) {
        int d = 0, v = 0;
        while (isdigit((unsigned char)*p) && d < 4) { v = v * 10 + (*p++ - '0'); d++; }
        if (d < 1 || d > 3 || v > 255) return 0;
        if (part < 3) {
            if (*p != '.') return 0;
            p++;
        }
    }
    if (isdigit((unsigned char)*p) || (*p == '.' && isdigit((unsigned char)p[1]))) return 0;
    return (size_t)(p - s);
}

/* MAC (xx:xx:xx:xx:xx:xx, also with _ or -) or IPv6 (4+ colons, or "::" with digits),
 * including IPv4-mapped IPv6 such as ::ffff:192.0.2.55. */
static size_t hwaddr_at(const char *s) {
    int i = 0, pairs = 0;
    while (pairs < 6 && isxdigit((unsigned char)s[i]) && isxdigit((unsigned char)s[i + 1])) {
        pairs++;
        i += 2;
        if (pairs < 6 && (s[i] == ':' || s[i] == '_' || s[i] == '-')) i++;
        else break;
    }
    if (pairs == 6 && !isxdigit((unsigned char)s[i])) return (size_t)i;

    int colons = 0, digits = 0, dbl = 0, len = 0;
    while (isxdigit((unsigned char)s[len]) || s[len] == ':') {
        if (s[len] == ':') { colons++; if (s[len + 1] == ':') dbl = 1; }
        else digits++;
        len++;
    }
    if (digits >= 2 && (colons >= 4 || (dbl && colons >= 2))) {
        if (s[len] == '.') {
            int back = len;
            while (back > 0 && isdigit((unsigned char)s[back - 1])) back--;
            size_t v4 = ipv4_at(s + back);
            if (v4 > 0) return (size_t)back + v4;
        }
        return (size_t)len;
    }
    return 0;
}

/* A long run mixing letters and digits is taken for a token or key (including Base64/JWT),
 * skipping filesystem paths (tokens starting at or right after '/'). */
static size_t longkey_at(const char *s, int after_slash) {
    if (s[0] == '/' || after_slash) return 0;
    size_t len = 0;
    int alpha = 0, digit = 0, slashes = 0;
    while (isalnum((unsigned char)s[len]) || (s[len] && strchr("+_=-./", s[len]))) {
        if (isalpha((unsigned char)s[len])) alpha = 1;
        if (isdigit((unsigned char)s[len])) digit = 1;
        if (s[len] == '/') slashes++;
        len++;
    }
    if (len < 32 || !alpha || !digit) return 0;
    if (slashes >= 2 && !memchr(s, '=', len) && !memchr(s, '+', len)) return 0;
    return len;
}

static size_t auth_scheme_at(const char *s, size_t *prefix_len) {
    static const char *const prefs[] = { "bearer ", "basic ", "--authkey ", "--auth-key " };
    for (size_t k = 0; k < sizeof prefs / sizeof prefs[0]; k++) {
        size_t pl = strlen(prefs[k]);
        if (strncasecmp(s, prefs[k], pl) != 0) continue;
        size_t j = pl;
        while (s[j] == ' ' || s[j] == '\t') j++;
        if (!s[j] || s[j] == '"' || s[j] == '\'') continue;
        size_t end = j;
        while (s[end] && !strchr(" \t\"'<>,;", s[end])) end++;
        if (end > j) {
            if (prefix_len) *prefix_len = j;
            return end;
        }
    }
    return 0;
}

static size_t email_at(const char *s) {
    size_t i = 0;
    while (isalnum((unsigned char)s[i]) || (s[i] && strchr("._+-", s[i]))) i++;
    if (i == 0 || s[i] != '@') return 0;
    size_t j = i + 1;
    int dot = 0;
    while (isalnum((unsigned char)s[j]) || s[j] == '.' || s[j] == '-') dot |= (s[j++] == '.');
    return (dot && j > i + 3) ? j : 0;
}

/* Tailnet and LAN host names. */
static size_t host_at(const char *s) {
    size_t len = 0;
    while (isalnum((unsigned char)s[len]) || s[len] == '.' || s[len] == '-') len++;
    while (len && s[len - 1] == '.') len--;
    static const char *const suf[] = { ".ts.net", ".local", ".lan", ".home.arpa", ".internal", ".localdomain" };
    for (size_t i = 0; i < sizeof suf / sizeof suf[0]; i++) {
        size_t l = strlen(suf[i]);
        if (len > l && strncasecmp(s + len - l, suf[i], l) == 0) return len;
    }
    return 0;
}

void diag_redact(const char *in, char *out, size_t n, DiagStats *st) {
    if (!out || n == 0) return;
    out[0] = '\0';
    if (!in) return;

    size_t cut = strlen(in);
    for (size_t k = 0; k < sizeof k_secret_keys / sizeof k_secret_keys[0]; k++) {
        const char *key = k_secret_keys[k];
        size_t klen = strlen(key);
        int is_short = is_short_key(key);
        const char *p = in;
        const char *hit;
        while ((hit = strcasestr(p, key)) != NULL) {
            if (is_short && hit > in && word_char(hit[-1])) {
                p = hit + 1;
                continue;
            }
            const char *val = value_after_key(hit + klen, is_short);
            if (val && (size_t)(val - in) < cut) cut = (size_t)(val - in);
            p = hit + 1;
        }
    }

    size_t o = 0, i = 0;
    while (i < cut) {
        const char *s = in + i;
        int start = (i == 0) || !isalnum((unsigned char)in[i - 1]);
        size_t len, plen = 0;
        if (start && (len = auth_scheme_at(s, &plen)) != 0) {
            put(out, n, &o, s, plen);
            put_tag(out, n, &o, "[removed]");
            if (st) st->secrets++;
            i += len;
            continue;
        }
        if (strncmp(s, "://", 3) == 0) {          /* the whole rest of the URL goes */
            size_t j = 3;
            while (s[j] && !strchr(" \t\"'<>", s[j])) j++;
            if (j > 3 && s[3] != '/') {
                put_tag(out, n, &o, "://[url]");
                if (st) st->addresses++;
                i += j;
                continue;
            }
        }
        if (start && (len = ipv4_at(s)) != 0) {
            if (strncmp(s, "127.", 4) != 0 && strncmp(s, "0.0.0.0", len) != 0) {
                put_tag(out, n, &o, "[ip]");
                if (st) st->addresses++;
            } else put(out, n, &o, s, len);
            i += len;
            continue;
        }
        if (start && (len = hwaddr_at(s)) != 0) {
            put_tag(out, n, &o, "[mac]");
            if (st) st->addresses++;
            i += len;
            continue;
        }
        if (start && (len = email_at(s)) != 0) {
            put_tag(out, n, &o, "[email]");
            if (st) st->secrets++;
            i += len;
            continue;
        }
        if (start && (len = host_at(s)) != 0) {
            put_tag(out, n, &o, "[host]");
            if (st) st->addresses++;
            i += len;
            continue;
        }
        if (start && (len = longkey_at(s, i > 0 && in[i - 1] == '/')) != 0) {
            put_tag(out, n, &o, "[token]");
            if (st) st->secrets++;
            i += len;
            continue;
        }
        put(out, n, &o, s, 1);
        i++;
    }
    if (in[cut]) {
        put_tag(out, n, &o, "[removed]");
        if (st) st->secrets++;
    }
}

/* ---------- collecting ---------- */
typedef struct {
    FILE      *f;
    DiagStats *st;
} Report;

static void section(Report *r, const char *title) { fprintf(r->f, "\n===== %s =====\n", title); }

static void emit(Report *r, char *line) {
    char clean[LINE_MAX_LEN];
    line[strcspn(line, "\r\n")] = '\0';
    diag_redact(line, clean, sizeof clean, r->st);
    fputs(clean, r->f);
    fputc('\n', r->f);
}

/* The whole file, or only its last TAIL_BYTES. Regular files only: links are not followed. */
static void add_file(Report *r, const char *root, const char *rel) {
    char path[512], line[LINE_MAX_LEN];
    struct stat st;
    if (snprintf(path, sizeof path, "%s/%s", root, rel) >= (int)sizeof path) return;
    if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode)) return;
    FILE *in = fopen(path, "r");
    if (!in) return;
    section(r, rel);
    if (st.st_size > TAIL_BYTES && fseek(in, -(long)TAIL_BYTES, SEEK_END) == 0) {
        int c;
        while ((c = fgetc(in)) != EOF && c != '\n') {}   /* drop the partial first line */
    }
    while (fgets(line, sizeof line, in)) {
        size_t ll = strlen(line);
        int truncated = 0;
        if (ll == sizeof line - 1 && line[ll - 1] != '\n') {
            truncated = 1;
            int ch;
            while ((ch = fgetc(in)) != EOF && ch != '\n') {}
        }
        emit(r, line);
        if (truncated) fputs("[truncated]\n", r->f);
    }
    fclose(in);
}

/* Process names only: command lines can carry passwords. */
static void add_processes(Report *r, const char *sysroot) {
    char dir[256], path[320], name[64];
    snprintf(dir, sizeof dir, "%s/proc", sysroot);
    DIR *d = opendir(dir);
    if (!d) return;
    section(r, "processes");
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        snprintf(path, sizeof path, "%s/%.32s/comm", dir, de->d_name);
        FILE *in = fopen(path, "r");
        if (!in) continue;
        if (fgets(name, sizeof name, in)) {
            name[strcspn(name, "\r\n")] = '\0';
            fprintf(r->f, "%s %s\n", de->d_name, name);
        }
        fclose(in);
    }
    closedir(d);
}

int diag_export(const char *sdroot, const char *sysroot, time_t now,
                char *out_path, size_t path_n, DiagStats *st) {
    static const char *const sd_files[] = {
        "System/bricktodap/VERSION",
        "System/bricktodap/led.conf",
        "System/bricktodap/power.conf",
        "System/bricktodap/input.conf",
        "System/bricktodap/charge.conf",
        "System/bricktodap/gamepad.conf",
        "System/bricktodap/btsink.conf",
        "System/bricktodap/home_cards.conf",
        "Apps/SonataBrick/settings.cfg",
        "System/bricktodap/install.log",
        "Apps/SonataBrick/app.log",
        "Apps/Kikoeru/app.log",
        "Apps/Jellyfin/app.log",
    };
    static const char *const sys_files[] = {
        "etc/version", "proc/version", "proc/meminfo",
        "tmp/bricktodap.log", "tmp/kikoeru.log", "tmp/powertuner_daemon.log",
        "tmp/brick_idle.log", "tmp/brick_osd.log", "tmp/btaudio_daemon.log",
        "tmp/btaudio_bluealsa.log", "tmp/btaudio_pair.log", "tmp/usbaudio_daemon.log",
        "tmp/tailscaled.log",
    };
    DiagStats local = { 0, 0 };
    if (!st) st = &local;
    st->secrets = st->addresses = 0;
    if (!sdroot || !sysroot || !out_path || path_n == 0) return -1;

    char dir[400], stamp[32];
    struct tm tm;
    if (!localtime_r(&now, &tm) || !strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm)) return -1;
    snprintf(dir, sizeof dir, "%s/System/bricktodap/diag", sdroot);
    (void)mkdir(dir, 0755);
    if (snprintf(out_path, path_n, "%s/diag-%s.txt", dir, stamp) >= (int)path_n) return -1;
    char tmp_path[640];
    if (snprintf(tmp_path, sizeof tmp_path, "%s.tmp.%ld", out_path, (long)getpid()) >= (int)sizeof tmp_path) return -1;
    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (fd < 0) return -1;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); unlink(tmp_path); return -1; }

    Report r = { f, st };
    fprintf(f, "BrickToDAP diagnostic report %s\n", stamp);
    for (size_t i = 0; i < sizeof sd_files / sizeof sd_files[0]; i++) add_file(&r, sdroot, sd_files[i]);
    for (size_t i = 0; i < sizeof sys_files / sizeof sys_files[0]; i++)
        add_file(&r, sysroot[0] ? sysroot : "", sys_files[i]);
    add_processes(&r, sysroot);
    fprintf(f, "\n===== end: %d secrets and %d addresses removed =====\n", st->secrets, st->addresses);
    int bad = ferror(f);
    if (fflush(f) != 0) bad = 1;
    if (!bad) (void)fsync(fileno(f));
    if (fclose(f) != 0 || bad || rename(tmp_path, out_path) != 0) {
        unlink(tmp_path);
        return -1;
    }
    return 0;
}
