/* Generated stand-in covers (see auto_cover.h).
 *
 * Everything is flat palette colour, so shapes are painted into a supersampled buffer of palette
 * indices and averaged down once at the end: overlaps can be recoloured without edge fringes.
 *
 * The order of the random draws is part of the picture. C does not fix the evaluation order of
 * function arguments, so every draw goes into its own variable first. */
#include "auto_cover.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PI2     6.283185307179586
#define KEY_MAX 512

/* background, main, accent, second, light/dark counterpart */
static const uint32_t PAL[][5] = {
    { 0x16324F, 0xF2C572, 0xE4572E, 0x2A6F97, 0xF4EDE0 }, { 0xE8622C, 0x2B2A33, 0xF6D9B8, 0xA63A1E, 0xF7B267 },
    { 0x2F4A3C, 0xC9D6A3, 0xE9B44C, 0x6B8F71, 0xF3EFE0 }, { 0x5B1F3A, 0xF2A7B5, 0xD6455D, 0x8F3A5F, 0xFBE9E2 },
    { 0xDCE6EA, 0x2E5E7E, 0xE07A5F, 0x8FB3C4, 0x1F2F3A }, { 0xE9C46A, 0x264653, 0xE76F51, 0xF4E3B2, 0x2A9D8F },
    { 0x1E1E22, 0xD8D3C8, 0xC8442C, 0x57565E, 0x8E8A82 }, { 0x9AD1C0, 0x20504F, 0xF0805A, 0x4F9A8E, 0xF6F1DE },
    { 0x3E7CB1, 0xF7F3E9, 0xF4B942, 0x1D3A5F, 0x9CC5E3 }, { 0xA23E2A, 0xF1D6B8, 0x2F3E46, 0xD97B4F, 0xF7EFE3 },
    { 0xD9B8C4, 0x6A3D55, 0xC7738C, 0xF5EDE6, 0x3D2A3A }, { 0xD5DB6B, 0x2C4B3E, 0xEE7F4B, 0x7FA65A, 0xF7F5E3 },
    { 0x0E3B43, 0x59C3C3, 0xF2795E, 0x1F6C74, 0xF3E9D2 }, { 0x38305C, 0xF0C66B, 0xB56BA0, 0x6C63A8, 0xF3E8F0 },
};
#define NPAL (sizeof(PAL) / sizeof(PAL[0]))

/* ---------- title -> key, seeds ---------- */
static uint32_t scramble(uint32_t h) {
    h ^= h >> 15; h *= 2246822507u; h ^= h >> 13;
    return h;
}

static uint32_t hash_n(const char *s, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= (uint8_t)s[i]; h *= 16777619u; }
    return scramble(h);
}

/* Next code point; a broken byte is returned as itself so damaged tags still work. */
static uint32_t next_cp(const unsigned char **p) {
    const unsigned char *s = *p;
    int n = s[0] >= 0xF0 ? 3 : s[0] >= 0xE0 ? 2 : s[0] >= 0xC0 ? 1 : 0;
    uint32_t c = n ? s[0] & (0x3Fu >> n) : s[0];
    for (int i = 1; i <= n; i++) {
        if ((s[i] & 0xC0) != 0x80) { *p = s + 1; return s[0]; }
        c = (c << 6) | (s[i] & 0x3Fu);
    }
    *p = s + n + 1;
    return c;
}

static int is_text_cp(uint32_t c) {
    if (c < 0x80) return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z');
    if (c < 0xC0 || (c >= 0x2000 && c <= 0x2BFF) || (c >= 0x3000 && c <= 0x3004)) return 0;
    if ((c >= 0x3008 && c <= 0x3020) || c == 0x3030 || c == 0x30FB) return 0;
    return !(c >= 0xFE00 && c <= 0xFE6F) && !(c >= 0xFF00 && c <= 0xFF65) && c < 0x1F000;
}

