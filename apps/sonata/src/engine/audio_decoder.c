/*
 * FFmpeg background audio decoder thread:
 * - Persistent AVPacket, AVFrame, and resample scratch buffer reused across tracks (P5)
 * - Blocks cleanly on cv_space when paused ahead of a USB rate switch (P5)
 * - Gapless decoding into the 8 MB ring buffer with native USB rate switching
 */
#define _GNU_SOURCE
#include "engine_internal.h"
#include "library/cue_parser.h"
#include "library.h"
#include "tube_h2.h"
#include "crossfeed.h"
#include "ir_fx.h"
#include "style_fx.h"
#include "bi_sound.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
#include <libavutil/channel_layout.h>
#include <libavutil/mathematics.h>
#include <libavutil/opt.h>

/* ---------- Tube H2: rendered here, on the resampler output and BEFORE SoC oversampling ----------
 * It therefore runs at the source-family rate (e.g. 48 kHz) rather than the 4-8x oversampled
 * output rate. Like the oversampler it lives per track: its 72-frame latency is dropped at the
 * head and flushed at the tail, so marks and durations stay frame-exact.
 *
 * Settings apply live: every decoded chunk picks up preset / parameter / match changes and
 * "off" through tube_set_target(), which glides parameters (10 ms) and crossfades on/off
 * (20 ms), so nothing is ever cut. While a track renders the tube the decoder stays at most
 * TUBE_LOOKAHEAD_MS ahead of playback (ring_soft_limit), so a change is heard within about
 * that long. Switching ON needs an instance (and its 72-frame latency) that the playing
 * track may not have: that one re-renders from the play position, declicked
 * (engine_rerender_current). */
#define TUBE_LOOKAHEAD_MS 1500
#define TUBE_FADE_IN_MS   12

static int tube_on_req = 0;
static int tube_preset_req = 2;
static int tube_match_req = 1;
static int tube_rev = 0;                     /* bumped on every settings change */
static pthread_mutex_t tube_mu = PTHREAD_MUTEX_INITIALIZER;
static double tube_custom[ENGINE_TUBE_NPARAM] = { 0.4, 0.20, -4.0, 5.0, -1.0 };   /* = Warm */

static TubeState s_tube;        /* decoder thread only */
static TubeState s_tube_prev;   /* previous track, to carry the loudness-match estimate */
static int       s_tube_valid = 0;

typedef struct {
    int on;        /* this track has a Tube H2 instance */
    int skip;      /* leading latency frames still to drop */
    int rev;       /* settings revision the instance targets */
    int live;      /* instance currently targeted on (lookahead limited) */
    int out_rate;  /* device rate, for the lookahead limit */
} TubeTrack;

static void lookahead_update(int tube_live, int out_rate);   /* shared with crossfeed, below */
static int  style_on(void);                                   /* below */

static void tube_bump(void) { __atomic_add_fetch(&tube_rev, 1, __ATOMIC_ACQ_REL); }

static void tube_params_now(TubeParams *p) {
    int k = __atomic_load_n(&tube_preset_req, __ATOMIC_ACQUIRE);
    if (k == ENGINE_TUBE_CUSTOM) {
        pthread_mutex_lock(&tube_mu);
        p->voice_db  = tube_custom[0];
        p->even_pct  = tube_custom[1];
        p->knee_db   = tube_custom[2];
        p->soft_pct  = tube_custom[3];
        p->output_db = tube_custom[4];
        pthread_mutex_unlock(&tube_mu);
    } else {
        tube_preset(k, p);
    }
}

void engine_set_tube(int on) {
    on = on ? 1 : 0;
    if (on) engine_set_style(STYLE_OFF);
    if (__atomic_exchange_n(&tube_on_req, on, __ATOMIC_ACQ_REL) == on) return;
    tube_bump();
    if (on) {
        engine_rerender_current();          /* needs a fresh instance: declicked re-render */
    } else if (!engine_get_crossfeed() && !engine_get_ir() && !style_on()) {
        engine_set_ring_soft_limit(0);      /* live fade-out in the decoder; refill the ring */
    }
}
int engine_get_tube(void) { return __atomic_load_n(&tube_on_req, __ATOMIC_ACQUIRE); }

void engine_set_tube_preset(int k) {
    if (k < 0) k = 0;
    if (k > ENGINE_TUBE_CUSTOM) k = ENGINE_TUBE_CUSTOM;
    if (__atomic_exchange_n(&tube_preset_req, k, __ATOMIC_ACQ_REL) != k) tube_bump();
}
int engine_get_tube_preset(void) { return __atomic_load_n(&tube_preset_req, __ATOMIC_ACQUIRE); }

void engine_set_tube_match(int on) {
    on = on ? 1 : 0;
    if (__atomic_exchange_n(&tube_match_req, on, __ATOMIC_ACQ_REL) != on) tube_bump();
}
int engine_get_tube_match(void) { return __atomic_load_n(&tube_match_req, __ATOMIC_ACQUIRE); }

void engine_tube_param_range(int i, double *lo, double *hi, double *step) { tube_param_range(i, lo, hi, step); }

void engine_get_tube_params(double v[ENGINE_TUBE_NPARAM]) {
    TubeParams p;
    tube_params_now(&p);
    v[0] = p.voice_db; v[1] = p.even_pct; v[2] = p.knee_db; v[3] = p.soft_pct; v[4] = p.output_db;
}

void engine_set_tube_custom(const double v[ENGINE_TUBE_NPARAM]) {
    pthread_mutex_lock(&tube_mu);
    for (int i = 0; i < ENGINE_TUBE_NPARAM; i++) {
        double lo, hi;
        tube_param_range(i, &lo, &hi, NULL);
        double x = v[i];
        if (!(x >= lo)) x = lo;   /* also catches NaN */
        if (x > hi) x = hi;
        tube_custom[i] = x;
    }
    pthread_mutex_unlock(&tube_mu);
    if (engine_get_tube_preset() == ENGINE_TUBE_CUSTOM) tube_bump();
}

void engine_get_tube_custom(double v[ENGINE_TUBE_NPARAM]) {
    pthread_mutex_lock(&tube_mu);
    memcpy(v, tube_custom, sizeof tube_custom);
    pthread_mutex_unlock(&tube_mu);
}

