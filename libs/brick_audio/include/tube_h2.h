/*
 * Tube H2: second-harmonic "tube glow" saturation for the Sonata PCM chain.
 *
 * DSP core ported from Glow H2 1.3 (Glow.c render() chain, match.h, taps.h),
 * with the VST2 shell, editor and stdatomic removed and the per-sample pow()
 * coefficient rebuild cached while parameters are settled. See
 * apps/sonata/THIRD_PARTY_LICENSES.md for provenance and licensing.
 *
 * Pure C99 + libm, single-threaded: the owner (the decoder thread, before SoC
 * oversampling) is the only caller.
 *
 * Internal oversampling adapts to the rate: 4x below 88.2 kHz (as Glow H2), 2x below
 * 176.4 kHz, none above (H2/H3 of audible content stay far below Nyquist there). The
 * residual is padded so the dry/wet latency is always TUBE_DELAY_FRAMES.
 *
 * License: GNU GPL v3.0 (confirmed for this Glow H2 port; see THIRD_PARTY_LICENSES.md).
 */
#pragma once

#define TUBE_DELAY_FRAMES 72   /* fixed dry/wet alignment latency */
#define TUBE_PRESET_COUNT 4    /* 0 Initial, 1 Transparent, 2 Warm, 3 Rich */

typedef struct {
    double voice_db;   /* 282.84 Hz peaking "vocal body", 0 .. +2 dB  */
    double even_pct;   /* second-harmonic injection,    0 .. 2 %     */
    double knee_db;    /* soft-overload knee,           -12 .. 0 dB  */
    double soft_pct;   /* soft-overload amount,         0 .. 100 %   */
    double output_db;  /* manual output gain (Match off), -12 .. +12 dB */
} TubeParams;

typedef struct { double buf[96]; int pos; } TubeRing;
typedef struct { TubeRing up, even, odd; } TubeStage;
typedef struct {
    TubeStage a, b;
    double z1, z2, dc;
    double dry[TUBE_DELAY_FRAMES], eq[TUBE_DELAY_FRAMES];
    double pad[TUBE_DELAY_FRAMES];  /* residual latency padding (2x / 1x modes) */
    int pos, ppos;
} TubeChannel;

typedef struct { double b0, b1, b2, a1, a2; } TubeCoeff;
typedef struct { double z1, z2; } TubeMem;
typedef struct {
    TubeCoeff c[2];
    TubeMem   mem[2][2][2];         /* [path dry/wet][channel][stage] */
    double    energy[2], a, b, correction, blend, goal;
    int       tick;                 /* decimation counter for sqrt() loudness ratio */
} TubeMatcher;

typedef struct {
    double      fs;
    int         stages;             /* half-band stages: 2 = 4x, 1 = 2x, 0 = none */
    int         pad_len;            /* residual padding: 0 / 24 / 72 frames       */
    TubeChannel ch[2];
    TubeMatcher match;
    double      v[5], target[5];    /* physical units, order = TubeParams fields */
    int         on;                 /* target: 1 = processed, 0 = (delayed) dry  */
    int         match_on;           /* target: automatic loudness match          */
    double      mix;                /* current dry/wet crossfade 0..1 (20 ms)    */
    int         dormant;            /* off and faded out: only the dry delay runs */
    /* per-rate constants */
    double      k, dc_k, alpha, co, mix_step;
    /* cached per-parameter coefficients */
    double      b0, b1, b2, a2, even, knee, soft, out_gain;
} TubeState;

/* Factory presets in physical units (k clamped to 0..TUBE_PRESET_COUNT-1). */
void   tube_preset(int k, TubeParams *out);

/* Full reset at sample rate fs (clamped to 8 k .. 768 k). Parameters start settled,
 * mix starts at on ? 1 : 0. Delay lines are zeroed. */
void   tube_init(TubeState *t, double fs, const TubeParams *p, int on, int match_on);

/* New targets; parameters glide with a 10 ms time constant, on/off with a 20 ms crossfade.
 * Once off and fully faded out the instance goes dormant: it only runs the 72-frame dry
 * delay (bit-exact, nearly free). Turning it back on clears the processing state and fades
 * in from there. */
void   tube_set_target(TubeState *t, const TubeParams *p, int on, int match_on);

/* Physical-unit range and UI step of parameter i (order = TubeParams fields). */
void   tube_param_range(int i, double *lo, double *hi, double *step);

/* One stereo frame, in place. */
void   tube_frame(TubeState *t, double *l, double *r);

/* Interleaved stereo float block, in place (tests / offline use). */
void   tube_run(TubeState *t, float *lr, int frames);

/* Zero tiny filter states; call once per block. */
void   tube_flush_denormals(TubeState *t);

/* Continue the loudness-match estimate of a previous instance at the same rate, so a
 * fresh per-track instance does not re-converge from 0 dB at every track boundary. */
void   tube_carry_match(TubeState *dst, const TubeState *src);

double tube_get_mix(const TubeState *t);
double tube_get_correction_db(const TubeState *t);
