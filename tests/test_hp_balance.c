#include "hp_balance.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int near(double a, double b) { return fabs(a - b) < 0.002; }

int main(void) {
    double g[2];
    hp_gains((HpBal){ 0, 0 }, 0, 0, g);
    assert(g[0] == 1.0 && g[1] == 1.0);
    hp_gains((HpBal){ 6, 0 }, 1, 0, g);                 /* built-in speaker: untouched */
    assert(g[0] == 1.0 && g[1] == 1.0);
    hp_gains((HpBal){ 6, 0 }, 1, 1, g);
    assert(near(g[0], 0.501) && near(g[1], 0.501));
    hp_gains((HpBal){ 0, 6 }, 0, 0, g);                 /* toward the right: left goes down */
    assert(near(g[0], 0.501) && g[1] == 1.0);
    hp_gains((HpBal){ 12, -10 }, 0, 0, g);
    assert(near(g[0], 0.251) && near(g[1], 0.0794));
    hp_gains((HpBal){ 99, -99 }, 0, 0, g);              /* out of range values are clamped */
    assert(near(g[1], pow(10, -22 / 20.0)));

    FILE *f = fopen("hp.tmp", "w");
    char line[32];
    hp_publish_format(line, sizeof(line), (HpBal){ 6, 2 }, 1);
    fputs(line, f);
    fclose(f);
    hp_read("hp.tmp", 1, g);
    assert(near(g[0], pow(10, -8 / 20.0)) && near(g[1], 0.501));
    hp_read("no-such-file", 0, g);
    assert(g[0] == 1.0 && g[1] == 1.0);
    f = fopen("hp.tmp", "w");
    fputs("atten=12\nbalance=-3\n", f);
    fclose(f);
    HpBal b;
    hp_cfg_load("hp.tmp", &b);
    assert(b.atten == 12 && b.balance == -3);
    remove("hp.tmp");

    /* scaling every format, settled gain */
    uint32_t rng = 1;
    int32_t s32[64];
    for (int i = 0; i < 64; i++) s32[i] = 1 << 30;
    double cur = 0.5;
    hp_scale((uint8_t *)s32, 4, HP_S32, 0, 64, &cur, 0.5, 0.004, &rng);
    assert(s32[63] == 1 << 29);
    int16_t s16[64];
    for (int i = 0; i < 64; i++) s16[i] = -20000;
    hp_scale((uint8_t *)s16, 2, HP_S16, 0, 64, &cur, 0.5, 0.004, &rng);
    assert(s16[0] >= -10001 && s16[0] <= -9999);
    uint8_t p3[3] = { 0x00, 0x00, 0xC0 };               /* -4194304 */
    hp_scale(p3, 3, HP_S24_3, 0, 1, &cur, 0.5, 0.004, &rng);
    assert(p3[0] == 0 && p3[1] == 0 && p3[2] == 0xE0);
    int32_t lo = -4194304 & 0x00ffffff;                 /* S24 in the low bytes */
    hp_scale((uint8_t *)&lo, 4, HP_S24, 0, 1, &cur, 0.5, 0.004, &rng);
    assert(lo == (-2097152 & 0x00ffffff));
    int32_t hi = (int32_t)0xC0000000;                   /* the sunxi layout */
    hp_scale((uint8_t *)&hi, 4, HP_S24, 1, 1, &cur, 0.5, 0.004, &rng);
    assert(hi == (int32_t)0xE0000000);

    /* a change glides instead of stepping */
    static int32_t ramp[4000];
    for (int i = 0; i < 4000; i++) ramp[i] = 1 << 30;
    cur = 1.0;
    hp_scale((uint8_t *)ramp, 4, HP_S32, 0, 4000, &cur, 0.25, 0.004, &rng);
    assert(cur == 0.25 && ramp[0] > (1 << 30) - (1 << 23) && ramp[3999] == 1 << 28);
    for (int i = 1; i < 4000; i++) assert(ramp[i] <= ramp[i - 1]);

    /* the same time at any rate: after 1 ms a 6 dB step has hardly begun */
    static int32_t fast[384];
    for (int i = 0; i < 384; i++) fast[i] = 1 << 30;
    cur = 1.0;
    hp_scale((uint8_t *)fast, 4, HP_S32, 0, 384, &cur, 0.5, hp_ramp(384000), &rng);
    assert(cur > 0.95);
    assert(fabs(hp_ramp(48000) * 48000 - hp_ramp(192000) * 192000) < 1e-9);

    /* DSD over PCM is recognised, music is not */
    int32_t dop[16], pcm[16];
    for (int i = 0; i < 16; i++) {
        dop[i] = (int32_t)(((i / 2) & 1 ? 0xFAu : 0x05u) << 24 | 0x00696900u);
        pcm[i] = i * 1000003;
    }
    assert(hp_is_dop((uint8_t *)dop, 8, HP_S32, 8));
    assert(!hp_is_dop((uint8_t *)pcm, 8, HP_S32, 8));
    assert(!hp_is_dop((uint8_t *)dop, 8, HP_S16, 8));

    puts("test_hp_balance: OK");
    return 0;
}
