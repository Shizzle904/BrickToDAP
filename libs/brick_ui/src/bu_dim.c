#include "bu_dim.h"

#include <stdio.h>
#include <string.h>

static const BuColor C_BG    = {   5,   4,   3, 255 };
static const BuColor C_MAIN  = { 185, 178, 166, 255 };
static const BuColor C_SUB   = { 111, 107, 100, 255 };
static const BuColor C_FAINT = {  86,  82,  76, 255 };
static const BuColor C_TRACK = {  28,  26,  23, 255 };

/* Accent mixed into the background; the page stays opaque so both callbacks can stay simple */
static BuColor tone(BuColor a, int pct) {
    BuColor c = { (uint8_t)(C_BG.r + (a.r - C_BG.r) * pct / 100),
                  (uint8_t)(C_BG.g + (a.g - C_BG.g) * pct / 100),
                  (uint8_t)(C_BG.b + (a.b - C_BG.b) * pct / 100), 255 };
    return c;
}

static void rect(const BuDimCanvas *cv, int x, int y, int w, int h, int r, BuColor c) {
    cv->fill(cv->ctx, x, y, w, h, r, c);
}

static void dot(const BuDimCanvas *cv, int cx, int cy, int r, BuColor c) {
    rect(cv, cx - r, cy - r, r * 2, r * 2, r, c);
}

/* Ring / frame on the solid background: fill, then punch out the inside */
static void ring(const BuDimCanvas *cv, int cx, int cy, int r, int t, BuColor c) {
    dot(cv, cx, cy, r, c);
    dot(cv, cx, cy, r - t, C_BG);
}

static void frame(const BuDimCanvas *cv, int x, int y, int w, int h, int r, int t, BuColor c) {
    rect(cv, x, y, w, h, r, c);
    rect(cv, x + t, y + t, w - t * 2, h - t * 2, r > t ? r - t : 0, C_BG);
}

static void stroke(const BuDimCanvas *cv, int x0, int y0, int x1, int y1, int t, BuColor c) {
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y1 - y0 : y0 - y1;
    int n = (dx > dy ? dx : dy) / (t > 3 ? t / 2 : 2) + 1;
    for (int i = 0; i <= n; i++)
        rect(cv, x0 + (x1 - x0) * i / n - t / 2, y0 + (y1 - y0) * i / n - t / 2, t, t, t / 2, c);
}

/* Seven-segment digits: no app has a font this large, and rects are the cheapest thing to draw */
static void digit(const BuDimCanvas *cv, int d, int x, int y, int w, int h, int t, BuColor c) {
    static const uint8_t SEG[10] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };
    const int hh = h / 2, s = SEG[d % 10];
    if (s & 0x01) rect(cv, x + t / 2, y, w - t, t, t / 2, c);                       /* a */
    if (s & 0x02) rect(cv, x + w - t, y + t / 2, t, hh - t / 2, t / 2, c);           /* b */
    if (s & 0x04) rect(cv, x + w - t, y + hh, t, hh - t / 2, t / 2, c);              /* c */
    if (s & 0x08) rect(cv, x + t / 2, y + h - t, w - t, t, t / 2, c);                /* d */
    if (s & 0x10) rect(cv, x, y + hh, t, hh - t / 2, t / 2, c);                      /* e */
    if (s & 0x20) rect(cv, x, y + t / 2, t, hh - t / 2, t / 2, c);                   /* f */
    if (s & 0x40) rect(cv, x + t / 2, y + hh - t / 2, w - t, t, t / 2, c);           /* g */
}

static void pair(const BuDimCanvas *cv, int v, int x, int y, int w, int h, int t, BuColor c) {
    digit(cv, v / 10, x, y, w, h, t, c);
    digit(cv, v % 10, x + w + t * 2, y, w, h, t, c);
}

static void clock_row(const BuDimCanvas *cv, const BuDimModel *m, int x, int y) {
    const int w = 58, h = 108, t = 9, step = w * 2 + t * 2;
    pair(cv, m->hour, x, y, w, h, t, C_MAIN);
    dot(cv, x + step + 26, y + h / 3, 7, C_MAIN);
    dot(cv, x + step + 26, y + h * 2 / 3, 7, C_MAIN);
    pair(cv, m->minute, x + step + 52, y, w, h, t, C_MAIN);
}

/* ---------------- Skin silhouettes (left column, about 440 x 460) ---------------- */

static void motif_record(const BuDimCanvas *cv, BuColor a) {
    ring(cv, 260, 350, 208, 3, tone(a, 34));
    ring(cv, 260, 350, 176, 2, tone(a, 22));
    ring(cv, 260, 350, 150, 2, tone(a, 22));
    ring(cv, 260, 350, 124, 2, tone(a, 22));
    ring(cv, 260, 350, 78, 3, tone(a, 34));
    ring(cv, 260, 350, 10, 4, tone(a, 45));
    ring(cv, 462, 160, 22, 6, tone(a, 55));
    stroke(cv, 462, 182, 438, 372, 8, tone(a, 55));
    stroke(cv, 438, 372, 390, 428, 8, tone(a, 55));
}

