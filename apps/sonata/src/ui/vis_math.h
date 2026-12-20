/* SDL-free spectrum math for the visualizer, so it can be unit-tested on the host. */
#ifndef SONATA_VIS_MATH_H
#define SONATA_VIS_MATH_H

#include <stdint.h>

#define VIS_N     1024
#define VIS_BANDS 48

/* 1024-point windowed FFT of a mono block into up to 48 log-spaced bands, each 0..1. */
void vis_spectrum(const float *mono, float *out, int nb);

/* Per-channel band levels from interleaved stereo int16.
 * got = valid frames in pcm (0 = paused / DSD / underrun: the FFTs are skipped and the
 * previous levels keep decaying). state_l/state_r are VIS_BANDS-sized smoothing memories
 * owned by the caller. nb <= VIS_BANDS; each output band is the loudest of the source
 * bands it covers, so a narrow peak never falls between two output bars. */
void vis_stereo_levels(const int16_t *pcm, int got, float *state_l, float *state_r,
                       float *out_l, float *out_r, int nb);

#endif
