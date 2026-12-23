/* Adaptive clock, computer side: the decision rules and the playback load table. */
#include "adaptive.h"
#include "os_engine.h"

#include <stdio.h>
#include <string.h>

static int g_fail = 0;
#define CHECK(cond, ...) do { if (!(cond)) { g_fail++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int khz, cores;

static int step(AdState *s, int dark, uint32_t now) {
    khz = cores = 0;
    return ad_step(s, dark, 0, 0, now, &khz, &cores);
}

static void test_rules(void) {
    AdState s;
    memset(&s, 0, sizeof(s));
    uint32_t t = 100000;

    CHECK(!step(&s, 0, t), "nothing declared, lit");
    CHECK(!step(&s, 1, t), "nothing declared, dark");

    ad_declare(&s, 100, 1, 408000, 2, t);
    CHECK(step(&s, 0, t) && khz == 600000 && cores == 2, "lit UI floor, got %d/%d", khz, cores);
    CHECK(step(&s, 1, t) && khz == 600000, "lowering waits, got %d", khz);
    CHECK(step(&s, 1, t + AD_DOWN_MS) && khz == 408000, "dark floor after the wait, got %d", khz);

    /* Raise at once, with a short boost because playback is (re)starting */
    t += 20000;
    ad_declare(&s, 100, 1, 816000, 4, t);
    CHECK(step(&s, 0, t) && khz == AD_CHANGE_KHZ && cores == 4, "boost on change, got %d/%d", khz, cores);
    t += AD_CHANGE_MS;
    CHECK(step(&s, 0, t) && khz == AD_CHANGE_KHZ, "still holding, got %d", khz);
    CHECK(step(&s, 0, t + AD_DOWN_MS) && khz == 816000 && cores == 4, "settles, got %d/%d", khz, cores);
    t += AD_DOWN_MS;

    /* A repeat of the same need is not a change */
    ad_declare(&s, 100, 1, 816000, 4, t);
    CHECK(step(&s, 0, t) && khz == 816000, "no boost on repeat, got %d", khz);

    /* The highest of several declarations wins; a background one only counts while somebody owns the screen */
    ad_declare(&s, 200, 0, 1200000, 4, t);
    CHECK(step(&s, 0, t) && khz == AD_CHANGE_KHZ, "a new declaration boosts, got %d", khz);
    t += AD_CHANGE_MS;
    step(&s, 0, t);   /* the boost is over: the lowering delay starts */
    step(&s, 0, t + AD_DOWN_MS);
    CHECK(khz == 1200000, "max of two, got %d", khz);
    t += AD_DOWN_MS;
    ad_declare(&s, 100, 1, 0, 0, t);   /* the foreground app releases */
    CHECK(!step(&s, 0, t), "lit and no declaring app owns the screen");
    CHECK(step(&s, 1, t) && khz == 1200000, "dark: background playback still counts, got %d", khz);

    /* Expiry */
    CHECK(!step(&s, 1, t + AD_TTL_MS + 1), "expired");

    /* Other floors */
    memset(&s, 0, sizeof(s));
    ad_declare(&s, 100, 1, 408000, 2, t);
    int ok = ad_step(&s, 0, 1008000, 3, t, &khz, &cores);
    CHECK(ok && khz == 1008000 && cores == 3, "stream floor, got %d/%d", khz, cores);

    /* Boost from key presses */
    memset(&s, 0, sizeof(s));
    ad_declare(&s, 100, 1, 408000, 2, t);
    step(&s, 0, t);
    ad_boost(&s, 1200000, 1500, t + 10000);
    CHECK(step(&s, 0, t + 10000) && khz == 1200000 && cores == 3, "key boost, got %d/%d", khz, cores);

    /* Bad input is dropped */
    memset(&s, 0, sizeof(s));
    ad_declare(&s, 1, 1, 816000, 4, t);
    ad_declare(&s, -5, 1, 816000, 4, t);
    CHECK(!step(&s, 1, t), "pid <= 1 ignored");
    for (int i = 0; i < AD_SLOTS + 3; i++) ad_declare(&s, 300 + i, 1, 600000, 9, t);
    CHECK(step(&s, 0, t) && cores == 4, "full table and a silly core count, got %d", cores);
}

static void test_steady(void) {
    AdState s;
    memset(&s, 0, sizeof(s));
    uint32_t t = 100000;

    /* Another app's key boost is still running when the receiver starts */
    ad_declare_steady(&s, 100, 1, 408000, 2, t);
    step(&s, 0, t);
    ad_boost(&s, 1200000, 1500, t + 100);
    CHECK(step(&s, 0, t + 100) && khz == 1200000 && cores == 3, "boost while idle, got %d/%d", khz, cores);

    /* Sound arrives: straight to the need, no boost, no third core, nothing left to lower later */
    ad_declare_steady(&s, 100, 1, 816000, 2, t + 200);
    CHECK(step(&s, 0, t + 200) && khz == 816000 && cores == 2, "steady start, got %d/%d", khz, cores);
    CHECK(step(&s, 0, t + 200 + AD_DOWN_MS) && khz == 816000 && cores == 2, "and stays, got %d/%d", khz, cores);

    /* Underruns during the start are not acted on, later ones are */
    ad_xrun(&s, 100, 1, t + 1000);
    CHECK(ad_bump(&s) == 0, "start-up underrun");
    ad_xrun(&s, 100, 1, t + 200 + AD_XRUN_GAP_MS);
    CHECK(ad_bump(&s) == 1, "later underrun");

    /* A repeat leaves everything alone; a lower need applies at once */
    ad_declare_steady(&s, 100, 1, 816000, 2, t + 9000);
    CHECK(step(&s, 0, t + 9000) && khz == 1008000 && ad_bump(&s) == 1, "repeat keeps the step, got %d", khz);
    ad_declare_steady(&s, 100, 1, 600000, 2, t + 10000);
    CHECK(step(&s, 0, t + 10000) && khz == 600000, "down at once, got %d", khz);
}

