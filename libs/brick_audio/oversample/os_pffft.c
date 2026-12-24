/*
 * The one copy of float PFFFT (from r8brain-free-src/fft, BSD-like licence) in
 * brick_audio. Used by the long FDL filters; other convolvers should link to it.
 */
#define _GNU_SOURCE
#include "r8brain/fft/pffft.c"