/* On, and the track now playing was rendered with it. */
int engine_tube_active(void) {
    if (!engine_get_tube()) return 0;
    pthread_mutex_lock(&g_eng.mu);
    int a = g_eng.cur_valid ? g_eng.cur.tube_on : 0;
    pthread_mutex_unlock(&g_eng.mu);
    return a;
}


static void tube_track_begin(TubeTrack *tt, int want, int rate, int out_rate) {
    memset(tt, 0, sizeof *tt);
    tt->out_rate = out_rate;
    if (!want || rate <= 0) return;
    tt->rev = __atomic_load_n(&tube_rev, __ATOMIC_ACQUIRE);
    TubeParams p;
    tube_params_now(&p);
    int match = engine_get_tube_match();
    int carry = s_tube_valid && match && s_tube.fs == (double)rate;
    if (carry) memcpy(&s_tube_prev, &s_tube, sizeof s_tube);
    tube_init(&s_tube, (double)rate, &p, 1, match);
    if (carry) tube_carry_match(&s_tube, &s_tube_prev);
    s_tube_valid = 1;
    tt->on = 1;
    tt->live = 1;
    tt->skip = TUBE_DELAY_FRAMES;
}

/* Pick up settings changes for the running instance (once per decoded chunk). */
static void tube_track_sync(TubeTrack *tt) {
    if (!tt || !tt->on) return;
    int rev = __atomic_load_n(&tube_rev, __ATOMIC_ACQUIRE);
    if (rev == tt->rev) return;
    tt->rev = rev;
    TubeParams p;
    tube_params_now(&p);
    int on = engine_get_tube();
    tube_set_target(&s_tube, &p, on, engine_get_tube_match());
    if (on != tt->live) {
        tt->live = on;
        lookahead_update(on, tt->out_rate);
    }
}

/* Process n frames in place; returns the frame count left after dropping the head latency. */
static int tube_track_render(TubeTrack *tt, float *f, int n) {
    if (!tt || !tt->on || n <= 0) return n;
    tube_track_sync(tt);
    tube_run(&s_tube, f, n);
    tube_flush_denormals(&s_tube);
    if (tt->skip > 0) {
        int d = tt->skip < n ? tt->skip : n;
        if (n > d) memmove(f, f + (size_t)d * 2u, (size_t)(n - d) * 2u * sizeof(float));
        n -= d;
        tt->skip -= d;
    }
    return n;
}

/* ---------- Crossfeed: after Tube H2, on the resampler output, BEFORE SoC oversampling ----------
 * Running here covers every PCM and DSD-modulated output and costs the least (source-family
 * rate). One instance carries its filter memory across gapless tracks. Changes are picked up
 * per decoded chunk, so it shares Tube H2's short lookahead while switched on. */
static int xf_on_req = 0;
static int xf_fcut_req = XF_FCUT_DEF;
static int xf_feed_req = XF_FEED_DEF;
static int xf_rev = 0;

static Crossfeed s_xf;          /* decoder thread only */
static int       s_xf_gen = -1;
static int       s_xf_seen = 0;

void engine_set_crossfeed(int on) {
    on = on ? 1 : 0;
    if (__atomic_exchange_n(&xf_on_req, on, __ATOMIC_ACQ_REL) == on) return;
    __atomic_add_fetch(&xf_rev, 1, __ATOMIC_ACQ_REL);
    /* Switching on: replace the long run of audio already buffered, declicked. Switching
     * off needs nothing: the decoder is close to playback and fades out by itself. */
    if (on) engine_rerender_current();
}
int engine_get_crossfeed(void) { return __atomic_load_n(&xf_on_req, __ATOMIC_ACQUIRE); }

void engine_set_crossfeed_params(int fcut_hz, int feed_db10) {
    __atomic_store_n(&xf_fcut_req, xf_clamp_fcut(fcut_hz), __ATOMIC_RELEASE);
    __atomic_store_n(&xf_feed_req, xf_clamp_feed(feed_db10), __ATOMIC_RELEASE);
    __atomic_add_fetch(&xf_rev, 1, __ATOMIC_ACQ_REL);
}

void engine_get_crossfeed_params(int *fcut_hz, int *feed_db10) {
    if (fcut_hz) *fcut_hz = __atomic_load_n(&xf_fcut_req, __ATOMIC_ACQUIRE);
    if (feed_db10) *feed_db10 = __atomic_load_n(&xf_feed_req, __ATOMIC_ACQUIRE);
}

/* ---------- Tape / vinyl / sampler: where Tube H2 sits, before crossfeed ----------
 * One instance carries its state across gapless tracks. Changes are picked up per decoded chunk
 * and fade through dry, so it shares the short lookahead while switched on. */
static int style_kind_req = STYLE_OFF;
static int style_level_req = 1, style_opt1_req = 0, style_opt2_req = 0;
static int style_rev = 0;

static StyleFx s_style;                      /* decoder thread only */
static int     s_style_gen = -1;
static int     s_style_seen = 0;

static int style_on(void) { return __atomic_load_n(&style_kind_req, __ATOMIC_ACQUIRE) != STYLE_OFF; }

static void style_now(StyleParams *p) {
    p->kind = __atomic_load_n(&style_kind_req, __ATOMIC_ACQUIRE);
    p->level = __atomic_load_n(&style_level_req, __ATOMIC_ACQUIRE);
    p->opt1 = __atomic_load_n(&style_opt1_req, __ATOMIC_ACQUIRE);
    p->opt2 = __atomic_load_n(&style_opt2_req, __ATOMIC_ACQUIRE);
}

void engine_set_style(int kind) {
    if (kind < 0 || kind >= STYLE_COUNT) kind = STYLE_OFF;
    int was = __atomic_exchange_n(&style_kind_req, kind, __ATOMIC_ACQ_REL);
    if (was == kind) return;
    __atomic_add_fetch(&style_rev, 1, __ATOMIC_ACQ_REL);
    if (kind != STYLE_OFF) engine_set_tube(0);
    if (kind == STYLE_OFF && !engine_get_tube() && !engine_get_crossfeed() && !engine_get_ir())
        engine_set_ring_soft_limit(0);       /* live fade-out in the decoder; refill the ring */
    /* from dry: replace the audio already buffered, declicked (as crossfeed does) */
    if (was == STYLE_OFF) engine_rerender_current();
}