static void test_xruns(void) {
    AdState s;
    memset(&s, 0, sizeof(s));
    uint32_t t = 100000;
    ad_declare(&s, 100, 1, 816000, 4, t);
    step(&s, 0, t);

    ad_xrun(&s, 100, 2, t + 500);
    CHECK(ad_bump(&s) == 0 && s.xruns == 2, "underrun during the boost is only counted");

    t += 10000;
    ad_declare(&s, 100, 1, 816000, 4, t);   /* apps repeat every 5 s */
    step(&s, 0, t);
    step(&s, 0, t + AD_DOWN_MS);
    t += AD_DOWN_MS;
    CHECK(khz == 816000, "settled, got %d", khz);
    ad_xrun(&s, 100, 1, t);
    CHECK(step(&s, 0, t) && khz == 1008000, "one step up, got %d", khz);
    ad_xrun(&s, 100, 5, t + 1000);
    CHECK(ad_bump(&s) == 1, "at most one step per gap");
    ad_xrun(&s, 100, 1, t + AD_XRUN_GAP_MS);
    CHECK(ad_bump(&s) == 2, "next step after the gap");
    CHECK(s.xruns == 9, "total %d", s.xruns);

    ad_declare(&s, 100, 1, 816000, 4, t + 4000);
    CHECK(ad_bump(&s) == 2, "same need keeps the bump");
    ad_declare(&s, 100, 1, 600000, 2, t + 4100);
    CHECK(ad_bump(&s) == 0, "a new need starts over");

    ad_xrun(&s, 999, 3, t + 20000);
    CHECK(ad_bump(&s) == 0, "unknown pid bumps nothing");

    ad_declare(&s, 100, 1, 2000000, 4, t + 20000);
    ad_xrun(&s, 100, 1, t + 40000);
    CHECK(ad_bump(&s) == 0, "nothing above the top clock");
    CHECK(ad_next_opp(408000) == 600000 && ad_next_opp(2000000) == 2000000, "opp table");
}

typedef struct {
    const char *name;
    OsOutMode   out;
    OsFilter    flt;
    int         tube, rate, mhz, cores;
} Need;

static void test_table_off(void) {
    static const Need k[] = {
        { "DSD64 direct",    OS_OUT_DSD64_CLANS,    OS_FLT_DSD_DIRECT, 0,  44100,  816, 3 },
        { "DSD64 SoXR",      OS_OUT_DSD64_CLANS,    OS_FLT_SOXR_LIN,   0,  44100, 1008, 3 },
        { "DSD64-EC SoXR",   OS_OUT_DSD64_TRELLIS,  OS_FLT_SOXR_LIN,   0,  44100, 1200, 3 },
        { "DSD128 SoXR",     OS_OUT_DSD128_CLANS,   OS_FLT_SOXR_LIN,   0,  44100, 1416, 3 },
        { "DSD128-EC SoXR",  OS_OUT_DSD128_TRELLIS, OS_FLT_SOXR_LIN,   0,  44100, 1800, 3 },
        { "DSD256 direct",   OS_OUT_DSD256_CLANS,   OS_FLT_DSD_DIRECT, 0,  44100, 2000, 4 },
        { "DSD128 131K",     OS_OUT_DSD128_CLANS,   OS_FLT_SINC_131K,  0,  44100, 1800, 4 },
        { "192k original",   OS_OUT_OFF,            OS_FLT_SOXR_LIN,   0, 192000,  600, 2 },
        { "PCM Gauss",       OS_OUT_PCM,            OS_FLT_GAUSS_XLA,  0,  44100,  600, 2 },
    };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        int f = 0, c = 0, lit = 0, lit_c = 0;
        os_adaptive_need_off(k[i].out, k[i].flt, k[i].tube, k[i].rate, &f, &c);
        os_adaptive_need(k[i].out, k[i].flt, k[i].tube, k[i].rate, &lit, &lit_c);
        CHECK(f == k[i].mhz * 1000 && c == k[i].cores, "off %s: want %d x %d, got %d x %d", k[i].name, k[i].mhz,
              k[i].cores, f / 1000, c);
        CHECK(f <= lit && c <= lit_c, "off %s is above lit", k[i].name);
    }
}

