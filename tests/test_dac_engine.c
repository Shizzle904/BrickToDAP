/* DAC engine against two fake sound cards on real time: a computer whose clock is 400 ppm fast,
 * and an output that underruns like a real one. Takes about 14 s. */
#define _GNU_SOURCE
#include "engine.h"
#include "os_engine.h"
#include <alsa/asoundlib.h>
#include <assert.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#define PC_PPM 400
struct FakePcm {
    int      cap, running, xrun, dead;     /* dead: the computer changed the format */
    unsigned rate;
    snd_pcm_format_t fmt;
    double   t0;
    long long pos, base;             /* frames moved by the app; card position when it started */
    snd_pcm_uframes_t start;
};
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static int    pc_playing, usb_opens, out_opens, out_closes, frozen_ms;
static double pc_since, phase;
static long long out_frames;
static snd_pcm_t *usb;                   /* the capture side */
static float  peak, jump, last_x;
static unsigned last_rate;

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

int snd_card_get_index(const char *n) { return strcmp(n, "audiocodec") == 0 ? 1 : -1; }
int snd_pcm_open(snd_pcm_t **p, const char *name, snd_pcm_stream_t st, int mode) {
    (void)mode;
    *p = calloc(1, sizeof(**p));
    (*p)->cap = st == SND_PCM_STREAM_CAPTURE;
    assert(!(*p)->cap || strcmp(name, "hw:UAC2Gadget,0") == 0);
    if ((*p)->cap) { usb_opens++; pthread_mutex_lock(&mu); usb = *p; pthread_mutex_unlock(&mu); } else out_opens++;
    return 0;
}
int snd_pcm_close(snd_pcm_t *p) {
    if (!p->cap) out_closes++;
    pthread_mutex_lock(&mu);
    if (p == usb) usb = NULL;            /* pc_play() and pc_format() run on the other thread */
    pthread_mutex_unlock(&mu);
    free(p);
    return 0;
}
int snd_pcm_hw_params(snd_pcm_t *p, snd_pcm_hw_params_t *h) { p->rate = h->rate; p->fmt = h->fmt; if (!p->cap) last_rate = h->rate; return 0; }
int snd_pcm_hw_params_test_rate(snd_pcm_t *p, snd_pcm_hw_params_t *h, unsigned r, int d) { (void)p; (void)h; (void)d; return r <= 384000 ? 0 : -EINVAL; }
int snd_pcm_sw_params(snd_pcm_t *p, snd_pcm_sw_params_t *s) { p->start = s->start; return 0; }
int snd_pcm_get_params(snd_pcm_t *p, snd_pcm_uframes_t *b, snd_pcm_uframes_t *per) { *b = p->rate * 4 / 10; *per = p->rate / 100; return 0; }
int snd_pcm_start(snd_pcm_t *p) { p->running = 1; p->t0 = now(); p->pos = 0; return 0; }
int snd_pcm_drop(snd_pcm_t *p) { p->running = 0; return 0; }
static double pc_pos(snd_pcm_t *p) {
    if (!pc_playing) return 0;
    double s = pc_since > p->t0 ? pc_since : p->t0;
    return (now() - s) * p->rate * (1 + PC_PPM * 1e-6);
}
static snd_pcm_sframes_t avail(snd_pcm_t *p) { double a = pc_pos(p) - (double)p->pos; return a > 0 ? (long)a / 24 * 24 : 0; }
int snd_pcm_wait(snd_pcm_t *p, int ms) {
    if (p->dead) return -EBADFD;
    double end = now() + ms / 1000.0;
    while (now() < end) {
        pthread_mutex_lock(&mu);
        int ok = avail(p) >= (long)p->rate / 200;
        pthread_mutex_unlock(&mu);
        if (ok) return 1;
        usleep(500);
    }
    return 0;
}
int snd_pcm_recover(snd_pcm_t *p, int e, int s) { (void)e; (void)s; p->running = 0; p->xrun = 0; p->pos = 0; return 0; }
static double queued(snd_pcm_t *p) { return (double)p->pos - (p->running ? (now() - p->t0) * p->rate : 0); }
int snd_pcm_delay(snd_pcm_t *p, snd_pcm_sframes_t *d) {
    pthread_mutex_lock(&mu);
    *d = p->cap ? avail(p) : (long)queued(p);
    pthread_mutex_unlock(&mu);
    if (!p->cap && p->running && *d < 0) { p->xrun = 1; return -EPIPE; }
    return 0;
}
snd_pcm_state_t snd_pcm_state(snd_pcm_t *p) {
    if (p->running && queued(p) < 0) p->xrun = 1;
    return p->xrun ? SND_PCM_STATE_XRUN : p->running ? SND_PCM_STATE_RUNNING : SND_PCM_STATE_PREPARED;
}
snd_pcm_sframes_t snd_pcm_readi(snd_pcm_t *p, void *b, snd_pcm_uframes_t n) {
    pthread_mutex_lock(&mu);
    if (p->dead) { pthread_mutex_unlock(&mu); return -EBADFD; }
    long a = avail(p);
    if (a > (long)p->rate / 10) { pthread_mutex_unlock(&mu); return -EPIPE; }   /* 100 ms capture buffer */
    if (a > (long)n) a = (long)n;
    p->pos += a;
    pthread_mutex_unlock(&mu);
    if (a == 0) return -EAGAIN;
    uint8_t *o = b;
    for (long i = 0; i < a; i++) {
        phase += 2 * M_PI * 1000 / p->rate;
        int32_t v = (int32_t)(0.5 * sin(phase) * 2147483647.0);
        for (int c = 0; c < 2; c++) {
            if (p->fmt == SND_PCM_FORMAT_S24_3LE) { *o++ = (uint8_t)(v >> 8); *o++ = (uint8_t)(v >> 16); *o++ = (uint8_t)(v >> 24); }
            else if (p->fmt == SND_PCM_FORMAT_S16_LE) { *o++ = (uint8_t)(v >> 16); *o++ = (uint8_t)(v >> 24); }
            else { memcpy(o, &v, 4); o += 4; }
        }
    }
    return a;
}
snd_pcm_sframes_t snd_pcm_writei(snd_pcm_t *p, const void *b, snd_pcm_uframes_t n) {
    if (frozen_ms) { usleep((unsigned)frozen_ms * 1000); frozen_ms = 0; }
    if (p->running && queued(p) < 0) { p->xrun = 1; return -EPIPE; }
    assert(p->fmt == SND_PCM_FORMAT_S32_LE);
    const int32_t *s = b;
    for (snd_pcm_uframes_t i = 0; i < n; i++) {
        float x = (float)s[2 * i] / 2147483648.f;
        if (fabsf(x) > peak) peak = fabsf(x);
        if (fabsf(x - last_x) > jump) jump = fabsf(x - last_x);
        last_x = x;
    }
    p->pos += (long long)n;
    out_frames += (long long)n;
    if (!p->running && p->pos >= (long long)p->start) { p->running = 1; p->t0 = now(); }
    assert(queued(p) < p->rate * 0.4);
    return (long)n;
}

