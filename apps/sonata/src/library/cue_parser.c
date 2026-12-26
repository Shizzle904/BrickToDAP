#define _GNU_SOURCE
#include "cue_parser.h"
#include "cue_enc_tables.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static void clean_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < cap; i++) {
        char c = src[i];
        if (c == '\t' || c == '\r' || c == '\n') c = ' ';
        dst[j++] = c;
    }
    dst[j] = '\0';
}

static const char *skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t') p++;
    return p;
}

static void rtrim_ws(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) {
        s[--n] = '\0';
    }
}

/* Extracts either a quoted token "..." or an unquoted token up to whitespace. */
static const char *extract_arg(const char *p, char *out, size_t cap) {
    p = skip_ws(p);
    if (!out || cap == 0) return p;
    out[0] = '\0';
    if (!*p) return p;
    if (*p == '"') {
        p++;
        size_t j = 0;
        while (*p) {
            if (*p == '"' && p[1] == '"') {
                if (j + 1 < cap) out[j++] = '"';
                p += 2;
                continue;
            }
            if (*p == '"') {
                p++;
                break;
            }
            if (j + 1 < cap) out[j++] = (*p == '\t' || *p == '\r' || *p == '\n') ? ' ' : *p;
            p++;
        }
        out[j] = '\0';
        return p;
    }
    size_t j = 0;
    while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
        if (j + 1 < cap) out[j++] = *p;
        p++;
    }
    out[j] = '\0';
    return p;
}

/* Extracts a quoted value or the remainder of the line (trimmed). */
static void extract_rest(const char *p, char *out, size_t cap) {
    p = skip_ws(p);
    if (!out || cap == 0) return;
    if (*p == '"') {
        (void)extract_arg(p, out, cap);
        return;
    }
    clean_copy(out, cap, p);
    rtrim_ws(out);
}

/* Normalize a FILE directive value to a safe basename (no directory traversal). */
static void sanitize_cue_filename(const char *raw, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!raw || !raw[0]) return;

    const char *base = raw;
    for (const char *p = raw; *p; p++) {
        if (*p == '/' || *p == '\\') base = p + 1;
    }
    if (!base[0] || strcmp(base, ".") == 0 || strcmp(base, "..") == 0) return;
    if (strstr(base, "..") != NULL) return;
    clean_copy(out, cap, base);
    rtrim_ws(out);
}

int cue_parse_time_ms(const char *ts, uint32_t *out_ms) {
    if (!ts || !out_ms) return -1;
    ts = skip_ws(ts);
    if (!isdigit((unsigned char)*ts)) return -1;

    char *end = NULL;
    long mins = strtol(ts, &end, 10);
    if (!end || end == ts || *end != ':' || mins < 0 || mins > 9999) return -1;

    const char *p = end + 1;
    if (!isdigit((unsigned char)*p)) return -1;
    long secs = strtol(p, &end, 10);
    if (!end || end == p || *end != ':' || secs < 0 || secs > 59) return -1;

    p = end + 1;
    if (!isdigit((unsigned char)*p)) return -1;
    long frames = strtol(p, &end, 10);
    if (!end || end == p || frames < 0 || frames > 74) return -1;
    if (*end != '\0' && *end != ' ' && *end != '\t' && *end != '\r' && *end != '\n') return -1;

    uint64_t total_sec = (uint64_t)mins * 60u + (uint64_t)secs;
    uint64_t frac_ms = ((uint64_t)frames * 1000u + 37u) / 75u;
    uint64_t ms = total_sec * 1000u + frac_ms;
    if (ms >= (uint64_t)CUE_NO_TIME) return -1;
    *out_ms = (uint32_t)ms;
    return 0;
}

static int kw_match(const char *line, const char *kw, const char **rest) {
    size_t n = strlen(kw);
    if (strncasecmp(line, kw, n) != 0) return 0;
    if (line[n] != '\0' && line[n] != ' ' && line[n] != '\t') return 0;
    if (rest) *rest = skip_ws(line + n);
    return 1;
}

