/* Host test: generated covers for albums without artwork.
 * AUTO_COVER_DUMP=<dir> also writes every sample title as a PPM sheet for a visual check. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "auto_cover.h"

static const char *const TITLES[] = {
    "灯港来信", "雾", "夜航电台第七夜", "给所有没有寄出的明信片", "春の手紙", "海辺のラジオ",
    "眠れない夜のための小さな灯り", "Paper Lighthouse", "Kettle", "The Long Way Home Through Winter Rain",
    "零点十七分", "雨の日のプレイリスト Vol.1", "雨の日のプレイリスト Vol.2", "Moss & Static",
    "旧城区散步地图", "屋上天文部", "Low Tide Letters", "青い自転車",
};
#define NT ((int)(sizeof(TITLES) / sizeof(TITLES[0])))

static int same(const char *a, const char *b, int size) {
    uint8_t *x = auto_cover_render(a, size), *y = auto_cover_render(b, size);
    assert(x && y);
    int r = !memcmp(x, y, (size_t)size * size * 4);
    free(x); free(y);
    return r;
}

static void sheet(const char *dir) {
    enum { S = 260, COLS = 6 };
    int rows = (NT + COLS - 1) / COLS, w = COLS * S, h = rows * S;
    uint8_t *img = calloc((size_t)w * h, 3);
    assert(img);
    for (int k = 0; k < NT; k++) {
        uint8_t *p = auto_cover_render(TITLES[k], S);
        assert(p);
        for (int y = 0; y < S; y++) for (int x = 0; x < S; x++)
            memcpy(img + ((size_t)(k / COLS * S + y) * w + k % COLS * S + x) * 3, p + (y * S + x) * 4, 3);
        free(p);
    }
    char path[512];
    snprintf(path, sizeof(path), "%s/auto_cover.ppm", dir);
    FILE *f = fopen(path, "wb");
    assert(f);
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    fwrite(img, 3, (size_t)w * h, f);
    fclose(f);
    free(img);
}

int main(void) {
    /* fixed per title, tolerant of case, spacing and full-width letters */
    for (int i = 0; i < NT; i++) assert(same(TITLES[i], TITLES[i], 64));
    assert(same("Paper Lighthouse", "  paper   LIGHTHOUSE ", 64));
    assert(same("Vol 3 ABC", "Ｖｏｌ　３　ＡＢＣ", 64));
    for (int i = 0; i < NT; i++) for (int j = 0; j < i; j++) assert(!same(TITLES[i], TITLES[j], 64));

    /* a series shares its style, not its picture */
    assert(auto_cover_style("Harbor Vol.1") == auto_cover_style("Harbor Vol. 12"));
    assert(auto_cover_style("Harbor") == auto_cover_style("Harbor - Disc 2"));
    assert(!same("Harbor Vol.1", "Harbor Vol.2", 64));

    /* every style turns up, none dominates */
    int count[AUTO_COVER_STYLES] = { 0 };
    for (int i = 0; i < 6000; i++) {
        char t[32];
        snprintf(t, sizeof(t), "album %d x", i);
        int s = auto_cover_style(t);
        assert(s >= 0 && s < AUTO_COVER_STYLES);
        count[s]++;
    }
    for (int s = 0; s < AUTO_COVER_STYLES; s++) assert(count[s] > 800 && count[s] < 1200);

    /* never blank, always opaque, whatever the title and size */
    char t[64];
    for (int i = 0; i < 600; i++) {
        int size = 17 + i % 90;
        snprintf(t, sizeof(t), "%.*s%d", i % 40, "a long title made of many many letters...", i);
        uint8_t *p = auto_cover_render(t, size);
        assert(p);
        int differs = 0;
        for (int k = 0; k < size * size; k++) {
            assert(p[k * 4 + 3] == 255);
            differs += memcmp(p, p + k * 4, 3) != 0;
        }
        assert(differs > size * size / 20);
        free(p);
    }

    /* odd input */
    static const char *const ODD[] = { "", "   ", "\xE7\x81", "\xFF\xFE", "???", "2046", "1", "\xF0\x9F\x8E\xB5" };
    for (int i = 0; i < (int)(sizeof(ODD) / sizeof(ODD[0])); i++) assert(same(ODD[i], ODD[i], 48));
    assert(same(NULL, "", 48));
    char big[4096];
    memset(big, 'z', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    assert(same(big, big, 48));
    assert(!auto_cover_render("x", 0) && !auto_cover_render("x", 4096));

    const char *dir = getenv("AUTO_COVER_DUMP");
    if (dir) sheet(dir);

    clock_t c0 = clock();
    for (int i = 0; i < NT; i++) free(auto_cover_render(TITLES[i], 520));
    printf("[test_auto_cover] OK (%.1f ms per 520 px cover on this host)\n",
           1000.0 * (double)(clock() - c0) / CLOCKS_PER_SEC / NT);
    return 0;
}