static void motif_reels(const BuDimCanvas *cv, BuColor a) {
    static const int HX[5] = { 0, 53, 33, -33, -53 }, HY[5] = { -56, -17, 45, 45, -17 };
    for (int k = 0; k < 2; k++) {
        int cx = 158 + k * 224;
        ring(cv, cx, 290, 106, 3, tone(a, 42));
        for (int i = 0; i < 5; i++) ring(cv, cx + HX[i], 290 + HY[i], 26, 2, tone(a, 32));
        ring(cv, cx, 290, 16, 3, tone(a, 50));
    }
    stroke(cv, 158, 398, 158, 452, 3, tone(a, 30));
    stroke(cv, 382, 398, 382, 452, 3, tone(a, 30));
    frame(cv, 100, 452, 340, 104, 6, 3, tone(a, 42));
    for (int i = 0; i < 12; i++) {
        rect(cv, 114 + i * 27, 462, 14, 8, 2, tone(a, 36));
        rect(cv, 114 + i * 27, 538, 14, 8, 2, tone(a, 36));
    }
}

static void motif_disc_case(const BuDimCanvas *cv, BuColor a) {
    frame(cv, 48, 140, 444, 420, 14, 2, tone(a, 36));
    stroke(cv, 88, 142, 88, 556, 2, tone(a, 36));
    for (int i = 0; i < 2; i++) {
        stroke(cv, 60, 160 + i * 16, 76, 160 + i * 16, 2, tone(a, 30));
        stroke(cv, 60, 524 + i * 16, 76, 524 + i * 16, 2, tone(a, 30));
    }
    ring(cv, 290, 350, 180, 3, tone(a, 48));
    ring(cv, 290, 350, 58, 2, tone(a, 40));
    ring(cv, 290, 350, 24, 3, tone(a, 48));
}

static void motif_cassette(const BuDimCanvas *cv, BuColor a) {
    frame(cv, 46, 206, 448, 288, 16, 3, tone(a, 42));
    frame(cv, 74, 232, 392, 190, 8, 3, tone(a, 32));
    frame(cv, 140, 296, 260, 92, 46, 3, tone(a, 42));
    stroke(cv, 136, 492, 160, 444, 3, tone(a, 36));
    stroke(cv, 160, 444, 380, 444, 3, tone(a, 36));
    stroke(cv, 380, 444, 404, 492, 3, tone(a, 36));
    for (int k = 0; k < 2; k++) {
        int cx = 188 + k * 164;
        ring(cv, cx, 342, 30, 4, tone(a, 62));
        stroke(cv, cx - 18, 342, cx + 18, 342, 4, tone(a, 62));
        stroke(cv, cx, 324, cx, 360, 4, tone(a, 62));
    }
}

static void motif_vhs(const BuDimCanvas *cv, BuColor a) {
    frame(cv, 46, 210, 448, 256, 10, 3, tone(a, 45));
    frame(cv, 88, 230, 364, 62, 4, 3, tone(a, 36));
    frame(cv, 88, 312, 364, 124, 8, 3, tone(a, 45));
    for (int k = 0; k < 2; k++) {
        int cx = 158 + k * 224;
        ring(cv, cx, 374, 46, 3, tone(a, 45));
        ring(cv, cx, 374, 18, 7, tone(a, 60));
    }
    frame(cv, 222, 344, 96, 60, 0, 3, tone(a, 32));
}

static void motif_petal(const BuDimCanvas *cv, BuColor a) {
    static const int P[4][3] = { { 92, 190, 15 }, { 448, 224, 13 }, { 110, 500, 12 }, { 360, 544, 14 } };
    static const int BX[5] = { 0, 55, 34, -34, -55 }, BY[5] = { -58, -18, 47, 47, -18 };
    ring(cv, 270, 350, 190, 10, tone(a, 22));
    dot(cv, 270, 350, 150, tone(a, 7));
    for (int i = 0; i < 4; i++) rect(cv, P[i][0], P[i][1], P[i][2] * 2, P[i][2] + 4, P[i][2] / 2 + 2, tone(a, 42));
    for (int i = 0; i < 5; i++) dot(cv, 270 + BX[i], 350 + BY[i], 40, tone(a, 24));
    dot(cv, 270, 350, 24, tone(a, 46));
}

/* ---------------- Page ---------------- */

static double step_time(double t) {
    if (!(t > 0.0) || t > 360000.0) return 0.0;
    return (double)((long)t / BU_DIM_PROGRESS_STEP * BU_DIM_PROGRESS_STEP);
}