static void append_utf8(char *dst, size_t *pos, uint32_t cp) {
    if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) cp = 0xFFFDu;
    size_t p = *pos;
    if (cp < 0x80u) {
        dst[p++] = (char)cp;
    } else if (cp < 0x800u) {
        dst[p++] = (char)(0xC0u | (cp >> 6));
        dst[p++] = (char)(0x80u | (cp & 0x3Fu));
    } else if (cp < 0x10000u) {
        dst[p++] = (char)(0xE0u | (cp >> 12));
        dst[p++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        dst[p++] = (char)(0x80u | (cp & 0x3Fu));
    } else {
        dst[p++] = (char)(0xF0u | (cp >> 18));
        dst[p++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        dst[p++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        dst[p++] = (char)(0x80u | (cp & 0x3Fu));
    }
    *pos = p;
}

static int is_valid_utf8(const unsigned char *s, size_t len) {
    size_t i = 0;
    while (i < len) {
        unsigned char b0 = s[i];
        if (b0 < 0x80u) {
            i++;
        } else if ((b0 & 0xE0u) == 0xC0u) {
            if (i + 1 >= len) return 0;
            unsigned char b1 = s[i + 1];
            if ((b1 & 0xC0u) != 0x80u) return 0;
            uint32_t cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(b1 & 0x3Fu);
            if (cp < 0x80u) return 0;
            i += 2;
        } else if ((b0 & 0xF0u) == 0xE0u) {
            if (i + 2 >= len) return 0;
            unsigned char b1 = s[i + 1], b2 = s[i + 2];
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return 0;
            uint32_t cp = ((uint32_t)(b0 & 0x0Fu) << 12) |
                          ((uint32_t)(b1 & 0x3Fu) << 6) |
                          (uint32_t)(b2 & 0x3Fu);
            if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return 0;
            i += 3;
        } else if ((b0 & 0xF8u) == 0xF0u) {
            if (i + 3 >= len) return 0;
            unsigned char b1 = s[i + 1], b2 = s[i + 2], b3 = s[i + 3];
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return 0;
            uint32_t cp = ((uint32_t)(b0 & 0x07u) << 18) |
                          ((uint32_t)(b1 & 0x3Fu) << 12) |
                          ((uint32_t)(b2 & 0x3Fu) << 6) |
                          (uint32_t)(b3 & 0x3Fu);
            if (cp < 0x10000u || cp > 0x10FFFFu) return 0;
            i += 4;
        } else {
            return 0;
        }
    }
    return 1;
}

static int decode_utf16_bom(const unsigned char *s, size_t len, int is_be,
                            char **out_buf, size_t *out_len) {
    if (len < 2) return -1;
    size_t body = len - 2;
    size_t units = body / 2;
    /* Each UTF-16 code unit produces at most 3 UTF-8 bytes; surrogate pair (2 units) -> 4 bytes. */
    size_t cap = units * 3u + 8u;
    char *dst = (char *)malloc(cap);
    if (!dst) return -1;
    size_t pos = 0;
    size_t i = 2;
    while (i + 1 < len) {
        uint32_t u1 = is_be
            ? (((uint32_t)s[i] << 8) | (uint32_t)s[i + 1])
            : ((uint32_t)s[i] | ((uint32_t)s[i + 1] << 8));
        i += 2;
        if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
            if (i + 1 < len) {
                uint32_t u2 = is_be
                    ? (((uint32_t)s[i] << 8) | (uint32_t)s[i + 1])
                    : ((uint32_t)s[i] | ((uint32_t)s[i + 1] << 8));
                if (u2 >= 0xDC00u && u2 <= 0xDFFFu) {
                    i += 2;
                    uint32_t cp = 0x10000u + (((u1 - 0xD800u) << 10) | (u2 - 0xDC00u));
                    append_utf8(dst, &pos, cp);
                } else {
                    append_utf8(dst, &pos, 0xFFFDu);
                }
            } else {
                append_utf8(dst, &pos, 0xFFFDu);
            }
        } else if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
            append_utf8(dst, &pos, 0xFFFDu);
        } else {
            append_utf8(dst, &pos, u1);
        }
    }
    if (i < len) append_utf8(dst, &pos, 0xFFFDu);
    dst[pos] = '\0';
    *out_buf = dst;
    if (out_len) *out_len = pos;
    return 0;
}

