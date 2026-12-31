/* Host test for ba_fade.h: no jumps on pause, resume, quick toggling, or a dropped tail. */
#include "ba_fade.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int fails;
#define CHECK(c, msg) do { if (!(c)) { printf("FAIL: %s\n", msg); fails++; } } while (0)

#define RATE 48000
#define STEP_MAX (1.0f / (RATE * BA_FADE_MS / 1000) + 1e-6f)

static float buf[2 * 4096];

static void fill(void) { for (int i = 0; i < 2 * 4096; i++) buf[i] = 1.0f; }

/* largest step between neighbouring samples of a full scale DC block */
static float max_step(float prev, int frames) {
    float m = 0.0f;
    for (int i = 0; i < frames; i++) {
        float d = fabsf(buf[2 * i] - prev);
        if (d > m) m = d;
        prev = buf[2 * i];
    }
    return m;
}

int main(void) {
    BaFade f = { 0.0f };
    int ramp = RATE * BA_FADE_MS / 1000;

    fill();
    ba_fade_run_f32(&f, buf, 4096, 1.0f, RATE);
    CHECK(max_step(0.0f, 4096) <= STEP_MAX, "fade-in has no jump");
    CHECK(f.g == 1.0f && buf[2 * ramp + 2] == 1.0f, "fade-in reaches unity in 10 ms");

    fill();
    ba_fade_run_f32(&f, buf, 4096, 1.0f, RATE);
    CHECK(buf[0] == 1.0f && buf[2 * 4095] == 1.0f, "settled gain leaves samples untouched");

    CHECK(ba_fade_frames_left(&f, RATE) >= ramp && ba_fade_frames_left(&f, RATE) <= ramp + 1,
          "fade-out needs about 10 ms of audio");

    /* pause, resume half way, pause again: the gain turns around where it is */
    float prev = 1.0f;
    float targets[] = { 0.0f, 1.0f, 0.0f, 1.0f, 0.0f };
    int lens[] = { 100, 37, 211, 5, 1000 };
    for (int i = 0; i < 5; i++) {
        fill();
        ba_fade_run_f32(&f, buf, lens[i], targets[i], RATE);
        CHECK(max_step(prev, lens[i]) <= STEP_MAX, "quick toggling has no jump");
        prev = buf[2 * (lens[i] - 1)];
    }
    CHECK(f.g == 0.0f && prev == 0.0f && ba_fade_frames_left(&f, RATE) == 0, "ends silent");

    int16_t s[2 * 1024];
    for (int i = 0; i < 2 * 1024; i++) s[i] = -30000;
    BaFade g = { 0.0f };
    ba_fade_run_s16(&g, s, 1024, 1.0f, RATE);
    int worst = abs(s[0]);
    for (int i = 1; i < 1024; i++) if (abs(s[2 * i] - s[2 * i - 2]) > worst) worst = abs(s[2 * i] - s[2 * i - 2]);
    CHECK(worst <= 30000 / ramp + 2, "16-bit fade-in has no jump");
    CHECK(s[2 * 1023] == -30000, "16-bit fade-in reaches unity");

    /* tail of a ring that wraps around */
    float ring[2 * 1024];
    for (int i = 0; i < 2 * 1024; i++) ring[i] = 1.0f;
    ba_fade_ring_tail(ring, 1024, 1000, ramp);
    CHECK(ring[2 * 1000] > 0.99f, "tail starts at unity");
    CHECK(ring[2 * ((1000 + ramp - 1) & 1023)] == 0.0f, "tail ends in silence");
    CHECK(ring[2 * 999] == 1.0f && ring[2 * ((1000 + ramp) & 1023)] == 1.0f, "tail stays in its range");

    CHECK(ba_sleep_fade_gain(60000u) == 1.0f && ba_sleep_fade_gain(BA_SLEEP_FADE_MS) == 1.0f, "sleep fade: unity before the last 30 s");
    CHECK(ba_sleep_fade_gain(BA_SLEEP_FADE_MS / 2u) == 0.25f, "sleep fade: squared curve");
    CHECK(ba_sleep_fade_gain(0u) == 0.0f, "sleep fade: ends in silence");

    printf(fails ? "test_fade: %d failure(s)\n" : "test_fade: all tests passed\n", fails);
    return fails ? 1 : 0;
}