/* Lower-case ASCII, full-width ASCII folded, white space collapsed. Returns the length and the
 * number of letters and digits. */
static size_t make_key(const char *title, char *out, int *letters) {
    const unsigned char *p = (const unsigned char *)(title ? title : "");
    size_t n = 0;
    int gap = 0;
    *letters = 0;
    while (*p) {
        const unsigned char *from = p;
        uint32_t c = next_cp(&p);
        if (c >= 0xFF01 && c <= 0xFF5E) c -= 0xFEE0;
        if (c == ' ' || (c >= 9 && c <= 13) || c == 0x3000 || c == 0xA0) { gap = n > 0; continue; }
        size_t len = c < 0x80 ? 1 : (size_t)(p - from);
        if (n + len + 2 > KEY_MAX) break;
        if (gap) { out[n++] = ' '; gap = 0; }
        if (c < 0x80) {
            if (c >= 'A' && c <= 'Z') c += 32;
            out[n++] = (char)c;
        } else {
            memcpy(out + n, from, len);
            n += len;
        }
        *letters += is_text_cp(c);
    }
    if (!n) out[n++] = '?';
    out[n] = '\0';
    return n;
}

/* Length of the key without a trailing volume number ("name vol. 2" -> "name"). */
static size_t series_len(const char *k, size_t n) {
    static const char *const WORD[] = { "vol", "disc", "cd", "no", "part" };
    size_t e = n;
    while (e > 0 && k[e - 1] >= '0' && k[e - 1] <= '9') e--;
    if (e == n) return n;
    while (e > 0 && (k[e - 1] == ' ' || k[e - 1] == '.')) e--;
    for (size_t i = 0; i < sizeof(WORD) / sizeof(WORD[0]); i++) {
        size_t w = strlen(WORD[i]);
        if (e >= w && !memcmp(k + e - w, WORD[i], w)) { e -= w; break; }
    }
    for (;;) {
        if (e > 0 && strchr(" -_.:", k[e - 1])) e--;
        else if (e >= 3 && !memcmp(k + e - 3, "\xE2\x80\x93", 3)) e -= 3;
        else break;
    }
    return e ? e : n;
}

/* ---------- drawing context ---------- */
enum { CIRCLE, HALF, QUARTER, SQUARE, TRI, RING, LEAF, BAR, BOX };

typedef struct {
    int kind;
    double x, y, r, c, s;       /* centre, scale, cos/sin of the turn */
    double hw, hh;              /* BOX only: half extents */
    int col;
} Shape;

typedef struct {
    uint8_t *ix;                /* n x n palette indices */
    int n;
    uint32_t rnd;
    const uint32_t *pal;
    double con[5][5];           /* contrast ratio between palette colours */
    double cx0, cy0, cx1, cy1;  /* clip rectangle, 0..1 */
} Ctx;

static double rnd(Ctx *g) {
    uint32_t x = g->rnd;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    g->rnd = x;
    return x / 4294967296.0;
}
static int    rnd_i(Ctx *g, int n) { return (int)(rnd(g) * n); }
static double rnd_r(Ctx *g, double a, double b) { return a + (b - a) * rnd(g); }

static double luminance(uint32_t c) {
    double v[3];
    for (int i = 0; i < 3; i++) {
        double x = ((c >> (16 - 8 * i)) & 255) / 255.0;
        v[i] = x <= 0.04045 ? x / 12.92 : pow((x + 0.055) / 1.055, 2.4);
    }
    return 0.2126 * v[0] + 0.7152 * v[1] + 0.0722 * v[2];
}

/* Random palette colour that differs from, and if possible stands out against, a, b and c (-1 = unused). */
static int pick(Ctx *g, int a, int b, int c) {
    int all[5], good[5], na = 0, ng = 0, no[3] = { a, b, c };
    for (int i = 0; i < 5; i++) {
        int same = 0, clear = 1;
        for (int k = 0; k < 3; k++) {
            if (no[k] < 0) continue;
            if (no[k] == i) same = 1;
            else if (g->con[i][no[k]] <= 1.45) clear = 0;
        }
        if (same) continue;
        all[na++] = i;
        if (clear) good[ng++] = i;
    }
    return ng ? good[rnd_i(g, ng)] : all[rnd_i(g, na)];
}

