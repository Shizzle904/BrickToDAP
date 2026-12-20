#include <math.h>
#include "vis_math.h"

static int   lut_ready;
static float hann[VIS_N];
static int   bitrev[VIS_N];
static float tw_re[VIS_N / 2];
static float tw_im[VIS_N / 2];
static int   bin0[VIS_BANDS], bin1[VIS_BANDS];
static float tilt[VIS_BANDS];

static void lut_init(void) {
    if (lut_ready) return;
    const float pi = 3.14159265358979f;
    for (int i = 0; i < VIS_N; i++)
        hann[i] = 0.5f - 0.5f * cosf(2.f * pi * (float)i / (float)(VIS_N - 1));
    for (int i = 0, j = 0; i < VIS_N; i++) {
        bitrev[i] = j;
        int bit = VIS_N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
    }
    for (int k = 0; k < VIS_N / 2; k++) {
        float ang = -2.f * pi * (float)k / (float)VIS_N;
        tw_re[k] = cosf(ang);
        tw_im[k] = sinf(ang);
    }
    for (int b = 0; b < VIS_BANDS; b++) {
        int i0 = (int)powf(300.f, (float)b / VIS_BANDS);
        int i1 = (int)powf(300.f, (float)(b + 1) / VIS_BANDS);
        if (i1 <= i0) i1 = i0 + 1;
        if (i0 >= VIS_N / 2) i0 = VIS_N / 2 - 1;
        if (i1 > VIS_N / 2) i1 = VIS_N / 2;
        bin0[b] = i0;
        bin1[b] = i1;
        tilt[b] = 1.f + 0.5f * (float)b / VIS_BANDS;
    }
    lut_ready = 1;
}

static void fft(float *re, float *im) {
    for (int i = 0; i < VIS_N; i++) {
        int j = bitrev[i];
        if (i < j) { float t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for (int len = 2; len <= VIS_N; len <<= 1) {
        int half = len >> 1;
        int step = VIS_N / len;
        for (int i = 0; i < VIS_N; i += len) {
            for (int k = 0; k < half; k++) {
                int a = i + k, b = a + half;
                float cr = tw_re[k * step], ci = tw_im[k * step];
                float vr = re[b] * cr - im[b] * ci, vi = re[b] * ci + im[b] * cr;
                re[b] = re[a] - vr; im[b] = im[a] - vi; re[a] += vr; im[a] += vi;
            }
        }
    }
}

void vis_spectrum(const float *mono, float *out, int nb) {
    static float re[VIS_N], im[VIS_N];
    lut_init();
    for (int i = 0; i < VIS_N; i++) { re[i] = mono[i] * hann[i]; im[i] = 0.f; }
    fft(re, im);
    if (nb > VIS_BANDS) nb = VIS_BANDS;
    const float inv_half = 1.f / (VIS_N / 2.f);
    for (int b = 0; b < nb; b++) {
        float m2 = 0.f;
        for (int i = bin0[b]; i < bin1[b]; i++) { float p2 = re[i] * re[i] + im[i] * im[i]; if (p2 > m2) m2 = p2; }
        float m = sqrtf(m2) * inv_half;
        float lv = (20.f * log10f(m + 1e-6f) + 65.f) / 65.f;
        lv *= tilt[b];
        out[b] = lv < 0.f ? 0.f : lv > 1.f ? 1.f : lv;
    }
}

void vis_stereo_levels(const int16_t *pcm, int got, float *state_l, float *state_r,
                       float *out_l, float *out_r, int nb) {
    static float ch[VIS_N];
    float lv[VIS_BANDS];
    if (nb > VIS_BANDS) nb = VIS_BANDS;
    if (nb <= 0) return;
    for (int c = 0; c < 2; c++) {
        float *state = c ? state_r : state_l;
        float *out = c ? out_r : out_l;
        if (got > 0) {
            for (int i = 0; i < VIS_N; i++) ch[i] = i < got ? pcm[2 * i + c] / 32768.f : 0.f;
            vis_spectrum(ch, lv, VIS_BANDS);
        }
        for (int b = 0; b < VIS_BANDS; b++) {           /* fast attack, slow decay */
            float v = got > 0 ? lv[b] : 0.f;
            state[b] = v > state[b] ? v : state[b] * 0.86f;
        }
        for (int b = 0; b < nb; b++) {
            float peak = 0.f;
            for (int i = b * VIS_BANDS / nb; i < (b + 1) * VIS_BANDS / nb; i++)
                if (state[i] > peak) peak = state[i];
            out[b] = peak;
        }
    }
}