static uint16_t sjis_lookup(unsigned char b1, unsigned char b2) {
    int row = -1;
    if (b1 >= 0x81u && b1 <= 0x9Fu) row = (int)(b1 - 0x81u);
    else if (b1 >= 0xE0u && b1 <= 0xFCu) row = 31 + (int)(b1 - 0xE0u);
    if (row < 0 || b2 < CUE_SJIS_TRAIL_MIN || b2 > CUE_SJIS_TRAIL_MAX || b2 == 0x7Fu) return 0u;
    return k_sjis_to_ucs2[row * CUE_SJIS_TRAIL_CNT + (int)(b2 - CUE_SJIS_TRAIL_MIN)];
}

static uint16_t gbk_lookup(unsigned char b1, unsigned char b2) {
    if (b1 < CUE_GBK_LEAD_MIN || b1 > CUE_GBK_LEAD_MAX) return 0u;
    if (b2 < CUE_GBK_TRAIL_MIN || b2 > CUE_GBK_TRAIL_MAX || b2 == 0x7Fu) return 0u;
    return k_gbk_to_ucs2[(int)(b1 - CUE_GBK_LEAD_MIN) * CUE_GBK_TRAIL_CNT + (int)(b2 - CUE_GBK_TRAIL_MIN)];
}

static void score_and_convert_cjk(const unsigned char *s, size_t len, int use_sjis,
                                  size_t *out_err, int *out_score, char *dst, size_t *out_pos) {
    size_t err = 0;
    int score = 0;
    size_t pos = 0;
    size_t i = 0;

    while (i < len) {
        unsigned char b = s[i];
        if (b < 0x80u) {
            if (dst) dst[pos++] = (char)b;
            i++;
            continue;
        }
        if (use_sjis) {
            if (b >= 0xA1u && b <= 0xDFu) {
                /* Half-width katakana overlaps GBK lead/trail range: valid (no err), neutral score. */
                if (dst) append_utf8(dst, &pos, 0xFF61u + (uint32_t)(b - 0xA1u));
                i++;
                continue;
            }
            if ((b >= 0x81u && b <= 0x9Fu) || (b >= 0xE0u && b <= 0xFCu)) {
                if (i + 1 < len) {
                    unsigned char b2 = s[i + 1];
                    uint16_t cp = sjis_lookup(b, b2);
                    if (cp != 0u) {
                        if (cp >= 0xE000u && cp <= 0xF8FFu) {
                            score -= 4;
                        } else if (cp >= 0x3040u && cp <= 0x30FFu) {
                            score += 6;
                        } else if (((b >= 0x88u && b <= 0x97u) || (b == 0x98u && b2 <= 0x72u)) &&
                                   cp >= 0x4E00u && cp <= 0x9FFFu) {
                            score += 4;
                        } else if ((cp >= 0x3000u && cp <= 0x303Fu) || (cp >= 0xFF00u && cp <= 0xFFEFu)) {
                            score += 2;
                        } else if (cp >= 0x4E00u && cp <= 0x9FFFu) {
                            score += 1;
                        }
                        if (dst) append_utf8(dst, &pos, cp);
                        i += 2;
                        continue;
                    }
                }
            }
            err++;
            if (dst) append_utf8(dst, &pos, 0xFFFDu);
            i++;
        } else {
            if (b >= CUE_GBK_LEAD_MIN && b <= CUE_GBK_LEAD_MAX && i + 1 < len) {
                unsigned char b2 = s[i + 1];
                uint16_t cp = gbk_lookup(b, b2);
                if (cp != 0u) {
                    if (cp >= 0xE000u && cp <= 0xF8FFu) {
                        score -= 4;
                    } else if (b >= 0xB0u && b <= 0xD7u && b2 >= 0xA1u && b2 <= 0xFEu &&
                               cp >= 0x4E00u && cp <= 0x9FFFu) {
                        score += 4;
                    } else if (b >= 0xD8u && b <= 0xF7u && b2 >= 0xA1u && b2 <= 0xFEu &&
                               cp >= 0x4E00u && cp <= 0x9FFFu) {
                        score += 2;
                    } else if (b >= 0xA1u && b <= 0xA9u && b2 >= 0xA1u && b2 <= 0xFEu) {
                        score += 2;
                    }
                    if (dst) append_utf8(dst, &pos, cp);
                    i += 2;
                    continue;
                }
            }
            err++;
            if (dst) append_utf8(dst, &pos, 0xFFFDu);
            i++;
        }
    }

    if (out_err) *out_err = err;
    if (out_score) *out_score = score;
    if (out_pos) *out_pos = pos;
}

