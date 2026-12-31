#define _POSIX_C_SOURCE 200809L
#include "brick_ui.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static size_t append_png_chunk(uint8_t *out, size_t off, const char type[4],
                               const uint8_t *data, size_t len) {
    put_be32(out + off, (uint32_t)len);
    memcpy(out + off + 4, type, 4);
    if (len > 0) memcpy(out + off + 8, data, len);
    uLong crc = crc32(0L, Z_NULL, 0);
    crc = crc32(crc, out + off + 4, (uInt)(4 + len));
    put_be32(out + off + 8 + len, (uint32_t)crc);
    return off + 12 + len;
}

static uint8_t *make_rgb_png(int w, int h, const uint8_t *rgb, size_t *out_len) {
    size_t raw_len = (size_t)h * (1u + (size_t)w * 3u);
    uint8_t *raw = (uint8_t *)malloc(raw_len);
    assert(raw != NULL);
    for (int y = 0; y < h; y++) {
        uint8_t *row = raw + (size_t)y * (1u + (size_t)w * 3u);
        row[0] = 0; /* filter: None */
        memcpy(row + 1, rgb + (size_t)y * (size_t)w * 3u, (size_t)w * 3u);
    }
    uLongf zlen = compressBound((uLong)raw_len);
    uint8_t *zbuf = (uint8_t *)malloc((size_t)zlen);
    assert(zbuf != NULL);
    assert(compress2(zbuf, &zlen, raw, (uLong)raw_len, 6) == Z_OK);
    free(raw);

    uint8_t *png = (uint8_t *)malloc(8u + 25u + 12u + (size_t)zlen + 12u);
    assert(png != NULL);
    static const uint8_t SIG[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    memcpy(png, SIG, 8);
    size_t off = 8;

    uint8_t ihdr[13] = {0};
    put_be32(ihdr, (uint32_t)w);
    put_be32(ihdr + 4, (uint32_t)h);
    ihdr[8] = 8; /* bit depth */
    ihdr[9] = 2; /* RGB */
    off = append_png_chunk(png, off, "IHDR", ihdr, sizeof(ihdr));
    off = append_png_chunk(png, off, "IDAT", zbuf, (size_t)zlen);
    off = append_png_chunk(png, off, "IEND", NULL, 0);
    free(zbuf);
    *out_len = off;
    return png;
}

static void press_btn(BuKeyboard *kbd, BpButton btn, BuKbdResult *out_res) {
    BpInputEvent ev = { .kind = BP_EV_PRESS, .btn = btn, .value = 1 };
    BuKbdResult r = bu_kbd_handle_input(kbd, &ev);
    if (out_res) *out_res = r;
}

static void test_keyboard_cursor(void) {
    BuKeyboard kbd;
    BuKbdResult r = BU_KBD_RES_EDITING;

    /* 1. ASCII mid-string insert/delete & clamping */
    bu_kbd_init(&kbd, "URL", "ac", 10, 0);
    assert(kbd.len == 2 && kbd.cursor_pos == 2);
    press_btn(&kbd, BP_BTN_R1, &r);
    assert(kbd.cursor_pos == 2); /* clamped at end */
    press_btn(&kbd, BP_BTN_L1, &r);
    assert(kbd.cursor_pos == 1);
    kbd.cursor_row = 1; kbd.cursor_col = 0; /* 'q' */
    press_btn(&kbd, BP_BTN_A, &r);
    assert(strcmp(kbd.buf, "aqc") == 0 && kbd.cursor_pos == 2);
    press_btn(&kbd, BP_BTN_X, &r); /* space */
    assert(strcmp(kbd.buf, "aq c") == 0 && kbd.cursor_pos == 3);
    press_btn(&kbd, BP_BTN_B, &r); /* delete space before cursor */
    assert(strcmp(kbd.buf, "aqc") == 0 && kbd.cursor_pos == 2);
    press_btn(&kbd, BP_BTN_L1, &r);
    press_btn(&kbd, BP_BTN_L1, &r);
    press_btn(&kbd, BP_BTN_L1, &r);
    assert(kbd.cursor_pos == 0); /* clamped at start */
    /* B at cursor_pos==0 while non-empty must NOT cancel or delete */
    press_btn(&kbd, BP_BTN_B, &r);
    assert(r == BU_KBD_RES_EDITING && kbd.open == 1 && strcmp(kbd.buf, "aqc") == 0);
    /* Action-row DEL at cursor_pos==0 is a safe no-op */
    kbd.cursor_row = 4; kbd.cursor_col = 6;
    press_btn(&kbd, BP_BTN_A, &r);
    assert(strcmp(kbd.buf, "aqc") == 0 && kbd.cursor_pos == 0);

    /* 2. UTF-8 multi-byte boundary safety ("音乐A歌" = 3+3+1+3 = 10 bytes) */
    bu_kbd_init(&kbd, "Search", "音乐A歌", 20, 0);
    assert(kbd.len == 10 && kbd.cursor_pos == 10);
    press_btn(&kbd, BP_BTN_L1, &r);
    assert(kbd.cursor_pos == 7); /* before "歌" */
    press_btn(&kbd, BP_BTN_L1, &r);
    assert(kbd.cursor_pos == 6); /* before "A" */
    press_btn(&kbd, BP_BTN_L1, &r);
    assert(kbd.cursor_pos == 3); /* before "乐" */
    press_btn(&kbd, BP_BTN_X, &r); /* insert space between 音 and 乐 */
    assert(strcmp(kbd.buf, "音 乐A歌") == 0 && kbd.cursor_pos == 4);
    press_btn(&kbd, BP_BTN_R1, &r);
    assert(kbd.cursor_pos == 7); /* after "乐" */
    press_btn(&kbd, BP_BTN_B, &r); /* delete "乐" */
    assert(strcmp(kbd.buf, "音 A歌") == 0 && kbd.cursor_pos == 4);

    /* 3. max_len boundary guard */
    bu_kbd_init(&kbd, "Max", "abcd", 4, 0);
    press_btn(&kbd, BP_BTN_L1, &r);
    press_btn(&kbd, BP_BTN_X, &r);
    assert(strcmp(kbd.buf, "abcd") == 0 && kbd.len == 4 && kbd.cursor_pos == 3);

    /* 4. START submits, empty B cancels, MENU cancels */
    press_btn(&kbd, BP_BTN_START, &r);
    assert(r == BU_KBD_RES_SUBMITTED && kbd.open == 0);

    bu_kbd_init(&kbd, "Empty", "", 10, 0);
    press_btn(&kbd, BP_BTN_B, &r);
    assert(r == BU_KBD_RES_CANCELLED && kbd.open == 0);

    bu_kbd_init(&kbd, "Menu", "xyz", 10, 0);
    press_btn(&kbd, BP_BTN_MENU, &r);
    assert(r == BU_KBD_RES_CANCELLED && kbd.open == 0);

    printf("[PASS] test_keyboard_cursor (ASCII, UTF-8, clamping, max_len, cancel/submit)\n");
}

static void test_image_decode(void) {
    /* 1. 64x64 1-px checkerboard -> target_size=8 averages smoothly via box cascade */
    {
        const int W = 64, H = 64;
        uint8_t *rgb = (uint8_t *)malloc((size_t)W * H * 3u);
        assert(rgb != NULL);
        for (int y = 0; y < H; y++) {
            for (int x = 0; x < W; x++) {
                uint8_t v = ((x + y) & 1) ? 255 : 0;
                uint8_t *p = rgb + ((size_t)y * W + x) * 3u;
                p[0] = v; p[1] = v; p[2] = v;
            }
        }
        size_t plen = 0;
        uint8_t *png = make_rgb_png(W, H, rgb, &plen);
        free(rgb);

        int ow = 0, oh = 0;
        uint8_t *out = bu_decode_image_rgba(png, plen, 8, 0, &ow, &oh, NULL);
        free(png);
        assert(out && ow == 8 && oh == 8);
        for (int i = 0; i < 64; i++) {
            uint8_t v = out[i * 4];
            assert(v >= 115 && v <= 140);
        }
        free(out);
    }

    /* 2. SDF AA rounded corners: both target_size=32 and target_size=0 */
    {
        const int W = 32, H = 32;
        uint8_t *rgb = (uint8_t *)malloc((size_t)W * H * 3u);
        assert(rgb != NULL);
        memset(rgb, 200, (size_t)W * H * 3u);
        size_t plen = 0;
        uint8_t *png = make_rgb_png(W, H, rgb, &plen);
        free(rgb);

        int tsizes[2] = { 32, 0 };
        for (int ti = 0; ti < 2; ti++) {
            int ow = 0, oh = 0;
            uint8_t *out = bu_decode_image_rgba(png, plen, tsizes[ti], 8, &ow, &oh, NULL);
            assert(out && ow == 32 && oh == 32);
            assert(out[3] == 0); /* corner (0,0) */
            assert(out[((16 * 32) + 16) * 4 + 3] == 255); /* interior */
            int partial = 0;
            for (int y = 0; y < 8; y++) {
                for (int x = 0; x < 8; x++) {
                    uint8_t a = out[(y * 32 + x) * 4 + 3];
                    if (a > 0 && a < 255) partial++;
                }
            }
            assert(partial > 0);
            free(out);
        }
        free(png);
    }

    /* 3. Weighted dominant color + luminance clamps */
    {
        const int W = 40, H = 40;
        uint8_t *rgb = (uint8_t *)malloc((size_t)W * H * 3u);
        assert(rgb != NULL);
        /* 80% black + 20% vivid blue -> picks blue */
        for (int y = 0; y < H; y++) {
            for (int x = 0; x < W; x++) {
                uint8_t *p = rgb + ((size_t)y * W + x) * 3u;
                if (y >= 32) {
                    p[0] = 20; p[1] = 80; p[2] = 240;
                } else {
                    p[0] = 0; p[1] = 0; p[2] = 0;
                }
            }
        }
        size_t plen = 0;
        uint8_t *png = make_rgb_png(W, H, rgb, &plen);
        BuColor acc = {0};
        uint8_t *out = bu_decode_image_rgba(png, plen, 0, 0, NULL, NULL, &acc);
        free(png);
        assert(out != NULL);
        assert((int)acc.b > (int)acc.r + 40);
        free(out);

        /* Pure black -> lifted luminance >= 65 */
        memset(rgb, 0, (size_t)W * H * 3u);
        png = make_rgb_png(W, H, rgb, &plen);
        out = bu_decode_image_rgba(png, plen, 0, 0, NULL, NULL, &acc);
        free(png);
        int lum_blk = (acc.r * 299 + acc.g * 587 + acc.b * 114) / 1000;
        assert(out && lum_blk >= 65);
        free(out);

        /* Pure white -> capped luminance <= 210 */
        memset(rgb, 255, (size_t)W * H * 3u);
        png = make_rgb_png(W, H, rgb, &plen);
        out = bu_decode_image_rgba(png, plen, 0, 0, NULL, NULL, &acc);
        free(png);
        int lum_wht = (acc.r * 299 + acc.g * 587 + acc.b * 114) / 1000;
        assert(out && lum_wht <= 210);
        free(out);
        free(rgb);
    }

    printf("[PASS] test_image_decode (box cascade, SDF AA mask, weighted clamped accent)\n");
}

int main(void) {
    test_keyboard_cursor();
    test_image_decode();
    return 0;
}