static Shape shape(int kind, double x, double y, double r, double deg, int col) {
    double a = deg / 360.0 * PI2;
    Shape s = { kind, x, y, r, cos(a), sin(a), 0, 0, col };
    return s;
}

static Shape box(double x, double y, double hw, double hh, double deg, int col) {
    Shape s = shape(BOX, x, y, 1.0, deg, col);
    s.hw = hw; s.hh = hh;
    return s;
}

static int inside(const Shape *s, double x, double y) {
    double dx = (x - s->x) / s->r, dy = (y - s->y) / s->r;
    double u = dx * s->c + dy * s->s, v = dy * s->c - dx * s->s;
    switch (s->kind) {
    case CIRCLE:  return u * u + v * v <= 1.0;
    case HALF:    return v >= 0.0 && u * u + v * v <= 1.0;
    case QUARTER: return u >= -1.0 && v >= -1.0 && (u + 1) * (u + 1) + (v + 1) * (v + 1) <= 4.0;
    case SQUARE:  return fabs(u) <= 0.86 && fabs(v) <= 0.86;
    case TRI:     return u >= -1.0 && v <= 1.0 && v >= u;
    case RING:    { double d = u * u + v * v; return d <= 1.0 && d >= 0.52 * 0.52; }
    case LEAF:    return (u + 1) * (u + 1) + (v - 1) * (v - 1) <= 4.0 && (u - 1) * (u - 1) + (v + 1) * (v + 1) <= 4.0;
    case BAR:     return fabs(u) <= 1.0 && fabs(v) <= 0.17;
    default:      return fabs(u) <= s->hw && fabs(v) <= s->hh;
    }
}

/* First sample whose centre is at or after v. */
static int edge(const Ctx *g, double v) {
    double i = ceil(v * g->n - 0.5);
    return i < 0 ? 0 : i > g->n ? g->n : (int)i;
}

static void clip_to(Ctx *g, double x, double y, double w, double h) {
    g->cx0 = x; g->cy0 = y; g->cx1 = x + w; g->cy1 = y + h;
}

/* ---------- filling by runs ----------
 * A row of samples can only change colour where an outline crosses it. The crossings are worked out
 * first; samples next to one are tested one by one, everything in between is filled in one go. The
 * picture is the same as when every sample is tested. */
typedef struct {
    double y;
    double at[16];              /* crossings, unordered */
    int n;
    int unsure;                 /* an outline runs along the row: test every sample */
} Row;

/* Outline a*u + b*v = k in the coordinates of s. */
static void cross_line(Row *w, const Shape *s, double a, double b, double k) {
    double slope = (a * s->c - b * s->s) / s->r, rest = k - (w->y - s->y) * (a * s->s + b * s->c) / s->r;
    if (fabs(slope) > 1e-9) w->at[w->n++] = s->x + rest / slope;
    else if (fabs(rest) < 1e-6) w->unsure = 1;
}

static void cross_circle(Row *w, double x, double y, double r) {
    double h = r * r - (w->y - y) * (w->y - y);
    if (h > 0) { h = sqrt(h); w->at[w->n++] = x - h; w->at[w->n++] = x + h; }
    else w->at[w->n++] = x;     /* may still touch it */
}

/* Circle around (u, v) in the coordinates of s. */
static void cross_disc(Row *w, const Shape *s, double u, double v, double r) {
    cross_circle(w, s->x + (u * s->c - v * s->s) * s->r, s->y + (u * s->s + v * s->c) * s->r, r * s->r);
}

