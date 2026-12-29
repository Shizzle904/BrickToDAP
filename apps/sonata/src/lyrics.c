#define _GNU_SOURCE
#include "lyrics.h"
#include "library/cue_enc_tables.h"
#include "library/big5_enc_table.h"

#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <libavformat/avformat.h>
#include <libavutil/dict.h>

#define LRC_MAX_FILE_BYTES (512 * 1024)
#define LRC_MAX_LINES      4096

void lyrics_free(Lyrics *l) {
    if (!l) return;
    if (l->lines) {
        for (int i = 0; i < l->count; i++) {
            free(l->lines[i].text);
            free(l->lines[i].trans);
        }
        free(l->lines);
    }
    memset(l, 0, sizeof(*l));
}

static void trim_ws(char *s) {
    if (!s) return;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == ' ' || s[n - 1] == '\t')) {
        s[--n] = '\0';
    }
    char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
}

/* ---------- zero-dependency UTF-8 / UTF-16 / Shift-JIS / GBK / Big5 decoding ---------- */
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

static char *decode_utf16_bom(const unsigned char *raw, size_t len, int be, size_t *out_len) {
    size_t cap = (len / 2) * 3 + 8;
    char *out = malloc(cap);
    if (!out) return NULL;
    size_t oi = 0;
    size_t i = 2;
    while (i + 1 < len) {
        uint32_t u = be ? (((uint32_t)raw[i] << 8) | raw[i + 1])
                        : (((uint32_t)raw[i + 1] << 8) | raw[i]);
        i += 2;
        if (u >= 0xD800u && u <= 0xDBFFu && i + 1 < len) {
            uint32_t u2 = be ? (((uint32_t)raw[i] << 8) | raw[i + 1])
                             : (((uint32_t)raw[i + 1] << 8) | raw[i]);
            if (u2 >= 0xDC00u && u2 <= 0xDFFFu) {
                i += 2;
                u = 0x10000u + (((u - 0xD800u) << 10) | (u2 - 0xDC00u));
            } else {
                u = 0xFFFDu;
            }
        } else if (u >= 0xDC00u && u <= 0xDFFFu) {
            u = 0xFFFDu;
        }
        if (oi + 5 >= cap) break;
        append_utf8(out, &oi, u);
    }
    out[oi] = '\0';
    if (out_len) *out_len = oi;
    return out;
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

static uint16_t big5_lookup(unsigned char b1, unsigned char b2) {
    if (b1 < BIG5_LEAD_MIN || b1 > BIG5_LEAD_MAX) return 0u;
    int col = -1;
    if (b2 >= 0x40u && b2 <= 0x7Eu) col = (int)(b2 - 0x40u);
    else if (b2 >= 0xA1u && b2 <= 0xFEu) col = 63 + (int)(b2 - 0xA1u);
    if (col < 0) return 0u;
    return k_big5_to_ucs2[(int)(b1 - BIG5_LEAD_MIN) * BIG5_TRAIL_CNT + col];
}

enum { LRC_ENC_SJIS = 0, LRC_ENC_GBK = 1, LRC_ENC_BIG5 = 2 };

static void cjk_score_convert(const unsigned char *s, size_t len, int enc,
                              size_t *out_err, int *out_score, int *out_kana,
                              char *dst, size_t *out_pos) {
    size_t err = 0, pos = 0;
    int score = 0, kana = 0;
    for (size_t i = 0; i < len; ) {
        unsigned char b = s[i];
        if (b < 0x80u) {
            if (dst) dst[pos++] = (char)b;
            i++;
            continue;
        }
        if (enc == LRC_ENC_SJIS) {
            if (b >= 0xA1u && b <= 0xDFu) {
                if (dst) append_utf8(dst, &pos, 0xFF61u + (uint32_t)(b - 0xA1u));
                kana++;
                i++;
                continue;
            }
            if (((b >= 0x81u && b <= 0x9Fu) || (b >= 0xE0u && b <= 0xFCu)) && i + 1 < len) {
                unsigned char b2 = s[i + 1];
                uint16_t cp = sjis_lookup(b, b2);
                if (cp != 0u) {
                    if (cp >= 0xE000u && cp <= 0xF8FFu) score -= 4;
                    else if (cp >= 0x3040u && cp <= 0x30FFu) { score += 6; kana++; }
                    else if (((b >= 0x88u && b <= 0x97u) || (b == 0x98u && b2 <= 0x72u)) &&
                             cp >= 0x4E00u && cp <= 0x9FFFu) score += 4;
                    else if ((cp >= 0x3000u && cp <= 0x303Fu) || (cp >= 0xFF00u && cp <= 0xFFEFu)) score += 2;
                    else if (cp >= 0x4E00u && cp <= 0x9FFFu) score += 1;
                    if (dst) append_utf8(dst, &pos, cp);
                    i += 2;
                    continue;
                }
            }
        } else if (enc == LRC_ENC_GBK) {
            if (b >= CUE_GBK_LEAD_MIN && b <= CUE_GBK_LEAD_MAX && i + 1 < len) {
                unsigned char b2 = s[i + 1];
                uint16_t cp = gbk_lookup(b, b2);
                if (cp != 0u) {
                    if (cp >= 0xE000u && cp <= 0xF8FFu) score -= 4;
                    else if (b >= 0xB0u && b <= 0xD7u && b2 >= 0xA1u && b2 <= 0xFEu &&
                             cp >= 0x4E00u && cp <= 0x9FFFu) score += 4;
                    else if (b >= 0xD8u && b <= 0xF7u && b2 >= 0xA1u && b2 <= 0xFEu &&
                             cp >= 0x4E00u && cp <= 0x9FFFu) score += 2;
                    else if (b >= 0xA1u && b <= 0xA9u && b2 >= 0xA1u && b2 <= 0xFEu) score += 2;
                    if (dst) append_utf8(dst, &pos, cp);
                    i += 2;
                    continue;
                }
            }
        } else {
            if (b >= BIG5_LEAD_MIN && b <= BIG5_LEAD_MAX && i + 1 < len) {
                unsigned char b2 = s[i + 1];
                uint16_t cp = big5_lookup(b, b2);
                if (cp != 0u) {
                    if (cp >= 0xE000u && cp <= 0xF8FFu) score -= 4;
                    /* Big5 level-1 common Traditional Hanzi block: 0xA440..0xC67E */
                    else if (b >= 0xA4u && b <= 0xC6u && cp >= 0x4E00u && cp <= 0x9FFFu) score += 5;
                    else if (b >= 0xC9u && b <= 0xF9u && cp >= 0x4E00u && cp <= 0x9FFFu) score += 1;
                    else if (b >= 0xA1u && b <= 0xA3u) score += 2;
                    if (dst) append_utf8(dst, &pos, cp);
                    i += 2;
                    continue;
                }
            }
        }
        err++;
        if (dst) append_utf8(dst, &pos, 0xFFFDu);
        i++;
    }
    if (out_err) *out_err = err;
    if (out_score) *out_score = score;
    if (out_kana) *out_kana = kana;
    if (out_pos) *out_pos = pos;
}

int lyrics_decode_to_utf8(const char *src, size_t len, char **out_buf, size_t *out_len) {
    if (!src || !out_buf) return -1;
    *out_buf = NULL;
    if (out_len) *out_len = 0;

    const unsigned char *s = (const unsigned char *)src;
    if (len == 0) {
        char *empty = malloc(1);
        if (!empty) return -1;
        empty[0] = '\0';
        *out_buf = empty;
        return 0;
    }

    if (len >= 2 && s[0] == 0xFFu && s[1] == 0xFEu) {
        char *u = decode_utf16_bom(s, len, 0, out_len);
        if (!u) return -1;
        *out_buf = u;
        return 0;
    }
    if (len >= 2 && s[0] == 0xFEu && s[1] == 0xFFu) {
        char *u = decode_utf16_bom(s, len, 1, out_len);
        if (!u) return -1;
        *out_buf = u;
        return 0;
    }

    size_t skip = 0;
    if (len >= 3 && s[0] == 0xEFu && s[1] == 0xBBu && s[2] == 0xBFu) skip = 3;
    if (is_valid_utf8(s + skip, len - skip)) {
        size_t n = len - skip;
        char *dst = malloc(n + 1);
        if (!dst) return -1;
        if (n > 0) memcpy(dst, s + skip, n);
        dst[n] = '\0';
        *out_buf = dst;
        if (out_len) *out_len = n;
        return 0;
    }

    size_t errs[3];
    int scores[3], kana = 0;
    cjk_score_convert(s, len, LRC_ENC_SJIS, &errs[0], &scores[0], &kana, NULL, NULL);
    cjk_score_convert(s, len, LRC_ENC_GBK,  &errs[1], &scores[1], NULL,  NULL, NULL);
    cjk_score_convert(s, len, LRC_ENC_BIG5, &errs[2], &scores[2], NULL,  NULL, NULL);

    int best = LRC_ENC_GBK;
    for (int e = 0; e < 3; e++) {
        if (errs[e] < errs[best] || (errs[e] == errs[best] && scores[e] > scores[best])) {
            best = e;
        }
    }
    /* Bias toward Shift-JIS only if error-free/minimal and Japanese kana are present */
    if (kana > 0 && errs[LRC_ENC_SJIS] <= errs[best] && scores[LRC_ENC_SJIS] >= scores[best]) {
        best = LRC_ENC_SJIS;
    }

    char *dst = malloc(len * 3u + 4u);
    if (!dst) return -1;
    size_t out_pos = 0;
    cjk_score_convert(s, len, best, NULL, NULL, NULL, dst, &out_pos);
    dst[out_pos] = '\0';
    *out_buf = dst;
    if (out_len) *out_len = out_pos;
    return 0;
}

/* ---------- LRC parsing ---------- */
typedef struct {
    double time_sec;
    int    order;
    char  *text;
} RawLine;

static int cmp_raw_line(const void *a, const void *b) {
    const RawLine *x = (const RawLine *)a;
    const RawLine *y = (const RawLine *)b;
    if (x->time_sec < y->time_sec) return -1;
    if (x->time_sec > y->time_sec) return 1;
    return (x->order > y->order) - (x->order < y->order);
}

static int parse_timestamp(const char *p, double *out_sec) {
    if (!p || *p != '[') return 0;
    const char *q = p + 1;
    if (!isdigit((unsigned char)*q)) return 0;
    char *end = NULL;
    long mins = strtol(q, &end, 10);
    if (!end || end == q || *end != ':' || mins < 0 || mins > 9999) return 0;
    q = end + 1;
    if (!isdigit((unsigned char)*q)) return 0;
    long secs = strtol(q, &end, 10);
    if (!end || end == q || secs < 0 || secs > 59) return 0;
    q = end;
    double frac = 0.0;
    if (*q == '.' || *q == ':') {
        q++;
        if (!isdigit((unsigned char)*q)) return 0;
        long f = 0;
        double div = 1.0;
        while (isdigit((unsigned char)*q)) {
            if (div < 1000000.0) {
                f = f * 10 + (*q - '0');
                div *= 10.0;
            }
            q++;
        }
        frac = (double)f / div;
    }
    if (*q != ']') return 0;
    *out_sec = (double)mins * 60.0 + (double)secs + frac;
    return (int)((q + 1) - p);
}

static int parse_lrc_text(const char *raw_text, const char *source, Lyrics *out) {
    lyrics_free(out);
    if (!raw_text || !raw_text[0]) return -1;

    if ((unsigned char)raw_text[0] == 0xEF &&
        (unsigned char)raw_text[1] == 0xBB &&
        (unsigned char)raw_text[2] == 0xBF) {
        raw_text += 3;
    }

    RawLine *raw = NULL;
    int nraw = 0, cap = 0;
    int synced_count = 0;
    double offset_sec = 0.0;

    char **plain_lines = NULL;
    int nplain = 0, plain_cap = 0;

    const char *p = raw_text;
    while (*p) {
        const char *eol = p;
        while (*eol && *eol != '\n' && *eol != '\r') eol++;
        size_t llen = (size_t)(eol - p);
        char line[1024];
        if (llen >= sizeof(line)) llen = sizeof(line) - 1;
        memcpy(line, p, llen);
        line[llen] = '\0';

        p = eol;
        if (*p == '\r') p++;
        if (*p == '\n') p++;

        trim_ws(line);
        if (!line[0]) continue;

        if (!strncasecmp(line, "[offset:", 8)) {
            long ms = strtol(line + 8, NULL, 10);
            offset_sec = (double)ms / 1000.0;
            continue;
        }

        double ts[16];
        int nts = 0;
        const char *q = line;
        while (*q == '[' && nts < 16) {
            double t = 0.0;
            int used = parse_timestamp(q, &t);
            if (used > 0) {
                ts[nts++] = t;
                q += used;
                while (*q == ' ' || *q == '\t') q++;
            } else {
                break;
            }
        }

        if (nts > 0) {
            synced_count += nts;
            char body[1024];
            size_t bi = 0;
            for (const char *s = q; *s && bi + 1 < sizeof(body); ) {
                if (*s == '<' && isdigit((unsigned char)s[1])) {
                    const char *gt = strchr(s + 1, '>');
                    if (gt && (gt - s) <= 14) { s = gt + 1; continue; }
                }
                body[bi++] = *s++;
            }
            body[bi] = '\0';
            trim_ws(body);
            for (int i = 0; i < nts && nraw < LRC_MAX_LINES; i++) {
                if (nraw == cap) {
                    int ncap = cap ? cap * 2 : 128;
                    RawLine *nr = realloc(raw, (size_t)ncap * sizeof(RawLine));
                    if (!nr) break;
                    raw = nr;
                    cap = ncap;
                }
                raw[nraw].time_sec = ts[i];
                raw[nraw].order = nraw;
                raw[nraw].text = strdup(body);
                if (raw[nraw].text) nraw++;
            }
        } else {
            if (line[0] == '[' && strchr(line, ':') && line[strlen(line) - 1] == ']') {
                continue;
            }
            if (nplain < LRC_MAX_LINES) {
                if (nplain == plain_cap) {
                    int ncap = plain_cap ? plain_cap * 2 : 128;
                    char **np = realloc(plain_lines, (size_t)ncap * sizeof(char *));
                    if (!np) continue;
                    plain_lines = np;
                    plain_cap = ncap;
                }
                char *dup = strdup(line);
                if (dup) plain_lines[nplain++] = dup;
            }
        }
    }

    if (synced_count > 0 && nraw > 0) {
        for (int i = 0; i < nplain; i++) free(plain_lines[i]);
        free(plain_lines);
        for (int i = 0; i < nraw; i++) {
            raw[i].time_sec -= offset_sec;
            if (raw[i].time_sec < 0.0) raw[i].time_sec = 0.0;
        }
        qsort(raw, (size_t)nraw, sizeof(RawLine), cmp_raw_line);

        out->lines = calloc((size_t)nraw, sizeof(LyricLine));
        if (!out->lines) {
            for (int i = 0; i < nraw; i++) free(raw[i].text);
            free(raw);
            return -1;
        }

        int out_n = 0;
        for (int i = 0; i < nraw; i++) {
            if (out_n > 0 && !out->lines[out_n - 1].trans &&
                out->lines[out_n - 1].text[0] && raw[i].text[0] &&
                fabs(raw[i].time_sec - out->lines[out_n - 1].time_sec) < 0.06 &&
                strcmp(raw[i].text, out->lines[out_n - 1].text) != 0) {
                out->lines[out_n - 1].trans = raw[i].text;
            } else {
                out->lines[out_n].time_sec = raw[i].time_sec;
                out->lines[out_n].text = raw[i].text;
                out->lines[out_n].trans = NULL;
                out_n++;
            }
        }
        free(raw);
        out->count = out_n;
        out->synced = 1;
        snprintf(out->source, sizeof(out->source), "%s", source ? source : "LRC");
        return 0;
    }

    for (int i = 0; i < nraw; i++) free(raw[i].text);
    free(raw);

    if (nplain > 0) {
        out->lines = calloc((size_t)nplain, sizeof(LyricLine));
        if (!out->lines) {
            for (int i = 0; i < nplain; i++) free(plain_lines[i]);
            free(plain_lines);
            return -1;
        }
        for (int i = 0; i < nplain; i++) {
            out->lines[i].time_sec = 0.0;
            out->lines[i].text = plain_lines[i];
            out->lines[i].trans = NULL;
        }
        free(plain_lines);
        out->count = nplain;
        out->synced = 0;
        snprintf(out->source, sizeof(out->source), "%s", source ? source : "TAG");
        return 0;
    }

    free(plain_lines);
    return -1;
}

static char *read_text_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz <= 0 || sz > LRC_MAX_FILE_BYTES) { fclose(f); return NULL; }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t nr = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[nr] = '\0';

    char *utf8 = NULL;
    size_t ulen = 0;
    if (lyrics_decode_to_utf8(buf, nr, &utf8, &ulen) == 0 && utf8) {
        free(buf);
        return utf8;
    }
    free(buf);
    return NULL;
}

