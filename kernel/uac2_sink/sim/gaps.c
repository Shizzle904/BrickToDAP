/* gaps SECONDS: 96 kHz / 24-bit numbered frames from stdin; every break in the numbering with its time, a summary at the end */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(int c, char **v)
{
	double end = now() + atof(v[1]), t0 = 0; static unsigned char b[5760];
	unsigned long got = 0, zero = 0, bad = 0, prev = 0, gaps = 0; size_t n;
	setvbuf(stdout, NULL, _IOLBF, 0);
	while (now() < end && (n = fread(b, 6, 960, stdin)) > 0)
		for (size_t i = 0; i < n; i++) {
			unsigned l = b[6*i] | b[6*i+1] << 8 | b[6*i+2] << 16, r = b[6*i+3] | b[6*i+4] << 8 | b[6*i+5] << 16;
			if (!l && !r) { zero++; continue; }
			if ((l ^ r) != 0xffffff) { bad++; continue; }
			if (!got) t0 = now();
			else if (l != ((prev + 1) & 0xffffff)) { gaps++; if (gaps <= 60) printf("t=%.3f after %lu -> %u (%+ld)\n", now() - t0, prev, l, (long)l - (long)prev - 1); }
			prev = l; got++;
		}
	printf("frames=%lu silent=%lu corrupt=%lu gaps=%lu secs=%.1f\n", got, zero, bad, gaps, now() - t0);
	return 0;
}