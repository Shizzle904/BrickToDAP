/*
 * Dim page (bu_dim): redraw signature rules and layout bounds. Runs without SDL.
 * With BU_DIM_DUMP=<dir> it also writes every draw call to <dir>/dim_*.tsv for previewing.
 */
#include "bu_dim.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    FILE *out;
    int   fills, texts, outside;
} Rec;

static void rec_fill(void *ctx, int x, int y, int w, int h, int radius, BuColor c) {
    Rec *r = ctx;
    r->fills++;
    if (x < 0 || y < 0 || w < 0 || h < 0 || x + w > BU_SCREEN_W || y + h > BU_SCREEN_H) r->outside++;
    if (r->out) fprintf(r->out, "F\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\n", x, y, w, h, radius, c.r, c.g, c.b);
}

static void rec_text(void *ctx, int size, const char *s, int x, int y, int maxw, int lines,
                     BuTextAlign align, BuColor c) {
    Rec *r = ctx;
    r->texts++;
    assert(size >= BU_DIM_TEXT_S && size <= BU_DIM_TEXT_L);
    if (y < 0 || y >= BU_SCREEN_H || x < 0 || x > BU_SCREEN_W) r->outside++;
    if (r->out) fprintf(r->out, "T\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%s\n", size, x, y, maxw, lines, (int)align,
                        c.r, c.g, c.b, s);
}

static BuDimModel sample(int layout, int video) {
    BuDimModel m;
    memset(&m, 0, sizeof(m));
    m.layout = layout;
    m.video = video;
    m.accent = (BuColor){ 217, 167, 91, 255 };
    m.hour = 23;
    m.minute = 48;
    m.bat_pct = 65;
    m.status = "定时 30 分钟";
    m.title = video ? "示例剧集" : "纸上的海";
    m.artist = video ? "E03 · 灯塔" : "虚构乐团";
    if (!video) {
        m.line = "潮水退到很远的地方";
        m.next_line = "我们还在等一封回信";
    }
    m.elapsed = 83.0;
    m.duration = 252.0;
    m.hint = "SELECT / B 退出暗屏";
    return m;
}

int main(void) {
    static const int LAYOUTS[] = { BU_HOME_TURNTABLE, BU_HOME_JEWEL_CD, BU_HOME_CASSETTE,
                                   BU_HOME_MAGAZINE, BU_HOME_PETAL };
    static const char *const NAMES[] = { "turntable", "cd", "cassette", "magazine", "petal" };
    const char *dump = getenv("BU_DIM_DUMP");

    for (int v = 0; v < 2; v++) {
        for (int i = 0; i < 5; i++) {
            Rec r = { NULL, 0, 0, 0 };
            BuDimModel m = sample(LAYOUTS[i], v);
            if (dump) {
                char path[512];
                snprintf(path, sizeof(path), "%s/dim_%s_%s.tsv", dump, v ? "video" : "audio", NAMES[i]);
                r.out = fopen(path, "w");
            }
            BuDimCanvas cv = { &r, rec_fill, rec_text };
            bu_dim_draw(&cv, &m);
            if (r.out) fclose(r.out);
            assert(r.outside == 0);
            assert(r.texts >= 6);
            /* static and cheap: a few hundred rects at the very most */
            assert(r.fills > 3 && r.fills < 1500);
        }
    }

    /* Nothing visible changes inside one progress step, so no repaint */
    BuDimModel a = sample(BU_HOME_TURNTABLE, 0), b = a;
    a.elapsed = 80.0;
    b.elapsed = 89.9;
    assert(bu_dim_signature(&a) == bu_dim_signature(&b));
    b.elapsed = 90.0;
    assert(bu_dim_signature(&a) != bu_dim_signature(&b));

    b = a; b.minute++;                 assert(bu_dim_signature(&a) != bu_dim_signature(&b));
    b = a; b.line = "下一句";          assert(bu_dim_signature(&a) != bu_dim_signature(&b));
    b = a; b.hint = NULL;              assert(bu_dim_signature(&a) != bu_dim_signature(&b));
    b = a; b.paused = 1;               assert(bu_dim_signature(&a) != bu_dim_signature(&b));
    b = a; b.status = "定时 29 分钟";  assert(bu_dim_signature(&a) != bu_dim_signature(&b));

    /* Missing data and nonsense values must not break the page */
    BuDimModel z;
    memset(&z, 0, sizeof(z));
    z.bat_pct = -1;
    z.elapsed = -5.0;
    z.duration = 0.0 / 1.0;
    Rec r = { NULL, 0, 0, 0 };
    BuDimCanvas cv = { &r, rec_fill, rec_text };
    bu_dim_draw(&cv, &z);
    assert(r.outside == 0);
    (void)bu_dim_signature(&z);

    printf("test_dim: OK\n");
    return 0;
}
