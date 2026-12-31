#define _POSIX_C_SOURCE 200809L

#include "brick_ui.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "stb_image.h"

#define MAX_IMG_DIM 2048

static uint8_t clamp_u8(float v) {
    if (v <= 0.0f) return 0;
    if (v >= 255.0f) return 255;
    return (uint8_t)(v + 0.5f);
}

static void extract_accent_rgba(const uint8_t *rgba, int iw, int ih, BuColor *out) {
    if (!rgba || iw <= 0 || ih <= 0 || !out) return;
    int min_dim = (iw < ih) ? iw : ih;
    int step = min_dim / 64;
    if (step < 1) step = 1;

    float bw[12] = {0}, br[12] = {0}, bg[12] = {0}, bb[12] = {0};
    double nr = 0.0, ng = 0.0, nb = 0.0;
    uint64_t ncnt = 0;

    for (int y = 0; y < ih; y += step) {
        for (int x = 0; x < iw; x += step) {
            const uint8_t *p = rgba + ((size_t)y * (size_t)iw + (size_t)x) * 4u;
            if (p[3] < 128) continue;
            int r = p[0], g = p[1], b = p[2];
            nr += (double)r;
            ng += (double)g;
            nb += (double)b;
            ncnt++;

            int mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
            int mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
            int delta = mx - mn;
            int lum = (r * 299 + g * 587 + b * 114) / 1000;
            if (delta < 24 || lum < 25 || lum > 235) continue;

            float hue = 0.0f;
            float fd = (float)delta;
            if (mx == r) {
                hue = 60.0f * (float)(g - b) / fd;
                if (hue < 0.0f) hue += 360.0f;
            } else if (mx == g) {
                hue = 60.0f * (2.0f + (float)(b - r) / fd);
            } else {
                hue = 60.0f * (4.0f + (float)(r - g) / fd);
            }
            int bkt = ((int)(hue / 30.0f)) % 12;
            if (bkt < 0) bkt += 12;

            float sat = fd / (float)(mx > 0 ? mx : 1);
            float mid = 1.0f - fabsf((float)lum - 128.0f) / 128.0f;
            if (mid < 0.15f) mid = 0.15f;
            float w = sat * sat * mid;
            bw[bkt] += w;
            br[bkt] += (float)r * w;
            bg[bkt] += (float)g * w;
            bb[bkt] += (float)b * w;
        }
    }

    int best = -1;
    float best_w = 0.0f;
    for (int i = 0; i < 12; i++) {
        if (bw[i] > best_w) {
            best_w = bw[i];
            best = i;
        }
    }

    float fr = 128.0f, fg = 128.0f, fb = 128.0f;
    if (best >= 0 && best_w >= 1.0f) {
        fr = br[best] / best_w;
        fg = bg[best] / best_w;
        fb = bb[best] / best_w;
    } else if (ncnt > 0) {
        fr = (float)(nr / (double)ncnt);
        fg = (float)(ng / (double)ncnt);
        fb = (float)(nb / (double)ncnt);
    }

    /* Cap extreme chroma (delta <= 190) before final luminance clamp */
    float fmx = fr > fg ? (fr > fb ? fr : fb) : (fg > fb ? fg : fb);
    float fmn = fr < fg ? (fr < fb ? fr : fb) : (fg < fb ? fg : fb);
    float flum = fr * 0.299f + fg * 0.587f + fb * 0.114f;
    float fdel = fmx - fmn;
    if (fdel > 190.0f) {
        float k = 190.0f / fdel;
        fr = flum + (fr - flum) * k;
        fg = flum + (fg - flum) * k;
        fb = flum + (fb - flum) * k;
    }

    /* Clamp final luminance into [72, 200] for readability on dark & light themes */
    flum = fr * 0.299f + fg * 0.587f + fb * 0.114f;
    if (flum < 72.0f) {
        float lift = 72.0f - flum;
        fr += lift;
        fg += lift;
        fb += lift;
    } else if (flum > 200.0f) {
        float drop = flum - 200.0f;
        fr -= drop;
        fg -= drop;
        fb -= drop;
    }

    out->r = clamp_u8(fr);
    out->g = clamp_u8(fg);
    out->b = clamp_u8(fb);
    out->a = 255;
}

static void box_halve_rgba(const uint8_t *src, int sw, int sh, uint8_t *dst, int dw, int dh) {
    for (int y = 0; y < dh; y++) {
        int sy = y * 2;
        const uint8_t *r0 = src + (size_t)sy * (size_t)sw * 4u;
        const uint8_t *r1 = src + (size_t)(sy + 1 < sh ? sy + 1 : sh - 1) * (size_t)sw * 4u;
        uint8_t *dp = dst + (size_t)y * (size_t)dw * 4u;
        for (int x = 0; x < dw; x++) {
            int sx0 = x * 2;
            int sx1 = (sx0 + 1 < sw) ? (sx0 + 1) : (sw - 1);
            const uint8_t *p00 = r0 + (size_t)sx0 * 4u;
            const uint8_t *p01 = r0 + (size_t)sx1 * 4u;
            const uint8_t *p10 = r1 + (size_t)sx0 * 4u;
            const uint8_t *p11 = r1 + (size_t)sx1 * 4u;
            for (int c = 0; c < 4; c++) {
                dp[x * 4 + c] = (uint8_t)((p00[c] + p01[c] + p10[c] + p11[c] + 2) >> 2);
            }
        }
    }
}