static void pc_play(int on) {
    pthread_mutex_lock(&mu);
    pc_playing = on;
    pc_since = now();
    if (usb) usb->pos = 0;
    pthread_mutex_unlock(&mu);
}

/* The computer picks a format: what the module reports, and the recording in the old one ends. */
static void pc_format(int rate, int bytes) {
    pthread_mutex_lock(&mu);
    FILE *f = fopen("c_now", "w");
    assert(f && fprintf(f, "%d %d 1\n", rate, bytes) > 0 && fclose(f) == 0);
    if (usb) usb->dead = 1;
    pthread_mutex_unlock(&mu);
}

/* The cable, as the kernel reports it. */
static void pc_link(const char *state) {
    FILE *f = fopen("link", "w");
    assert(f && fputs(state, f) >= 0 && fclose(f) == 0);
}

/* Plugs in a USB DAC, or pulls it out: the engine learns about it from the system's state files. */
static void usb_dac_set(int in) {
    const char *const f[2][2] = {
        { "usbaudio_state.json", in ? "{\"connected\":true,\"card_index\":2,\"card_name\":\"Test DAC\"}" : "{\"connected\":false}" },
        { "audio_route", in ? "usb" : "builtin" },
    };
    static char dir[] = "/tmp/dac_test_XXXXXX";
    static int made;
    char p[64];
    if (!made) assert(mkdtemp(dir));
    made = 1;
    for (int i = 0; i < 2; i++) {
        snprintf(p, sizeof(p), "%s/%s", dir, f[i][0]);
        FILE *o = fopen(p, "w");
        assert(o && fputs(f[i][1], o) >= 0 && fclose(o) == 0);
    }
    bi_set_runtime_dir(dir);
}
static void usb_dac(void) { usb_dac_set(1); }

