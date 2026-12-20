/* Host-test stub for os_r8b_* when g++ is absent from the container host. */
#include "os_internal.h"
#include <stddef.h>

OsR8b *os_r8b_create(int factor, int min_phase, double gain) {
    (void)factor;
    (void)min_phase;
    (void)gain;
    return NULL;
}

void os_r8b_destroy(OsR8b *st) {
    (void)st;
}

void os_r8b_reset(OsR8b *st) {
    (void)st;
}

int os_r8b_process(OsR8b *st, const float *in_stereo, int in_frames,
                   float *out_stereo, int out_cap_frames) {
    (void)st;
    (void)in_stereo;
    (void)in_frames;
    (void)out_stereo;
    (void)out_cap_frames;
    return 0;
}

int os_r8b_flush(OsR8b *st, float *out_stereo, int out_cap_frames) {
    (void)st;
    (void)out_stereo;
    (void)out_cap_frames;
    return 0;
}

int os_r8b_max_out(const OsR8b *st, int in_frames) {
    (void)st;
    return in_frames * 8 + 1024;
}