static void cross_shape(Row *w, const Shape *s) {
    double hw = s->hw, hh = s->hh;
    switch (s->kind) {
    case CIRCLE:  cross_disc(w, s, 0, 0, 1); return;
    case HALF:    cross_line(w, s, 0, 1, 0); cross_disc(w, s, 0, 0, 1); return;
    case QUARTER: cross_line(w, s, 1, 0, -1); cross_line(w, s, 0, 1, -1); cross_disc(w, s, -1, -1, 2); return;
    case TRI:     cross_line(w, s, 1, 0, -1); cross_line(w, s, 0, 1, 1); cross_line(w, s, -1, 1, 0); return;
    case RING:    cross_disc(w, s, 0, 0, 1); cross_disc(w, s, 0, 0, 0.52); return;
    case LEAF:    cross_disc(w, s, -1, 1, 2); cross_disc(w, s, 1, -1, 2); return;
    case SQUARE:  hw = hh = 0.86; break;
    case BAR:     hw = 1.0; hh = 0.17; break;
    default:      break;
    }
    cross_line(w, s, 1, 0, -hw); cross_line(w, s, 1, 0, hw);
    cross_line(w, s, 0, 1, -hh); cross_line(w, s, 0, 1, hh);
}

typedef int (*Probe)(const void *arg, double x, double y);     /* colour, or -1 to leave the sample alone */

static void fill_row(Ctx *g, int j, int x0, int x1, const Row *w, Probe probe, const void *arg) {
    uint8_t *row = g->ix + (size_t)j * g->n;
    int at[16], n = 0, i = x0;
    for (int k = 0; k < w->n && !w->unsure; k++) {
        double p = floor(w->at[k] * g->n);
        if (!(p >= x0 - 2 && p <= x1 + 2)) continue;
        int q = n++;
        while (q > 0 && at[q - 1] > (int)p) { at[q] = at[q - 1]; q--; }
        at[q] = (int)p;
    }
    for (int k = 0; k <= n; k++) {
        int calm = k < n ? at[k] - 1 : x1, busy = k < n ? at[k] + 2 : x1;
        if (calm > x1) calm = x1;
        if (busy > x1) busy = x1;
        if (w->unsure) calm = i;
        if (calm > i) {
            int c = probe(arg, ((i + calm) / 2 + 0.5) / g->n, w->y);
            if (c >= 0) memset(row + i, c, (size_t)(calm - i));
            i = calm;
        }
        for (; i < busy; i++) {
            int c = probe(arg, (i + 0.5) / g->n, w->y);
            if (c >= 0) row[i] = (uint8_t)c;
        }
    }
}

typedef struct { const Shape *s, *also; int col; } Paint;

static int probe_paint(const void *arg, double x, double y) {
    const Paint *p = arg;
    return inside(p->s, x, y) && (!p->also || inside(p->also, x, y)) ? p->col : -1;
}

/* Paint s, only where it also covers `also` when that is given. */
static void paint(Ctx *g, const Shape *s, const Shape *also, int col) {
    double bx0 = g->cx0, by0 = g->cy0, bx1 = g->cx1, by1 = g->cy1;
    for (const Shape *q = s; q; q = q == s ? also : NULL) {
        double ext = q->kind == BOX ? sqrt(q->hw * q->hw + q->hh * q->hh) : q->r * 1.41422;
        bx0 = fmax(bx0, q->x - ext); bx1 = fmin(bx1, q->x + ext);
        by0 = fmax(by0, q->y - ext); by1 = fmin(by1, q->y + ext);
    }
    int x0 = edge(g, bx0), x1 = edge(g, bx1), y0 = edge(g, by0), y1 = edge(g, by1);
    Paint p = { s, also, col };
    for (int j = y0; j < y1; j++) {
        Row w = { .y = (j + 0.5) / g->n };
        cross_shape(&w, s);
        if (also) cross_shape(&w, also);
        fill_row(g, j, x0, x1, &w, probe_paint, &p);
    }
}

