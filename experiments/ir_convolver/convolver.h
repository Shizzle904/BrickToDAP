/* Standalone IR convolver prototype (Gitea #8). Not linked into any app. */
#ifndef CONVOLVER_H
#define CONVOLVER_H

#include <stddef.h>

#define CV_MAX_IR_FRAMES 65536
/* Silence irw_load puts in front of an IR so a resampler's pre-ringing has
 * room. The stream delays the dry signal by the same amount. */
#define CV_PREDELAY      256
#define CV_MAX_DELAY     4096

typedef enum {
    CV_PFFFT_F = 0,   /* uniform partitioned, float,  PFFFT (NEON)        */
    CV_PFFFT_D,       /* uniform partitioned, double, PFFFT-Double (NEON) */
    CV_AVTX_F,        /* uniform partitioned, float,  FFmpeg av_tx        */
    CV_DIRECT_F,      /* time-domain FIR, float NEON, zero latency        */
    CV_BACKEND_COUNT
} CvBackend;

/* Impulse response. channels: 1 (same filter on L and R), 2 (L->L, R->R)
 * or 4 (true stereo, file order LL, LR, RL, RR: input->output). */
typedef struct {
    float *ch[4];
    int    channels;
    int    frames;
    int    rate;
    int    delay;      /* leading frames that are padding, not filter */
} CvIr;

/* --- engine: fixed block, wet signal only, interleaved stereo float ------- */
typedef struct Conv Conv;

int         cv_backend_available(CvBackend be);
const char *cv_backend_name(CvBackend be);
Conv       *cv_create(const CvIr *ir, int block, CvBackend be, float gain);
void        cv_destroy(Conv *c);
void        cv_reset(Conv *c);
void        cv_process(Conv *c, const float *in, float *out);  /* `block` frames */
size_t      cv_memory_bytes(const Conv *c);

/* --- stream: any chunk size, dry/wet, bypass and IR switch crossfades ----- */
typedef struct CvStream CvStream;

/* Takes ownership of `first`. Latency is `block` + the IR's delay, bypassed or not. */
CvStream *cvs_create(Conv *first, int block, int rate);
void      cvs_destroy(CvStream *s);
void      cvs_set_mix(CvStream *s, float wet);          /* 0..1 */
void      cvs_set_bypass(CvStream *s, int bypass);
void      cvs_set_conv(CvStream *s, Conv *next);        /* takes ownership */
void      cvs_process(CvStream *s, const float *in, float *out, int frames);
int       cvs_latency(const CvStream *s);

/* --- IR loading ------------------------------------------------------------ */
/* 0 on success; otherwise `err` says why. out_rate 0 keeps the file's rate. */
int   irw_load(const char *path, int out_rate, CvIr *ir, char *err, size_t errlen);
void  irw_free(CvIr *ir);
/* Peak of the summed magnitude response per output, linear. */
float irw_peak_gain(const CvIr *ir);
/* Attenuate-only preamp that keeps a full-scale sine from clipping. */
float irw_safe_gain(const CvIr *ir);

#endif
