#define _GNU_SOURCE
#include "engine.h"
#include "asrc.h"
#include "btsink.h"
#include "crossfeed.h"
#include "os_engine.h"
#include "tube_h2.h"
#include "style_fx.h"
#include "ir_fx.h"

#include <alsa/asoundlib.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define TARGET_MS     60       /* audio kept queued: rides out scheduling hiccups */
#define PERIOD_MS     5
#define IDLE_MS       300      /* no data for this long = the computer stopped */
#define OUT_LINGER_MS 5000     /* the output stays open on silence, so a short pause does not click */
#define MAX_BLOCK     2048     /* input frames per turn: 5 ms at 384 kHz = 1920 */
#ifndef DAC_NOW_FILE             /* "rate bytes streaming", as the computer has set them */
#define DAC_NOW_FILE  "/sys/kernel/config/usb_gadget/g1/functions/uac2.0/c_now"
#endif

static struct {
    pthread_mutex_t mu;
    pthread_t       thr;
    int             running, quit;
    /* requests */
    int             mode, rate, bits, fmt_rev;
    BiSoundCfg      snd;
    int             snd_rev, reload;
    int             muted, metering;
    /* published */
    DacStatus       st;
    float           vu[2];
} g = { .mu = PTHREAD_MUTEX_INITIALIZER };

/* Everything below is used by the audio thread only. */
static snd_pcm_t *s_cap, *s_out;
static int        s_mode, s_in_rate, s_in_bits;
#ifndef DAC_LINK_FILE            /* DISCONNECTED, CONNECTED or CONFIGURED */
#define DAC_LINK_FILE "/sys/class/android_usb/android0/state"
#endif
static int        s_auto;                   /* the computer picks the rate, the depth or both */
static BiAudioRoute s_route;
static int        s_card;
static int        s_out_rate, s_out_bits;   /* 16 or 32 bit samples on the ALSA side */
static OsPlan     s_plan;
static OsContext *s_os;
static Asrc       s_asrc;
static Drift      s_drift;
static TubeState  s_tube;
static StyleFx    s_style;
static Crossfeed  s_xf;
static BiSoundCfg s_snd;
static IrFx      *s_ir;                     /* NULL = convolver off: nothing in the path */
static char       s_ir_path[640];           /* what s_ir was opened from */
static int        s_ir_change;              /* replace s_ir behind a fade */
static int        s_ir_fade_in;
static long long  s_os_in, s_os_out;        /* frames that went into and came out of the oversampler */
static double     s_target;                 /* queue, ms, when the output (re)started: silence keeps it there; 0 = not yet */
static double     s_level;                  /* queue, ms, when the sound (re)started: the clock matching holds it; 0 = not yet */
static float      s_gain;
static int        s_stale;                  /* a dropout just happened: what piled up meanwhile is late */
static float     *s_f_asrc, *s_f_os;
static int32_t   *s_i_out;
static int        s_cap_asrc, s_cap_os;
static int        s_target_ms = TARGET_MS;  /* larger for Bluetooth, whose packets arrive in bursts */
static int        s_bt_on;                  /* the radio is in the receiver role */

static long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static int gadget(const char *args) {
    char cmd[128];
    snprintf(cmd, sizeof(cmd), "sh ./dac.sh %s", args);
    int rc = system(cmd);
    return WIFEXITED(rc) ? WEXITSTATUS(rc) : 99;
}

/* Not /sys/class/udc/.../state: this controller's driver never takes that back from "configured".
 * A computer that sleeps but still powers the port stays CONFIGURED here. */
static int host_connected(void) {
    char s[32] = "";
    FILE *f = fopen(DAC_LINK_FILE, "r");
    if (f) {
        if (!fgets(s, sizeof(s), f)) s[0] = 0;
        fclose(f);
    }
    return strncmp(s, "CONFIGURED", 10) == 0;
}

/* ---------------- ALSA ---------------- */

static int pcm_setup(snd_pcm_t *p, snd_pcm_format_t fmt, int rate, unsigned period_us, unsigned buffer_us) {
    snd_pcm_hw_params_t *hw;
    snd_pcm_hw_params_alloca(&hw);
    int e;
    if ((e = snd_pcm_hw_params_any(p, hw)) < 0) return e;
    if ((e = snd_pcm_hw_params_set_access(p, hw, SND_PCM_ACCESS_RW_INTERLEAVED)) < 0) return e;
    if ((e = snd_pcm_hw_params_set_format(p, hw, fmt)) < 0) return e;
    if ((e = snd_pcm_hw_params_set_channels(p, hw, 2)) < 0) return e;
    if ((e = snd_pcm_hw_params_set_rate(p, hw, (unsigned)rate, 0)) < 0) return e;
    snd_pcm_hw_params_set_buffer_time_near(p, hw, &buffer_us, NULL);
    snd_pcm_hw_params_set_period_time_near(p, hw, &period_us, NULL);
    return snd_pcm_hw_params(p, hw);
}