static void fill(Ctx *g, Shape s) { paint(g, &s, NULL, s.col); }

static void fill_clip(Ctx *g, int col) {
    int x0 = edge(g, g->cx0), x1 = edge(g, g->cx1), y0 = edge(g, g->cy0), y1 = edge(g, g->cy1);
    for (int j = y0; j < y1 && x1 > x0; j++) memset(g->ix + (size_t)j * g->n + x0, col, (size_t)(x1 - x0));
}

/* Paint in order and recolour every overlap with another palette colour. */
static void paint_overlapping(Ctx *g, const Shape *l, int n) {
    for (int i = 0; i < n; i++) {
        paint(g, &l[i], NULL, l[i].col);
        for (int j = 0; j < i; j++) paint(g, &l[i], &l[j], pick(g, l[i].col, l[j].col, -1));
    }
}

/* ---------- styles; lv = 0 short, 1 medium, 2 long title ---------- */
static void collage_cell(Ctx *g, double x, double y, double s) {
    int b = rnd_i(g, 4), f = rnd_i(g, 5);
    while (f == b || g->con[f][b] < 1.5) f = (f + 1) % 5;
    clip_to(g, x, y, s, s);
    fill_clip(g, b);
    int t = rnd_i(g, 4), k = rnd_i(g, 6);
    double deg = t * 90, a = t * PI2 / 4, c = cos(a), sn = sin(a), h = s / 2, cx = x + h, cy = y + h;
#define ROT_X(u, v) (cx + (u) * c - (v) * sn)
#define ROT_Y(u, v) (cy + (u) * sn + (v) * c)
    if (k < 2) {
        fill(g, shape(QUARTER, cx, cy, h, deg, f));
        if (k) fill(g, shape(CIRCLE, ROT_X(-h, -h), ROT_Y(-h, -h), s * 0.45, 0, b));
    } else if (k == 2) {
        fill(g, shape(HALF, ROT_X(-h, 0), ROT_Y(-h, 0), h, deg - 90, f));
        fill(g, shape(HALF, cx, cy, h, deg - 90, f));
    } else if (k == 3) {
        fill(g, shape(CIRCLE, cx, cy, h * 0.72, 0, f));
    } else if (k == 4) {
        fill(g, shape(TRI, cx, cy, h, deg + 90, f));
    } else {
        for (int i = 0; i < 3; i++) {
            double v = -h + s * (i * 2 + 1) / 6;
            fill(g, box(ROT_X(0, v), ROT_Y(0, v), h, s / 12, deg, f));
        }
    }
#undef ROT_X
#undef ROT_Y
}

static void draw_collage(Ctx *g, int lv) {
    int n = 2 + lv, bx = -9, by = -9;
    double q = 1.0 / n;
    if (n > 2) { bx = rnd_i(g, n - 1); by = rnd_i(g, n - 1); }     /* one cell is 2x2 */
    for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) {
        if (x >= bx && x < bx + 2 && y >= by && y < by + 2) {
            if (x == bx && y == by) collage_cell(g, x * q, y * q, q * 2);
        } else {
            collage_cell(g, x * q, y * q, q);
        }
    }
}

static void draw_overlap(Ctx *g, int lv) {
    static const uint8_t K[7] = { CIRCLE, HALF, QUARTER, SQUARE, RING, LEAF, CIRCLE };
    Shape l[5];
    int bg = rnd(g) < 0.6 ? 0 : rnd_i(g, 5), n = 3 + lv;
    double a0 = rnd(g) * PI2;
    fill_clip(g, bg);
    for (int i = 0; i < n; i++) {
        double a = a0 + i * PI2 / n + rnd_r(g, -0.25, 0.25), d = rnd_r(g, 0.17, 0.27);
        int k = K[rnd_i(g, 7)];
        double r = rnd_r(g, 0.23, 0.35) - (n - 3) * 0.02;
        int t = rnd_i(g, 4), c = pick(g, bg, -1, -1);
        l[i] = shape(k, 0.5 + cos(a) * d, 0.5 + sin(a) * d, r, t * 90, c);
    }
    paint_overlapping(g, l, n);
}

