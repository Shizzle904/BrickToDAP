/*
 * Installer step list, drawn once into the framebuffer and left there.
 *   brick_install_ui <1..7>          that step is running, earlier ones are done
 *   brick_install_ui fail <1..7>     that step failed
 *   ... --out FILE                   write a raw 1024x768 BGRA picture instead (tests)
 * No SDL or font code: it has to work while nothing else is running.
 */
#define _GNU_SOURCE
#include "install_text.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define W     1024
#define H     768
#define STEPS 7

#define C_BG    0xFF101418u
#define C_TEXT  0xFFF2F4F7u
#define C_DIM   0xFF7C8794u
#define C_ACC   0xFF00C8FFu
#define C_OK    0xFF30D060u
#define C_BAD   0xFFFF4040u

static uint32_t g_px[W * H];

static void rect(int x, int y, int w, int h, uint32_t c) {
    for (int j = y < 0 ? 0 : y; j < y + h && j < H; j++)
        for (int i = x < 0 ? 0 : x; i < x + w && i < W; i++) g_px[j * W + i] = c;
}

static uint32_t mix(uint32_t under, uint32_t over, unsigned a) {   /* a: 0..15 */
    uint32_t out = 0xFF000000u;
    for (int s = 0; s < 24; s += 8) {
        unsigned u = (under >> s) & 255u, o = (over >> s) & 255u;
        out |= ((u * (15u - a) + o * a) / 15u) << s;
    }
    return out;
}

static void text(int id, int x, int y, uint32_t c) {
    const InstText *t = &k_texts[id];
    int n = 0;
    for (uint32_t i = 0; i < t->len; i++) {
        unsigned a = t->rle[i] >> 4;
        for (int run = (t->rle[i] & 15) + 1; run > 0; run--, n++) {
            int px = x + n % t->w, py = y + n / t->w;
            if (a && px >= 0 && px < W && py >= 0 && py < H)
                g_px[py * W + px] = mix(g_px[py * W + px], c, a);
        }
    }
}

static void centred(int id, int y, uint32_t c) { text(id, (W - k_texts[id].w) / 2, y, c); }

static void draw(int step, int failed) {
    rect(0, 0, W, H, C_BG);
    centred(TXT_TITLE, 44, C_TEXT);
    centred(TXT_TITLE_EN, 112, C_DIM);
    for (int i = 1; i <= STEPS; i++) {
        int y = 172 + (i - 1) * 64;
        int done = i < step, now = i == step;
        uint32_t mark = done ? C_OK : now ? (failed ? C_BAD : C_ACC) : C_DIM;
        if (now) rect(150, y, W - 300, 56, 0xFF1C242Eu);
        if (done || now) rect(180, y + 16, 24, 24, mark);
        else {
            rect(180, y + 16, 24, 24, mark);
            rect(183, y + 19, 18, 18, C_BG);
        }
        text(TXT_STEP1 + i - 1, 236, y + 28 - k_texts[TXT_STEP1 + i - 1].h / 2,
             now ? (failed ? C_BAD : C_TEXT) : done ? C_TEXT : C_DIM);
        int en = TXT_STEP1_EN + i - 1;
        text(en, W - 180 - k_texts[en].w, y + 28 - k_texts[en].h / 2, C_DIM);
    }
    if (failed) {
        centred(TXT_FAIL, 628, C_BAD);
        centred(TXT_FAIL_EN, 678, C_TEXT);
        centred(TXT_LOG, 718, C_DIM);
    } else {
        centred(TXT_WAIT, 660, C_DIM);
    }
}

/* The visible page: fb0 may be double buffered and panned. */
static int blit_fb(const char *dev) {
    int fd = open(dev, O_RDWR | O_CLOEXEC);
    if (fd < 0) return 1;
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo f;
    int rc = 1;
    if (ioctl(fd, FBIOGET_VSCREENINFO, &v) == 0 && ioctl(fd, FBIOGET_FSCREENINFO, &f) == 0 &&
        v.bits_per_pixel == 32 && v.xres >= W && v.yres >= H &&
        (uint64_t)(v.yoffset + H) * f.line_length <= (uint64_t)f.smem_len) {
        rc = 0;
        for (int y = 0; y < H && rc == 0; y++) {
            off_t off = (off_t)(v.yoffset + (unsigned)y) * f.line_length + (off_t)v.xoffset * 4;
            const uint8_t *row = (const uint8_t *)(g_px + y * W);
            size_t left = W * 4;
            while (left > 0) {
                ssize_t w = pwrite(fd, row, left, off);
                if (w < 0) {
                    if (errno == EINTR) continue;
                    rc = 1;
                    break;
                }
                if (w == 0) { rc = 1; break; }
                row += w;
                off += w;
                left -= (size_t)w;
            }
        }
    }
    close(fd);
    return rc;
}

int main(int argc, char **argv) {
    const char *out = NULL;
    int failed = 0, step = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "fail") == 0) failed = 1;
        else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) out = argv[++i];
        else step = atoi(argv[i]);
    }
    if (step < 1 || step > STEPS) {
        fprintf(stderr, "usage: %s [fail] <1..%d> [--out FILE]\n", argv[0], STEPS);
        return 2;
    }
    draw(step, failed);
    if (!out) return blit_fb("/dev/fb0");
    FILE *fp = fopen(out, "wb");
    if (!fp) return 1;
    size_t n = fwrite(g_px, 4, W * H, fp);
    return (fclose(fp) != 0 || n != W * H) ? 1 : 0;
}