static void capture_close(void) {
    if (s_cap) snd_pcm_close(s_cap);
    s_cap = NULL;
}

static int capture_open(void) {
    snd_pcm_format_t f = s_in_bits == 16 ? SND_PCM_FORMAT_S16_LE : s_in_bits == 24 ? SND_PCM_FORMAT_S24_3LE
                                                                                  : SND_PCM_FORMAT_S32_LE;
    char dev[80] = "hw:UAC2Gadget,0";
    unsigned buffer_us = 100000;
    if (s_mode == DAC_MODE_BT) {
        BtSinkInfo bt;
        btsink_info(&bt);
        if (!bt.rate) return -1;
        snprintf(dev, sizeof(dev), "bluealsa_direct:DEV=%s,PROFILE=a2dp", bt.mac);
        buffer_us = 200000;
    }
    if (snd_pcm_open(&s_cap, dev, SND_PCM_STREAM_CAPTURE, SND_PCM_NONBLOCK) < 0) { s_cap = NULL; return -1; }
    /* The kernel wants the buffer in one piece; when memory is too fragmented, a short one has to do. */
    if ((pcm_setup(s_cap, f, s_in_rate, PERIOD_MS * 1000, buffer_us) < 0 &&
         pcm_setup(s_cap, f, s_in_rate, PERIOD_MS * 1000, 20000) < 0) || snd_pcm_start(s_cap) < 0) {
        capture_close();
        return -1;
    }
    return 0;
}

static int host_format(void) {
    int rate, bytes, n;
    FILE *f = fopen(DAC_NOW_FILE, "r");
    if (!f) return -1;
    n = fscanf(f, "%d %d", &rate, &bytes);
    fclose(f);
    if (n != 2) return -1;
    s_in_rate = rate;
    s_in_bits = bytes * 8;
    return 0;
}

static void output_close(void) {
    if (s_out) {
        snd_pcm_drop(s_out);
        snd_pcm_close(s_out);
    }
    s_out = NULL;
    if (s_os) os_destroy(s_os);
    s_os = NULL;
    asrc_free(&s_asrc);
}

static snd_pcm_t *try_open(const char *dev, snd_pcm_format_t fmt, int rate) {
    snd_pcm_t *p = NULL;
    unsigned buf_us = s_mode == DAC_MODE_BT ? 500000u : 400000u;
    if (snd_pcm_open(&p, dev, SND_PCM_STREAM_PLAYBACK, 0) < 0) return NULL;
    if (pcm_setup(p, fmt, rate, 10000, buf_us) == 0) return p;
    snd_pcm_close(p);
    return NULL;
}

static int usb_rates(const char *dev, int *out) {
    static const int all[] = { 44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000 };
    snd_pcm_t *p;
    int n = 0;
    if (snd_pcm_open(&p, dev, SND_PCM_STREAM_PLAYBACK, 0) < 0) return 0;
    snd_pcm_hw_params_t *hw;
    snd_pcm_hw_params_alloca(&hw);
    if (snd_pcm_hw_params_any(p, hw) >= 0)
        for (unsigned i = 0; i < sizeof(all) / sizeof(all[0]); i++)
            if (snd_pcm_hw_params_test_rate(p, hw, (unsigned)all[i], 0) == 0) out[n++] = all[i];
    snd_pcm_close(p);
    return n;
}

/* Long filters take sound in steadily but hand it over in blocks of up to 0.1 s. What they are
 * holding counts as queued; otherwise the clock matching would chase that sawtooth. */
static double held_ms(void) { return s_os ? s_os_in * 1000.0 / s_plan.swr_rate - s_os_out * 1000.0 / s_out_rate : 0; }

static double out_ms(void) {
    snd_pcm_sframes_t d;
    return snd_pcm_delay(s_out, &d) < 0 ? 0 : d * 1000.0 / s_out_rate;
}