void engine_get_style(int *kind, int *level, int *opt1, int *opt2) {
    StyleParams p;
    style_now(&p);
    if (kind) *kind = p.kind;
    if (level) *level = p.level;
    if (opt1) *opt1 = p.opt1;
    if (opt2) *opt2 = p.opt2;
}

void engine_set_style_params(int level, int opt1, int opt2) {
    __atomic_store_n(&style_level_req, level >= 0 && level < STYLE_LEVELS ? level : 1, __ATOMIC_RELEASE);
    __atomic_store_n(&style_opt1_req, opt1 >= 0 && opt1 < STYLE_LEVELS ? opt1 : 0, __ATOMIC_RELEASE);
    __atomic_store_n(&style_opt2_req, opt2 >= 0 && opt2 < STYLE_LEVELS ? opt2 : 0, __ATOMIC_RELEASE);
    __atomic_add_fetch(&style_rev, 1, __ATOMIC_ACQ_REL);
}

/* rate 0 = this track takes no effects (DSD passthrough) */
static void style_track_begin(int gen, int rate) {
    StyleParams p;
    style_now(&p);
    s_style_seen = __atomic_load_n(&style_rev, __ATOMIC_ACQUIRE);
    if (rate <= 0) {
        s_style_gen = -1;
    } else if (gen != s_style_gen || s_style.fs != (double)rate) {
        style_init(&s_style, (double)rate, &p);
        s_style_gen = gen;
    } else {
        style_set(&s_style, &p);             /* gapless: keep the delay line and filters */
    }
}

static void style_track_render(float *f, int n) {
    if (s_style_gen < 0 || n <= 0) return;
    int rev = __atomic_load_n(&style_rev, __ATOMIC_ACQUIRE);
    if (rev != s_style_seen) {
        s_style_seen = rev;
        StyleParams p;
        style_now(&p);
        style_set(&s_style, &p);
    }
    style_run(&s_style, f, n);
}

/* ---------- Convolver: last in the chain, after crossfeed ----------
 * Its latency is hidden like Tube H2's (ir_fx.h, IrTrack), so switched off it costs nothing
 * and switched on it shifts nothing. The mix applies live; on/off and another file replace
 * the audio already buffered (engine_rerender_current). */
static int ir_on_req = 0;
static int ir_mix_req = 100;
static char ir_file_req[112];                /* guarded by tube_mu */
static int ir_rev = 0;
static IrTrack s_ir;                         /* decoder thread only */
static int     s_ir_seen = 0;

void engine_set_ir(int on) {
    on = on ? 1 : 0;
    if (__atomic_exchange_n(&ir_on_req, on, __ATOMIC_ACQ_REL) == on) return;
    engine_rerender_current();
}
int engine_get_ir(void) { return __atomic_load_n(&ir_on_req, __ATOMIC_ACQUIRE); }

void engine_set_ir_file(const char *name) {
    if (!name || strlen(name) >= sizeof(ir_file_req) || strchr(name, '/') || name[0] == '.') name = "";
    pthread_mutex_lock(&tube_mu);
    int changed = strcmp(name, ir_file_req) != 0;
    if (changed) snprintf(ir_file_req, sizeof(ir_file_req), "%s", name);
    pthread_mutex_unlock(&tube_mu);
    if (changed && engine_get_ir()) engine_rerender_current();
}

void engine_get_ir_file(char *out, size_t n) {
    pthread_mutex_lock(&tube_mu);
    snprintf(out, n, "%s", ir_file_req);
    pthread_mutex_unlock(&tube_mu);
}

void engine_set_ir_mix(int percent) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    __atomic_store_n(&ir_mix_req, percent, __ATOMIC_RELEASE);
    __atomic_add_fetch(&ir_rev, 1, __ATOMIC_ACQ_REL);
}
int engine_get_ir_mix(void) { return __atomic_load_n(&ir_mix_req, __ATOMIC_ACQUIRE); }

static void ir_track_begin(int gen, int rate, int want) {
    BiSoundCfg c;
    char path[640];
    memset(&c, 0, sizeof(c));
    c.ir_on = want && engine_get_ir();
    engine_get_ir_file(c.ir_file, sizeof(c.ir_file));
    if (bi_sound_ir_path(&c, path, sizeof(path)) != 0) path[0] = 0;
    s_ir_seen = __atomic_load_n(&ir_rev, __ATOMIC_ACQUIRE);
    irtrack_begin(&s_ir, path, rate, engine_get_ir_mix() / 100.f, gen);
}

static int ir_track_render(float *f, int n) {
    int rev = __atomic_load_n(&ir_rev, __ATOMIC_ACQUIRE);
    if (rev != s_ir_seen) {
        s_ir_seen = rev;
        if (s_ir.on) irfx_set_mix(s_ir.fx, engine_get_ir_mix() / 100.f);
    }
    return irtrack_render(&s_ir, f, n);
}

/* Keep the decoder close to playback while any live-adjustable stage is running. */
static void lookahead_update(int tube_live, int out_rate) {
    int live = tube_live || engine_get_crossfeed() || engine_get_ir() || style_on();
    engine_set_ring_soft_limit(live ? (int)((int64_t)out_rate * TUBE_LOOKAHEAD_MS / 1000) : 0);
}

static void xf_track_begin(int gen, int rate) {
    s_xf_seen = __atomic_load_n(&xf_rev, __ATOMIC_ACQUIRE);
    int fcut, feed, on = engine_get_crossfeed();
    engine_get_crossfeed_params(&fcut, &feed);
    if (gen != s_xf_gen || s_xf.fs != (double)rate) {
        xf_init(&s_xf, (double)rate, fcut, feed, on);   /* seek / new queue / new rate */
        s_xf_gen = gen;
    } else {
        xf_set(&s_xf, fcut, feed, on);                  /* gapless: keep the filter memory */
    }
}