static const char *find_lyrics_in_dict(AVDictionary *dict) {
    if (!dict) return NULL;
    AVDictionaryEntry *e = NULL;
    while ((e = av_dict_get(dict, "", e, AV_DICT_IGNORE_SUFFIX)) != NULL) {
        if (!e->key || !e->value || !e->value[0]) continue;
        if (strcasestr(e->key, "lyric") || strcasestr(e->key, "uslt") || !strcasecmp(e->key, "\xC2\xA9lyr")) {
            return e->value;
        }
    }
    return NULL;
}

int lyrics_load_for_song(const char *audio_path, Lyrics *out) {
    lyrics_free(out);
    if (!audio_path || !audio_path[0]) return -1;

    const char *dot = strrchr(audio_path, '.');
    const char *sl = strrchr(audio_path, '/');
    if (dot && (!sl || dot > sl)) {
        size_t base_len = (size_t)(dot - audio_path);
        if (base_len + 6 < 560) {
            static const char *const EXTS[2] = { ".lrc", ".LRC" };
            for (int i = 0; i < 2; i++) {
                char lrc_path[560];
                snprintf(lrc_path, sizeof(lrc_path), "%.*s%s", (int)base_len, audio_path, EXTS[i]);
                char *txt = read_text_file(lrc_path);
                if (txt) {
                    int rc = parse_lrc_text(txt, "LRC", out);
                    free(txt);
                    if (rc == 0) return 0;
                }
            }
        }
    }

    AVFormatContext *fc = NULL;
    if (avformat_open_input(&fc, audio_path, NULL, NULL) == 0) {
        const char *tag = find_lyrics_in_dict(fc->metadata);
        if (!tag) {
            for (unsigned i = 0; i < fc->nb_streams && !tag; i++) {
                tag = find_lyrics_in_dict(fc->streams[i]->metadata);
            }
        }
        int rc = -1;
        if (tag) {
            size_t tlen = strlen(tag);
            if (!is_valid_utf8((const unsigned char *)tag, tlen)) {
                char *utf8 = NULL;
                if (lyrics_decode_to_utf8(tag, tlen, &utf8, NULL) == 0 && utf8) {
                    rc = parse_lrc_text(utf8, "TAG", out);
                    free(utf8);
                }
            } else {
                rc = parse_lrc_text(tag, "TAG", out);
            }
        }
        avformat_close_input(&fc);
        if (rc == 0) return 0;
    }

    return -1;
}