/* Playback starts by itself with the first sound behind the silence from prefill(). */
static void set_start_level(void) {
    snd_pcm_sw_params_t *sw;
    snd_pcm_sw_params_alloca(&sw);
    if (snd_pcm_sw_params_current(s_out, sw) < 0) return;
    snd_pcm_sw_params_set_start_threshold(s_out, sw, (snd_pcm_uframes_t)(s_out_rate / 1000 * s_target_ms + 1));
    snd_pcm_sw_params(s_out, sw);
}

static void prefill(int ms) {
    static const char zero[4096];
    int size = s_out_bits == 32 ? 8 : 4;
    for (int left = s_out_rate / 1000 * ms; left > 0;) {
        int n = left < (int)sizeof(zero) / size ? left : (int)sizeof(zero) / size;
        if (snd_pcm_writei(s_out, zero, (snd_pcm_uframes_t)n) < 0) return;
        left -= n;
    }
}

static int output_open(void) {
    static const int builtin_rates[] = { 44100, 48000, 96000, 192000 };
    char hw[32], plug[32];
    int rates[8], n = 0;
    output_close();
    if (s_card < 0) return -1;
    snprintf(hw, sizeof(hw), "hw:%d,0", s_card);
    snprintf(plug, sizeof(plug), "plughw:%d,0", s_card);
    if (s_route == BI_ROUTE_USB) n = usb_rates(hw, rates);
    else { memcpy(rates, builtin_rates, sizeof(builtin_rates)); n = os_filter_builtin_rates(rates, 4); }
    if (n == 0) return -1;

    /* DSD output needs its own transport; here those settings mean PCM oversampling. */
    OsOutMode mode = s_snd.os_out == OS_OUT_OFF ? OS_OUT_OFF : OS_OUT_PCM;
    os_plan_target_v3(s_in_rate, mode, (OsFilter)s_snd.os_filter, (OsMult)s_snd.os_mult, OS_DSD_MODE_NATIVE,
                      s_snd.os_avoid_352k, rates, n, 0, 0, 0, 1, 48000, &s_plan);
    if (s_plan.factor <= 1 && s_plan.target_rate < s_in_rate) {     /* no such rate here: the next one up, or the highest */
        int r = rates[n - 1];
        for (int i = n - 1; i >= 0 && rates[i] >= s_in_rate; i--) r = rates[i];
        s_plan.target_rate = s_plan.swr_rate = r;
    }
    s_out_rate = s_plan.target_rate;
    s_out_bits = 32;
    if (s_route == BI_ROUTE_USB) s_out = try_open(hw, SND_PCM_FORMAT_S32_LE, s_out_rate);
    if (!s_out) s_out = try_open(plug, SND_PCM_FORMAT_S32_LE, s_out_rate);
    if (!s_out) {
        s_out_bits = 16;
        s_out = try_open(hw, SND_PCM_FORMAT_S16_LE, s_out_rate);
    }
    if (!s_out) return -1;

    if (s_plan.factor > 1) {
        s_os = os_create_v2(s_plan.eff_out, s_plan.eff_filter, s_plan.swr_rate, s_plan.factor, s_snd.os_headroom, 0);
        if (!s_os) goto fail;
    }
    if (asrc_init(&s_asrc, s_in_rate, s_plan.swr_rate) != 0) goto fail;
    s_cap_asrc = asrc_max_out(&s_asrc, MAX_BLOCK);
    s_cap_os = s_os ? os_max_output_frames(s_os, s_cap_asrc) : s_cap_asrc;
    free(s_f_asrc); free(s_f_os); free(s_i_out);
    s_f_asrc = malloc(sizeof(float) * 2 * (size_t)s_cap_asrc);
    s_f_os = malloc(sizeof(float) * 2 * (size_t)s_cap_os);
    s_i_out = malloc(sizeof(int32_t) * 2 * (size_t)s_cap_os);
    if (!s_f_asrc || !s_f_os || !s_i_out) goto fail;
    s_os_in = s_os_out = 0;
    s_target = s_level = 0;
    s_gain = 0.f;
    drift_restart(&s_drift);
    set_start_level();
    /* What came in meanwhile takes the place of as much silence: nothing is lost and nothing is late.
     * If it is more than that (building a filter takes a while), it is dropped. Bluetooth counts differently. */
    snd_pcm_sframes_t waiting;
    int ms = s_target_ms;
    s_stale = 1;
    if (s_mode != DAC_MODE_BT && snd_pcm_delay(s_cap, &waiting) == 0 && waiting <= (long)s_in_rate / 1000 * s_target_ms) {
        ms -= (int)(waiting * 1000 / s_in_rate);
        s_stale = 0;
    }
    prefill(ms);
    return 0;
fail:
    output_close();
    return -1;
}

