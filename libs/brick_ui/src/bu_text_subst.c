#include "bu_text_subst.h"

#include <string.h>

int bu_cp_subst(int cp) {
    if (cp < 0x200B) return cp;
    if (cp <= 0xFFFF) {
        /* Joiners, direction marks, variation selectors: invisible, but the fonts draw a box */
        if (cp <= 0x200F || (cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2060 && cp <= 0x206F) ||
            (cp >= 0xFE00 && cp <= 0xFE0F) || cp == 0xFEFF) return 0;
        switch (cp) {
        case 0x2705: return 0x2714;                 /* check mark */
        case 0x2728: return 0x2726;                 /* sparkles */
        case 0x274C: case 0x274E: return 0x2716;    /* cross */
        case 0x2753: case 0x2754: return '?';
        case 0x2755: return '!';
        case 0x2795: return '+';
        case 0x2796: return 0x2212;
        case 0x2797: return 0xF7;
        case 0x2A4A: return 0x2229;                 /* used as cat ears / paws in kaomoji */
        case 0x2A4C: return 0x222A;
        default:     return cp;
        }
    }
    if (cp >= 0x20000 && cp <= 0x3FFFF) return 0x3013;                 /* rare kanji: the geta mark */
    if (cp >= 0x1D400 && cp <= 0x1D6A3) {                              /* styled Latin letters */
        int i = (cp - 0x1D400) % 52;
        return i < 26 ? 'A' + i : 'a' + i - 26;
    }
    if (cp >= 0x1D7CE && cp <= 0x1D7FF) return '0' + (cp - 0x1D7CE) % 10;
    if ((cp >= 0x1F493 && cp <= 0x1F49F) || cp == 0x1F5A4 || cp == 0x1F9E1 ||
        (cp >= 0x1F90D && cp <= 0x1F90F)) return 0x2665;               /* hearts */
    if ((cp >= 0x1F600 && cp <= 0x1F644) || (cp >= 0x1F910 && cp <= 0x1F917) ||
        (cp >= 0x1F920 && cp <= 0x1F92F) || (cp >= 0x1F970 && cp <= 0x1F97A)) return 0x263A; /* faces */
    if ((cp >= 0x1F3A4 && cp <= 0x1F3A7) || (cp >= 0x1F3B5 && cp <= 0x1F3BC)) return 0x266A; /* music */
    if (cp >= 0x1F311 && cp <= 0x1F31E) return 0x263E;                 /* moons */
    if (cp == 0x1F31F || cp == 0x1F320) return 0x2605;                 /* stars */
    if (cp == 0x1F51E) return 0x26A0;                                  /* adults only */
    return 0;
}

/* Length of the UTF-8 sequence at s (1 for a broken byte, which is passed through) and its code point */
static int decode(const unsigned char *s, int *cp) {
    int n = s[0] < 0xC0 ? 1 : s[0] < 0xE0 ? 2 : s[0] < 0xF0 ? 3 : s[0] < 0xF8 ? 4 : 1;
    int v = n == 1 ? 0 : s[0] & (0x7F >> n);
    for (int i = 1; i < n; i++) {
        if ((s[i] & 0xC0) != 0x80) { *cp = 0; return 1; }
        v = (v << 6) | (s[i] & 0x3F);
    }
    *cp = v;
    return n;
}

static int encode(int cp, char *o) {
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) { o[0] = (char)(0xC0 | (cp >> 6)); o[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    o[0] = (char)(0xE0 | (cp >> 12));
    o[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    o[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
}

const char *bu_text_subst(const char *s, char *out, size_t cap) {
    if (!s || !out || cap == 0) return s;
    const unsigned char *p = (const unsigned char *)s;
    int cp, n;
    for (; *p; p += n) {                 /* almost every string needs nothing */
        if (*p < 0xE2) { n = 1; continue; }
        n = decode(p, &cp);
        if (n > 1 && bu_cp_subst(cp) != cp) break;
    }
    if (!*p) return s;

    size_t w = (size_t)(p - (const unsigned char *)s);
    if (w >= cap) w = 0, p = (const unsigned char *)s;
    memcpy(out, s, w);
    for (; *p; p += n) {
        char tmp[4];
        int len;
        n = decode(p, &cp);
        int r = n > 1 ? bu_cp_subst(cp) : 0;
        if (n == 1 || r == cp) { memcpy(tmp, p, (size_t)n); len = n; }
        else len = r ? encode(r, tmp) : 0;
        if (w + (size_t)len >= cap) break;
        memcpy(out + w, tmp, (size_t)len);
        w += (size_t)len;
    }
    out[w] = 0;
    return out;
}