typedef struct { int x, y, w, h; } Cell;

static void draw_blocks(Ctx *g, int lv) {
    enum { PLAIN = -1 };
    static const int K[7] = { CIRCLE, QUARTER, HALF, TRI, LEAF, PLAIN, QUARTER };
    static const double RATIO[3] = { 1.0 / 3, 1.0 / 2, 2.0 / 3 };
    int want = 4 + 3 * lv, n = 1;
    Cell l[12] = { { 0, 0, 6, 6 } };
    while (n < want) {
        for (int i = 1; i < n; i++) {                               /* stable, largest first */
            Cell c = l[i]; int j = i;
            while (j > 0 && l[j - 1].w * l[j - 1].h < c.w * c.h) { l[j] = l[j - 1]; j--; }
            l[j] = c;
        }
        int k = 0;
        while (k < n && l[k].w <= 1 && l[k].h <= 1) k++;
        if (k == n) break;
        Cell c = l[k];
        memmove(&l[k], &l[k + 1], (size_t)(n - 1 - k) * sizeof(Cell));
        n--;
        int across = c.w > c.h || (c.w == c.h && rnd(g) < 0.5), len = across ? c.w : c.h;
        int s = (int)floor(len * RATIO[rnd_i(g, 3)] + 0.5);
        if (s > len - 1) s = len - 1;
        if (s < 1) s = 1;
        l[n++] = across ? (Cell){ c.x, c.y, s, c.h } : (Cell){ c.x, c.y, c.w, s };
        l[n++] = across ? (Cell){ c.x + s, c.y, c.w - s, c.h } : (Cell){ c.x, c.y + s, c.w, c.h - s };
    }
    for (int q = 0; q < n; q++) {
        double x = l[q].x / 6.0, y = l[q].y / 6.0, w = l[q].w / 6.0, h = l[q].h / 6.0;
        int b = rnd_i(g, 5), f = pick(g, b, -1, -1), k = K[rnd_i(g, 7)], r = rnd_i(g, 4) * 90;
        int wide = l[q].w > l[q].h;
        double m = wide ? h : w;
        int reps = (int)floor((wide ? w / h : h / w) + 0.5);
        clip_to(g, x, y, w, h);
        fill_clip(g, b);
        for (int i = 0; k != PLAIN && i < reps; i++) {
            double o = (i + 0.5) / reps;
            fill(g, shape(k, wide ? x + w * o : x + w / 2, wide ? y + h / 2 : y + h * o,
                          k == CIRCLE ? m * 0.38 : m / 2, r + (k == TRI && (i & 1) ? 180 : 0), f));
        }
    }
}

static void draw_diamond(Ctx *g, int lv) {
    static const double DIV[3] = { 1.0, 1.5, 2.0 };
    const double R = 0.70710678118654752;
    double s = R / DIV[lv], o = lv == 1 ? s / 2 : 0, h = s / 2, e = h + 0.001;     /* e: tiles overlap a little, no seams */
#define AT_X(X, Y) (0.5 + ((X) - (Y)) * R)
#define AT_Y(X, Y) (0.5 + ((X) + (Y)) * R)
    for (int j = -3; j < 3; j++) for (int i = -3; i < 3; i++) {
        double X = i * s + h + o, Y = j * s + h + o, cx = AT_X(X, Y), cy = AT_Y(X, Y);
        int b = rnd_i(g, 5), f = pick(g, b, -1, -1), k = rnd_i(g, 6);
        fill(g, box(cx, cy, e, e, 45, b));
        if (k < 2) {
            fill(g, shape(TRI, cx, cy, e, 45 + rnd_i(g, 4) * 90, f));
        } else if (k == 2) {
            fill(g, box(cx, cy, h * 0.55, h * 0.55, 45, f));
            fill(g, box(cx, cy, h * 0.2, h * 0.2, 45, b));
        } else if (k == 3) {
            fill(g, shape(CIRCLE, cx, cy, h * 0.6, 0, f));
        } else if (k == 4) {
            fill(g, shape(QUARTER, cx, cy, e, 45 + rnd_i(g, 4) * 90, f));
        } else {
            for (int t = 0; t < 2; t++) {
                double v = Y - h + s * (t * 2 + 1) / 4;
                fill(g, box(AT_X(X, v), AT_Y(X, v), e, s / 8, 45, f));
            }
        }
    }
#undef AT_X
#undef AT_Y
}