/* ---------------- processing ---------------- */

/* Opens, changes or closes the convolver to match the settings and the input rate. */
static void ir_apply(void) {
    char path[640] = "";
    if (bi_sound_ir_path(&s_snd, path, sizeof(path)) != 0 || s_in_rate > IRFX_MAX_RATE) path[0] = 0;
    if (s_ir && irfx_rate(s_ir) == s_in_rate && strcmp(path, s_ir_path) == 0) {
        irfx_set_mix(s_ir, s_snd.ir_mix / 100.f);
        return;
    }
    irfx_close(s_ir);
    s_ir = NULL;
    snprintf(s_ir_path, sizeof(s_ir_path), "%s", path);
    if (!path[0]) return;
    char err[64];
    s_ir = irfx_open(path, s_in_rate, s_snd.ir_mix / 100.f, err, sizeof(err));
    if (!s_ir) fprintf(stderr, "[dac] IR %s: %s\n", path, err);
}

/* Whether ir_apply() would open or close something rather than just set the mix. */
static int ir_differs(void) {
    char path[640] = "";
    if (bi_sound_ir_path(&s_snd, path, sizeof(path)) != 0 || s_in_rate > IRFX_MAX_RATE) path[0] = 0;
    return strcmp(path, s_ir_path) != 0;
}

static void ramp(float *f, int frames, int up) {
    for (int i = 0; i < frames; i++) {
        float g = (up ? i : frames - 1 - i) / (float)frames;
        f[2 * i] *= g;
        f[2 * i + 1] *= g;
    }
}

static void sound_apply(int init) {
    TubeParams p;
    if (s_snd.tube_preset == BI_SOUND_TUBE_CUSTOM) {
        p.voice_db = s_snd.tube_v[0] / 100.0;
        p.even_pct = s_snd.tube_v[1] / 100.0;
        p.knee_db = s_snd.tube_v[2] / 10.0;
        p.soft_pct = s_snd.tube_v[3];
        p.output_db = s_snd.tube_v[4] / 10.0;
    } else {
        tube_preset(s_snd.tube_preset, &p);
    }
    /* like the convolver, the colouring leaves faster streams alone */
    StyleParams sp = { s_in_rate > IRFX_MAX_RATE ? STYLE_OFF : s_snd.style,
                       s_snd.style_level, s_snd.style_opt1, s_snd.style_opt2 };
    if (init) {
        style_init(&s_style, s_in_rate, &sp);
        tube_init(&s_tube, s_in_rate, &p, s_snd.tube_on, s_snd.tube_match);
        xf_init(&s_xf, s_in_rate, s_snd.xf_fcut, s_snd.xf_feed, s_snd.xf_on);
        ir_apply();
        if (s_ir) irfx_reset(s_ir);
        s_ir_change = s_ir_fade_in = 0;
    } else {
        style_set(&s_style, &sp);
        tube_set_target(&s_tube, &p, s_snd.tube_on, s_snd.tube_match);
        xf_set(&s_xf, s_snd.xf_fcut, s_snd.xf_feed, s_snd.xf_on);
        /* opening or closing waits for process() to fade the old path out */
        if (ir_differs()) s_ir_change = 1;
        else if (s_ir) irfx_set_mix(s_ir, s_snd.ir_mix / 100.f);
    }
}

static void to_float(const uint8_t *p, float *f, int samples) {
    if (s_in_bits == 16) {
        for (int i = 0; i < samples; i++) { int16_t v; memcpy(&v, p + 2 * i, 2); f[i] = v / 32768.f; }
    } else if (s_in_bits == 24) {
        for (int i = 0; i < samples; i++, p += 3)
            f[i] = (float)(int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) / 2147483648.f;
    } else {
        for (int i = 0; i < samples; i++) { int32_t v; memcpy(&v, p + 4 * i, 4); f[i] = (float)v / 2147483648.f; }
    }
}

static void meter(const float *f, int frames) {
    static double sum[2];
    static int n;
    for (int i = 0; i < frames; i++) { sum[0] += f[2 * i] * f[2 * i]; sum[1] += f[2 * i + 1] * f[2 * i + 1]; }
    n += frames;
    if (n < s_in_rate / 40) return;
    float l = (float)sqrt(sum[0] / n), r = (float)sqrt(sum[1] / n);
    sum[0] = sum[1] = 0;
    n = 0;
    pthread_mutex_lock(&g.mu);
    g.vu[0] = l;
    g.vu[1] = r;
    pthread_mutex_unlock(&g.mu);
}

