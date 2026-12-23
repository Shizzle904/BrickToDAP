#pragma once
/*
 * Clock matching for the DAC app. The PC and the output each run on their own clock; the PC's
 * stream cannot be slowed down (adaptive USB audio has no feedback), so a resampler whose ratio
 * follows the buffer level absorbs the difference. Pure C, no I/O.
 */

typedef struct {
    int     taps;                /* a multiple of 64; longer when the output rate is lower */
    float  *table;               /* (ASRC_PHASES + 1) windowed-sinc rows */
    float  *hist[2];             /* planar input, taps + ASRC_MAX_IN frames */
    int     fill;                /* frames in hist */
    double  pos;                 /* next output instant, in input frames from hist[0] */
    double  step;                /* input frames per output frame at 0 ppm */
} Asrc;

#define ASRC_PHASES 512
#define ASRC_MAX_IN 4096         /* frames per call */

int  asrc_init(Asrc *a, double in_rate, double out_rate);   /* 0 = ok; one thread only, it keeps a table */
void asrc_free(Asrc *a);
int  asrc_max_out(const Asrc *a, int in_frames);
/* ppm > 0 consumes the input faster, giving fewer output frames. Returns the frames written. */
int  asrc_run(Asrc *a, double ppm, const float *in, int frames, float *out, int cap);

/* Turns "how much more audio is queued than wanted" into the correction for asrc_run(). */
typedef struct { double avg, integ; int have; } Drift;
double drift_step(Drift *d, double error_ms, double dt_s);
void   drift_restart(Drift *d);  /* after a gap: forget the level, keep the learned clock offset */