static const double FLOW_BAND[4] = { 0.045, 0.15, 0.27, 0.33 };
typedef struct { double x, y, s; int col[4]; } Arc;

static int probe_arc(const void *arg, double x, double y) {
    const Arc *a = arg;
    double dx = x - a->x, dy = y - a->y, d = fabs(sqrt(dx * dx + dy * dy) - a->s / 2) / a->s;
    for (int i = 0; i < 4; i++) if (d <= FLOW_BAND[i]) return a->col[i];
    return -1;
}

static void draw_flow(Ctx *g, int lv) {
    int n = 2 + lv, c1 = pick(g, 0, -1, -1), c2 = pick(g, 0, c1, -1), c3 = pick(g, 0, c1, c2);
    double s = 1.0 / n;
    fill_clip(g, 0);
    for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) {
        int slash = rnd_i(g, 2), swap = rnd_i(g, 2);
        int x0 = edge(g, x * s), x1 = edge(g, (x + 1) * s), y0 = edge(g, y * s), y1 = edge(g, (y + 1) * s);
        for (int e = 0; e < 2; e++) {               /* two arcs around opposite corners, the second on top */
            int w = e ^ swap;
            Arc a = { (x + (slash ? w : 1 - w)) * s, (y + w) * s, s, { c3, c2, c1, 0 } };
            for (int j = y0; j < y1; j++) {
                Row r = { .y = (j + 0.5) / g->n };
                for (int k = 0; k < 8; k++)
                    cross_circle(&r, a.x, a.y, s / 2 + (k & 1 ? s : -s) * FLOW_BAND[k / 2]);
                fill_row(g, j, x0, x1, &r, probe_arc, &a);
            }
        }
    }
}

static void draw_tilt(Ctx *g, int lv) {
    Shape l[6];
    int bg = rnd(g) < 0.6 ? 0 : 4, n = 2 + lv, m = 0;
    double sign = rnd(g) < 0.5 ? -1 : 1, deg = sign * rnd_r(g, 24, 58);
    double a = deg / 360 * PI2, c = cos(a), s = sin(a);
    fill_clip(g, bg);
    {
        int k = rnd(g) < 0.7 ? CIRCLE : HALF;
        double x = rnd_r(g, 0.34, 0.66), y = rnd_r(g, 0.34, 0.66), r = rnd_r(g, 0.24, 0.33);
        l[m++] = shape(k, x, y, r, deg, pick(g, bg, -1, -1));
    }
    for (int i = 0; i < n; i++) {
        double o = (i - (n - 1) / 2.0) * (0.62 / n) + rnd_r(g, -0.04, 0.04);
        double t = rnd_r(g, -0.2, 0.2), w = rnd_r(g, 0.3, 0.62);
        l[m++] = shape(BAR, 0.5 - s * o + c * t, 0.5 + c * o + s * t, w * (1 - lv * 0.1), deg, pick(g, bg, -1, -1));
    }
    if (rnd(g) < 0.6) {
        double x = rnd_r(g, 0.35, 0.65), y = rnd_r(g, 0.35, 0.65);
        l[m++] = shape(BAR, x, y, 0.3, deg + 90, pick(g, bg, -1, -1));
    }
    paint_overlapping(g, l, m);
    int ink = pick(g, bg, -1, -1);
    for (int i = 0; i < 2 + lv; i++) {
        double o = rnd_r(g, -0.4, 0.4);
        fill(g, box(0.5 - s * o, 0.5 + c * o, 1.0, 0.0045, deg, ink));
    }
}