static void xf_track_render(int tube_live, int out_rate, float *f, int n) {
    int rev = __atomic_load_n(&xf_rev, __ATOMIC_ACQUIRE);
    if (rev != s_xf_seen) {
        s_xf_seen = rev;
        int fcut, feed, on = engine_get_crossfeed();
        engine_get_crossfeed_params(&fcut, &feed);
        xf_set(&s_xf, fcut, feed, on);
        lookahead_update(tube_live, out_rate);
    }
    xf_run(&s_xf, f, n);
}

/* Exact start for a declicked re-render: drop the decoded frames before the requested time
 * (av_seek_frame lands on the packet before it) and fade the first 12 ms in. */
typedef struct {
    int        pending;    /* waiting for the first frame's timestamp */
    double     target;     /* seconds, same (raw pts) convention as av_seek_frame */
    AVRational tb;         /* stream time base */
    int        rate;       /* resampler output rate */
    int64_t    skip;       /* resampler-output frames still to drop */
    int        fade_len, fade_pos;
} SeekTrim;

static void seek_trim_frame(SeekTrim *st, const AVFrame *fr) {
    if (!st || !st->pending || !fr) return;
    st->pending = 0;
    int64_t ts = fr->best_effort_timestamp;
    if (ts == AV_NOPTS_VALUE) return;
    double lead = st->target - (double)ts * av_q2d(st->tb);
    int64_t skip = (int64_t)(lead * (double)st->rate + 0.5);
    if (skip > 0 && skip <= (int64_t)st->rate * 5) st->skip = skip;   /* sane: <= 5 s */
}

static int seek_trim_apply(SeekTrim *st, float *f, int n) {
    if (!st || n <= 0) return n;
    if (st->skip > 0) {
        int d = st->skip < n ? (int)st->skip : n;
        if (n > d) memmove(f, f + (size_t)d * 2u, (size_t)(n - d) * 2u * sizeof(float));
        n -= d;
        st->skip -= d;
    }
    return n;
}

static void seek_fade_apply(SeekTrim *st, float *f, int n) {
    if (!st) return;
    for (int i = 0; i < n && st->fade_pos < st->fade_len; i++, st->fade_pos++) {
        float g = (float)st->fade_pos / (float)st->fade_len;
        f[i * 2] *= g;
        f[i * 2 + 1] *= g;
    }
}

/* Post-resampler path shared by decoded audio and the Tube H2 tail. */
static int emit_pcm(int gen, float *f_in, int n,
                    OsContext *os, float **os_buf, int *os_cap, float pre_gain) {
    if (n <= 0) return 1;
    if (!os) {
        return ring_write(gen, f_in, n);
    }
    if (pre_gain > 0.0f && (pre_gain < 0.9995f || pre_gain > 1.0005f)) {
        for (int i = 0; i < n * 2; i++) f_in[i] *= pre_gain;
    }
    int max_out = os_max_output_frames(os, n);
    if (max_out > *os_cap) {
        float *nb = realloc(*os_buf, (size_t)max_out * (size_t)RING_BPF);
        if (!nb) return 0;
        *os_buf = nb;
        *os_cap = max_out;
    }
    int n_out = os_process(os, f_in, n, *os_buf, *os_cap);
    if (n_out <= 0) return 1;
    return ring_write(gen, *os_buf, n_out);
}

static int emit(int gen, SwrContext *swr, AVCodecContext *cc, AVFrame *fr,
                uint8_t **buf, int *cap, int swr_rate,
                OsContext *os, float **os_buf, int *os_cap, float pre_gain, TubeTrack *tt,
                SeekTrim *sk) {
    seek_trim_frame(sk, fr);
    int64_t delay = swr_get_delay(swr, cc->sample_rate);
    int n_in = fr ? fr->nb_samples : 0;
    int need = (int)av_rescale_rnd(delay + n_in, swr_rate, cc->sample_rate, AV_ROUND_UP) + 64;
    if (need > *cap) {
        uint8_t *nb = realloc(*buf, (size_t)need * (size_t)RING_BPF);
        if (!nb) return 0;
        *buf = nb;
        *cap = need;
    }
    uint8_t *o[1] = { *buf };
    int n = swr_convert(swr, o, need, fr ? (const uint8_t **)fr->extended_data : NULL, n_in);
    if (n <= 0) return 1;

    float *f_in = (float *)*buf;
    n = seek_trim_apply(sk, f_in, n);
    n = tube_track_render(tt, f_in, n);
    style_track_render(f_in, n);
    xf_track_render(tt->live, tt->out_rate, f_in, n);
    n = ir_track_render(f_in, n);
    seek_fade_apply(sk, f_in, n);
    return emit_pcm(gen, f_in, n, os, os_buf, os_cap, pre_gain);
}

/* Push the last TUBE_DELAY_FRAMES frames out of Tube H2 at the end of a track. */
static int tube_track_flush(int gen, TubeTrack *tt, OsContext *os, float **os_buf, int *os_cap) {
    if (!tt || !tt->on) return 1;
    float tail[TUBE_DELAY_FRAMES * 2];
    memset(tail, 0, sizeof tail);
    int n = tube_track_render(tt, tail, TUBE_DELAY_FRAMES);
    tt->on = 0;
    style_track_render(tail, n);
    xf_track_render(0, tt->out_rate, tail, n);
    n = ir_track_render(tail, n);
    return emit_pcm(gen, tail, n, os, os_buf, os_cap, 1.0f);
}

/* The frames the convolver still holds at the end of a track. */
static int ir_track_flush(int gen, OsContext *os, float **os_buf, int *os_cap) {
    float *tail = NULL;
    int n = irtrack_tail(&s_ir, &tail);
    return emit_pcm(gen, tail, n, os, os_buf, os_cap, 1.0f);
}

static void format_codec_name(const AVCodec *codec, const AVFormatContext *fc, char out[24]) {
    const char *nm = (codec && codec->name) ? codec->name : "AUDIO";
    if (!strncmp(nm, "dsd_", 4)) nm = "DSD";
    else if (!strncmp(nm, "pcm_", 4)) {
        const char *fn = (fc && fc->iformat && fc->iformat->name) ? fc->iformat->name : "";
        if (strstr(fn, "wav")) nm = "WAV";
        else if (strstr(fn, "aiff")) nm = "AIFF";
        else nm = "PCM";
    }
    else if (!strncmp(nm, "mp3", 3)) nm = "MP3";
    else if (!strcmp(nm, "vorbis")) nm = "OGG";
    else if (!strcmp(nm, "wavpack")) nm = "WV";
    size_t i = 0;
    for (; nm[i] && i < 23; i++) out[i] = (char)toupper((unsigned char)nm[i]);
    out[i] = '\0';
}

