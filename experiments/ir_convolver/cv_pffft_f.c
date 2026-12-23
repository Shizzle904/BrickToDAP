#include "cv_pffft_f.h"
#include "pffft.h"

void *cvf_new(int n) { return pffft_new_setup(n, PFFFT_REAL); }
void  cvf_free(void *s) { if (s) pffft_destroy_setup(s); }
void  cvf_transform(void *s, const float *in, float *out, float *work, int inverse) {
    pffft_transform(s, in, out, work, inverse ? PFFFT_BACKWARD : PFFFT_FORWARD);
}
void cvf_cmac(void *s, const float *a, const float *b, float *acc, float scale) {
    pffft_zconvolve_accumulate(s, a, b, acc, scale);
}
