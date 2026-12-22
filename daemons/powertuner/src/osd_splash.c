#include "osd_splash.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---------------- Requests ---------------- */

static void copy_line(const char **p, const char *end, char *out, size_t out_sz) {
    size_t n = 0;
    while (*p < end && **p != '\n') {
        if (n + 1 < out_sz) out[n++] = **p;
        (*p)++;
    }
    if (*p < end) (*p)++;
    /* never leave half a UTF-8 character behind when the line was cut */
    if (n + 1 == out_sz) {
        size_t k = n;
        while (k > 0 && ((unsigned char)out[k - 1] & 0xC0) == 0x80) k--;
        if (k > 0) {
            unsigned char c = (unsigned char)out[k - 1];
            size_t need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
            if (n - (k - 1) < need) n = k - 1;
        }
    }
    out[n] = '\0';
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

int spl_parse(const char *buf, size_t len, SplRequest *out) {
    static const char *const VERBS[] = { "open", "cover", "ready", "close" };
    char head[160], verb[12] = "";
    const char *p = buf, *end = buf + len;
    memset(out, 0, sizeof(*out));
    copy_line(&p, end, head, sizeof(head));
    int n = sscanf(head, "%11s %d %d %d %d %d %d %d %d %d", verb, &out->x, &out->y, &out->w, &out->h,
                   &out->radius, &out->icon_x, &out->icon_y, &out->icon_size, &out->hold_ms);
    if (n < 1) return -1;
    int v = -1;
    for (int i = 0; i < 4; i++) if (strcmp(verb, VERBS[i]) == 0) v = i;
    if (v < 0) return -1;
    out->verb = (SplVerb)v;
    if (out->verb != SPL_REQ_READY && n != 10) return -1;
    copy_line(&p, end, out->glyph, sizeof(out->glyph));
    copy_line(&p, end, out->title, sizeof(out->title));

    /* Keep the card on screen: everything below relies on it */
    if (out->w > 0 && out->h > 0) {
        int x1 = clampi(out->x + out->w, 1, SPL_W), y1 = clampi(out->y + out->h, 1, SPL_H);
        out->x = clampi(out->x, 0, x1 - 1);
        out->y = clampi(out->y, 0, y1 - 1);
        out->w = x1 - out->x;
        out->h = y1 - out->y;
        int m = (out->w < out->h ? out->w : out->h) / 2;
        out->radius = clampi(out->radius, 0, m);
    } else {
        out->w = out->h = out->radius = 0;
    }
    out->hold_ms = clampi(out->hold_ms, 200, 10000);
    return 0;
}

/* ---------------- Shape ---------------- */

typedef struct { float x0, y0, x1, y1, r; } Shape;

static float lerpf(float a, float b, float t) { return a + (b - a) * t; }
static float clamp01(float v) { return v < 0.f ? 0.f : v > 1.f ? 1.f : v; }

static Shape shape_at(const Splash *s, float p) {
    const SplRequest *f = &s->from;
    Shape o;
    o.x0 = lerpf((float)f->x, 0.f, p);
    o.y0 = lerpf((float)f->y, 0.f, p);
    o.x1 = lerpf((float)(f->x + f->w), (float)SPL_W, p);
    o.y1 = lerpf((float)(f->y + f->h), (float)SPL_H, p);
    o.r  = lerpf((float)f->radius, 0.f, p);
    return o;
}

/* Solid part of a row, and how much of the pixel on either side of it is covered */
static void row_span(const Shape *o, int y, int *l, int *r, int *cl, int *cr) {
    float yc = (float)y + 0.5f;
    *l = *r = *cl = *cr = 0;
    if (yc < o->y0 || yc > o->y1) return;
    float d = 0.f, inset = 0.f;
    if (yc < o->y0 + o->r) d = o->y0 + o->r - yc;
    else if (yc > o->y1 - o->r) d = yc - (o->y1 - o->r);
    if (d > 0.f) inset = o->r - sqrtf(o->r * o->r > d * d ? o->r * o->r - d * d : 0.f);
    float fl = o->x0 + inset, fr = o->x1 - inset;
    if (fr <= fl) return;
    *l = (int)ceilf(fl - 0.002f);
    *r = (int)floorf(fr + 0.002f);
    if (*l < 0) *l = 0;
    if (*r > SPL_W) *r = SPL_W;
    if (*r <= *l) { *l = *r = 0; return; }
    *cl = clampi((int)(((float)*l - fl) * 255.f), 0, 255);
    *cr = clampi((int)((fr - (float)*r) * 255.f), 0, 255);
}

static void fill(uint32_t *row, int a, int b, uint32_t c) {
    for (int x = a; x < b; x++) row[x] = c;
}

static uint32_t mix(uint32_t under, uint32_t over, int a) {
    if (a <= 0) return under;
    if (a >= 255) return over;
    uint32_t ia = 255u - (uint32_t)a, ua = (uint32_t)a;
    uint32_t rb = ((under & 0xFF00FFu) * ia + (over & 0xFF00FFu) * ua + 0x800080u) >> 8 & 0xFF00FFu;
    uint32_t g = ((under & 0x00FF00u) * ia + (over & 0x00FF00u) * ua + 0x008000u) >> 8 & 0x00FF00u;
    return 0xFF000000u | rb | g;
}

/* Edge pixel over the desktop snapshot, or over nothing when the desktop itself shows through */
static uint32_t edge(uint32_t under, uint32_t card, int a) {
    if ((under >> 24) == 0) return a <= 0 ? 0u : ((uint32_t)a << 24) | (card & 0xFFFFFFu);
    return mix(under, card, a);
}

/* ---------------- Icon and title ---------------- */

static void icon_box(const Splash *s, float p, int *x, int *y, int *size) {
    const SplRequest *f = &s->from;
    float fs = (float)f->icon_size, fx = (float)f->icon_x, fy = (float)f->icon_y;
    if (f->icon_size <= 0) {                    /* text-only card: grow out of its middle */
        fs = (float)(f->h < f->w ? f->h : f->w) * 0.6f;
        if (fs > 72.f) fs = 72.f;
        fx = (float)f->x + ((float)f->w - fs) / 2.f;
        fy = (float)f->y + ((float)f->h - fs) / 2.f;
    }
    *x = (int)(lerpf(fx, SPL_ICON_X, p) + 0.5f);
    *y = (int)(lerpf(fy, SPL_ICON_Y, p) + 0.5f);
    *size = (int)(lerpf(fs, SPL_ICON, p) + 0.5f);
    if (*size < 8) *size = 8;
}

static int mask_at(const SplMask *m, float x, float y) {
    if (!m->a) return 0;
    x -= 0.5f; y -= 0.5f;
    int ix = (int)floorf(x), iy = (int)floorf(y);
    float fx = x - (float)ix, fy = y - (float)iy, v = 0.f;
    for (int j = 0; j < 2; j++) {
        for (int i = 0; i < 2; i++) {
            int px = ix + i, py = iy + j;
            if (px < 0 || py < 0 || px >= m->w || py >= m->h) continue;
            v += (float)m->a[py * m->w + px] * (i ? fx : 1.f - fx) * (j ? fy : 1.f - fy);
        }
    }
    return (int)(v + 0.5f);
}

static uint32_t icon_pixel(const Splash *s, uint32_t c, int x, int y) {
    float size = (float)s->bs, half = size / 2.f, k = SPL_ICON / size;
    float r = s->icon_radius / k;
    if (r > half) r = half;
    float dx = fabsf((float)x + 0.5f - half) - (half - r), dy = fabsf((float)y + 0.5f - half) - (half - r);
    float d = (dx > 0.f && dy > 0.f ? sqrtf(dx * dx + dy * dy) : (dx > dy ? dx : dy)) - r;
    int cov = (int)(clamp01(0.5f - d) * 255.f);
    if (cov <= 0) return c;
    uint32_t tile = s->accent;
    float gx = ((float)x + 0.5f) * k - (float)(SPL_ICON - s->glyph.w) / 2.f;
    float gy = ((float)y + 0.5f) * k - (float)(SPL_ICON - s->glyph.h) / 2.f;
    if (gx > -1.f && gy > -1.f && gx < (float)s->glyph.w + 1.f && gy < (float)s->glyph.h + 1.f)
        tile = mix(tile, s->ink, mask_at(&s->glyph, gx, gy));
    return mix(c, tile, cov);
}

/* Repaint a box of the card's face. Composed in normal memory first: the display buffer is
 * uncached, so it only ever sees one straight write per row. */
static void face(Splash *s, int x0, int y0, int x1, int y1) {
    uint32_t line[SPL_W];
    int tx = (SPL_W - s->title.w) / 2, ty = SPL_TITLE_CY - s->title.h / 2;
    for (int y = clampi(y0, 0, SPL_H); y < clampi(y1, 0, SPL_H); y++) {
        int a = x0 > s->il[y] ? x0 : s->il[y], b = x1 < s->ir[y] ? x1 : s->ir[y];
        if (b <= a) continue;
        for (int x = a; x < b; x++) {
            uint32_t c = s->card;
            if (s->title_a > 0 && s->title.a && x >= tx && x < tx + s->title.w && y >= ty && y < ty + s->title.h)
                c = mix(c, s->text, s->title.a[(y - ty) * s->title.w + (x - tx)] * s->title_a / 255);
            if (s->bs > 0 && x >= s->bx && x < s->bx + s->bs && y >= s->by && y < s->by + s->bs)
                c = icon_pixel(s, c, x - s->bx, y - s->by);
            line[x] = c;
        }
        memcpy(s->px + (size_t)y * SPL_W + a, line + a, (size_t)(b - a) * 4u);
    }
}

static void move_face(Splash *s, float p, int title_a) {
    int ox = s->bx, oy = s->by, os = s->bs;
    icon_box(s, p, &s->bx, &s->by, &s->bs);
    int title_moved = title_a != s->title_a;
    s->title_a = title_a;
    int x0 = s->bx, y0 = s->by, x1 = s->bx + s->bs, y1 = s->by + s->bs;
    if (os > 0) {
        if (ox < x0) x0 = ox;
        if (oy < y0) y0 = oy;
        if (ox + os > x1) x1 = ox + os;
        if (oy + os > y1) y1 = oy + os;
    }
    if (os == 0 || ox != s->bx || oy != s->by || os != s->bs) face(s, x0, y0, x1, y1);
    if (title_moved && s->title.a)
        face(s, (SPL_W - s->title.w) / 2, SPL_TITLE_CY - s->title.h / 2,
             (SPL_W + s->title.w + 1) / 2, SPL_TITLE_CY + (s->title.h + 1) / 2);
}

/* ---------------- Steps ---------------- */

void spl_begin(Splash *s, const SplRequest *from) {
    s->from = *from;
    if (s->from.w <= 0 || s->from.h <= 0) {     /* no card: a small one in the middle */
        s->from.w = 320; s->from.h = 240; s->from.radius = 24;
        s->from.x = (SPL_W - s->from.w) / 2;
        s->from.y = (SPL_H - s->from.h) / 2;
        s->from.icon_size = 0;
    }
    memset(s->il, 0, sizeof(s->il));
    memset(s->ir, 0, sizeof(s->ir));
    s->bs = 0;
    s->title_a = 0;
}

void spl_grow(Splash *s, float p) {
    p = clamp01(p);
    Shape o = shape_at(s, p);
    for (int y = 0; y < SPL_H; y++) {
        int l, r, cl, cr;
        row_span(&o, y, &l, &r, &cl, &cr);
        if (r <= l) continue;
        uint32_t *row = s->px + (size_t)y * SPL_W;
        int ol = s->il[y], or = s->ir[y];
        if (or <= ol) {
            fill(row, l, r, s->card);
            ol = r; or = l;                     /* both edges are new */
        } else {
            if (l > ol) l = ol;                 /* rounding never takes pixels back */
            if (r < or) r = or;
            fill(row, l, ol, s->card);
            fill(row, or, r, s->card);
        }
        if (l < ol && l > 0) row[l - 1] = edge(row[l - 1], s->card, cl);
        if (r > or && r < SPL_W) row[r] = edge(row[r], s->card, cr);
        s->il[y] = l;
        s->ir[y] = r;
    }
    /* late enough that the icon, coming from anywhere, has cleared the title's place */
    move_face(s, p, (int)(clamp01((p - 0.85f) / 0.15f) * 255.f + 0.5f));
}

void spl_full(Splash *s) {
    for (int y = 0; y < SPL_H; y++) {
        fill(s->px + (size_t)y * SPL_W, 0, SPL_W, s->card);
        s->il[y] = 0;
        s->ir[y] = SPL_W;
    }
    s->bs = 0;
    s->title_a = 0;
    move_face(s, 1.f, 255);
}

void spl_shrink(Splash *s, float p) {
    p = clamp01(p);
    Shape o = shape_at(s, 1.f - p);
    for (int y = 0; y < SPL_H; y++) {
        int ol = s->il[y], or = s->ir[y], l, r, cl, cr;
        if (or <= ol) continue;
        row_span(&o, y, &l, &r, &cl, &cr);
        if (r > l && l < ol) l = ol;            /* rounding never gives pixels back */
        if (r > or) r = or;
        uint32_t *row = s->px + (size_t)y * SPL_W;
        /* the previous step left a soft edge pixel on either side */
        int a = ol > 0 ? ol - 1 : 0, b = or < SPL_W ? or + 1 : SPL_W;
        if (r <= l) {
            fill(row, a, b, 0u);
            s->il[y] = s->ir[y] = 0;
            continue;
        }
        fill(row, a, l, 0u);
        fill(row, r, b, 0u);
        if (l > 0) row[l - 1] = edge(0u, s->card, cl);
        if (r < SPL_W) row[r] = edge(0u, s->card, cr);
        s->il[y] = l;
        s->ir[y] = r;
    }
    move_face(s, 1.f - p, (int)(clamp01(1.f - p / 0.3f) * 255.f + 0.5f));
}

void spl_dots(Splash *s, int lit) {
    for (int i = 0; i < 3; i++) {
        int cx = SPL_W / 2 + (i - 1) * 28;
        uint32_t c = lit < 0 ? s->card : mix(s->card, s->text, i == lit ? 230 : 70);
        for (int y = -6; y < 6; y++) {
            uint32_t line[12];
            for (int x = -6; x < 6; x++) {
                float d = sqrtf(((float)x + .5f) * ((float)x + .5f) + ((float)y + .5f) * ((float)y + .5f));
                line[x + 6] = mix(s->card, c, (int)(clamp01(5.5f - d) * 255.f));
            }
            memcpy(s->px + (size_t)(SPL_DOTS_Y + y) * SPL_W + cx - 6, line, sizeof(line));
        }
    }
}