int cue_decode_to_utf8(const char *src, size_t len, char **out_buf, size_t *out_len) {
    if (!src || !out_buf) return -1;
    *out_buf = NULL;
    if (out_len) *out_len = 0;

    const unsigned char *s = (const unsigned char *)src;
    if (len == 0) {
        char *empty = (char *)malloc(1u);
        if (!empty) return -1;
        empty[0] = '\0';
        *out_buf = empty;
        return 0;
    }

    /* Layer 1: UTF-16 LE/BE BOM */
    if (len >= 2 && s[0] == 0xFFu && s[1] == 0xFEu) {
        return decode_utf16_bom(s, len, 0, out_buf, out_len);
    }
    if (len >= 2 && s[0] == 0xFEu && s[1] == 0xFFu) {
        return decode_utf16_bom(s, len, 1, out_buf, out_len);
    }

    /* Layer 2: Strict UTF-8 fast-path (skip optional UTF-8 BOM) */
    size_t skip = 0;
    if (len >= 3 && s[0] == 0xEFu && s[1] == 0xBBu && s[2] == 0xBFu) skip = 3;
    if (is_valid_utf8(s + skip, len - skip)) {
        size_t n = len - skip;
        char *dst = (char *)malloc(n + 1u);
        if (!dst) return -1;
        if (n > 0) memcpy(dst, s + skip, n);
        dst[n] = '\0';
        *out_buf = dst;
        if (out_len) *out_len = n;
        return 0;
    }

    /* Layer 3: Auto-detect Shift-JIS (CP932) vs GBK (CP936) and transcode */
    size_t sjis_err = 0, gbk_err = 0;
    int sjis_score = 0, gbk_score = 0;
    score_and_convert_cjk(s, len, 1, &sjis_err, &sjis_score, NULL, NULL);
    score_and_convert_cjk(s, len, 0, &gbk_err, &gbk_score, NULL, NULL);

    int use_sjis = 0;
    if (sjis_err < gbk_err) use_sjis = 1;
    else if (sjis_err == gbk_err && sjis_score > gbk_score) use_sjis = 1;

    /* Any single byte expands to at most 3 UTF-8 bytes (BMP or U+FFFD). */
    char *dst = (char *)malloc(len * 3u + 4u);
    if (!dst) return -1;
    size_t out_pos = 0;
    score_and_convert_cjk(s, len, use_sjis, NULL, NULL, dst, &out_pos);
    dst[out_pos] = '\0';
    *out_buf = dst;
    if (out_len) *out_len = out_pos;
    return 0;
}