/* 0 = ok, -1 = the output is gone. */
static int out_write(const float *f, int frames, int muted) {
    float goal = muted ? 0.f : 1.f, step = 1.f / (0.015f * (float)s_out_rate);
    int16_t *s16 = (int16_t *)s_i_out;
    for (int i = 0; i < frames; i++) {
        if (s_gain < goal) s_gain = s_gain + step > goal ? goal : s_gain + step;
        else if (s_gain > goal) s_gain = s_gain - step < goal ? goal : s_gain - step;
        for (int c = 0; c < 2; c++) {
            float x = f[2 * i + c] * s_gain;
            if (s_out_bits == 32) {
                s_i_out[2 * i + c] = x >= 1.f ? 2147483647 : x <= -1.f ? (int32_t)-2147483647 - 1 : (int32_t)(x * 2147483648.f);
            } else {
                long v = lrintf(x * 32767.f);
                s16[2 * i + c] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
            }
        }
    }
    const char *p = (const char *)s_i_out;
    int size = s_out_bits == 32 ? 8 : 4, tries = 0;
    while (frames > 0) {
        snd_pcm_sframes_t w = snd_pcm_writei(s_out, p, (snd_pcm_uframes_t)frames);
        if (w > 0) { p += w * size; frames -= (int)w; tries = 0; continue; }
        if (++tries > 3) return -1;
        if (w == -EPIPE) {
            pthread_mutex_lock(&g.mu);
            g.st.dropouts++;
            pthread_mutex_unlock(&g.mu);
            drift_restart(&s_drift);
            s_level = 0;            /* keep s_target: s_os is not reset, so its steady queue depth stays valid */
            s_stale = 1;
        }
        if (w < 0 && snd_pcm_recover(s_out, (int)w, 1) < 0) return -1;
        if (w == -EPIPE) prefill(s_target_ms);
    }
    return 0;
}

static int process(float *f, int frames, int muted, int metering, int live) {
    tube_run(&s_tube, f, frames);
    tube_flush_denormals(&s_tube);
    style_run(&s_style, f, frames);
    xf_run(&s_xf, f, frames);
    if (s_ir_fade_in) { ramp(f, frames, 1); s_ir_fade_in = 0; }
    if (s_ir) irfx_process(s_ir, f, frames);
    int swap_ir = s_ir_change;
    if (swap_ir) ramp(f, frames, 0);
    if (metering) meter(f, frames);

    double ppm = s_drift.integ;
    snd_pcm_sframes_t delay = 0, waiting = 0;
    if (live && !s_stale && snd_pcm_state(s_out) == SND_PCM_STATE_RUNNING && snd_pcm_delay(s_out, &delay) == 0) {
        if (snd_pcm_delay(s_cap, &waiting) < 0) waiting = 0;
        double q = delay * 1000.0 / s_out_rate + (waiting + frames) * 1000.0 / s_in_rate + held_ms();
        /* It started on TARGET_MS of silence plus one full block, so this level never runs dry. */
        if (s_target == 0) s_target = q - frames * 1000.0 / s_in_rate;
        if (s_level == 0) { s_level = q; drift_restart(&s_drift); }
        ppm = drift_step(&s_drift, q - s_level, (double)frames / s_in_rate);
        pthread_mutex_lock(&g.mu);
        g.st.queued_ms = q;
        g.st.ppm = ppm;
        pthread_mutex_unlock(&g.mu);
    }
    int n = asrc_run(&s_asrc, ppm, f, frames, s_f_asrc, s_cap_asrc);
    const float *out = s_f_asrc;
    if (s_os) {
        s_os_in += n;
        n = os_process(s_os, s_f_asrc, n, s_f_os, s_cap_os);
        s_os_out += n;
        out = s_f_os;
    }
    int rc = n > 0 ? out_write(out, n, muted) : 0;
    if (swap_ir) {                  /* the faded block is queued: now there is time to load */
        s_ir_change = 0;
        s_ir_fade_in = 1;
        ir_apply();
    }
    return rc;
}