static void test_table(void) {
    static const Need k[] = {
        { "original",        OS_OUT_OFF,            OS_FLT_SOXR_LIN,   0,  44100,  408, 2 },
        { "PCM SoXR",        OS_OUT_PCM,            OS_FLT_SOXR_LIN,   0,  44100,  408, 2 },
        { "PCM 131K",        OS_OUT_PCM,            OS_FLT_SINC_131K,  0,  44100,  408, 2 },
        { "PCM Gauss",       OS_OUT_PCM,            OS_FLT_GAUSS_XLA,  0,  44100,  600, 2 },
        { "DSD64 direct",    OS_OUT_DSD64_CLANS,    OS_FLT_DSD_DIRECT, 0,  44100,  816, 4 },
        { "DSD64 SoXR",      OS_OUT_DSD64_CLANS,    OS_FLT_SOXR_LIN,   0,  44100, 1008, 4 },
        { "DSD64-EC SoXR",   OS_OUT_DSD64_TRELLIS,  OS_FLT_SOXR_LIN,   0,  44100, 1200, 4 },
        { "DSD128 SoXR",     OS_OUT_DSD128_CLANS,   OS_FLT_SOXR_LIN,   0,  44100, 1416, 4 },
        { "DSD128-EC SoXR",  OS_OUT_DSD128_TRELLIS, OS_FLT_SOXR_LIN,   0,  44100, 1800, 4 },
        { "DSD128 131K",     OS_OUT_DSD128_CLANS,   OS_FLT_SINC_131K,  0,  44100, 1800, 4 },
        { "DSD256",          OS_OUT_DSD256_CLANS,   OS_FLT_SOXR_LIN,   0,  44100, 2000, 4 },
        { "96k original",    OS_OUT_OFF,            OS_FLT_SOXR_LIN,   0,  96000,  408, 2 },
        { "176.4k original", OS_OUT_OFF,            OS_FLT_SOXR_LIN,   0, 176400,  816, 2 },
        { "384k original",   OS_OUT_OFF,            OS_FLT_SOXR_LIN,   0, 384000, 1008, 2 },
    };
    printf("  setup            tube    rate    MHz x cores\n");
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        int f = 0, c = 0;
        os_adaptive_need(k[i].out, k[i].flt, k[i].tube, k[i].rate, &f, &c);
        printf("  %-16s %d  %7d  %5d x %d\n", k[i].name, k[i].tube, k[i].rate, f / 1000, c);
        CHECK(f == k[i].mhz * 1000 && c == k[i].cores, "%s: want %d x %d", k[i].name, k[i].mhz, k[i].cores);
    }
    /* The tube stage never lowers the need */
    for (int o = 0; o < OS_OUT_COUNT; o++) {
        for (int f = 0; f < OS_FLT_COUNT; f++) {
            int a = 0, b = 0;
            os_adaptive_need((OsOutMode)o, (OsFilter)f, 0, 44100, &a, NULL);
            os_adaptive_need((OsOutMode)o, (OsFilter)f, 1, 44100, &b, NULL);
            CHECK(a >= 408000 && a <= 2000000 && b >= a, "out %d filter %d: %d / %d", o, f, a, b);
        }
    }
}

static void test_dac(void) {
    static const struct { OsOutMode out; OsFilter flt; int tube, rate, bt, khz; } k[] = {
        { OS_OUT_OFF, OS_FLT_SOXR_LIN, 0,  48000, 0,  600000 },
        { OS_OUT_OFF, OS_FLT_SOXR_LIN, 0,  96000, 0,  600000 },
        { OS_OUT_OFF, OS_FLT_SOXR_LIN, 0, 192000, 0,  816000 },
        { OS_OUT_OFF, OS_FLT_SOXR_LIN, 0, 384000, 0, 1200000 },
        { OS_OUT_PCM, OS_FLT_SINC_131K, 1, 384000, 0, 1200000 },
        { OS_OUT_OFF, OS_FLT_SOXR_LIN, 0,  48000, 1,  816000 },
        { OS_OUT_OFF, OS_FLT_SOXR_LIN, 1,  48000, 0,  816000 },
    };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        int got = os_adaptive_dac_khz(k[i].out, k[i].flt, k[i].tube, k[i].rate, k[i].bt);
        CHECK(got == k[i].khz, "dac case %zu: %d, want %d", i, got, k[i].khz);
    }
    /* Oversampling keeps one step over what the filter alone needs */
    for (int f = 0; f < OS_FLT_COUNT; f++) {
        int need = 0;
        os_adaptive_need(OS_OUT_PCM, (OsFilter)f, 0, 48000, &need, NULL);
        int got = os_adaptive_dac_khz(OS_OUT_PCM, (OsFilter)f, 0, 48000, 0);
        CHECK(got >= 600000 && (got > need || need >= 2000000), "filter %d: need %d, dac %d", f, need, got);
    }
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    test_rules();
    test_steady();
    test_xruns();
    test_table();
    test_table_off();
    test_dac();
    if (g_fail) { printf("test_adaptive: %d FAILED\n", g_fail); return 1; }
    printf("test_adaptive: OK\n");
    return 0;
}
