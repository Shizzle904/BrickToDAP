/*
 * DSD256 with the filters on their own thread must give the same words as
 * without it, for every filter, both word formats and uneven chunk sizes.
 */
#define _GNU_SOURCE
#include "os_engine.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const int CHUNKS[] = { 4096, 1152, 4096, 700, 8192, 1024, 4095, 63, 4096, 1500 };
#define NCHUNKS ((int)(sizeof CHUNKS / sizeof CHUNKS[0]))

/* Returns the number of output frames; the words go to *out (caller frees). */
static int render(OsFilter flt, unsigned int fmt, const float *in, int32_t **out) {
    OsContext *ctx = os_create_v2(OS_OUT_DSD256_CLANS, flt, 44100, 256, OS_HR_OFF, fmt);
    if (!ctx) return -1;
    int cap = 0, total = 0;
    int32_t *all = NULL;
    for (int pass = 0; pass < 2; pass++) {          /* the second pass follows a reset (seek) */
        int at = 0;
        for (int k = 0; k <= NCHUNKS; k++) {
            int flush = k == NCHUNKS;
            int n = flush ? 0 : CHUNKS[k];
            int room = os_max_output_frames(ctx, flush ? 131072 : n) + 4096;
            if (total + room > cap) {
                cap = (total + room) * 2;
                all = realloc(all, (size_t)cap * 2u * sizeof *all);
                if (!all) { os_destroy(ctx); return -1; }
            }
            total += flush ? os_flush(ctx, (float *)(all + 2 * (size_t)total), room)
                           : os_process(ctx, in + 2 * (size_t)at, n, (float *)(all + 2 * (size_t)total), room);
            at += n;
        }
        os_reset(ctx);
    }
    os_destroy(ctx);
    *out = all;
    return total;
}

int main(void) {
    int frames = 0;
    for (int k = 0; k < NCHUNKS; k++) frames += CHUNKS[k];
    float *in = malloc((size_t)frames * 2u * sizeof *in);
    if (!in) return 1;
    unsigned int rng = 12345u;
    for (int i = 0; i < frames; i++) {
        rng = rng * 1103515245u + 12345u;
        float noise = (float)(int)(rng >> 16) / 65536.0f - 0.5f;
        in[2 * i] = 0.4f * (float)sin(i * 0.142) + 0.05f * noise;
        in[2 * i + 1] = 0.4f * (float)sin(i * 0.031) - 0.05f * noise;
    }

    static const unsigned int FMT[] = { 0u, OS_DAC_FMT_DSD_U32_BE };
    int fails = 0, ran = 0;
    for (int f = 0; f < OS_FLT_COUNT; f++) {
        if (!os_filter_available_for_out((OsFilter)f, OS_OUT_DSD256_CLANS)) continue;
        for (int m = 0; m < 2; m++) {
            int32_t *a = NULL, *b = NULL;
            setenv("BRICK_DSD_PIPE", "0", 1);
            int na = render((OsFilter)f, FMT[m], in, &a);
            unsetenv("BRICK_DSD_PIPE");
            int nb = render((OsFilter)f, FMT[m], in, &b);
            if (na < 0 && nb < 0) {   /* backend not in this build (r8brain on the host) */
                printf("  filter %2d fmt %u: not built here, skipped\n", f, FMT[m]);
                continue;
            }
            int ok = na > 0 && na == nb && !memcmp(a, b, (size_t)na * 2u * sizeof *a);
            int first = -1;
            if (!ok)
                for (int i = 0; i < na && i < nb; i++)
                    if (a[2 * i] != b[2 * i] || a[2 * i + 1] != b[2 * i + 1]) { first = i; break; }
            printf("  filter %2d fmt %u: %d / %d frames %s", f, FMT[m], na, nb, ok ? "identical" : "DIFFER");
            if (!ok) printf(" (first at %d)", first);
            printf("\n");
            fails += !ok;
            ran++;
            free(a);
            free(b);
        }
    }
    free(in);
    printf("dsd pipe: %d of %d combinations identical\n", ran - fails, ran);
    return fails || !ran;
}