/* Where the sound should go; returns 1 when it moved. */
static int route_poll(void) {
    BiAudioRouteState r;
    BiUsbAudioState u;
    memset(&r, 0, sizeof(r));
    memset(&u, 0, sizeof(u));
    (void)bi_audio_route_read(&r, NULL);
    int have = bi_usbaudio_state_read(&u, NULL) == 0;
    BiAudioRoute route = r.effective == BI_ROUTE_USB && have && u.connected ? BI_ROUTE_USB : BI_ROUTE_BUILTIN;
    int card = route == BI_ROUTE_USB ? u.card_index : snd_card_get_index("audiocodec");
    int moved = route != s_route || card != s_card;
    s_route = route;
    s_card = card;
    pthread_mutex_lock(&g.mu);
    g.st.route = route;
    g.st.headphones = u.hp_plugged;
    g.st.dac_present = have && u.connected;
    snprintf(g.st.out_name, sizeof(g.st.out_name), "%.60s", route == BI_ROUTE_USB ? u.card_name : "");
    pthread_mutex_unlock(&g.mu);
    return moved;
}

static void publish(int receiving) {
    pthread_mutex_lock(&g.mu);
    g.st.receiving = receiving;
    g.st.out_ok = s_out != NULL;
    g.st.out_rate = s_out ? s_out_rate : 0;
    g.st.swr_rate = s_out ? s_plan.swr_rate : 0;
    g.st.out_bits = s_out_bits;
    if (!receiving) g.vu[0] = g.vu[1] = 0.f;
    pthread_mutex_unlock(&g.mu);
}

static void usb_state(DacUsb u, int err) {
    pthread_mutex_lock(&g.mu);
    g.st.usb = u;
    g.st.usb_error = err;
    g.st.in_rate = s_in_rate;
    g.st.in_bits = s_in_bits;
    pthread_mutex_unlock(&g.mu);
}

/* The computer changed the format, which ended the recording: go on in the new one. */
static int capture_follow(void) {
    if (host_format() != 0 || capture_open() != 0) return -1;
    sound_apply(1);
    usb_state(DAC_USB_READY, 0);
    return 0;
}

