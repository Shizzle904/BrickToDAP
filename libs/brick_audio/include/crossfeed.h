/*
 * Headphone crossfeed (Bauer stereophonic-to-binaural), continuously adjustable.
 *
 * Filter design from libbs2b 3.1.0, Copyright (c) 2005 Boris Mikhaylov, MIT License
 * (see THIRD_PARTY_LICENSES.md). Each output is its own channel through a one-pole
 * high boost plus the other channel through a one-pole lowpass, scaled so that a
 * centred (mono) bass signal keeps its level.
 *
 * Pure C, no platform dependencies. Not thread-safe: one owner per instance.
 */
#ifndef BRICK_CROSSFEED_H
#define BRICK_CROSSFEED_H

#ifdef __cplusplus
extern "C" {
#endif

/* Cut frequency of the fed-over signal, Hz */
#define XF_FCUT_MIN   300
#define XF_FCUT_MAX   2000
#define XF_FCUT_DEF   700
/* Feed level in dB x10: how far below the near ear the far ear sits in the bass.
 * A SMALLER number therefore means a STRONGER crossfeed. */
#define XF_FEED_MIN   10
#define XF_FEED_MAX   150
#define XF_FEED_DEF   45

typedef struct {
    double a0_lo, b1_lo, a0_hi, a1_hi, b1_hi, gain;
} XfCoef;

typedef struct {
    double fs;
    int    fcut, feed;            /* targets, already clamped */
    XfCoef cur, tgt, step;
    int    glide;                 /* samples left until cur == tgt */
    double mix, mix_tgt;          /* 0 = dry (bypassed), 1 = crossfed */
    double lo[2], hi[2], in[2];
} Crossfeed;

int  xf_clamp_fcut(int fcut);
int  xf_clamp_feed(int feed_db10);

/* Start in the requested state without any ramp. */
void xf_init(Crossfeed *x, double fs, int fcut, int feed_db10, int on);

/* Change settings on a running instance: parameters glide and on/off crossfades
 * over 20 ms, so nothing clicks. */
void xf_set(Crossfeed *x, int fcut, int feed_db10, int on);

/* Process interleaved stereo in place. Leaves the samples untouched (bit-exact)
 * while the instance is off and its fade-out has finished. */
void xf_run(Crossfeed *x, float *lr, int frames);

#ifdef __cplusplus
}
#endif

#endif /* BRICK_CROSSFEED_H */
