/* The float and double PFFFT headers declare the same enum names, so the float
 * one is wrapped in its own translation unit. */
#ifndef CV_PFFFT_F_H
#define CV_PFFFT_F_H

void *cvf_new(int n);
void  cvf_free(void *setup);
void  cvf_transform(void *setup, const float *in, float *out, float *work, int inverse);
void  cvf_cmac(void *setup, const float *a, const float *b, float *acc, float scale);

#endif
