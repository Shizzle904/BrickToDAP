/* Host test: the app-launch transition, from an app's request to the pixels brick_osd shows. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "brick_ipc.h"
#include "osd_splash.h"

#define DESK 0xFF123456u     /* desktop snapshot */
#define CARD 0xFF303A44u

static uint32_t px[SPL_W * SPL_H];
static uint8_t glyph[48 * 60], title[300 * 44];
static Splash s;

static void dump(const char *dir, const char *name) {
    if (!dir) return;
    char p[512];
    snprintf(p, sizeof(p), "%s/splash_%s.ppm", dir, name);
    FILE *f = fopen(p, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", SPL_W, SPL_H);
    for (int i = 0; i < SPL_W * SPL_H; i++) {
        uint32_t c = px[i], a = c >> 24;                    /* over a green desktop */
        uint8_t o[3] = { (uint8_t)(((c >> 16) & 255) * a / 255), (uint8_t)((((c >> 8) & 255) * a + 90 * (255 - a)) / 255),
                         (uint8_t)((c & 255) * a / 255) };
        fwrite(o, 1, 3, f);
    }
    fclose(f);
}

static void reset(uint32_t under) {
    for (int i = 0; i < SPL_W * SPL_H; i++) px[i] = under;
    memset(&s, 0, sizeof(s));
    s.px = px;
    s.card = CARD; s.accent = 0xFFE0A040u; s.ink = 0xFF101010u; s.text = 0xFFFFFFFFu;
    s.icon_radius = 24.f;
    s.glyph = (SplMask){ 48, 60, glyph };
    s.title = (SplMask){ 300, 44, title };
}

static int in_card(const SplRequest *r, int x, int y, int grow) {
    return x >= r->x - grow && x < r->x + r->w + grow && y >= r->y - grow && y < r->y + r->h + grow;
}

/* The finished cover must be the same whichever way it was reached */
static uint32_t full[SPL_W * SPL_H];

static void check_round_trip(const SplRequest *from, const char *dir, const char *tag) {
    char name[64];
    reset(DESK);
    spl_begin(&s, from);
    spl_grow(&s, 0.f);
    for (int y = 0; y < SPL_H; y++)
        for (int x = 0; x < SPL_W; x++)
            if (!in_card(&s.from, x, y, 1)) assert(px[y * SPL_W + x] == DESK);
    snprintf(name, sizeof(name), "%s_open0", tag);
    dump(dir, name);
    for (int i = 1; i < 16; i++) {
        float u = 1.f - (float)i / 16.f;
        spl_grow(&s, 1.f - u * u * u);
        for (int k = 0; k < SPL_W * SPL_H; k++) assert(px[k] >> 24 == 255);   /* never see-through */
        if (i == 5) { snprintf(name, sizeof(name), "%s_open5", tag); dump(dir, name); }
    }
    spl_grow(&s, 1.f);
    assert(memcmp(px, full, sizeof(px)) == 0);

    spl_dots(&s, 1);
    assert(memcmp(px, full, sizeof(px)) != 0);
    spl_dots(&s, -1);
    assert(memcmp(px, full, sizeof(px)) == 0);

    for (int i = 0; i <= 14; i++) {
        float p = (float)i / 15.f, u = 1.f - p;
        spl_shrink(&s, p < 0.5f ? 4.f * p * p * p : 1.f - 4.f * u * u * u);
        if (i == 7) { snprintf(name, sizeof(name), "%s_close7", tag); dump(dir, name); }
    }
    spl_shrink(&s, 1.f);
    snprintf(name, sizeof(name), "%s_close15", tag);
    dump(dir, name);
    /* everything outside the card gives way to the real desktop; its middle is still the card */
    for (int y = 0; y < SPL_H; y++)
        for (int x = 0; x < SPL_W; x++)
            if (!in_card(&s.from, x, y, 1)) assert(px[y * SPL_W + x] == 0);
    assert(px[(s.from.y + s.from.h - 3) * SPL_W + s.from.x + s.from.w / 2] >> 24 == 255);
}

static int read_req(const char *rt, SplRequest *r) {
    char p[300], buf[512];
    snprintf(p, sizeof(p), "%s/trimui_osd/brick_splash", rt);
    FILE *f = fopen(p, "rb");
    if (!f) return -1;
    size_t n = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    unlink(p);
    return spl_parse(buf, n, r);
}

static void touch(const char *rt, const char *name, const char *body) {
    char p[300];
    snprintf(p, sizeof(p), "%s/%s", rt, name);
    FILE *f = fopen(p, "wb");
    assert(f);
    fputs(body, f);
    fclose(f);
}

static void check_client(void) {
    char rt[] = "/tmp/splash_test_XXXXXX", p[300], pid[32];
    assert(mkdtemp(rt));
    bi_set_runtime_dir(rt);
    SplRequest r;
    BiSplashFrom from = { 572, 84, 424, 92, 16, 588, 98, 64 };

    /* no daemon: nothing is written, nothing waits */
    bi_splash_open(&from, "S", "Sonata", 8000);
    assert(read_req(rt, &r) != 0);
    bi_splash_wait();

    snprintf(pid, sizeof(pid), "%d\n", (int)getpid());
    touch(rt, "brick_osd.pid", pid);
    bi_splash_open(&from, "设", "系统设置", 8000);
    assert(read_req(rt, &r) == 0);
    assert(r.verb == SPL_REQ_OPEN && r.x == 572 && r.w == 424 && r.radius == 16 && r.icon_size == 64 && r.hold_ms == 8000);
    assert(!strcmp(r.glyph, "设") && !strcmp(r.title, "系统设置"));
    bi_splash_wait();                                        /* already answered */

    /* a first frame is only reported while something covers the screen, and only once */
    bi_splash_arm_ready();
    bi_splash_frame_done();
    assert(read_req(rt, &r) != 0);
    touch(rt, "brick_splash.active", "");
    bi_splash_frame_done();
    assert(read_req(rt, &r) != 0);
    bi_splash_arm_ready();
    bi_splash_frame_done();
    assert(read_req(rt, &r) == 0 && r.verb == SPL_REQ_READY);
    bi_splash_arm_ready();
    bi_splash_arm_close(&from);
    bi_splash_frame_done();
    assert(read_req(rt, &r) == 0 && r.verb == SPL_REQ_CLOSE && r.y == 84 && r.icon_x == 588);

    /* not started by the desktop: an app never covers a screen nobody will uncover */
    unsetenv("BRICK_SPLASH_FACE");
    bi_splash_cover(NULL, NULL, 3000);
    bi_splash_set_face("S", "Sonata");
    bi_splash_cover(NULL, NULL, 3000);                       /* the desktop is not running here */
    assert(read_req(rt, &r) != 0);

    /* a daemon that does not answer costs one short wait, then never again */
    bi_splash_open(&from, "S", "Sonata", 8000);
    bi_splash_wait();
    assert(read_req(rt, &r) != 0);
    bi_splash_open(&from, "S", "Sonata", 8000);
    assert(read_req(rt, &r) != 0);

    snprintf(p, sizeof(p), "%s/brick_osd.pid", rt); unlink(p);
    snprintf(p, sizeof(p), "%s/brick_splash.active", rt); unlink(p);
    snprintf(p, sizeof(p), "%s/trimui_osd", rt); rmdir(p);
    rmdir(rt);
}

int main(void) {
    const char *dir = getenv("SPLASH_DUMP");
    SplRequest r;

    assert(spl_parse("ready 0 0 0 0 0 0 0 0 0\n\n\n", 24, &r) == 0 && r.verb == SPL_REQ_READY);
    assert(spl_parse("ready", 5, &r) == 0);
    assert(spl_parse("open 1 2\n", 9, &r) == -1);
    assert(spl_parse("", 0, &r) == -1);
    assert(spl_parse("bogus 0 0 0 0 0 0 0 0 0\n", 24, &r) == -1);
    {   /* off-screen card and an over-long title: clamped, cut on a character boundary */
        char b[512] = "open 900 -20 400 100 999 0 0 0 99999\nA\n";
        for (int i = 0; i < 60; i++) strcat(b, "\xE9\x9F\xB3");
        assert(spl_parse(b, strlen(b), &r) == 0);
        assert(r.x == 900 && r.y == 0 && r.w == 124 && r.h == 80 && r.radius == 40 && r.hold_ms == 10000);
        assert(strlen(r.title) > 60 && strlen(r.title) % 3 == 0 && !strcmp(r.glyph, "A"));
    }

    for (int y = 0; y < 60; y++) for (int x = 0; x < 48; x++) glyph[y * 48 + x] = (x < 12 || y < 12) ? 255 : 0;
    for (int y = 0; y < 44; y++) for (int x = 0; x < 300; x++) title[y * 300 + x] = (x % 30) < 20 ? 255 : 0;

    SplRequest none;
    memset(&none, 0, sizeof(none));
    reset(DESK);
    spl_begin(&s, &none);
    spl_full(&s);
    memcpy(full, px, sizeof(px));
    dump(dir, "full");
    assert(px[0] == CARD && px[SPL_W * SPL_H - 1] == CARD);
    assert(px[(SPL_ICON_Y + 10) * SPL_W + SPL_W / 2 + 40] == s.accent);

    static const SplRequest FROM[] = {
        { SPL_REQ_OPEN, 572, 84, 424, 92, 16, 588, 98, 64, 8000, "S", "Sonata" },     /* turntable */
        { SPL_REQ_OPEN, 28, 470, 148, 150, 14, 70, 486, 64, 8000, "S", "Sonata" },    /* jewel cd */
        { SPL_REQ_OPEN, 36, 602, 520, 94, 0, 36, 602, 0, 8000, "S", "Sonata" },       /* magazine */
        { SPL_REQ_OPEN, 28, 84, 306, 302, 28, 131, 124, 100, 8000, "S", "Sonata" },   /* petal */
        { SPL_REQ_OPEN, 160, 144, 346, 52, 10, 168, 152, 36, 900, "S", "Sonata" },    /* app list */
        { SPL_REQ_OPEN, 160, 564, 704, 52, 10, 168, 572, 36, 900, "S", "Sonata" },    /* list, one column */
        { SPL_REQ_OPEN, 0, 0, 0, 0, 0, 0, 0, 0, 900, "S", "Sonata" },                 /* no card */
    };
    static const char *const TAG[] = { "turntable", "jewel", "magazine", "petal", "list", "list1", "none" };
    for (size_t i = 0; i < sizeof(FROM) / sizeof(FROM[0]); i++) check_round_trip(&FROM[i], dir, TAG[i]);

    check_client();
    puts("test_osd_splash: OK");
    return 0;
}