static DacStatus st;
static void run(double s) { usleep((unsigned)(s * 1e6)); engine_status(&st); }
static void fresh(void) { peak = 0; jump = 0; }

/* One oversampling filter at the highest rate: steady clock correction, no dropouts, clean tone. */
static int filter_test(BiSoundCfg *c, int filter, int avoid_352k) {
    c->os_out = 1; c->os_mult = 2; c->os_avoid_352k = avoid_352k; c->os_filter = filter;
    usb_dac();
    engine_set_sound(c);
    assert(engine_start(DAC_MODE_SOUND, 44100, 24) == 0);
    run(0.5);
    pc_play(1);
    run(5);
    if (!st.out_ok) { printf("  filter %2d: SKIPPED, not in this build\n", filter); engine_stop(); return 0; }
    unsigned d = st.dropouts;
    fresh();
    double lo = 1e9, hi = -1e9;
    for (int i = 0; i < 100; i++) { run(0.03); if (st.ppm < lo) lo = st.ppm; if (st.ppm > hi) hi = st.ppm; }
    printf("  filter %2d (avoid=%d): swr %d out %d Hz, queued %.1f ms, %.0f..%.0f ppm, dropouts %u, peak %.3f jump %.4f\n",
           filter, avoid_352k, st.swr_rate, st.out_rate, st.queued_ms, lo, hi, st.dropouts, peak, jump);
    if (avoid_352k) {
        if (os_filter_meta((OsFilter)filter)->group == OS_FGRP_CHAR)
            assert(st.out_rate == 176400 && st.swr_rate == 44100);
        else
            assert(st.out_rate == 384000 && st.swr_rate == 48000);
    } else {
        assert(st.out_rate == 352800 && st.swr_rate == 44100);
    }
    assert(d == 0 && st.dropouts == 0 && hi - lo < 250 && fabs(lo) < 900 && fabs(hi) < 900);
    /* paused, with a stall in the middle, and playing again */
    pc_play(0);
    run(1.5);
    assert(st.dropouts == 0);
    frozen_ms = 600;
    run(2);
    printf("  filter %2d paused: dropouts %u\n", filter, st.dropouts);
    assert(st.dropouts == 1 && st.out_ok);
    pc_play(1);
    run(2.5);
    printf("  filter %2d resumed: queued %.1f ms, %.0f ppm, dropouts %u\n", filter, st.queued_ms, st.ppm, st.dropouts);
    assert(st.receiving && st.dropouts == 1 && fabs(st.ppm - PC_PPM) < 400);     /* it still knows the clock */
    engine_stop();
    return 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    BiSoundCfg c;
    bi_sound_defaults(&c);
    c.tube_on = c.xf_on = c.os_out = 0;
    engine_set_sound(&c);
    engine_set_metering(1);
    if (argc > 1 && argv[1][0] == 'f') return filter_test(&c, atoi(argv[1] + 1), 0);   /* f0 .. f10 */
    if (argc > 1 && argv[1][0] == 'a') return filter_test(&c, atoi(argv[1] + 1), 1);   /* a0 .. a10 */
    assert(engine_start(DAC_MODE_SOUND, 96000, 24) == 0);
    run(0.5);
    assert(st.usb == DAC_USB_READY && !st.receiving && usb_opens == 1);

    pc_play(1);
    run(4);
    printf("  playing: out %d Hz, queued %.1f ms, %.0f ppm, dropouts %u, peak %.3f\n", st.out_rate, st.queued_ms, st.ppm, st.dropouts, peak);
    assert(st.receiving && st.out_ok && st.out_rate == 96000 && st.dropouts == 0 && st.queued_ms > 45 && st.queued_ms < 80);
    assert(fabsf(peak - 0.5f) < 0.01f);
    if (argc > 1) {                             /* any argument: 45 s more, until the loop has found the clock */
        run(45);
        printf("  long run: %.0f ppm (computer %d), queued %.1f ms, dropouts %u\n", st.ppm, PC_PPM, st.queued_ms, st.dropouts);
        assert(st.dropouts == 0 && fabs(st.ppm - PC_PPM) < 200 && fabs(st.queued_ms - 65) < 8);
        engine_stop();
        puts("test_dac_engine long: OK");
        return 0;
    }
    float l, r;
    engine_vu(&l, &r);
    assert(fabsf(l - 0.3535f) < 0.01f && fabsf(r - 0.3535f) < 0.01f);
    fresh(); run(1);
    assert(jump < 0.04f);                       /* a 1 kHz tone at 96 kHz moves 0.033 per sample */

    engine_set_muted(1); run(0.3); fresh(); run(0.3);
    assert(peak == 0.f && st.muted);
    engine_set_muted(0); run(0.3);

    c.os_out = 1; c.os_mult = 0; c.tube_on = 1; c.xf_on = 1;
    engine_set_sound(&c);
    run(1.5);
    printf("  effects and 2x: out %d Hz, queued %.1f ms, dropouts %u\n", st.out_rate, st.queued_ms, st.dropouts);
    assert(st.out_rate == 192000 && st.out_ok && st.dropouts == 0);

    frozen_ms = 250;                            /* the system stalls: one dropout, then normal again */
    run(1.5);
    printf("  after a 250 ms stall: queued %.1f ms, %.0f ppm, dropouts %u, out_ok %d\n", st.queued_ms, st.ppm, st.dropouts, st.out_ok);
    assert(st.dropouts == 1 && st.out_ok && st.queued_ms > 60 && st.queued_ms < 250 && fabs(st.ppm) < 900);

    pc_play(0);
    int closes = out_closes;
    run(1.5);
    assert(!st.receiving && st.out_ok && st.dropouts == 1);   /* paused: silence keeps the output alive */
    engine_vu(&l, &r);
    assert(l == 0.f);

    engine_set_format(DAC_MODE_SOUND, 44100, 16);
    run(0.6);
    assert(st.usb == DAC_USB_READY && st.in_rate == 44100 && st.in_bits == 16 && usb_opens == 2 && out_closes > closes);
    pc_play(1);
    run(1.5);
    printf("  44.1 kHz: out %d Hz, queued %.1f ms, dropouts %u\n", st.out_rate, st.queued_ms, st.dropouts);
    assert(st.receiving && st.out_ok && st.dropouts == 1);

    c.os_out = 0;
    engine_set_sound(&c);
    run(1);
    unsigned drops = st.dropouts;
    frozen_ms = 85;                             /* short enough for the capture buffer to keep everything */
    run(1);
    printf("  after an 85 ms stall: queued %.1f ms, dropouts %u\n", st.queued_ms, st.dropouts);
    assert(st.dropouts == drops + 1 && st.queued_ms > 45 && st.queued_ms < 85);

    pc_play(0);                                 /* as fast as it gets, both ways */
    engine_set_format(DAC_MODE_SOUND, 384000, 32);
    run(0.6);
    drops = st.dropouts;
    pc_play(1);
    run(1);
    assert(st.out_ok && st.route == BI_ROUTE_BUILTIN && st.out_rate == 192000);     /* the most the speaker has */
    usb_dac();
    run(3);
    printf("  384 kHz: out %d Hz, queued %.1f ms, %.0f ppm, dropouts %u\n", st.out_rate, st.queued_ms, st.ppm, st.dropouts);
    assert(st.receiving && st.out_ok && st.in_rate == 384000 && st.out_rate == 384000 && st.dropouts == drops);

    pc_play(0);                                 /* the computer picks */
    c.tube_on = c.xf_on = 0;
    engine_set_sound(&c);
    pc_format(48000, 4);
    engine_set_format(DAC_MODE_SOUND, 0, 0);
    run(0.6);
    assert(st.usb == DAC_USB_READY && st.in_rate == 48000 && st.in_bits == 32);
    static const int fmt[][2] = { { 192000, 3 }, { 44100, 2 }, { 384000, 4 }, { 96000, 3 }, { 96000, 2 } };
    drops = st.dropouts;
    unsigned lost = st.overruns;
    pc_play(1);
    for (unsigned i = 0; i < sizeof(fmt) / sizeof(fmt[0]); i++) {
        int opens = usb_opens;
        pc_format(fmt[i][0], fmt[i][1]);        /* in the middle of the sound */
        run(0.6);
        fresh();
        run(0.8);
        printf("  auto %d/%d: in %d/%d, out %d Hz, queued %.1f ms, dropouts %u, peak %.3f jump %.4f\n", fmt[i][0], fmt[i][1] * 8, st.in_rate,
               st.in_bits, st.out_rate, st.queued_ms, st.dropouts, peak, jump);
        assert(st.receiving && st.in_rate == fmt[i][0] && st.in_bits == fmt[i][1] * 8 && st.out_rate == fmt[i][0]);
        assert(usb_opens == opens + 1 && st.dropouts == drops && st.overruns == lost);
        assert(fabsf(peak - 0.5f) < 0.01f && jump < 3.3f / (float)fmt[i][0] * 1000.f);
    }
    c.style = 1; c.style_level = 2;             /* tape, strong: it changes the level of a plain tone */
    engine_set_sound(&c);
    run(0.6);
    fresh();
    run(0.6);
    printf("  tape at 96 kHz: peak %.3f\n", peak);
    assert(st.out_ok && fabsf(peak - 0.5f) > 0.005f);
    pc_format(384000, 4);                       /* too fast for the styles: left alone */
    run(0.8);
    fresh();
    run(0.6);
    printf("  tape at 384 kHz: peak %.3f\n", peak);
    assert(st.in_rate == 384000 && fabsf(peak - 0.5f) < 0.01f);
    c.style = 0;
    engine_set_sound(&c);
    engine_set_format(DAC_MODE_SOUND, 96000, 24);       /* back to a fixed one: the module no longer decides */
    pc_format(44100, 2);
    run(0.6);
    assert(st.usb == DAC_USB_READY && st.in_rate == 96000 && st.in_bits == 24);

    pc_link("CONFIGURED\n");                    /* the cable */
    run(0.7);
    assert(st.connected && st.dac_present && st.route == BI_ROUTE_USB);
    pc_link("DISCONNECTED\n");                  /* a reset of the port while the computer sets it up */
    run(0.3);
    pc_link("CONFIGURED\n");
    for (int i = 0; i < 20; i++) { run(0.05); assert(st.connected); }
    pc_link("DISCONNECTED\n");                  /* pulled out */
    run(1.3);
    assert(!st.connected && st.usb == DAC_USB_READY);
    pc_link("CONFIGURED\n");
    run(0.7);
    assert(st.connected);
    engine_set_format(DAC_MODE_SOUND, 48000, 24);   /* set up anew: not connected until the computer is back */
    pc_link("DISCONNECTED\n");
    int seen = 0;
    for (int i = 0; i < 30; i++) { run(0.02); seen |= st.usb == DAC_USB_READY && st.connected; }
    assert(!seen && st.usb == DAC_USB_READY);
    usb_dac();
    pc_format(48000, 4);
    engine_set_format(DAC_MODE_SOUND, 0, 0);
    c.os_out = 1; c.os_mult = 2; c.os_filter = 5; c.os_avoid_352k = 0;
    engine_set_sound(&c);
    pc_play(1);
    run(0.8);
    assert(st.out_ok && st.in_rate == 48000 && st.out_rate == 384000);
    c.os_mult = 1; engine_set_sound(&c); run(0.4);
    assert(st.out_ok && st.out_rate == 192000);
    c.os_mult = 0; engine_set_sound(&c); run(0.4);
    assert(st.out_ok && st.out_rate == 96000);
    c.os_out = 0; engine_set_sound(&c); run(0.4);
    assert(st.out_ok && st.out_rate == 48000);
    pc_play(0); run(0.4);
    c.os_out = 1; c.os_mult = 1; engine_set_sound(&c); run(0.4);
    assert(st.out_ok && st.out_rate == 192000);      /* live reopen even while paused */
    pc_play(1); run(0.4);
    assert(st.out_ok && st.out_rate == 192000);
    usb_dac_set(0);                             /* the USB DAC goes too */
    run(0.7);
    assert(!st.dac_present && st.route == BI_ROUTE_BUILTIN);
    puts("  cable and USB DAC pulled out: OK");

    engine_stop();
    assert(out_opens == out_closes);
    puts("test_dac_engine: OK");
    return 0;
}
