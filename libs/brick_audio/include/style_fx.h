/*
 * "Media" colouring styles: tape, vinyl, 12-bit sampler. One of them at a time.
 *
 * Runs on interleaved stereo float at the source-family rate, in the decoder,
 * before crossfeed and oversampling. Off means the samples are left untouched.
 * Tape and vinyl wobble through a variable delay, so while they are on the
 * stream is about 1.4 ms late; the state carries across gapless tracks.
 *
 * Pure C, no platform dependencies. Not thread-safe: one owner per instance.
 */
#ifndef BRICK_STYLE_FX_H
#define BRICK_STYLE_FX_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { STYLE_OFF = 0, STYLE_TAPE, STYLE_VINYL, STYLE_SAMPLER, STYLE_COUNT };

#define STYLE_LEVELS 3   /* level, opt1 and opt2 are all 0..2 */

/*
 *            level                      opt1                        opt2
 * tape       light / medium / strong    wow: light / medium / off   hiss: low / medium / off
 * vinyl      light / medium / strong    wow: light / medium / off   noise and pops: low / medium / off
 * sampler    32 kHz 13 bit /            input filter:               unused
 *            26 kHz 12 bit /            normal / darker / off
 *            19 kHz 10 bit
 */
typedef struct {
    int kind, level, opt1, opt2;
} StyleParams;

#define STYLE_DELAY_LEN 2048   /* power of two, enough for 384 kHz */

typedef struct { double b0, b1, b2, a1, a2; } StyleBiquad;
typedef struct { double z1, z2; } StyleState;

typedef struct {
    double      fs;
    StyleParams want, run;            /* requested / being processed */
    double      mix, mix_step;        /* 0 = dry, 1 = styled */

    StyleBiquad bq[4];
    StyleState  st[2][4];
    int         nbq;
    double      drive, bias, bias_out, sat_norm;
    double      adaa_u[2], adaa_r[2]; /* 1st-order ADAA state for algebraic sigmoid */
    double      dc_x[2], dc_y[2], dc_a;

    float       delay[2][STYLE_DELAY_LEN];
    int         wpos;
    double      base, wow_dev, flutter_dev, wow_ph, flutter_ph, wow_inc, flutter_inc;
    double      wow_c, wow_s, wow_dc, wow_ds;
    double      flut_c, flut_s, flut_dc, flut_ds;
    int         lfo_cnt;

    StyleBiquad side_hp;              /* vinyl: bass to mono */
    StyleState  side_st;
    double      width;

    double      noise_lp[2], rumble_amp, hiss_amp;
    double      pop_prob, pop_env, pop_decay, pop_amp;
    uint32_t    rng;

    double      sh_phase, sh_inc, sh_hold[2], quant;
    float       sh_in[2][4];          /* recent input, to read between samples */
    int         nout;                 /* reconstruction filters, after nbq */

    double      guard, guard_rel;     /* gain that keeps the colour below full scale */
} StyleFx;

/* Start in the requested state without any ramp. */
void style_init(StyleFx *s, double fs, const StyleParams *p);

/* Change on a running instance: fades to dry, swaps, fades back (20 ms each way). */
void style_set(StyleFx *s, const StyleParams *p);

void style_run(StyleFx *s, float *lr, int frames);

/* Names for the sound panels. which: 0 = level, 1 = opt1, 2 = opt2; zh 1 = Chinese.
 * style_rows() is how many of the three a kind uses. */
int         style_rows(int kind);
const char *style_name(int kind, int zh);
const char *style_label(int kind, int which, int zh);
const char *style_value(int kind, int which, int i, int zh);

#ifdef __cplusplus
}
#endif

#endif /* BRICK_STYLE_FX_H */