static void *audio_thread(void *arg) {
    (void)arg;
    static uint8_t raw[MAX_BLOCK * 8];
    static float f[MAX_BLOCK * 2];
    int fmt_rev = -1, snd_rev = -1, receiving = 0, linked = 0, gone = 0;
    long long last_data = 0, next_poll = 0, next_open = 0;
    struct sched_param sp = { .sched_priority = 12 };
    s_route = BI_ROUTE_BUILTIN;
    s_card = -1;
    if (asrc_init(&s_asrc, 1, 1) == 0) asrc_free(&s_asrc);      /* has its table ready before the first sound */

    for (;;) {
        pthread_mutex_lock(&g.mu);
        int quit = g.quit, new_fmt = g.fmt_rev != fmt_rev, new_snd = g.snd_rev != snd_rev, reload = g.reload;
        int muted = g.muted, metering = g.metering;
        BiSoundCfg old = s_snd;
        fmt_rev = g.fmt_rev;
        snd_rev = g.snd_rev;
        g.reload = 0;
        s_snd = g.snd;
        if (new_fmt) { s_mode = g.mode; s_in_rate = g.rate; s_in_bits = g.bits; }
        pthread_mutex_unlock(&g.mu);
        if (quit) break;

        if (new_fmt) {
            capture_close();
            output_close();
            receiving = 0;
            publish(0);
            usb_state(DAC_USB_STARTING, 0);
            pthread_setschedparam(pthread_self(), SCHED_OTHER, &(struct sched_param){ 0 });   /* the script inherits it */
            int rc;
            s_auto = 0;
            if (s_mode == DAC_MODE_BT) {
                BtSinkCfg bc;
                btsink_config(&bc);
                s_target_ms = bc.buffer_ms;
                if (access("./dac.sh", R_OK) == 0) (void)gadget("off"); /* the USB port is not used */
                rc = btsink_start();
                s_bt_on = 1;                /* even a failed start may need undoing */
                s_in_rate = 44100;          /* until the phone says otherwise */
                s_in_bits = 32;
            } else {
                if (s_bt_on) { btsink_stop(); s_bt_on = 0; }
                s_target_ms = TARGET_MS;
                char a[48], r[16] = "auto", b[16] = "auto";
                if (s_in_rate) snprintf(r, sizeof(r), "%d", s_in_rate);
                if (s_in_bits) snprintf(b, sizeof(b), "%d", s_in_bits / 8);
                s_auto = s_mode != DAC_MODE_KEYS && (!s_in_rate || !s_in_bits);
                if (!s_in_rate) s_in_rate = 48000;      /* until the computer says otherwise */
                if (!s_in_bits) s_in_bits = 32;
                snprintf(a, sizeof(a), "on %s %s %s", s_mode == DAC_MODE_KEYS ? "keys" : s_mode == DAC_MODE_BOTH ? "both" : "dac", r, b);
                rc = gadget(a);
                /* In auto the computer may be changing the format this very moment. */
                for (int tries = s_auto ? 20 : 1; rc == 0 && s_mode != DAC_MODE_KEYS; usleep(50000)) {
                    if ((!s_auto || host_format() == 0) && capture_open() == 0) break;
                    if (--tries == 0) rc = 98;
                }
                if (rc) s_auto = 0;
            }
            linked = gone = 0;          /* the port was just set up anew: nobody has connected yet */
            next_poll = 0;
            pthread_mutex_lock(&g.mu);
            g.st.connected = 0;
            pthread_mutex_unlock(&g.mu);
            usb_state(rc ? DAC_USB_FAILED : DAC_USB_READY, rc);
            pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
            sound_apply(1);
            new_snd = 0;
        }
        if (new_snd) {
            sound_apply(0);
            if (old.os_out != s_snd.os_out || old.os_filter != s_snd.os_filter || old.os_mult != s_snd.os_mult ||
                old.os_avoid_352k != s_snd.os_avoid_352k || old.os_headroom != s_snd.os_headroom) reload = 1;
        }

        long long t = now_ms();
        if (t >= next_poll) {
            next_poll = t + 500;
            if (route_poll()) reload = 1;
            int con;
            if (s_mode == DAC_MODE_BT) {
                BtSinkInfo bt;
                btsink_info(&bt);
                con = bt.mac[0] != 0;
                /* The phone left, or changed codec: start over with the new rate. */
                if (s_cap && bt.rate != s_in_rate) {
                    capture_close();
                    output_close();
                    receiving = 0;
                }
                if (!s_cap && bt.rate && s_bt_on) {
                    s_in_rate = bt.rate;
                    if (capture_open() == 0) {
                        sound_apply(1);
                        usb_state(DAC_USB_READY, 0);
                    }
                }
            } else {
                con = host_connected();
                /* A computer resets the port now and then while setting it up: gone means gone for two polls. */
                gone = con ? 0 : gone + 1;
                if (!con && gone < 2) con = linked;
            }
            linked = con;
            pthread_mutex_lock(&g.mu);
            g.st.connected = con;
            pthread_mutex_unlock(&g.mu);
            publish(receiving);
        }
        if (reload) {
            int was_open = s_out != NULL;
            output_close();
            next_open = 0;
            if (was_open) {
                if (output_open() != 0) {
                    if (s_route == BI_ROUTE_USB) usleep(20000);
                    if (output_open() != 0) next_open = now_ms() + 200;
                }
            }
            publish(receiving);
        }
        if (!s_cap) {
            if (!s_auto || capture_follow() != 0) usleep(s_auto ? 10000 : 50000);
            continue;
        }

        (void)snd_pcm_wait(s_cap, s_out ? 5 : 20);
        int want = s_in_rate * PERIOD_MS / 1000;
        snd_pcm_sframes_t n = snd_pcm_readi(s_cap, raw, (snd_pcm_uframes_t)want);
        t = now_ms();
        if (n < 0 && n != -EAGAIN) {
            /* The Bluetooth link went away: the poll reopens it. In auto: a new format, see capture_follow(). */
            if ((s_mode == DAC_MODE_BT || s_auto) && n != -EPIPE) {
                capture_close();
                output_close();
                receiving = 0;
                publish(0);
                continue;
            }
            if (n == -EPIPE && s_out) {
                pthread_mutex_lock(&g.mu);
                g.st.overruns++;
                pthread_mutex_unlock(&g.mu);
            }
            if (snd_pcm_recover(s_cap, (int)n, 1) < 0 || snd_pcm_start(s_cap) < 0) usleep(20000);
            continue;
        }
        if (n > 0) {
            last_data = t;
            if (!receiving) { receiving = 1; publish(1); }
            if (!s_out && t >= next_open) {
                if (output_open() != 0) next_open = now_ms() + 200;
                publish(1);
            }
            to_float(raw, f, (int)n * 2);
        } else if (receiving && t - last_data > IDLE_MS) {
            receiving = 0;
            publish(0);
        }
        if (!s_out) continue;
        if (n <= 0) {
            long long gap = t - last_data;
            if (gap > OUT_LINGER_MS) { output_close(); publish(0); continue; }
            int bt = s_mode == DAC_MODE_BT;
            long long grace_ms = bt ? IDLE_MS : 20;
            double low_ms = bt ? 45.0 : s_target_ms / 2.0;
            double cur_out = out_ms();
            if (gap < grace_ms && cur_out > low_ms) continue;
            int emergency = bt && gap < IDLE_MS && receiving;
            if (emergency) {
                fprintf(stderr, "bt low-water silence fill (out %.1f ms, gap %lld ms)\n", cur_out, gap);
            }
            /* The stream stopped (or BT drained dangerously low): keep the output alive on silence. */
            n = 0;
            int guard = 0;
            while (n == 0 && ++guard <= 128) {
                if (snd_pcm_state(s_out) == SND_PCM_STATE_RUNNING) {
                    double q = emergency ? out_ms() : out_ms() + held_ms();
                    if (!emergency && s_target == 0) s_target = q;    /* just (re)started: measured later it would be too low */
                    double goal = emergency ? low_ms + 15.0 : s_target;
                    if (q >= goal) break;
                }
                memset(f, 0, sizeof(float) * 2 * (size_t)want);
                s_level = 0;
                n = process(f, want, muted, 0, 0);
            }
        } else {
            n = process(f, (int)n, muted, metering, 1);
        }
        if (s_stale) {          /* playing it would leave the sound behind the picture for minutes */
            s_stale = 0;
            snd_pcm_sframes_t r;
            while ((r = snd_pcm_readi(s_cap, raw, (snd_pcm_uframes_t)want)) > 0) {}
            if (r == -EPIPE && snd_pcm_recover(s_cap, (int)r, 1) == 0) (void)snd_pcm_start(s_cap);   /* same gap, not a new one */
        }
        if (n != 0) {
            output_close();
            next_open = now_ms() + 500;
            publish(receiving);
        }
    }
    capture_close();
    output_close();
    pthread_setschedparam(pthread_self(), SCHED_OTHER, &(struct sched_param){ 0 });
    if (s_bt_on) { btsink_stop(); s_bt_on = 0; }
    (void)gadget("off");
    return NULL;
}

