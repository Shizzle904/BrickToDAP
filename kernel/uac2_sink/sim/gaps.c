/* gaps SECONDS BYTES RATE: records numbered stereo frames, BYTES (3 or 4) per sample, from the USB sound
 * card (arecord stops at 192 kHz); every break in the numbering with its time, a summary at the end.
 * gcc gaps.c -lasound */
#include <alsa/asoundlib.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static snd_pcm_t *pcm; static unsigned long xruns;
static size_t rec(void *b, size_t n)
{
	for (;;) {
		snd_pcm_sframes_t r = snd_pcm_readi(pcm, b, n);
		if (r > 0) return (size_t)r;
		xruns++;
		if (snd_pcm_recover(pcm, (int)r, 1) < 0 || snd_pcm_start(pcm) < 0) return 0;
	}
}
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(int c, char **v)
{
	if (c < 4) return 1;
	double end = now() + atof(v[1]), t0 = 0; static unsigned char b[960 * 8];
	const size_t w = (size_t)atoi(v[2]); const uint32_t mask = w == 4 ? 0xffffffffu : 0xffffffu;
	unsigned long got = 0, zero = 0, bad = 0, gaps = 0; uint32_t prev = 0; size_t n;
	setvbuf(stdout, NULL, _IOLBF, 0);
	sched_setscheduler(0, SCHED_FIFO, &(struct sched_param){ .sched_priority = 12 });	/* like the DAC app */
	if (snd_pcm_open(&pcm, "hw:UAC2Gadget,0", SND_PCM_STREAM_CAPTURE, 0) < 0 ||
	    snd_pcm_set_params(pcm, w == 4 ? SND_PCM_FORMAT_S32_LE : SND_PCM_FORMAT_S24_3LE, SND_PCM_ACCESS_RW_INTERLEAVED, 2, (unsigned)atoi(v[3]), 0, 100000) < 0)
		return puts("cannot record"), 1;
	snd_pcm_uframes_t bs, ps; snd_pcm_get_params(pcm, &bs, &ps); printf("buffer %lu period %lu\n", bs, ps); snd_pcm_start(pcm);
	while (now() < end && (n = rec(b, 960)) > 0)
		for (size_t i = 0; i < n; i++) {
			uint32_t l = 0, r = 0;
			memcpy(&l, b + 2 * w * i, w); memcpy(&r, b + 2 * w * i + w, w);
			if (!l && !r) { zero++; continue; }
			if ((l ^ r) != mask) { bad++; continue; }
			if (!got) t0 = now();
			else if (l != ((prev + 1) & mask)) { gaps++; if (gaps <= 60) printf("t=%.3f after %u -> %u (%+ld)\n", now() - t0, prev, l, (long)l - (long)prev - 1); }
			prev = l; got++;
		}
	printf("frames=%lu silent=%lu corrupt=%lu gaps=%lu overruns=%lu secs=%.1f\n", got, zero, bad, gaps, xruns, now() - t0);
	return 0;
}