static int try_load_lrc_path(const char *base_path, Lyrics *out) {
    static const char *const EXTS[2] = { ".lrc", ".LRC" };
    char lrc_path[640];
    for (int i = 0; i < 2; i++) {
        if (snprintf(lrc_path, sizeof(lrc_path), "%s%s", base_path, EXTS[i]) >= (int)sizeof(lrc_path)) continue;
        char *txt = read_text_file(lrc_path);
        if (txt) {
            int rc = parse_lrc_text(txt, "LRC", out);
            free(txt);
            if (rc == 0) return 0;
        }
    }
    return -1;
}

int lyrics_load_for_entry(const Song *song, Lyrics *out) {
    lyrics_free(out);
    if (!song || !song->path[0]) return -1;
    if (!song_is_cue(song)) return lyrics_load_for_song(song->path, out);

    const char *sl = strrchr(song->path, '/');
    char dir[512] = ".";
    const char *fname = sl ? sl + 1 : song->path;
    if (sl && sl > song->path) {
        size_t dlen = (size_t)(sl - song->path);
        if (dlen >= sizeof(dir)) dlen = sizeof(dir) - 1;
        memcpy(dir, song->path, dlen);
        dir[dlen] = '\0';
    } else if (sl == song->path) {
        snprintf(dir, sizeof(dir), "/");
    }

    char stem[256];
    const char *dot = strrchr(fname, '.');
    size_t stlen = dot ? (size_t)(dot - fname) : strlen(fname);
    if (stlen >= sizeof(stem)) stlen = sizeof(stem) - 1;
    memcpy(stem, fname, stlen);
    stem[stlen] = '\0';

    char cand[620];
    if (song->title[0]) {
        if (snprintf(cand, sizeof(cand), "%s/%02u - %s", dir, (unsigned)song->cue_track, song->title) < (int)sizeof(cand) &&
            try_load_lrc_path(cand, out) == 0) return 0;
        if (snprintf(cand, sizeof(cand), "%s/%02u. %s", dir, (unsigned)song->cue_track, song->title) < (int)sizeof(cand) &&
            try_load_lrc_path(cand, out) == 0) return 0;
        if (snprintf(cand, sizeof(cand), "%s/%s", dir, song->title) < (int)sizeof(cand) &&
            try_load_lrc_path(cand, out) == 0) return 0;
    }
    if (stem[0] &&
        snprintf(cand, sizeof(cand), "%s/%s - %02u", dir, stem, (unsigned)song->cue_track) < (int)sizeof(cand) &&
        try_load_lrc_path(cand, out) == 0) {
        return 0;
    }
    return -1;
}