int cue_parse_buffer(const char *buf, size_t len, CueSheet *out) {
    if (!buf || !out) return -1;
    memset(out, 0, sizeof(*out));
    if (len == 0 || len > CUE_MAX_FILE_BYTES) return -1;

    char *utf8_buf = NULL;
    size_t utf8_len = 0;
    if (cue_decode_to_utf8(buf, len, &utf8_buf, &utf8_len) != 0 || !utf8_buf) {
        return -1;
    }
    const char *src = utf8_buf;
    size_t slen = utf8_len;
    size_t pos = 0;

    char cur_file[256] = "";
    int in_track = 0;
    int in_audio_track = 0;
    int has_index01 = 0;
    CueTrack cur;
    memset(&cur, 0, sizeof(cur));
    cur.pregap_ms = CUE_NO_TIME;

    while (pos < slen) {
        size_t eol = pos;
        while (eol < slen && src[eol] != '\n' && src[eol] != '\r') eol++;
        size_t llen = eol - pos;
        char line[1024];
        if (llen >= sizeof(line)) llen = sizeof(line) - 1;
        memcpy(line, src + pos, llen);
        line[llen] = '\0';

        pos = eol;
        if (pos < slen && src[pos] == '\r') pos++;
        if (pos < slen && src[pos] == '\n') pos++;

        const char *s = skip_ws(line);
        if (!*s) continue;

        const char *arg = NULL;
        if (kw_match(s, "REM", &arg)) {
            const char *sub = NULL;
            if (!in_track) {
                if (kw_match(arg, "DATE", &sub)) extract_rest(sub, out->date, sizeof(out->date));
                else if (kw_match(arg, "GENRE", &sub)) extract_rest(sub, out->genre, sizeof(out->genre));
            }
            continue;
        }

        if (kw_match(s, "FILE", &arg)) {
            if (in_audio_track && has_index01 && cur.file[0] && out->ntracks < CUE_MAX_TRACKS) {
                out->tracks[out->ntracks++] = cur;
            }
            in_track = 0;
            in_audio_track = 0;
            has_index01 = 0;
            char raw_fn[512];
            (void)extract_arg(arg, raw_fn, sizeof(raw_fn));
            sanitize_cue_filename(raw_fn, cur_file, sizeof(cur_file));
            continue;
        }

        if (kw_match(s, "TRACK", &arg)) {
            if (in_audio_track && has_index01 && cur.file[0] && out->ntracks < CUE_MAX_TRACKS) {
                out->tracks[out->ntracks++] = cur;
            }
            in_track = 1;
            in_audio_track = 0;
            has_index01 = 0;
            memset(&cur, 0, sizeof(cur));
            cur.pregap_ms = CUE_NO_TIME;

            char num_s[16], kind_s[32];
            arg = extract_arg(arg, num_s, sizeof(num_s));
            (void)extract_arg(arg, kind_s, sizeof(kind_s));
            long tno = strtol(num_s, NULL, 10);
            if (tno >= 1 && tno <= CUE_MAX_TRACKS && strcasecmp(kind_s, "AUDIO") == 0 && cur_file[0]) {
                in_audio_track = 1;
                cur.track_no = (uint16_t)tno;
                snprintf(cur.file, sizeof(cur.file), "%s", cur_file);
            }
            continue;
        }

        if (kw_match(s, "TITLE", &arg)) {
            if (!in_track) {
                extract_rest(arg, out->title, sizeof(out->title));
            } else if (in_audio_track) {
                extract_rest(arg, cur.title, sizeof(cur.title));
            }
            continue;
        }

        if (kw_match(s, "PERFORMER", &arg)) {
            if (!in_track) {
                extract_rest(arg, out->performer, sizeof(out->performer));
            } else if (in_audio_track) {
                extract_rest(arg, cur.artist, sizeof(cur.artist));
            }
            continue;
        }

        if (kw_match(s, "INDEX", &arg) && in_audio_track) {
            char idx_s[16], ts_s[32];
            arg = extract_arg(arg, idx_s, sizeof(idx_s));
            (void)extract_arg(arg, ts_s, sizeof(ts_s));
            long idx_no = strtol(idx_s, NULL, 10);
            uint32_t ms = 0;
            if (cue_parse_time_ms(ts_s, &ms) == 0) {
                if (idx_no == 0) {
                    cur.pregap_ms = ms;
                } else if (idx_no == 1) {
                    cur.start_ms = ms;
                    has_index01 = 1;
                }
            }
            continue;
        }
    }

    if (in_audio_track && has_index01 && cur.file[0] && out->ntracks < CUE_MAX_TRACKS) {
        out->tracks[out->ntracks++] = cur;
    }

    /* Post-process defaults and track end boundaries per physical FILE. */
    for (int i = 0; i < out->ntracks; i++) {
        CueTrack *t = &out->tracks[i];
        if (!t->album[0]) snprintf(t->album, sizeof(t->album), "%s", out->title);
        if (!t->albumartist[0]) snprintf(t->albumartist, sizeof(t->albumartist), "%s", out->performer);
        if (!t->artist[0]) snprintf(t->artist, sizeof(t->artist), "%s", out->performer);
        if (!t->title[0]) snprintf(t->title, sizeof(t->title), "Track %02u", (unsigned)t->track_no);

        t->end_ms = 0u;
        if (i + 1 < out->ntracks) {
            const CueTrack *nx = &out->tracks[i + 1];
            if (strcasecmp(t->file, nx->file) == 0) {
                uint32_t boundary = (nx->pregap_ms != CUE_NO_TIME && nx->pregap_ms >= t->start_ms)
                                        ? nx->pregap_ms
                                        : nx->start_ms;
                if (boundary > t->start_ms) t->end_ms = boundary;
            }
        }
    }

    free(utf8_buf);
    return out->ntracks;
}