static void fmt_time(double sec, char *out, size_t n) {
    long s = (sec > 0.0 && sec < 360000.0) ? (long)sec : 0;
    if (s >= 3600) snprintf(out, n, "%ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60);
    else snprintf(out, n, "%ld:%02ld", s / 60, s % 60);
}

static void say(const BuDimCanvas *cv, int size, const char *s, int x, int y, int w, int lines,
                BuTextAlign al, BuColor c) {
    if (s && s[0]) cv->text(cv->ctx, size, s, x, y, w, lines, al, c);
}

void bu_dim_draw(const BuDimCanvas *cv, const BuDimModel *m) {
    if (!cv || !cv->fill || !cv->text || !m) return;
    const BuColor a = m->accent;
    const int mag = (m->layout == BU_HOME_MAGAZINE);
    rect(cv, 0, 0, BU_SCREEN_W, BU_SCREEN_H, 0, C_BG);

    switch (m->layout) {
    case BU_HOME_JEWEL_CD: motif_disc_case(cv, a); break;
    case BU_HOME_CASSETTE: if (m->video) motif_vhs(cv, a); else motif_cassette(cv, a); break;
    case BU_HOME_PETAL:    motif_petal(cv, a); break;
    case BU_HOME_MAGAZINE:
        rect(cv, 56, 56, BU_SCREEN_W - 112, 2, 0, C_FAINT);
        pair(cv, m->hour, 70, 104, 150, 240, 24, C_MAIN);
        pair(cv, m->minute, 70, 384, 150, 240, 24, C_SUB);
        rect(cv, 512, 96, 1, 540, 0, C_FAINT);
        break;
    default:               if (m->video) motif_reels(cv, a); else motif_record(cv, a); break;
    }

    const int x = 548, w = 428;
    if (!mag) clock_row(cv, m, x, 110);

    char st[96] = "";
    if (m->bat_pct >= 0) snprintf(st, sizeof(st), "%s %d%%%s", bu_tr("电量", "Battery"), m->bat_pct, m->charging ? "+" : "");
    if (m->status && m->status[0]) {
        size_t n = strlen(st);
        snprintf(st + n, sizeof(st) - n, "%s%s", n ? " \xC2\xB7 " : "", m->status);
    }
    say(cv, BU_DIM_TEXT_S, st, x, 244, w, 1, BU_ALIGN_LEFT, C_SUB);

    say(cv, BU_DIM_TEXT_L, m->title, x, 320, w, 2, BU_ALIGN_LEFT, C_MAIN);
    say(cv, BU_DIM_TEXT_M, m->artist, x, 408, w, 1, BU_ALIGN_LEFT, C_SUB);
    say(cv, BU_DIM_TEXT_L, m->line, x, 470, w, 2, BU_ALIGN_LEFT, tone(a, 80));
    say(cv, BU_DIM_TEXT_S, m->next_line, x, 564, w, 2, BU_ALIGN_LEFT, C_FAINT);

    if (m->duration > 0.0) {
        char t1[24], t2[24];
        double el = step_time(m->elapsed);
        double frac = el / m->duration;
        if (frac < 0.0 || frac != frac) frac = 0.0; else if (frac > 1.0) frac = 1.0;
        fmt_time(el, t1, sizeof(t1));
        fmt_time(m->duration, t2, sizeof(t2));
        say(cv, BU_DIM_TEXT_S, t1, 56, 668, 160, 1, BU_ALIGN_LEFT, C_SUB);
        say(cv, BU_DIM_TEXT_S, t2, BU_SCREEN_W - 56, 668, 160, 1, BU_ALIGN_RIGHT, C_SUB);
        rect(cv, 56, 704, BU_SCREEN_W - 112, 4, 2, C_TRACK);
        int fw = (int)((BU_SCREEN_W - 112) * frac);
        if (fw > 0) rect(cv, 56, 704, fw < 4 ? 4 : fw, 4, 2, tone(a, 60));
    }
    if (m->paused) say(cv, BU_DIM_TEXT_S, bu_tr("已暂停", "Paused"), BU_SCREEN_W / 2, 668, 200, 1, BU_ALIGN_CENTER, C_SUB);
    say(cv, BU_DIM_TEXT_S, m->hint, BU_SCREEN_W / 2, 724, BU_SCREEN_W - 112, 1, BU_ALIGN_CENTER, C_SUB);
}

static uint32_t mix(uint32_t h, const void *p, size_t n) {
    const unsigned char *s = p;
    while (n--) h = (h ^ *s++) * 16777619u;
    return h;
}

static uint32_t mix_str(uint32_t h, const char *s) {
    return s ? mix(h, s, strlen(s) + 1) : mix(h, "\x01", 1);
}

uint32_t bu_dim_signature(const BuDimModel *m) {
    uint32_t h = 2166136261u;
    if (!m) return h;
    long v[9] = { m->layout, m->video, m->hour * 60 + m->minute, m->bat_pct, m->charging, m->paused,
                  (long)step_time(m->elapsed), (long)m->duration,
                  (long)((m->accent.r << 16) | (m->accent.g << 8) | m->accent.b) };
    h = mix(h, v, sizeof(v));
    h = mix_str(h, m->status);
    h = mix_str(h, m->title);
    h = mix_str(h, m->artist);
    h = mix_str(h, m->line);
    h = mix_str(h, m->next_line);
    h = mix_str(h, m->hint);
    return h;
}
