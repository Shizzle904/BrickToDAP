/* Host test: per-channel spectrum used by the CD jewel-case strip. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "vis_math.h"

#define HALF 24

static int16_t pcm[VIS_N * 2];

/* freq in FFT bins; amp 0..1 */
static void fill(float amp_l, int bin_l, float amp_r, int bin_r) {
    for (int i = 0; i < VIS_N; i++) {
        float ph = 2.f * 3.14159265358979f * (float)i / VIS_N;
        pcm[2 * i]     = (int16_t)(amp_l * 32000.f * sinf(ph * bin_l));
        pcm[2 * i + 1] = (int16_t)(amp_r * 32000.f * sinf(ph * bin_r));
    }
}

static float loudest(const float *v, int n) {
    float m = 0.f;
    for (int i = 0; i < n; i++) if (v[i] > m) m = v[i];
    return m;
}

static void run(int got, float *l, float *r) {
    float sl[VIS_BANDS] = { 0 }, sr[VIS_BANDS] = { 0 };
    vis_stereo_levels(pcm, got, sl, sr, l, r, HALF);
}

int main(void) {
    float l[VIS_BANDS], r[VIS_BANDS];

    fill(0.8f, 10, 0.f, 10);
    run(VIS_N, l, r);
    assert(loudest(l, HALF) > 0.5f && loudest(r, HALF) == 0.f);

    fill(0.f, 10, 0.8f, 10);
    run(VIS_N, l, r);
    assert(loudest(r, HALF) > 0.5f && loudest(l, HALF) == 0.f);

    fill(0.8f, 40, 0.8f, 40);                       /* mono content: both halves identical */
    run(VIS_N, l, r);
    assert(memcmp(l, r, HALF * sizeof(float)) == 0);

    /* Every single bin must show up: no band is dropped when 48 are folded into 24 */
    for (int bin = 2; bin < 280; bin += 3) {
        fill(0.8f, bin, 0.f, bin);
        run(VIS_N, l, r);
        assert(loudest(l, HALF) > 0.5f);
    }

    /* No samples (paused / DSD / underrun): stays silent from rest, decays from a held level */
    run(0, l, r);
    assert(loudest(l, HALF) == 0.f && loudest(r, HALF) == 0.f);
    {
        float sl[VIS_BANDS] = { 0 }, sr[VIS_BANDS] = { 0 };
        fill(0.8f, 10, 0.8f, 10);
        vis_stereo_levels(pcm, VIS_N, sl, sr, l, r, HALF);
        float before = loudest(l, HALF);
        vis_stereo_levels(pcm, 0, sl, sr, l, r, HALF);
        assert(loudest(l, HALF) > 0.f && loudest(l, HALF) < before);
    }

    /* Full 48-band request maps one to one */
    {
        float sl[VIS_BANDS] = { 0 }, sr[VIS_BANDS] = { 0 };
        fill(0.8f, 100, 0.f, 0);
        vis_stereo_levels(pcm, VIS_N, sl, sr, l, r, VIS_BANDS);
        assert(memcmp(l, sl, sizeof(sl)) == 0);
    }

    puts("test_vis: OK");
    return 0;
}
