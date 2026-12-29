/*
 * Impulse-response convolver (headphone correction / room IRs), Gitea #8.
 *
 * Uniform partitioned overlap-save on PFFFT float. One instance serves one IR
 * file at one stream rate. It delays the stream by irfx_latency() frames, so
 * "off" means not calling it at all: no instance, no delay, samples untouched.
 *
 * Loudness: the filter is normalised by its energy (a broadband signal keeps
 * its level) and a look-ahead peak limiter catches what then exceeds full scale.
 *
 * Pure C, no platform dependencies. Not thread-safe: one owner per instance.
 */
#ifndef BRICK_IR_FX_H
#define BRICK_IR_FX_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* IR files live in <BrickToDAP config dir>/ir/ */
#define IRFX_SUBDIR     "ir"
#define IRFX_NAME_MAX   112            /* file name including the terminator */
#define IRFX_MAX_RATE   192000         /* faster streams are left alone */
/* Longest IR, as its length at 44.1 kHz (1.49 s) */
#define IRFX_MAX_FRAMES_44K 65536

typedef struct IrFx IrFx;

/* Latency-compensating users drop irfx_latency() frames when a track starts and
 * append irfx_tail() when it ends; the instance carries on into the next track. */

/* Fast header-only WAV probe for UI display (no sample decode, no soxr, no FFT).
 * Returns 0 on success with *seconds and *channels filled, or -1 with reason in err. */
int   irfx_probe_wav(const char *path, double *seconds, int *channels, char *err, size_t errlen);

/* Loads, resamples to `rate` and prepares. mix 0..1 (1 = filtered only).
 * NULL on failure, with the reason in err. Takes tens of milliseconds. */
IrFx *irfx_open(const char *path, int rate, float mix, char *err, size_t errlen);
void  irfx_close(IrFx *fx);

int   irfx_rate(const IrFx *fx);
int   irfx_latency(const IrFx *fx);                  /* frames */
void  irfx_set_mix(IrFx *fx, float mix);             /* glides over 15 ms */
void  irfx_reset(IrFx *fx);                          /* forget the sound so far */

/* Interleaved stereo float in place; same number of frames out. */
void  irfx_process(IrFx *fx, float *lr, int frames);

/* The irfx_latency() frames still inside, as if silence followed, without
 * disturbing the state: what comes next continues seamlessly. Returns the
 * frame count written (0 if cap is too small). */
int   irfx_tail(IrFx *fx, float *lr, int cap);

/* For the UI: length of the IR in seconds and its channel count (1, 2 or 4). */
void  irfx_info(const IrFx *fx, double *seconds, int *channels);
size_t irfx_memory_bytes(const IrFx *fx);

/* ---- A player's stage: hides the latency of the files it decodes ----
 * Every track comes out with as many frames as went in, aligned with them.
 * One decoder thread owns it; zero-initialise it once. */
typedef struct {
    IrFx  *fx;
    char   path[640];
    int    gen, skip, on;          /* on: this track goes through fx */
    float *tail;
    int    tail_cap;
} IrTrack;

/* Start a track. path "" or a rate above the limit = off. A new `gen` (seek,
 * new queue) starts from silence; the same one carries the filter's memory
 * across the boundary. */
void irtrack_begin(IrTrack *t, const char *path, int rate, float mix, int gen);
/* n frames in place; returns how many are left after hiding the latency. */
int  irtrack_render(IrTrack *t, float *lr, int n);
/* The frames that end the track: *lr stays valid until the next call. */
int  irtrack_tail(IrTrack *t, float **lr);
void irtrack_free(IrTrack *t);

#ifdef __cplusplus
}
#endif

#endif /* BRICK_IR_FX_H */