/* ---------- public ---------- */
static int style_of(uint32_t series_hash) {
    return (int)(scramble(series_hash ^ 0x9E3779B9u) % AUTO_COVER_STYLES);
}

int auto_cover_style(const char *title) {
    char key[KEY_MAX];
    int letters;
    size_t n = make_key(title, key, &letters);
    return style_of(hash_n(key, series_len(key, n)));
}

uint8_t *auto_cover_render(const char *title, int size) {
    static void (*const DRAW[AUTO_COVER_STYLES])(Ctx *, int) = {
        draw_collage, draw_overlap, draw_blocks, draw_diamond, draw_flow, draw_tilt
    };
    static const uint8_t FLAT[5][4] = { { 0, 0, 0, 0 }, { 1, 1, 1, 1 }, { 2, 2, 2, 2 }, { 3, 3, 3, 3 }, { 4, 4, 4, 4 } };
    if (size <= 0 || size > 1024) return NULL;
    int ss = size <= 256 ? 4 : 3, letters;
    char key[KEY_MAX];
    size_t len = make_key(title, key, &letters);
    uint32_t sh = hash_n(key, series_len(key, len));

    Ctx g;
    memset(&g, 0, sizeof(g));
    g.n = size * ss;
    g.pal = PAL[sh % NPAL];
    g.rnd = hash_n(key, len);
    if (!g.rnd) g.rnd = 1;
    for (int i = 0; i < 4; i++) (void)rnd(&g);
    for (int i = 0; i < 5; i++) for (int j = 0; j < 5; j++) {
        double a = luminance(g.pal[i]), b = luminance(g.pal[j]);
        g.con[i][j] = (fmax(a, b) + 0.05) / (fmin(a, b) + 0.05);
    }
    clip_to(&g, 0, 0, 1, 1);
    g.ix = calloc((size_t)g.n, (size_t)g.n);
    uint8_t *px = malloc((size_t)size * (size_t)size * 4);
    if (!g.ix || !px) { free(g.ix); free(px); return NULL; }

    DRAW[style_of(sh)](&g, letters <= 3 ? 0 : letters <= 12 ? 1 : 2);

    unsigned area = (unsigned)(ss * ss);
    for (int y = 0; y < size; y++) for (int x = 0; x < size; x++) {
        uint8_t *o = px + ((size_t)y * size + x) * 4;
        const uint8_t *s0 = g.ix + (size_t)(y * ss) * g.n + x * ss;
        int flat = 1;
        for (int j = 0; j < ss && flat; j++) flat = !memcmp(s0 + (size_t)j * g.n, FLAT[s0[0]], (size_t)ss);
        if (flat) {                 /* most pixels lie inside one colour */
            uint32_t c = g.pal[s0[0]];
            o[0] = (uint8_t)(c >> 16); o[1] = (uint8_t)(c >> 8); o[2] = (uint8_t)c; o[3] = 255;
            continue;
        }
        unsigned r = area / 2, gr = area / 2, b = area / 2;
        for (int j = 0; j < ss; j++) {
            const uint8_t *s = g.ix + (size_t)(y * ss + j) * g.n + x * ss;
            for (int i = 0; i < ss; i++) {
                uint32_t c = g.pal[s[i]];
                r += c >> 16; gr += (c >> 8) & 255; b += c & 255;
            }
        }
        o[0] = (uint8_t)(r / area); o[1] = (uint8_t)(gr / area); o[2] = (uint8_t)(b / area); o[3] = 255;
    }
    free(g.ix);
    return px;
}