/* ---------------- interface ---------------- */

int engine_start(DacMode mode, int rate, int bits) {
    if (g.running) return 0;
    g.quit = 0;
    g.mode = mode;
    g.rate = rate;
    g.bits = bits;
    memset(&g.st, 0, sizeof(g.st));
    g.running = pthread_create(&g.thr, NULL, audio_thread, NULL) == 0;
    return g.running ? 0 : -1;
}

void engine_stop(void) {
    if (!g.running) return;
    pthread_mutex_lock(&g.mu);
    g.quit = 1;
    pthread_mutex_unlock(&g.mu);
    pthread_join(g.thr, NULL);
    g.running = 0;
}

void engine_set_format(DacMode mode, int rate, int bits) {
    pthread_mutex_lock(&g.mu);
    if ((int)mode != g.mode || rate != g.rate || bits != g.bits) { g.mode = mode; g.rate = rate; g.bits = bits; g.fmt_rev++; }
    pthread_mutex_unlock(&g.mu);
}

void engine_set_sound(const BiSoundCfg *c) {
    pthread_mutex_lock(&g.mu);
    g.snd = *c;
    g.snd_rev++;
    pthread_mutex_unlock(&g.mu);
}

void engine_reload_output(void) {
    pthread_mutex_lock(&g.mu);
    g.reload = 1;
    pthread_mutex_unlock(&g.mu);
}

void engine_set_muted(int on) {
    pthread_mutex_lock(&g.mu);
    g.muted = g.st.muted = on;
    pthread_mutex_unlock(&g.mu);
}

void engine_set_metering(int on) {
    pthread_mutex_lock(&g.mu);
    g.metering = on;
    if (!on) g.vu[0] = g.vu[1] = 0.f;
    pthread_mutex_unlock(&g.mu);
}

void engine_vu(float *l, float *r) {
    pthread_mutex_lock(&g.mu);
    *l = g.vu[0];
    *r = g.vu[1];
    pthread_mutex_unlock(&g.mu);
}

void engine_status(DacStatus *s) {
    pthread_mutex_lock(&g.mu);
    *s = g.st;
    s->muted = g.muted;
    pthread_mutex_unlock(&g.mu);
}