int lyrics_find_index(const Lyrics *l, double t_sec) {
    if (!l || !l->lines || l->count <= 0) return -1;
    if (!l->synced) return 0;
    if (t_sec < l->lines[0].time_sec) return -1;
    int lo = 0, hi = l->count - 1, ans = 0;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (l->lines[mid].time_sec <= t_sec) {
            ans = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return ans;
}

/* ---------- background async lyrics loader ---------- */
static pthread_mutex_t g_la_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_la_cv = PTHREAD_COND_INITIALIZER;
static pthread_t       g_la_thr;
static int             g_la_started = 0;
static int             g_la_quit = 0;
static void          (*g_la_wake)(void) = NULL;
static uint32_t        g_la_req_gen = 0;
static int             g_la_has_req = 0;
static int             g_la_req_song = -1;
static Song            g_la_req_entry;
static int             g_la_has_res = 0;
static uint32_t        g_la_res_gen = 0;
static int             g_la_res_song = -1;
static Lyrics          g_la_res;

static void *lyrics_async_main(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_la_mu);
        while (!g_la_quit && !g_la_has_req) {
            pthread_cond_wait(&g_la_cv, &g_la_mu);
        }
        if (g_la_quit) {
            pthread_mutex_unlock(&g_la_mu);
            break;
        }
        uint32_t gen = g_la_req_gen;
        int song_idx = g_la_req_song;
        Song entry = g_la_req_entry;
        g_la_has_req = 0;
        pthread_mutex_unlock(&g_la_mu);

        Lyrics loaded;
        memset(&loaded, 0, sizeof(loaded));
        (void)lyrics_load_for_entry(&entry, &loaded);

        void (*wake)(void) = NULL;
        pthread_mutex_lock(&g_la_mu);
        if (gen == g_la_req_gen && !g_la_quit) {
            lyrics_free(&g_la_res);
            g_la_res = loaded;
            g_la_res_gen = gen;
            g_la_res_song = song_idx;
            g_la_has_res = 1;
            wake = g_la_wake;
        } else {
            lyrics_free(&loaded);
        }
        pthread_mutex_unlock(&g_la_mu);
        if (wake) wake();
    }
    return NULL;
}