int cue_parse_file(const char *cue_path, CueSheet *out) {
    if (!cue_path || !cue_path[0] || !out) return -1;
    struct stat st;
    if (stat(cue_path, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size <= 0 || st.st_size > CUE_MAX_FILE_BYTES) {
        return -1;
    }
    FILE *f = fopen(cue_path, "rb");
    if (!f) return -1;
    size_t sz = (size_t)st.st_size;
    char *buf = (char *)malloc(sz + 1u);
    if (!buf) {
        fclose(f);
        return -1;
    }
    size_t nr = fread(buf, 1, sz, f);
    fclose(f);
    buf[nr] = '\0';
    int n = cue_parse_buffer(buf, nr, out);
    free(buf);
    return n;
}

static int is_reg_file(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static int try_join_file(const char *dir, const char *name, char *out, size_t out_sz) {
    if (!dir || !name || !name[0] || strstr(name, "..") != NULL) return -1;
    int n = snprintf(out, out_sz, "%s/%s", dir, name);
    if (n < 0 || (size_t)n >= out_sz) return -1;
    return is_reg_file(out) ? 0 : -1;
}

static void extract_stem(const char *filename, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!filename) return;
    const char *sl = strrchr(filename, '/');
    const char *base = sl ? sl + 1 : filename;
    const char *dot = strrchr(base, '.');
    size_t len = dot ? (size_t)(dot - base) : strlen(base);
    if (len >= cap) len = cap - 1;
    memcpy(out, base, len);
    out[len] = '\0';
}

static int find_in_dir_ci(const char *dir, const char *target_name, char *out, size_t out_sz) {
    DIR *d = opendir(dir);
    if (!d) return -1;
    struct dirent *de;
    int found = -1;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        if (strcasecmp(de->d_name, target_name) == 0) {
            if (try_join_file(dir, de->d_name, out, out_sz) == 0) {
                found = 0;
                break;
            }
        }
    }
    closedir(d);
    return found;
}