static void bilinear_resample_rgba(const uint8_t *src, int sw, int sh, uint8_t *dst, int dw, int dh) {
    for (int y = 0; y < dh; y++) {
        float fy = ((float)y + 0.5f) * (float)sh / (float)dh - 0.5f;
        if (fy < 0.0f) fy = 0.0f;
        if (fy > (float)(sh - 1)) fy = (float)(sh - 1);
        int y0 = (int)fy;
        int y1 = (y0 + 1 < sh) ? (y0 + 1) : (sh - 1);
        float wy = fy - (float)y0;
        const uint8_t *ry0 = src + (size_t)y0 * (size_t)sw * 4u;
        const uint8_t *ry1 = src + (size_t)y1 * (size_t)sw * 4u;
        uint8_t *dp = dst + (size_t)y * (size_t)dw * 4u;

        for (int x = 0; x < dw; x++) {
            float fx = ((float)x + 0.5f) * (float)sw / (float)dw - 0.5f;
            if (fx < 0.0f) fx = 0.0f;
            if (fx > (float)(sw - 1)) fx = (float)(sw - 1);
            int x0 = (int)fx;
            int x1 = (x0 + 1 < sw) ? (x0 + 1) : (sw - 1);
            float wx = fx - (float)x0;
            const uint8_t *p00 = ry0 + (size_t)x0 * 4u;
            const uint8_t *p01 = ry0 + (size_t)x1 * 4u;
            const uint8_t *p10 = ry1 + (size_t)x0 * 4u;
            const uint8_t *p11 = ry1 + (size_t)x1 * 4u;
            for (int c = 0; c < 4; c++) {
                float top = (float)p00[c] + ((float)p01[c] - (float)p00[c]) * wx;
                float bot = (float)p10[c] + ((float)p11[c] - (float)p10[c]) * wx;
                dp[x * 4 + c] = clamp_u8(top + (bot - top) * wy);
            }
        }
    }
}

static void apply_aa_round_mask(uint8_t *rgba, int w, int h, int round_r) {
    if (!rgba || round_r <= 0 || w < 2 || h < 2) return;
    int r = round_r;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r <= 0) return;

    float fr = (float)r;
    for (int ly = 0; ly < r; ly++) {
        float dy = fr - ((float)ly + 0.5f);
        for (int lx = 0; lx < r; lx++) {
            float dx = fr - ((float)lx + 0.5f);
            float d = sqrtf(dx * dx + dy * dy) - (fr - 0.5f);
            if (d <= -0.5f) continue;
            float a = (d >= 0.5f) ? 0.0f : (0.5f - d);

            int xs[4] = { lx, w - 1 - lx, lx, w - 1 - lx };
            int ys[4] = { ly, ly, h - 1 - ly, h - 1 - ly };
            for (int k = 0; k < 4; k++) {
                uint8_t *px = rgba + ((size_t)ys[k] * (size_t)w + (size_t)xs[k]) * 4u;
                px[3] = (uint8_t)((float)px[3] * a + 0.5f);
            }
        }
    }
}

uint8_t *bu_decode_image_rgba(const uint8_t *buf, size_t len, int target_size, int round_r,
                               int *out_w, int *out_h, BuColor *out_accent) {
    if (!buf || len == 0 || len > 16 * 1024 * 1024) return NULL;
    int iw = 0, ih = 0, ic = 0;
    if (!stbi_info_from_memory(buf, (int)len, &iw, &ih, &ic)) return NULL;
    if (iw <= 0 || ih <= 0 || iw > MAX_IMG_DIM || ih > MAX_IMG_DIM) return NULL;

    uint8_t *raw = stbi_load_from_memory(buf, (int)len, &iw, &ih, &ic, 4);
    if (!raw) return NULL;

    if (out_accent) {
        extract_accent_rgba(raw, iw, ih, out_accent);
    }

    if (target_size <= 0) {
        if (round_r > 0) apply_aa_round_mask(raw, iw, ih, round_r);
        if (out_w) *out_w = iw;
        if (out_h) *out_h = ih;
        return raw;
    }

    uint8_t *dst = malloc((size_t)target_size * (size_t)target_size * 4u);
    if (!dst) {
        stbi_image_free(raw);
        return NULL;
    }

    uint8_t *work = raw;
    int work_owned = 0;
    int cw = iw, ch = ih;

    /* Multi-level 2x box-filter cascade: first halving allocates 1/4 buffer and frees stbi raw;
       subsequent halvings execute in-place with zero extra heap allocation. */
    while (cw >= target_size * 2 && ch >= target_size * 2) {
        int nw = cw / 2;
        int nh = ch / 2;
        if (!work_owned) {
            uint8_t *half = malloc((size_t)nw * (size_t)nh * 4u);
            if (!half) break;
            box_halve_rgba(work, cw, ch, half, nw, nh);
            stbi_image_free(raw);
            raw = NULL;
            work = half;
            work_owned = 1;
        } else {
            box_halve_rgba(work, cw, ch, work, nw, nh);
        }
        cw = nw;
        ch = nh;
    }

    bilinear_resample_rgba(work, cw, ch, dst, target_size, target_size);
    if (work_owned) free(work);
    else stbi_image_free(raw);

    if (round_r > 0) apply_aa_round_mask(dst, target_size, target_size, round_r);

    if (out_w) *out_w = target_size;
    if (out_h) *out_h = target_size;
    return dst;
}