void lyrics_async_start(void (*wake_fn)(void)) {
    pthread_mutex_lock(&g_la_mu);
    g_la_wake = wake_fn;
    g_la_quit = 0;
    if (!g_la_started) {
        if (pthread_create(&g_la_thr, NULL, lyrics_async_main, NULL) == 0) {
            g_la_started = 1;
        }
    }
    pthread_mutex_unlock(&g_la_mu);
}

void lyrics_async_stop(void) {
    pthread_mutex_lock(&g_la_mu);
    g_la_quit = 1;
    g_la_req_gen++;
    g_la_has_req = 0;
    g_la_has_res = 0;
    lyrics_free(&g_la_res);
    pthread_cond_broadcast(&g_la_cv);
    int was_started = g_la_started;
    g_la_started = 0;
    g_la_wake = NULL;
    pthread_mutex_unlock(&g_la_mu);
    if (was_started) pthread_join(g_la_thr, NULL);
}

void lyrics_async_request(int song_idx, const Song *song) {
    if (!song || !song->path[0]) {
        lyrics_async_cancel();
        return;
    }
    pthread_mutex_lock(&g_la_mu);
    g_la_req_gen++;
    g_la_has_res = 0;
    lyrics_free(&g_la_res);
    g_la_req_song = song_idx;
    g_la_req_entry = *song;
    g_la_has_req = 1;
    if (!g_la_started && !g_la_quit) {
        if (pthread_create(&g_la_thr, NULL, lyrics_async_main, NULL) == 0) {
            g_la_started = 1;
        }
    }
    pthread_cond_signal(&g_la_cv);
    pthread_mutex_unlock(&g_la_mu);
}

void lyrics_async_cancel(void) {
    pthread_mutex_lock(&g_la_mu);
    g_la_req_gen++;
    g_la_has_req = 0;
    g_la_has_res = 0;
    lyrics_free(&g_la_res);
    pthread_mutex_unlock(&g_la_mu);
}

int lyrics_async_poll(int expected_song, Lyrics *dst) {
    if (!dst) return 0;
    int got = 0;
    pthread_mutex_lock(&g_la_mu);
    if (g_la_has_res && g_la_res_gen == g_la_req_gen && g_la_res_song == expected_song) {
        lyrics_free(dst);
        *dst = g_la_res;
        memset(&g_la_res, 0, sizeof(g_la_res));
        g_la_has_res = 0;
        got = 1;
    } else if (g_la_has_res && g_la_res_gen != g_la_req_gen) {
        lyrics_free(&g_la_res);
        g_la_has_res = 0;
    }
    pthread_mutex_unlock(&g_la_mu);
    return got;
}
