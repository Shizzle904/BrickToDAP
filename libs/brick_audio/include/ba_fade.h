/*
 * Short linear fade for pause, resume, skip and seek, so that playback never jumps between
 * a sample and silence. The gain is kept between blocks: pausing again half way through a
 * fade turns around from the current value.
 *
 * PCM only. DSD and DoP streams must stay bit exact and never go through here.
 * Header only, no platform dependencies; one owner (the audio thread) per instance.
 */
#ifndef BRICK_BA_FADE_H
#define BRICK_BA_FADE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BA_FADE_MS 10

#define BA_SLEEP_FADE_MS 30000u

/* Sleep-timer gain for the time left. Squared, so the loudness falls evenly instead of
 * dropping away in the last few seconds as a linear ramp does. */
static inline float ba_sleep_fade_gain(uint32_t rem_ms) {
    if (rem_ms >= BA_SLEEP_FADE_MS) return 1.0f;
    float x = (float)rem_ms / (float)BA_SLEEP_FADE_MS;
    return x * x;
}

typedef struct { float g; } BaFade;   /* 0 = silent, 1 = unity */

static inline float ba_fade_step(int rate) {
    int frames = rate > 0 ? rate * BA_FADE_MS / 1000 : 0;
    return 1.0f / (float)(frames > 0 ? frames : 1);
}

/* Frames still needed to reach silence, i.e. how much audio a fade-out has to consume. */
static inline int ba_fade_frames_left(const BaFade *f, int rate) {
    if (f->g <= 0.0f) return 0;
    float n = f->g / ba_fade_step(rate);
    int i = (int)n;
    return (float)i < n ? i + 1 : i;
}

/* Moves the gain towards target (0 or 1) by one frame and returns it. */
static inline float ba_fade_next(BaFade *f, float target, float step) {
    if (f->g < target) f->g = f->g + step >= target ? target : f->g + step;
    else if (f->g > target) f->g = f->g - step <= target ? target : f->g - step;
    return f->g;
}

/* Interleaved stereo float. A settled unity gain leaves the samples untouched. */
static inline void ba_fade_run_f32(BaFade *f, float *lr, int frames, float target, int rate) {
    if (f->g == target && target >= 1.0f) return;
    float step = ba_fade_step(rate);
    for (int i = 0; i < frames; i++) {
        float g = ba_fade_next(f, target, step);
        if (g >= 1.0f) return;          /* the rest of the block stays as it is */
        lr[2 * i] *= g;
        lr[2 * i + 1] *= g;
    }
}

static inline void ba_fade_run_s16(BaFade *f, int16_t *lr, int frames, float target, int rate) {
    if (f->g == target && target >= 1.0f) return;
    float step = ba_fade_step(rate);
    for (int i = 0; i < frames; i++) {
        float g = ba_fade_next(f, target, step);
        if (g >= 1.0f) return;
        lr[2 * i] = (int16_t)((float)lr[2 * i] * g);
        lr[2 * i + 1] = (int16_t)((float)lr[2 * i + 1] * g);
    }
}

/* Fades out the last frames of a stretch of a power-of-two stereo float ring, ending in
 * silence: used to keep a short tail of the old audio when a skip or seek drops the rest. */
static inline void ba_fade_ring_tail(float *ring, int cap_frames, int64_t start, int64_t frames) {
    for (int64_t i = 0; i < frames; i++) {
        float g = (float)(frames - 1 - i) / (float)frames;
        float *s = ring + (size_t)((start + i) & (cap_frames - 1)) * 2u;
        s[0] *= g;
        s[1] *= g;
    }
}

#ifdef __cplusplus
}
#endif
#endif /* BRICK_BA_FADE_H */
