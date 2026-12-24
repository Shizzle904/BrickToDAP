#ifndef BRICK_IR_INTERNAL_H
#define BRICK_IR_INTERNAL_H

#include <stddef.h>

/* Silence put in front of an IR so a resampler's pre-ringing has room. The dry
 * signal is delayed by the same amount. */
#define IR_PREDELAY   256
#define IR_MAX_DELAY  4096

/* channels: 1 (same filter on L and R), 2 (L->L, R->R) or 4 (true stereo, file
 * order LL, LR, RL, RR: input->output). */
typedef struct {
    float *ch[4];
    int    channels;
    int    frames;          /* including the padding */
    int    rate;
    int    delay;           /* leading frames that are padding, not filter */
    int    tail;            /* trailing ones, kept for resampling ringing */
    double energy;          /* larger output's sum of squares, at the file's rate */
} IrData;

/* 0 on success; otherwise err says why. */
int  ir_load(const char *path, int out_rate, IrData *ir, char *err, size_t errlen);
void ir_data_free(IrData *ir);

#endif
