#include <SDL.h>
#include <math.h>
#include <stdint.h>
#include "app_state.h"
#include "vis_math.h"

/* ---------- visualizer (now playing; FFT and band math live in vis_math.c) ---------- */
static float vis_lv[48];
static int   vis_lut_ready = 0;
static float vis_circ_c[72], vis_circ_s[72];

void vis_lut_init(void) {
    if (vis_lut_ready) return;
    for (int j = 0; j < 72; j++) {
        float ang = (float)j / 72.f * 6.2831853f - 1.5707963f;
        vis_circ_c[j] = cosf(ang);
        vis_circ_s[j] = sinf(ang);
    }
    vis_lut_ready = 1;
}

/* Per-channel spectrum for skinned screens (CD spectrum strip). */
void vis_levels_stereo(float *out_l, float *out_r, int nb) {
    static int16_t pcm[VIS_N * 2];
    static float state_l[VIS_BANDS], state_r[VIS_BANDS];
    int got = (sn.paused || !sn.valid) ? 0 : engine_peek(pcm, VIS_N);
    vis_stereo_levels(pcm, got, state_l, state_r, out_l, out_r, nb);
}

void thick_line(int x0, int y0, int x1, int y1, float nx, float ny) {
    for (int o = -1; o <= 1; o++)
        SDL_RenderDrawLine(ren, x0 + (int)(nx * o), y0 + (int)(ny * o), x1 + (int)(nx * o), y1 + (int)(ny * o));
}

void draw_visualizer(int cx, int cy, int A) {
    if (!vis_mode) return;
    vis_lut_init();
    static int16_t pcm[VIS_N * 2];
    static float mono[VIS_N];
    int got = (sn.paused || !sn.valid) ? 0 : engine_peek(pcm, VIS_N);
    for (int i = 0; i < VIS_N; i++) mono[i] = i < got ? (pcm[2 * i] + pcm[2 * i + 1]) / 65536.f : 0.f;
    int r = (int)gcol[0], g = (int)gcol[1], b = (int)gcol[2];
    if (vis_mode == 2) {                                            /* waveform */
        int t0 = 0;                                                 /* start at a rising zero crossing so the shape holds still */
        for (int i = 1; i < 320; i++) if (mono[i - 1] < 0.f && mono[i] >= 0.f) { t0 = i; break; }
        enum { NP = 220 };
        int px = 0, py = H / 2, amp = H * 30 / 100;
        SDL_SetRenderDrawColor(ren, r, g, b, 210);
        for (int p = 0; p < NP; p++) {
            int s0 = t0 + p * 3;
            float v = (mono[s0] + mono[s0 + 1] + mono[s0 + 2]) / 3.f * 2.f;
            v = v < -1.f ? -1.f : v > 1.f ? 1.f : v;
            int x = p * W / (NP - 1), y = H / 2 - (int)(v * amp);
            if (p) thick_line(px, py, x, y, 0.f, 1.f);
            px = x; py = y;
        }
        return;
    }
    float lv[48];
    vis_spectrum(mono, lv, 48);
    for (int i = 0; i < 48; i++) vis_lv[i] = lv[i] > vis_lv[i] ? lv[i] : vis_lv[i] * 0.88f;   /* fast attack, slow decay */
    if (vis_mode == 1) {                                            /* bars */
        int bw = W / 48;
        for (int i = 0; i < 48; i++) { int h = (int)(vis_lv[i] * H * 0.55f); fill(i * bw + 2, H - h, bw - 4, h, r, g, b, 150); }
    } else {                                                        /* circle */
        float r0 = A * 0.62f, maxl = A * 0.38f;
        SDL_SetRenderDrawColor(ren, r, g, b, 170);
        for (int j = 0; j < 72; j++) {
            int idx = j < 36 ? j : 71 - j;
            float c = vis_circ_c[j], sn_ = vis_circ_s[j];
            float l = vis_lv[idx * 47 / 35] * maxl + S(4);
            thick_line(cx + (int)(c * r0), cy + (int)(sn_ * r0), cx + (int)(c * (r0 + l)), cy + (int)(sn_ * (r0 + l)), -sn_, c);
        }
    }
}
