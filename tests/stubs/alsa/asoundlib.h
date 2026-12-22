#pragma once
/* The few ALSA calls apps/dac/src/engine.c makes, played by the fake sound cards in tests/test_dac_engine.c. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef struct FakePcm snd_pcm_t;
typedef long snd_pcm_sframes_t;
typedef unsigned long snd_pcm_uframes_t;
typedef enum { SND_PCM_FORMAT_S16_LE, SND_PCM_FORMAT_S24_3LE, SND_PCM_FORMAT_S32_LE } snd_pcm_format_t;
typedef enum { SND_PCM_STREAM_PLAYBACK, SND_PCM_STREAM_CAPTURE } snd_pcm_stream_t;
typedef enum { SND_PCM_STATE_PREPARED, SND_PCM_STATE_RUNNING, SND_PCM_STATE_XRUN } snd_pcm_state_t;
typedef struct { snd_pcm_format_t fmt; unsigned rate; } snd_pcm_hw_params_t;
typedef struct { snd_pcm_uframes_t start; } snd_pcm_sw_params_t;
#define SND_PCM_NONBLOCK 1
#define SND_PCM_ACCESS_RW_INTERLEAVED 3
#define snd_pcm_hw_params_alloca(p) (*(p) = alloca(sizeof(**(p))))
#define snd_pcm_sw_params_alloca(p) (*(p) = alloca(sizeof(**(p))))
#define snd_pcm_hw_params_any(p, h) (memset((h), 0, sizeof(*(h))), (void)(p), 0)
#define snd_pcm_hw_params_set_access(p, h, a) (0)
#define snd_pcm_hw_params_set_format(p, h, f) ((h)->fmt = (f), 0)
#define snd_pcm_hw_params_set_channels(p, h, n) (0)
#define snd_pcm_hw_params_set_rate(p, h, r, d) ((h)->rate = (r), 0)
#define snd_pcm_hw_params_set_buffer_time_near(p, h, t, d) ((void)(t))
#define snd_pcm_hw_params_set_period_time_near(p, h, t, d) ((void)(t))
#define snd_pcm_sw_params_current(p, s) (0)
#define snd_pcm_sw_params_set_start_threshold(p, s, v) ((s)->start = (v))
int snd_pcm_open(snd_pcm_t **p, const char *name, snd_pcm_stream_t st, int mode);
int snd_pcm_close(snd_pcm_t *p);
int snd_pcm_hw_params(snd_pcm_t *p, snd_pcm_hw_params_t *h);
int snd_pcm_hw_params_test_rate(snd_pcm_t *p, snd_pcm_hw_params_t *h, unsigned r, int d);
int snd_pcm_sw_params(snd_pcm_t *p, snd_pcm_sw_params_t *s);
int snd_pcm_get_params(snd_pcm_t *p, snd_pcm_uframes_t *buf, snd_pcm_uframes_t *per);
int snd_pcm_start(snd_pcm_t *p);
int snd_pcm_drop(snd_pcm_t *p);
int snd_pcm_wait(snd_pcm_t *p, int ms);
int snd_pcm_recover(snd_pcm_t *p, int e, int silent);
int snd_pcm_delay(snd_pcm_t *p, snd_pcm_sframes_t *d);
snd_pcm_state_t snd_pcm_state(snd_pcm_t *p);
snd_pcm_sframes_t snd_pcm_readi(snd_pcm_t *p, void *b, snd_pcm_uframes_t n);
snd_pcm_sframes_t snd_pcm_writei(snd_pcm_t *p, const void *b, snd_pcm_uframes_t n);
int snd_card_get_index(const char *name);