/* returns 1 = finished normally, 0 = aborted (new request/reopen), -1 = failed to open */
static int decode_track(int gen, int *io_pos, double seek, int exact, int fresh,
                        AVPacket *pkt, AVFrame *fr,
                        uint8_t **buf, int *bufcap,
                        float **os_buf, int *os_cap) {
    char path[512];
    int pos = *io_pos;
    int song;
    Song cur_song;
    EngineAudioConfig local_cfg;
    int cur_rate, cur_hw_bits, prev_is_dop, prev_is_native_dsd;
    unsigned int cur_native_dsd_fmt;
    SDL_AudioFormat cur_fmt;

    AVFormatContext *fc = NULL;
    AVCodecContext *cc = NULL;
    SwrContext *swr = NULL;
    OsContext *os = NULL;
    const AVCodec *codec = NULL;
    AVChannelLayout outl;
    int si, result = -1;
    double dur, file_dur = 0.0, start_s = 0.0, phys_seek = 0.0;

    pthread_mutex_lock(&g_eng.mu);
    if (pos >= g_eng.norder || g_eng.order[pos] >= g_nsongs ||
        gen != g_eng.generation || g_eng.quit || g_eng.audio_reopening) {
        pthread_mutex_unlock(&g_eng.mu);
        return 0;
    }
    song = g_eng.order[pos];
    cur_song = g_songs[song];
    snprintf(path, sizeof(path), "%s", cur_song.path);
    local_cfg = g_eng.audio_cfg;
    cur_rate = g_eng.out_rate;
    cur_fmt = g_eng.out_format;
    cur_hw_bits = g_eng.out_hw_bits;
    cur_native_dsd_fmt = g_eng.out_native_dsd_fmt;
    prev_is_dop = (g_eng.nmarks > 0) ? g_eng.marks[g_eng.nmarks - 1].is_dop
                                     : (g_eng.cur_valid ? g_eng.cur.is_dop : 0);
    prev_is_native_dsd = (g_eng.nmarks > 0) ? g_eng.marks[g_eng.nmarks - 1].is_native_dsd
                                            : (g_eng.cur_valid ? g_eng.cur.is_native_dsd : 0);
    pthread_mutex_unlock(&g_eng.mu);

    if (avformat_open_input(&fc, path, NULL, NULL) < 0) goto end;
    if (avformat_find_stream_info(fc, NULL) < 0) goto end;
    si = av_find_best_stream(fc, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
    if (si < 0 || !codec) goto end;
    cc = avcodec_alloc_context3(codec);
    if (!cc) goto end;
    avcodec_parameters_to_context(cc, fc->streams[si]->codecpar);
    if (cc->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC) {
        av_channel_layout_default(&cc->ch_layout, cc->ch_layout.nb_channels ? cc->ch_layout.nb_channels : 2);
    }
    if (avcodec_open2(cc, codec, NULL) < 0) goto end;

    /* Native sample rate & SoC oversampling / Native DSD / DoP planning (USB DAC + Built-in exclusive direct) */
    OsPlan plan;
    device_plan_audio(cc->sample_rate, &local_cfg, &plan);
    int is_direct_route = (local_cfg.out_route != ENGINE_ROUTE_DMIX || local_cfg.use_usb);
    int need_rate_switch = is_direct_route &&
                           (local_cfg.native_rate || local_cfg.oversample_out_mode != OS_OUT_OFF || cur_native_dsd_fmt != 0u) &&
                           (plan.target_rate != cur_rate || plan.native_dsd_fmt != cur_native_dsd_fmt);
    int need_dop_drain = (plan.is_dop != prev_is_dop) || (plan.is_native_dsd != prev_is_native_dsd);

    if (need_rate_switch || need_dop_drain) {
        /* Wait for previous track audio in ring to finish playing cleanly */
        pthread_mutex_lock(&g_eng.mu);
        while (gen == g_eng.generation && !g_eng.quit && !g_eng.audio_reopening &&
               (g_eng.wr_pos - g_eng.rd_pos) > 0) {
            if (g_eng.paused) {
                pthread_cond_wait(&g_eng.cv_space, &g_eng.mu);
            } else {
                engine_wait_space_locked(100);
            }
        }
        int aborted = (gen != g_eng.generation || g_eng.quit || g_eng.audio_reopening);
        int start_paused = g_eng.paused;
        pthread_mutex_unlock(&g_eng.mu);
        if (aborted) { result = 0; goto end; }

        if (need_rate_switch) {
            pthread_mutex_lock(&g_eng.dev_mu);
            pthread_mutex_lock(&g_eng.mu);
            aborted = (gen != g_eng.generation || g_eng.quit || g_eng.audio_reopening);
            start_paused = g_eng.paused;
            pthread_mutex_unlock(&g_eng.mu);
            int open_rc = 0;
            if (!aborted) {
                open_rc = device_open_audio_locked(&local_cfg, plan.target_rate, plan.native_dsd_fmt, start_paused);
            }
            pthread_mutex_unlock(&g_eng.dev_mu);
            if (aborted) { result = 0; goto end; }
            if (open_rc < 0) {
                fprintf(stderr, "[AUDIO] ERROR: device reopen failed at rate=%d, pausing playback\n",
                        plan.target_rate);
                pthread_mutex_lock(&g_eng.mu);
                g_eng.paused = 1;
                pthread_mutex_unlock(&g_eng.mu);
                result = 0;
                goto end;
            }

            pthread_mutex_lock(&g_eng.mu);
            cur_rate = g_eng.out_rate;
            cur_fmt = g_eng.out_format;
            cur_hw_bits = g_eng.out_hw_bits;
            cur_native_dsd_fmt = g_eng.out_native_dsd_fmt;
            pthread_mutex_unlock(&g_eng.mu);
        }
    }

    /* Validate Native DSD & DoP transport requirements against actual opened hardware */
    if (plan.is_native_dsd && (cur_native_dsd_fmt != plan.native_dsd_fmt || cur_rate != plan.target_rate)) {
        fprintf(stderr, "[AUDIO] Native DSD unavailable (got fmt=0x%x rate=%d) -> fallback PCM\n",
                cur_native_dsd_fmt, cur_rate);
        plan.is_native_dsd = 0;
        plan.native_dsd_fmt = 0u;
        plan.eff_out = OS_OUT_OFF;
        plan.factor = 1;
        plan.swr_rate = cur_rate;
    }
    if (plan.is_dop && (cur_native_dsd_fmt != 0u || cur_fmt != AUDIO_S32SYS || cur_hw_bits < 24 || cur_rate != plan.target_rate)) {
        fprintf(stderr, "[AUDIO] DoP blocked (sdl_fmt=0x%x hw_bits=%d rate=%d want=%d) -> fallback PCM\n",
                (unsigned)cur_fmt, cur_hw_bits, cur_rate, plan.target_rate);
        plan.is_dop = 0;
        plan.eff_out = OS_OUT_OFF;
        plan.factor = 1;
        plan.swr_rate = cur_rate;
    }
    if (!plan.is_dop && !plan.is_native_dsd && plan.eff_out != OS_OUT_OFF && plan.target_rate != cur_rate) {
        plan.eff_out = OS_OUT_OFF;
        plan.factor = 1;
        plan.swr_rate = cur_rate;
    }

    int swr_out_rate = (plan.eff_out != OS_OUT_OFF) ? plan.swr_rate : cur_rate;
    if (plan.eff_out != OS_OUT_OFF) {
        os = os_create_v2(plan.eff_out, plan.eff_filter, swr_out_rate, plan.factor,
                          local_cfg.oversample_headroom, plan.native_dsd_fmt);
        if (!os) {
            plan.eff_out = OS_OUT_OFF;
            plan.is_dop = 0;
            plan.is_native_dsd = 0;
            plan.native_dsd_fmt = 0u;
            plan.factor = 1;
            swr_out_rate = cur_rate;
        }
    }
    {
        char cbadge[48];
        os_combo_badge(plan.eff_out, plan.eff_filter, cbadge, sizeof(cbadge));
        fprintf(stderr, "[AUDIO] track plan: src=%d -> swr=%d -> out=%d mode=%d flt=%d(%s) x%d dop=%d nat_dsd=0x%x hw_bits=%d\n",
                cc->sample_rate, swr_out_rate, cur_rate, (int)plan.eff_out, (int)plan.eff_filter,
                cbadge[0] ? cbadge : "Off", plan.factor, plan.is_dop,
                plan.native_dsd_fmt, cur_hw_bits);
    }

    /* Unified 32-bit float internal pipeline: preserves >0 dBFS inter-sample peaks
     * into ReplayGain/EQ and avoids double 16-bit quantization. 16/24-bit integer
     * PCM round-trips 100% bit-exact in IEEE-754 float. */
    av_channel_layout_default(&outl, 2);
    if (swr_alloc_set_opts2(&swr, &outl, AV_SAMPLE_FMT_FLT, swr_out_rate,
                            &cc->ch_layout, cc->sample_fmt, cc->sample_rate, 0, NULL) < 0) {
        goto end;
    }
    if (swr_out_rate != cc->sample_rate) {
        /* Note: "internal_sample_fmt" (NOT "isf" which overrides in_sample_fmt!) */
        av_opt_set_sample_fmt(swr, "internal_sample_fmt", AV_SAMPLE_FMT_FLTP, 0);
        av_opt_set_int(swr, "filter_size", 64, 0);
        av_opt_set_double(swr, "kaiser_beta", 12.0, 0);
        av_opt_set_double(swr, "cutoff", 0.96, 0);
        av_opt_set_int(swr, "exact_rational", 1, 0);
    }
    if (swr_init(swr) < 0) {
        goto end;
    }

    file_dur = fc->duration > 0 ? fc->duration / (double)AV_TIME_BASE : 0.0;
    start_s = song_is_cue(&cur_song) ? (double)cur_song.cue_start_ms / 1000.0 : 0.0;
    phys_seek = start_s + (seek > 0.0 ? seek : 0.0);
    dur = cue_track_duration(&cur_song, file_dur);

    SeekTrim sk;
    memset(&sk, 0, sizeof sk);
    if (phys_seek > 0.0) {
        av_seek_frame(fc, -1, (int64_t)(phys_seek * AV_TIME_BASE), AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(cc);
    }
    if (exact || (song_is_cue(&cur_song) && phys_seek > 0.0)) {
        /* Exact sample start: re-render declick or CUE virtual track boundary */
        sk.pending = phys_seek > 0.0;
        sk.target = phys_seek;
        sk.tb = fc->streams[si]->time_base;
        sk.rate = swr_out_rate;
    }
    if (exact || (fresh && !g_eng.bt_dev)) {
        /* Start of a re-render, skip or seek: fade in (before any DSD modulation). */
        sk.fade_len = swr_out_rate * (exact ? TUBE_FADE_IN_MS : BA_FADE_MS) / 1000;
        if (sk.fade_len < 1) sk.fade_len = 1;
    }

    Mark mk;
    memset(&mk, 0, sizeof(mk));
    mk.song = song;
    mk.dur = dur;
    mk.offset = seek;
    mk.src_rate = cc->sample_rate;
    mk.src_ch = cc->ch_layout.nb_channels;
    mk.src_bits = cc->bits_per_raw_sample;
    if (mk.src_bits <= 0 && codec && !strncmp(codec->name, "dsd_", 4)) {
        mk.src_bits = 1;
    } else if (mk.src_bits <= 0 && codec && !strncmp(codec->name, "pcm_", 4)) {
        mk.src_bits = av_get_bits_per_sample(cc->codec_id);
    }
    int is_lossless_int = (cc->sample_fmt == AV_SAMPLE_FMT_S16 ||
                           cc->sample_fmt == AV_SAMPLE_FMT_S16P ||
                           cc->sample_fmt == AV_SAMPLE_FMT_S32 ||
                           cc->sample_fmt == AV_SAMPLE_FMT_S32P);
    int eff_bits = mk.src_bits;
    if (eff_bits <= 0 && is_lossless_int) {
        eff_bits = (cc->sample_fmt == AV_SAMPLE_FMT_S16 || cc->sample_fmt == AV_SAMPLE_FMT_S16P) ? 16 : 24;
    }
    mk.os_out_mode = os ? plan.eff_out : OS_OUT_OFF;
    mk.os_filter = os ? plan.eff_filter : OS_FLT_SOXR_LIN;
    mk.os_factor = os ? plan.factor : 1;
    mk.swr_rate = swr_out_rate;
    mk.is_dop = (os && plan.is_dop) ? 1 : 0;
    mk.is_native_dsd = (os && plan.is_native_dsd) ? 1 : 0;
    mk.native_dsd_fmt = mk.is_native_dsd ? plan.native_dsd_fmt : 0u;
    mk.needs_dither = (mk.is_dop || mk.is_native_dsd) ? 0
                    : (os || !is_lossless_int || swr_out_rate != cc->sample_rate ||
                       cc->ch_layout.nb_channels != 2 || eff_bits > cur_hw_bits) ? 1 : 0;

    /* Tube H2 on PCM only (DoP / Native DSD stay untouched). It can push peaks past 0 dBFS
     * (+3 dB Match), so the callback must soft-clip + dither this track. */
    TubeTrack tt;
    tube_track_begin(&tt, engine_get_tube() && !mk.is_dop && !mk.is_native_dsd, swr_out_rate, cur_rate);
    mk.tube_on = tt.on;
    if (tt.on) mk.needs_dither = 1;
    xf_track_begin(gen, swr_out_rate);
    if (engine_get_crossfeed() && !mk.is_dop && !mk.is_native_dsd) mk.needs_dither = 1;
    style_track_begin(gen, mk.is_dop || mk.is_native_dsd ? 0 : swr_out_rate);
    if (style_on() && !mk.is_dop && !mk.is_native_dsd) mk.needs_dither = 1;
    ir_track_begin(gen, swr_out_rate, !mk.is_dop && !mk.is_native_dsd);
    if (s_ir.on) mk.needs_dither = 1;
    lookahead_update(tt.live, cur_rate);

    int64_t br = fc->bit_rate > 0 ? fc->bit_rate : cc->bit_rate;
    if (br <= 0 && fc->pb && dur > 0.1) {
        int64_t fsz = avio_size(fc->pb);
        if (fsz > 0) br = (int64_t)((double)fsz * 8.0 / dur);
    }
    mk.src_kbps = (br > 0) ? (int)(br / 1000) : 0;
    format_codec_name(codec, fc, mk.src_codec);
    dsp_parse_replaygain_tags(fc, fc->streams[si], &mk.rg_track_gain, &mk.rg_album_gain);

    /* For DSD (Native or DoP), apply ReplayGain in float BEFORE SDM (never alter packed DSD bits!) */
    float dop_pre_gain = 1.0f;
    if (mk.is_dop || mk.is_native_dsd) {
        ReplayGainMode rgm = engine_get_replaygain_mode();
        if (rgm == RG_TRACK && mk.rg_track_gain > 0.01f) dop_pre_gain = mk.rg_track_gain;
        else if (rgm == RG_ALBUM && mk.rg_album_gain > 0.01f) dop_pre_gain = mk.rg_album_gain;
        else if (rgm == RG_ALBUM && mk.rg_track_gain > 0.01f) dop_pre_gain = mk.rg_track_gain;
    }

    if (!ring_push_mark(gen, &mk)) { result = 0; goto end; }

    /* Sample-accurate end boundary for CUE virtual tracks (-1 = decode to EOF). */
    int64_t track_emitted = 0;
    int64_t track_limit = -1;
    if (song_is_cue(&cur_song) && cur_song.cue_end_ms > cur_song.cue_start_ms) {
        double rem_s = (double)cur_song.cue_end_ms / 1000.0 - phys_seek;
        track_limit = rem_s > 0.0 ? (int64_t)llround(rem_s * (double)swr_out_rate) : 0;
    }
    int cue_ended = 0;

    result = 1;
    while (result == 1 && !cue_ended && av_read_frame(fc, pkt) >= 0) {
        if (pkt->stream_index == si && avcodec_send_packet(cc, pkt) >= 0) {
            while (result == 1 && !cue_ended && avcodec_receive_frame(cc, fr) >= 0) {
                seek_trim_frame(&sk, fr);
                int64_t delay = swr_get_delay(swr, cc->sample_rate);
                int n_in = fr->nb_samples;
                int need = (int)av_rescale_rnd(delay + n_in, swr_out_rate, cc->sample_rate, AV_ROUND_UP) + 64;
                if (need > *bufcap) {
                    uint8_t *nb = realloc(*buf, (size_t)need * (size_t)RING_BPF);
                    if (!nb) { result = 0; av_frame_unref(fr); break; }
                    *buf = nb;
                    *bufcap = need;
                }
                uint8_t *o[1] = { *buf };
                int n = swr_convert(swr, o, need, (const uint8_t **)fr->extended_data, n_in);
                if (n > 0) {
                    float *ptr = (float *)*buf;
                    n = seek_trim_apply(&sk, ptr, n);
                    while (n > 0 && result == 1 && !cue_ended) {
                        int take = n;
                        int hit_end = 0;
                        if (track_limit >= 0 && track_emitted + n >= track_limit) {
                            int64_t left = track_limit - track_emitted;
                            take = left > 0 ? (int)left : 0;
                            hit_end = 1;
                        }
                        if (take > 0) {
                            int m = tube_track_render(&tt, ptr, take);
                            style_track_render(ptr, m);
                            xf_track_render(tt.live, tt.out_rate, ptr, m);
                            m = ir_track_render(ptr, m);
                            seek_fade_apply(&sk, ptr, m);
                            if (!emit_pcm(gen, ptr, m, os, os_buf, os_cap, dop_pre_gain)) {
                                result = 0;
                                break;
                            }
                            track_emitted += take;
                            ptr += (size_t)take * 2u;
                            n -= take;
                        }
                        if (hit_end) {
                            /* Zero-Reopen Gapless transition for adjacent tracks in the same physical file. */
                            int switched = 0;
                            pthread_mutex_lock(&g_eng.mu);
                            if (gen == g_eng.generation && !g_eng.quit && !g_eng.audio_reopening) {
                                int np = engine_next_pos_locked(*io_pos);
                                if (np >= 0 && np < g_eng.norder && g_eng.order[np] < g_nsongs) {
                                    const Song *nsg = &g_songs[g_eng.order[np]];
                                    if (cue_can_gapless_continue(&cur_song, nsg, g_eng.repeat_mode, g_eng.sleep_stop_mode != 0)) {
                                        *io_pos = np;
                                        g_eng.dec_pos = np;
                                        song = g_eng.order[np];
                                        cur_song = *nsg;
                                        switched = 1;
                                    }
                                }
                            }
                            pthread_mutex_unlock(&g_eng.mu);
                            if (switched) {
                                mk.song = song;
                                mk.dur = cue_track_duration(&cur_song, file_dur);
                                mk.offset = 0.0;
                                if (!ring_push_mark(gen, &mk)) { result = 0; break; }
                                track_emitted = 0;
                                if (cur_song.cue_end_ms > cur_song.cue_start_ms) {
                                    double next_dur_s = (double)(cur_song.cue_end_ms - cur_song.cue_start_ms) / 1000.0;
                                    track_limit = (int64_t)llround(next_dur_s * (double)swr_out_rate);
                                } else {
                                    track_limit = -1;
                                }
                            } else {
                                cue_ended = 1;
                            }
                        }
                    }
                }
                av_frame_unref(fr);
            }
        }
        av_packet_unref(pkt);
        if (__atomic_load_n(&g_eng.generation, __ATOMIC_RELAXED) != gen ||
            __atomic_load_n(&g_eng.quit, __ATOMIC_RELAXED) ||
            __atomic_load_n(&g_eng.audio_reopening, __ATOMIC_RELAXED)) {
            result = 0;
        }
    }
    if (result == 1) {
        if (!cue_ended) {
            avcodec_send_packet(cc, NULL);
            while (result == 1 && avcodec_receive_frame(cc, fr) >= 0) {
                if (!emit(gen, swr, cc, fr, buf, bufcap, swr_out_rate, os, os_buf, os_cap, dop_pre_gain, &tt, &sk)) result = 0;
                av_frame_unref(fr);
            }
            if (result == 1 && !emit(gen, swr, cc, NULL, buf, bufcap, swr_out_rate, os, os_buf, os_cap, dop_pre_gain, &tt, &sk)) result = 0;
        }
        if (result == 1 && !tube_track_flush(gen, &tt, os, os_buf, os_cap)) result = 0;
        if (result == 1 && !ir_track_flush(gen, os, os_buf, os_cap)) result = 0;
        if (result == 1 && os) {
            int max_f = os_max_output_frames(os, 256);
            if (max_f > *os_cap) {
                float *nb = realloc(*os_buf, (size_t)max_f * (size_t)RING_BPF);
                if (nb) { *os_buf = nb; *os_cap = max_f; }
            }
            if (*os_buf && *os_cap > 0) {
                int nf = os_flush(os, *os_buf, *os_cap);
                if (nf > 0 && !ring_write(gen, *os_buf, nf)) result = 0;
            }
        }
    }

end:
    if (pkt) av_packet_unref(pkt);
    if (fr)  av_frame_unref(fr);
    if (os)  os_destroy(os);
    if (swr) swr_free(&swr);
    if (cc)  avcodec_free_context(&cc);
    if (fc)  avformat_close_input(&fc);
    return result;
}

void *decoder_main(void *arg) {
    (void)arg;
    if (setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), -5)) {}

    /* P5: Reuse persistent AVPacket, AVFrame, and resample scratch buffer across tracks */
    AVPacket *pkt = av_packet_alloc();
    AVFrame  *fr  = av_frame_alloc();
    uint8_t  *buf = NULL;
    int       bufcap = 0;
    float    *os_buf = NULL;
    int       os_cap = 0;

    for (;;) {
        pthread_mutex_lock(&g_eng.mu);
        g_eng.dec_busy = 0;
        pthread_cond_broadcast(&g_eng.cv_dec_idle);
        while (!g_eng.quit && (!g_eng.req_pending || g_eng.audio_reopening)) {
            pthread_cond_wait(&g_eng.cv_cmd, &g_eng.mu);
        }
        if (g_eng.quit) {
            pthread_mutex_unlock(&g_eng.mu);
            break;
        }
        g_eng.req_pending = 0;
        g_eng.dec_busy = 1;
        int gen = g_eng.generation, pos = g_eng.req_pos;
        double seek = g_eng.req_seek;
        int exact = g_eng.req_exact;
        g_eng.req_exact = 0;
        pthread_mutex_unlock(&g_eng.mu);

        if (!pkt || !fr) continue;

        int fails = 0;
        int fresh = 1;                      /* the requested track, not a gapless follower */
        for (;;) {
            pthread_mutex_lock(&g_eng.mu);
            g_eng.dec_pos = pos;
            pthread_mutex_unlock(&g_eng.mu);

            int r = decode_track(gen, &pos, seek, exact, fresh, pkt, fr, &buf, &bufcap, &os_buf, &os_cap);
            seek = 0;
            exact = 0;
            fresh = 0;
            if (r == 0) break;
            fails = r < 0 ? fails + 1 : 0;

            pthread_mutex_lock(&g_eng.mu);
            int np = (gen != g_eng.generation || g_eng.audio_reopening)
                         ? -2
                         : engine_next_pos_locked(g_eng.dec_pos);
            if (np >= 0 && fails >= g_eng.norder) np = -1;
            if (np == -1) g_eng.dec_finished = 1;
            pthread_mutex_unlock(&g_eng.mu);
            if (np < 0) break;
            pos = np;
        }
    }

    free(os_buf);
    free(buf);
    if (pkt) av_packet_free(&pkt);
    if (fr)  av_frame_free(&fr);
    return NULL;
}