static int find_by_stem_fallback(const char *dir, const char *stem, char *out, size_t out_sz) {
    static const char *const k_exts[] = {
        "flac", "wav", "ape", "wv", "m4a", "mp3", "ogg", "opus", NULL
    };
    if (!stem || !stem[0]) return -1;
    char cand[300];
    for (int i = 0; k_exts[i]; i++) {
        if (snprintf(cand, sizeof(cand), "%s.%s", stem, k_exts[i]) >= (int)sizeof(cand)) continue;
        if (try_join_file(dir, cand, out, out_sz) == 0) return 0;
    }
    /* Case-insensitive directory scan for uppercase extensions such as .FLAC / .WAV */
    DIR *d = opendir(dir);
    if (!d) return -1;
    size_t slen = strlen(stem);
    struct dirent *de;
    int found = -1;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        const char *dot = strrchr(de->d_name, '.');
        if (!dot || (size_t)(dot - de->d_name) != slen) continue;
        if (strncasecmp(de->d_name, stem, slen) != 0) continue;
        for (int i = 0; k_exts[i]; i++) {
            if (strcasecmp(dot + 1, k_exts[i]) == 0) {
                if (try_join_file(dir, de->d_name, out, out_sz) == 0) {
                    found = 0;
                    break;
                }
            }
        }
        if (found == 0) break;
    }
    closedir(d);
    return found;
}

int cue_resolve_audio_path(const char *cue_path, const char *cue_file_field,
                           char *out_path, size_t out_sz) {
    if (!cue_path || !cue_path[0] || !out_path || out_sz == 0) return -1;
    out_path[0] = '\0';

    char dir[512];
    const char *sl = strrchr(cue_path, '/');
    if (sl && sl > cue_path) {
        size_t dlen = (size_t)(sl - cue_path);
        if (dlen >= sizeof(dir)) return -1;
        memcpy(dir, cue_path, dlen);
        dir[dlen] = '\0';
    } else if (sl == cue_path) {
        snprintf(dir, sizeof(dir), "/");
    } else {
        snprintf(dir, sizeof(dir), ".");
    }

    char safe_name[256];
    sanitize_cue_filename(cue_file_field, safe_name, sizeof(safe_name));
    if (safe_name[0]) {
        if (try_join_file(dir, safe_name, out_path, out_sz) == 0) return 0;
        if (find_in_dir_ci(dir, safe_name, out_path, out_sz) == 0) return 0;

        char file_stem[256];
        extract_stem(safe_name, file_stem, sizeof(file_stem));
        if (find_by_stem_fallback(dir, file_stem, out_path, out_sz) == 0) return 0;
    }

    char cue_stem[256];
    extract_stem(cue_path, cue_stem, sizeof(cue_stem));
    if (find_by_stem_fallback(dir, cue_stem, out_path, out_sz) == 0) return 0;

    return -1;
}

double cue_track_duration(const Song *s, double file_dur_s) {
    if (!s || !song_is_cue(s)) return file_dur_s > 0.0 ? file_dur_s : 0.0;
    double start_s = (double)s->cue_start_ms / 1000.0;
    if (s->cue_end_ms > s->cue_start_ms) {
        double d = (double)(s->cue_end_ms - s->cue_start_ms) / 1000.0;
        if (file_dur_s > 0.0 && start_s + d > file_dur_s) {
            double rem = file_dur_s - start_s;
            return rem > 0.0 ? rem : 0.0;
        }
        return d;
    }
    if (file_dur_s > start_s) return file_dur_s - start_s;
    return 0.0;
}

int cue_can_gapless_continue(const Song *cur, const Song *next,
                             int repeat_mode, int stop_after_active) {
    if (!cur || !next) return 0;
    if (repeat_mode == 2 || stop_after_active) return 0;
    if (!song_is_cue(cur) || !song_is_cue(next)) return 0;
    if (cur->cue_end_ms == 0u) return 0;
    if (strcmp(cur->path, next->path) != 0) return 0;
    int64_t diff = (int64_t)next->cue_start_ms - (int64_t)cur->cue_end_ms;
    if (diff < 0) diff = -diff;
    return diff <= 20 ? 1 : 0;
}
