/*
 * Gapless Hi-Res audio engine core for SonataBrick:
 * - Lifecycle (engine_init / engine_shutdown / engine_reset / engine_resize)
 * - Queue management & transport control
 * - Real-time SDL audio callback delegating to audio_ring + audio_dsp
 * - Diagnostics & sleep-timer boundary stop
 */
#define _GNU_SOURCE
#include "engine_internal.h"
#include "library.h"
#include "brick_ipc.h"
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

EngineState g_eng = {
    .out_rate            = DEFAULT_OUT_RATE,
    .out_format          = AUDIO_S16SYS,
    .out_bytes_per_frame = 4,
    .out_hw_bits         = 16,
    .out_direct_hw       = 0,
    .ring_cap_frames     = RING_CAP_FRAMES,
    .ring_wake_low       = RING_CAP_FRAMES / 4,
    .mu                  = PTHREAD_MUTEX_INITIALIZER,
    .dev_mu              = PTHREAD_MUTEX_INITIALIZER,
    .env_mu              = PTHREAD_MUTEX_INITIALIZER,
    .cv_space            = PTHREAD_COND_INITIALIZER,
    .cv_cmd              = PTHREAD_COND_INITIALIZER,
    .cv_dec_idle         = PTHREAD_COND_INITIALIZER,
    .paused              = 1,
    .repeat_mode         = 1,
    .dbg_fill_min        = 1 << 30,
    .period_frames       = 4096,
};

volatile int g_track_changed;

int64_t engine_now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000;
}

/* R4: g_eng.mu MUST be held; cv_space uses CLOCK_MONOTONIC */
void engine_wait_space_locked(int ms) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    pthread_cond_timedwait(&g_eng.cv_space, &g_eng.mu, &ts);
}

/* ---------- real-time audio callback ---------- */

void engine_audio_cb(void *ud, Uint8 *stream, int len) {
    static __thread int rt_done = 0;
    if (!rt_done) {
        rt_done = 1;
        /* Keep Bluetooth writer (ud != NULL) at SCHED_OTHER so it never starves bluealsa */
        if (ud == NULL) {
            struct sched_param sp;
            sp.sched_priority = 20;
            if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp)) {}
        }
    }

    int64_t t0 = engine_now_us();
    pthread_mutex_lock(&g_eng.mu);
    int bpf = g_eng.out_bytes_per_frame;
    SDL_AudioFormat fmt = g_eng.out_format;
    int hw_bits = g_eng.out_hw_bits;
    unsigned int native_dsd_fmt = g_eng.out_native_dsd_fmt;
    int rate = g_eng.out_rate;
    int cap = g_eng.ring_cap_frames;
    /* Paused and faded out: plain silence and nothing else, as cheap as a paused device. */
    if (g_eng.paused && !g_eng.audio_reopening && g_eng.fade.g <= 0.0f && native_dsd_fmt == 0u) {
        g_eng.dbg_last_us = 0;
        pthread_mutex_unlock(&g_eng.mu);
        memset(stream, 0, (size_t)len);
        return;
    }
    int want = (bpf > 0) ? (len / bpf) : 0;
    float *cb_f32 = g_eng.cb_f32_buf;
    int cb_cap = g_eng.cb_f32_cap;

    int64_t period_us = (rate > 0) ? ((int64_t)want * 1000000LL / rate) : 40000LL;
    if (g_eng.dbg_last_us && t0 - g_eng.dbg_last_us > period_us * 3 / 2 && g_eng.dbg_grace <= 0) {
        int late = (int)((t0 - g_eng.dbg_last_us) / 1000);
        g_eng.dbg_late++;
        if (late > g_eng.dbg_late_max) g_eng.dbg_late_max = late;
    }
    g_eng.dbg_last_us = t0;

    int lw = (int)((engine_now_us() - t0) / 1000);
    if (lw >= 3) {
        g_eng.dbg_lockwait++;
        if (lw > g_eng.dbg_lock_max) g_eng.dbg_lock_max = lw;
    }

    int was_muted = (g_eng.paused || g_eng.audio_reopening) ? 1 : 0;
    int avail = (int)(g_eng.wr_pos - g_eng.rd_pos);
    int max_n = (cb_f32 && cb_cap > 0) ? (want < cb_cap ? want : cb_cap) : 0;
    int n = was_muted ? 0 : (avail < max_n ? avail : max_n);
    /* A pause keeps consuming just long enough to fade out (PCM only). */
    if (g_eng.paused && !g_eng.audio_reopening && native_dsd_fmt == 0u &&
        !(g_eng.cur_valid && g_eng.cur.is_dop)) {
        int left = ba_fade_frames_left(&g_eng.fade, rate);
        if (g_eng.nmarks > 0 && g_eng.marks[0].frame - g_eng.rd_pos < left) {
            left = (int)(g_eng.marks[0].frame - g_eng.rd_pos);   /* never into the next track */
        }
        n = avail < max_n ? avail : max_n;
        if (n > left) n = left > 0 ? left : 0;
    }
    if (g_eng.dbg_grace > 0) {
        g_eng.dbg_grace--;
    } else if (!was_muted) {
        if (avail < g_eng.dbg_fill_min) g_eng.dbg_fill_min = avail;
        if (n < want && g_eng.cur_valid && !(g_eng.dec_finished && avail == 0)) {
            g_eng.dbg_underruns++;
            __atomic_add_fetch(&g_eng.underruns_total, 1u, __ATOMIC_RELAXED);
        }
    }

    int64_t rd_before = g_eng.rd_pos;
    if (n > 0) {
        n = ring_read_locked(cb_f32, n, cap);
    }
    if (n < want) {
        if (native_dsd_fmt != 0u) {
            os_fill_native_dsd_silence(stream + (size_t)n * (size_t)bpf, want - n, bpf);
        } else {
            memset(stream + (size_t)n * (size_t)bpf, 0, (size_t)(want - n) * (size_t)bpf);
        }
    }

    /* Snapshot outgoing track metadata so sleep-timer boundary cuts still process the tail
     * with the outgoing track's DoP/dither/ReplayGain flags instead of the next track's. */
    Mark out_cur = g_eng.cur;
    int out_cur_valid = g_eng.cur_valid;
    int stop_hit = 0;
    while (g_eng.nmarks > 0 && g_eng.marks[0].frame <= g_eng.rd_pos) {
        if (g_eng.cur_valid && g_eng.sleep_stop_mode > 0) {
            int boundary = (g_eng.sleep_stop_mode == 1);
            if (!boundary && g_eng.sleep_stop_mode == 2 &&
                g_eng.marks[0].song >= 0 && g_eng.marks[0].song < g_nsongs) {
                if (strcasecmp(g_songs[g_eng.marks[0].song].album, g_eng.sleep_stop_album) != 0) {
                    boundary = 1;
                }
            }
            if (boundary) {
                int cut = (int)(g_eng.marks[0].frame - rd_before);
                if (cut < 0) cut = 0;
                if (cut > n) cut = n;
                if (cut < want) {
                    if (native_dsd_fmt != 0u) {
                        os_fill_native_dsd_silence(stream + (size_t)cut * (size_t)bpf, want - cut, bpf);
                    } else {
                        memset(stream + (size_t)cut * (size_t)bpf, 0, (size_t)(want - cut) * (size_t)bpf);
                    }
                }
                g_eng.rd_pos = g_eng.marks[0].frame;
                n = cut;
                g_eng.paused = 1;
                g_eng.sleep_stop_mode = 0;
                __atomic_store_n(&g_eng.sleep_stop_fired, 1, __ATOMIC_RELEASE);
                stop_hit = 1;
            }
        }
        g_eng.cur = g_eng.marks[0];
        g_eng.cur_valid = 1;
        memmove(&g_eng.marks[0], &g_eng.marks[1], (size_t)(g_eng.nmarks - 1) * sizeof(Mark));
        g_eng.nmarks--;
        __atomic_store_n(&g_track_changed, 1, __ATOMIC_RELEASE);
        dsp_reset_vu_dyn();
        if (stop_hit) break;
    }

    if (native_dsd_fmt != 0u || g_eng.bt_dev || (g_eng.cur_valid && g_eng.cur.is_dop)) {
        g_eng.fade.g = 0.0f;        /* bit streams are never scaled; Bluetooth stops at once */
    } else {
        int muting = g_eng.paused || g_eng.audio_reopening;
        if (n > 0) ba_fade_run_f32(&g_eng.fade, cb_f32, n, muting ? 0.0f : 1.0f, rate);
        if (muting && (n == 0 || g_eng.rd_pos == g_eng.wr_pos)) g_eng.fade.g = 0.0f;
    }

    g_eng.cb_time_us = t0;
    g_eng.cb_rd = g_eng.rd_pos;
    if (g_eng.dec_finished && !g_eng.ended && g_eng.nmarks == 0 && g_eng.rd_pos == g_eng.wr_pos) {
        g_eng.ended = 1;
        g_eng.paused = 1;
        __atomic_store_n(&g_track_changed, 1, __ATOMIC_RELEASE);
        if (g_eng.sleep_stop_mode > 0) {
            g_eng.sleep_stop_mode = 0;
            __atomic_store_n(&g_eng.sleep_stop_fired, 1, __ATOMIC_RELEASE);
        }
    }

    float cur_rg_gain = 1.0f;
    int src_needs_dither = 0;
    int is_dop = 0;
    int is_native_dsd = (native_dsd_fmt != 0u) ? 1 : 0;
    const Mark *eff_cur = (stop_hit && out_cur_valid) ? &out_cur
                        : (g_eng.cur_valid ? &g_eng.cur : NULL);
    if (eff_cur) {
        src_needs_dither = eff_cur->needs_dither;
        /* Gate DoP/DSD on pre-EOF/pre-boundary was_muted so the final block of a DoP track
         * is NEVER reinterpreted as float PCM (which would emit full-scale digital noise). */
        is_dop = (!was_muted && !is_native_dsd && eff_cur->is_dop && fmt == AUDIO_S32SYS && hw_bits >= 24) ? 1 : 0;
        ReplayGainMode m = engine_get_replaygain_mode();
        if (m == RG_TRACK && eff_cur->rg_track_gain > 0.01f) cur_rg_gain = eff_cur->rg_track_gain;
        else if (m == RG_ALBUM && eff_cur->rg_album_gain > 0.01f) cur_rg_gain = eff_cur->rg_album_gain;
        else if (m == RG_ALBUM && eff_cur->rg_track_gain > 0.01f) cur_rg_gain = eff_cur->rg_track_gain;
    }

    if (n > 0) {
        int wl = g_eng.ring_wake_low;
        int sl = g_eng.ring_soft_limit;
        if (sl > 0 && RING_SOFT_REFILL(sl) < wl) wl = RING_SOFT_REFILL(sl);
        if ((g_eng.wr_pos - g_eng.rd_pos) < wl) pthread_cond_signal(&g_eng.cv_space);
    }
    pthread_mutex_unlock(&g_eng.mu);

    if (is_native_dsd) {
        /* 100% bit-exact ALSA Native DSD passthrough (0x69 balanced idle on mute/underrun) */
        if (!was_muted && n > 0 && cb_f32) {
            if (bpf == RING_BPF) {
                memcpy(stream, cb_f32, (size_t)n * (size_t)RING_BPF);
            } else {
                const uint8_t *src8 = (const uint8_t *)cb_f32;
                for (int i = 0; i < n; i++) {
                    memcpy(stream + (size_t)i * (size_t)bpf, src8 + (size_t)i * (size_t)RING_BPF, (size_t)bpf);
                }
            }
            if (n < want) {
                os_fill_native_dsd_silence(stream + (size_t)n * (size_t)bpf, want - n, bpf);
            }
        } else {
            os_fill_native_dsd_silence(stream, want, bpf);
        }
        dsp_clear_vu();
        return;
    }

    static uint8_t s_dop_marker = 0x05u;
    if (is_dop) {
        /* 100% bit-exact DoP v1.1 passthrough: zero float math, zero EQ/dither/soft-clip */
        if (n > 0 && cb_f32) {
            memcpy(stream, cb_f32, (size_t)n * (size_t)RING_BPF);
            const int32_t *last_pair = (const int32_t *)cb_f32 + (size_t)(n - 1) * 2u;
            uint8_t lm = (uint8_t)(((uint32_t)last_pair[0]) >> 24);
            s_dop_marker = (lm == 0x05u) ? 0xFAu : 0x05u;
        }
        if (n < want) {
            os_fill_dop_silence((int32_t *)(stream + (size_t)n * (size_t)bpf), want - n, &s_dop_marker);
        }
        dsp_clear_vu();
        return;
    }
    s_dop_marker = 0x05u;

    float target_gain = dsp_get_master_gain() * cur_rg_gain;
    dsp_process_block(cb_f32, stream, n, fmt, hw_bits, target_gain, src_needs_dither, 1 /* meters always on */);
}

/* ---------- internal queue & transport helpers ---------- */

int engine_next_pos_locked(int pos) {
    if (g_eng.repeat_mode == 2) return pos;
    if (pos + 1 < g_eng.norder) return pos + 1;
    if (g_eng.repeat_mode == 1) return 0;
    return -1;
}

/* Frames of the old audio a skip or seek may still play while they fade out. */
static int64_t tail_frames_locked(void) {
    if (g_eng.paused || g_eng.audio_reopening || g_eng.bt_dev || !g_eng.ring_buf || !g_eng.cur_valid ||
        g_eng.out_native_dsd_fmt != 0u || g_eng.cur.is_dop || g_eng.cur.is_native_dsd) return 0;
    int64_t keep = (int64_t)g_eng.out_rate * BA_FADE_MS / 1000;
    if (keep > g_eng.wr_pos - g_eng.rd_pos) keep = g_eng.wr_pos - g_eng.rd_pos;
    if (g_eng.nmarks > 0 && keep > g_eng.marks[0].frame - g_eng.rd_pos) {
        keep = g_eng.marks[0].frame - g_eng.rd_pos;
    }
    return keep > 0 ? keep : 0;
}

/* Asks the decoder for a new position. The caller decides what stays in the ring. */
static void request_locked(int pos, double seek, int keep_pause) {
    __atomic_store_n(&g_eng.generation, g_eng.generation + 1, __ATOMIC_RELEASE);
    g_eng.dbg_grace = 12;
    g_eng.nmarks = 0;
    g_eng.req_pending = 1;
    g_eng.req_pos = pos;
    g_eng.req_seek = seek;
    g_eng.req_exact = 0;
    g_eng.ring_soft_limit = 0;
    if (!keep_pause) g_eng.paused = 0;
    g_eng.ended = 0;
    g_eng.dec_finished = 0;
    pthread_cond_signal(&g_eng.cv_cmd);
    pthread_cond_broadcast(&g_eng.cv_space);
}

void engine_play_locked(int pos, double seek, int keep_pause) {
    int64_t keep = tail_frames_locked();
    if (keep > 0) {
        ba_fade_ring_tail(g_eng.ring_buf, g_eng.ring_cap_frames, g_eng.rd_pos, keep);
        g_eng.wr_pos = g_eng.rd_pos + keep;       /* the new audio follows the faded tail */
    } else {
        g_eng.rd_pos = g_eng.wr_pos;
    }
    request_locked(pos, seek, keep_pause);
}

/* Fades out and waits for it to reach the output, before the device is closed or the
 * ring is thrown away. Leaves the engine paused. g_eng.mu MUST NOT be held. */
void engine_fade_out_wait(void) {
    pthread_mutex_lock(&g_eng.mu);
    int audible = !g_eng.paused && !g_eng.audio_reopening && g_eng.fade.g > 0.0f;
    int rate = g_eng.out_rate, period = g_eng.period_frames;
    g_eng.paused = 1;
    pthread_mutex_unlock(&g_eng.mu);
    if (!audible || rate <= 0) return;
    for (int i = 0; i < 40; i++) {
        pthread_mutex_lock(&g_eng.mu);
        float g = g_eng.fade.g;
        pthread_mutex_unlock(&g_eng.mu);
        if (g <= 0.0f) break;
        usleep(5000);
    }
    int64_t us = (int64_t)period * 1000000LL / rate;    /* let the faded block play */
    usleep((useconds_t)(us > 100000 ? 100000 : us));
}

void engine_apply_pause(void) {
    /* Consistent lock order (dev_mu -> mu) eliminates pause/unpause TOCTOU inversion */
    pthread_mutex_lock(&g_eng.dev_mu);
    pthread_mutex_lock(&g_eng.mu);
    int p = g_eng.paused;
    pthread_mutex_unlock(&g_eng.mu);

    if (g_eng.dsd_dev) os_alsa_dsd_pause(g_eng.dsd_dev, p);
    if (g_eng.bt_dev)  os_alsa_bt_pause(g_eng.bt_dev, p);
    /* The SDL device keeps running while paused: the callback fades out and then writes
     * silence. Pausing it here would cut the audio off before the fade. */
    if (g_eng.dev && !p) SDL_PauseAudioDevice(g_eng.dev, 0);
    pthread_mutex_unlock(&g_eng.dev_mu);
}

int engine_find_pos_locked(int song) {
    for (int i = 0; i < g_eng.norder; i++) {
        if (g_eng.order[i] == song) return i;
    }
    return 0;
}

static void shuffle_order_locked(void) {
    for (int i = g_eng.norder - 1; i > 0; i--) {
        int j = rand() % (i + 1);
        int t = g_eng.order[i];
        g_eng.order[i] = g_eng.order[j];
        g_eng.order[j] = t;
    }
}

static int ensure_queue_cap_locked(int need) {
    if (need <= 0) need = 1;
    if (need <= g_eng.queue_cap && g_eng.order && g_eng.base) return 1;
    int ncap = g_eng.queue_cap > 0 ? g_eng.queue_cap : 64;
    while (ncap < need) ncap = (ncap < (1 << 20)) ? (ncap * 2) : need;
    int *no = realloc(g_eng.order, (size_t)ncap * sizeof(int));
    if (!no) return 0;
    g_eng.order = no;
    int *nb = realloc(g_eng.base, (size_t)ncap * sizeof(int));
    if (!nb) return 0;
    g_eng.base = nb;
    g_eng.queue_cap = ncap;
    return 1;
}

static int set_base_locked(const int *songs, int n) {
    if (!songs) n = g_nsongs;
    if (n <= 0) { g_eng.nbase = 0; return 0; }
    if (!ensure_queue_cap_locked(n)) { g_eng.nbase = 0; return 0; }
    if (!songs) {
        for (int i = 0; i < n; i++) g_eng.base[i] = i;
    } else {
        memcpy(g_eng.base, songs, (size_t)n * sizeof(int));
    }
    g_eng.nbase = n;
    return 1;
}

static int order_build_locked(int startpos) {
    if (g_eng.nbase <= 0 || !g_eng.order || !g_eng.base) {
        g_eng.norder = 0;
        return 0;
    }
    if (startpos < 0 || startpos >= g_eng.nbase) startpos = 0;
    g_eng.norder = g_eng.nbase;
    memcpy(g_eng.order, g_eng.base, (size_t)g_eng.norder * sizeof(int));
    if (!g_eng.shuffle_on) return startpos;
    int s = g_eng.order[startpos];
    shuffle_order_locked();
    int j = engine_find_pos_locked(s);
    int t = g_eng.order[0];
    g_eng.order[0] = g_eng.order[j];
    g_eng.order[j] = t;
    return 0;
}

/* ---------- lifecycle ---------- */

int engine_init(void) {
    pthread_mutexattr_t ma;
    pthread_mutexattr_init(&ma);
    pthread_mutexattr_setprotocol(&ma, PTHREAD_PRIO_INHERIT);
    pthread_mutex_destroy(&g_eng.mu);
    pthread_mutex_init(&g_eng.mu, &ma);
    pthread_mutexattr_destroy(&ma);

    /* R4: Configure cv_space with CLOCK_MONOTONIC so wall-clock jumps cannot stall timed waits */
    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_destroy(&g_eng.cv_space);
    pthread_cond_init(&g_eng.cv_space, &ca);
    pthread_condattr_destroy(&ca);

    srand((unsigned)time(NULL));
    dsp_init();

    g_eng.ring_buf = calloc(1, RING_BYTES);
    if (!g_eng.ring_buf) return -1;

    if (!ensure_queue_cap_locked(g_nsongs ? g_nsongs : 1)) {
        free(g_eng.ring_buf); g_eng.ring_buf = NULL;
        free(g_eng.order);    g_eng.order = NULL;
        free(g_eng.base);     g_eng.base = NULL;
        g_eng.queue_cap = 0;
        return -1;
    }
    memset(&g_eng.audio_cfg, 0, sizeof(g_eng.audio_cfg));
    __atomic_store_n(&g_eng.quit, 0, __ATOMIC_RELEASE);
    g_eng.dec_thr_started = 0;

    BiPlayerState peer_ps;
    int peer_active = (bi_player_get_active(&peer_ps) == 1 && peer_ps.player != BI_PLAYER_SONATA);
    if (peer_active && peer_ps.status == BI_PLAY_PLAYING) {
        fprintf(stderr, "[AUDIO] Deferred open: competing player (%d) active\n", (int)peer_ps.player);
    } else {
        pthread_mutex_lock(&g_eng.dev_mu);
        int rc = device_open_audio_locked(&g_eng.audio_cfg, DEFAULT_OUT_RATE, 0u, 1);
        pthread_mutex_unlock(&g_eng.dev_mu);
        if (rc < 0) {
            if (peer_active) {
                fprintf(stderr, "[AUDIO] Deferred open after EBUSY while peer player exists\n");
            } else {
                free(g_eng.ring_buf); g_eng.ring_buf = NULL;
                free(g_eng.order);    g_eng.order = NULL;
                free(g_eng.base);     g_eng.base = NULL;
                g_eng.queue_cap = 0;
                return -1;
            }
        }
    }

    if (pthread_create(&g_eng.dec_thr, NULL, decoder_main, NULL) != 0) {
        pthread_mutex_lock(&g_eng.dev_mu);
        if (g_eng.dsd_dev) { os_alsa_dsd_close(g_eng.dsd_dev); g_eng.dsd_dev = NULL; }
        if (g_eng.bt_dev)  { os_alsa_bt_close(g_eng.bt_dev);   g_eng.bt_dev = NULL; }
        if (g_eng.dev) { SDL_CloseAudioDevice(g_eng.dev); g_eng.dev = 0; }
        pthread_mutex_unlock(&g_eng.dev_mu);
        free(g_eng.cb_f32_buf); g_eng.cb_f32_buf = NULL; g_eng.cb_f32_cap = 0;
        free(g_eng.ring_buf); g_eng.ring_buf = NULL;
        free(g_eng.order);    g_eng.order = NULL;
        free(g_eng.base);     g_eng.base = NULL;
        g_eng.queue_cap = 0;
        return -1;
    }
    g_eng.dec_thr_started = 1;
    return 0;
}

void engine_shutdown(void) {
    engine_fade_out_wait();
    pthread_mutex_lock(&g_eng.mu);
    __atomic_store_n(&g_eng.quit, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_eng.generation, g_eng.generation + 1, __ATOMIC_RELEASE);
    pthread_cond_broadcast(&g_eng.cv_cmd);
    pthread_cond_broadcast(&g_eng.cv_space);
    pthread_mutex_unlock(&g_eng.mu);

    if (g_eng.dec_thr_started) {
        pthread_join(g_eng.dec_thr, NULL);
        g_eng.dec_thr_started = 0;
    }

    pthread_mutex_lock(&g_eng.dev_mu);
    if (g_eng.dsd_dev) { os_alsa_dsd_close(g_eng.dsd_dev); g_eng.dsd_dev = NULL; }
    if (g_eng.bt_dev)  { os_alsa_bt_close(g_eng.bt_dev);   g_eng.bt_dev = NULL; }
    if (g_eng.dev) { SDL_CloseAudioDevice(g_eng.dev); g_eng.dev = 0; }
    pthread_mutex_unlock(&g_eng.dev_mu);

    free(g_eng.cb_f32_buf); g_eng.cb_f32_buf = NULL; g_eng.cb_f32_cap = 0;
    free(g_eng.ring_buf); g_eng.ring_buf = NULL;
    free(g_eng.order);    g_eng.order = NULL;
    free(g_eng.base);     g_eng.base = NULL;
    g_eng.queue_cap = 0;
}

int engine_has_open_device(void) {
    pthread_mutex_lock(&g_eng.dev_mu);
    int has = (g_eng.dev != 0 || g_eng.dsd_dev != NULL || g_eng.bt_dev != NULL) ? 1 : 0;
    pthread_mutex_unlock(&g_eng.dev_mu);
    return has;
}

void engine_suspend_audio(void) {
    engine_fade_out_wait();
    pthread_mutex_lock(&g_eng.mu);
    g_eng.paused = 1;
    __atomic_store_n(&g_eng.audio_reopening, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_eng.generation, g_eng.generation + 1, __ATOMIC_RELEASE);
    pthread_cond_broadcast(&g_eng.cv_space);
    pthread_cond_broadcast(&g_eng.cv_cmd);
    while (g_eng.dec_busy) {
        pthread_cond_wait(&g_eng.cv_dec_idle, &g_eng.mu);
    }
    pthread_mutex_unlock(&g_eng.mu);

    pthread_mutex_lock(&g_eng.dev_mu);
    if (g_eng.dsd_dev) { os_alsa_dsd_close(g_eng.dsd_dev); g_eng.dsd_dev = NULL; }
    if (g_eng.bt_dev)  { os_alsa_bt_close(g_eng.bt_dev);   g_eng.bt_dev = NULL; }
    if (g_eng.dev)     { SDL_PauseAudioDevice(g_eng.dev, 1); SDL_CloseAudioDevice(g_eng.dev); g_eng.dev = 0; }
    pthread_mutex_unlock(&g_eng.dev_mu);

    pthread_mutex_lock(&g_eng.mu);
    __atomic_store_n(&g_eng.audio_reopening, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_eng.mu);
}

/* R5: Wait on cv_dec_idle so the decoder thread has completely stopped accessing
 * queue arrays and g_songs before returning (e.g., prior to library rescan). */
void engine_reset(void) {
    engine_fade_out_wait();
    pthread_mutex_lock(&g_eng.mu);
    __atomic_store_n(&g_eng.generation, g_eng.generation + 1, __ATOMIC_RELEASE);
    g_eng.req_pending = 0;
    g_eng.paused = 1;
    pthread_cond_broadcast(&g_eng.cv_space);
    pthread_cond_broadcast(&g_eng.cv_cmd);
    while (g_eng.dec_busy) {
        pthread_cond_wait(&g_eng.cv_dec_idle, &g_eng.mu);
    }
    g_eng.rd_pos = g_eng.wr_pos = 0;
    g_eng.nmarks = 0;
    g_eng.cur_valid = 0;
    g_eng.norder = 0;
    g_eng.nbase = 0;
    g_eng.dec_pos = 0;
    g_eng.ended = 0;
    g_eng.dec_finished = 0;
    g_eng.sleep_stop_mode = 0;
    g_eng.sleep_stop_album[0] = '\0';
    __atomic_store_n(&g_eng.sleep_stop_fired, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_eng.mu);

    dsp_reset_state();
    engine_apply_pause();
}

void engine_resize(void) {
    pthread_mutex_lock(&g_eng.mu);
    ensure_queue_cap_locked(g_nsongs ? g_nsongs : 1);
    pthread_mutex_unlock(&g_eng.mu);
}

/* ---------- public transport & queue API ---------- */

void engine_start_queue_seek(const int *songs, int n, int startpos, double seek) {
    pthread_mutex_lock(&g_eng.mu);
    if ((!songs && g_nsongs <= 0) || (songs && n <= 0)) {
        pthread_mutex_unlock(&g_eng.mu);
        return;
    }
    set_base_locked(songs, n);
    if (g_eng.nbase <= 0) {
        pthread_mutex_unlock(&g_eng.mu);
        return;
    }
    if (startpos < 0 || startpos >= g_eng.nbase) startpos = 0;
    int pos = order_build_locked(startpos);
    engine_play_locked(pos, seek, 0);
    pthread_mutex_unlock(&g_eng.mu);
    engine_apply_pause();
}

void engine_start_queue(const int *songs, int n, int startpos) {
    engine_start_queue_seek(songs, n, startpos, 0.0);
}

void engine_set_modes(int shuffle, int repeat) {
    pthread_mutex_lock(&g_eng.mu);
    g_eng.shuffle_on = shuffle != 0;
    g_eng.repeat_mode = ((repeat % 3) + 3) % 3;
    pthread_mutex_unlock(&g_eng.mu);
}

int engine_shuffle_queue(const int *songs, int n) {
    pthread_mutex_lock(&g_eng.mu);
    if ((!songs && g_nsongs <= 0) || (songs && n <= 0)) {
        pthread_mutex_unlock(&g_eng.mu);
        return -1;
    }
    set_base_locked(songs, n);
    if (g_eng.nbase <= 0) {
        pthread_mutex_unlock(&g_eng.mu);
        return -1;
    }
    g_eng.shuffle_on = 1;
    int pos = order_build_locked(rand() % g_eng.nbase);
    int song = g_eng.order[pos];
    engine_play_locked(pos, 0, 0);
    pthread_mutex_unlock(&g_eng.mu);
    engine_apply_pause();
    return song;
}

int engine_get_queue(int *out_songs, int max, int *out_cur_idx) {
    pthread_mutex_lock(&g_eng.mu);
    int n = g_eng.norder;
    int cur_idx = -1;
    if (n > 0) {
        if (g_eng.req_pending && g_eng.req_pos >= 0 && g_eng.req_pos < n) cur_idx = g_eng.req_pos;
        else if (g_eng.cur_valid) cur_idx = engine_find_pos_locked(g_eng.cur.song);
        else if (g_eng.dec_pos >= 0 && g_eng.dec_pos < n) cur_idx = g_eng.dec_pos;
    }
    int copy_n = (out_songs && max > 0) ? (n < max ? n : max) : 0;
    if (copy_n > 0) memcpy(out_songs, g_eng.order, (size_t)copy_n * sizeof(int));
    if (out_cur_idx) *out_cur_idx = cur_idx;
    pthread_mutex_unlock(&g_eng.mu);
    return n;
}

int engine_get_queue_all(int **out_songs, int *out_cur_idx) {
    if (!out_songs) return 0;
    *out_songs = NULL;
    if (out_cur_idx) *out_cur_idx = -1;
    pthread_mutex_lock(&g_eng.mu);
    int n = g_eng.norder;
    int cur_idx = -1;
    if (n > 0) {
        if (g_eng.req_pending && g_eng.req_pos >= 0 && g_eng.req_pos < n) cur_idx = g_eng.req_pos;
        else if (g_eng.cur_valid) cur_idx = engine_find_pos_locked(g_eng.cur.song);
        else if (g_eng.dec_pos >= 0 && g_eng.dec_pos < n) cur_idx = g_eng.dec_pos;
        int *buf = malloc((size_t)n * sizeof(int));
        if (buf) {
            memcpy(buf, g_eng.order, (size_t)n * sizeof(int));
            *out_songs = buf;
        } else {
            n = 0;
            cur_idx = -1;
        }
    }
    if (out_cur_idx) *out_cur_idx = cur_idx;
    pthread_mutex_unlock(&g_eng.mu);
    return n;
}

static int engine_cur_order_pos_locked(void) {
    if (g_eng.norder <= 0) return -1;
    if (g_eng.req_pending && g_eng.req_pos >= 0 && g_eng.req_pos < g_eng.norder) return g_eng.req_pos;
    if (g_eng.cur_valid) return engine_find_pos_locked(g_eng.cur.song);
    if (g_eng.dec_pos >= 0 && g_eng.dec_pos < g_eng.norder) return g_eng.dec_pos;
    return 0;
}

int engine_queue_insert_next(int song_idx) {
    pthread_mutex_lock(&g_eng.mu);
    if (song_idx < 0 || song_idx >= g_nsongs || g_eng.norder <= 0) {
        pthread_mutex_unlock(&g_eng.mu);
        return -1;
    }
    int need = (g_eng.norder > g_eng.nbase ? g_eng.norder : g_eng.nbase) + 1;
    if (!ensure_queue_cap_locked(need)) {
        pthread_mutex_unlock(&g_eng.mu);
        return -1;
    }
    int cur = engine_cur_order_pos_locked();
    int ins = cur + 1;
    if (ins < 0) ins = 0;
    if (ins > g_eng.norder) ins = g_eng.norder;
    if (ins < g_eng.norder) {
        memmove(&g_eng.order[ins + 1], &g_eng.order[ins], (size_t)(g_eng.norder - ins) * sizeof(int));
    }
    g_eng.order[ins] = song_idx;
    g_eng.norder++;
    if (g_eng.req_pending && g_eng.req_pos >= ins) g_eng.req_pos++;
    if (g_eng.dec_pos >= ins) g_eng.dec_pos++;
    g_eng.base[g_eng.nbase++] = song_idx;
    pthread_mutex_unlock(&g_eng.mu);
    return ins;
}

int engine_queue_append(int song_idx) {
    pthread_mutex_lock(&g_eng.mu);
    if (song_idx < 0 || song_idx >= g_nsongs || g_eng.norder <= 0) {
        pthread_mutex_unlock(&g_eng.mu);
        return -1;
    }
    int need = (g_eng.norder > g_eng.nbase ? g_eng.norder : g_eng.nbase) + 1;
    if (!ensure_queue_cap_locked(need)) {
        pthread_mutex_unlock(&g_eng.mu);
        return -1;
    }
    int pos = g_eng.norder;
    g_eng.order[g_eng.norder++] = song_idx;
    g_eng.base[g_eng.nbase++] = song_idx;
    pthread_mutex_unlock(&g_eng.mu);
    return pos;
}

int engine_queue_move(int from_idx, int to_idx) {
    pthread_mutex_lock(&g_eng.mu);
    if (from_idx < 0 || from_idx >= g_eng.norder || to_idx < 0 || to_idx >= g_eng.norder || from_idx == to_idx) {
        pthread_mutex_unlock(&g_eng.mu);
        return -1;
    }
    int val = g_eng.order[from_idx];
    if (from_idx < to_idx) {
        memmove(&g_eng.order[from_idx], &g_eng.order[from_idx + 1], (size_t)(to_idx - from_idx) * sizeof(int));
        if (g_eng.dec_pos == from_idx) g_eng.dec_pos = to_idx;
        else if (g_eng.dec_pos > from_idx && g_eng.dec_pos <= to_idx) g_eng.dec_pos--;
        if (g_eng.req_pending) {
            if (g_eng.req_pos == from_idx) g_eng.req_pos = to_idx;
            else if (g_eng.req_pos > from_idx && g_eng.req_pos <= to_idx) g_eng.req_pos--;
        }
    } else {
        memmove(&g_eng.order[to_idx + 1], &g_eng.order[to_idx], (size_t)(from_idx - to_idx) * sizeof(int));
        if (g_eng.dec_pos == from_idx) g_eng.dec_pos = to_idx;
        else if (g_eng.dec_pos >= to_idx && g_eng.dec_pos < from_idx) g_eng.dec_pos++;
        if (g_eng.req_pending) {
            if (g_eng.req_pos == from_idx) g_eng.req_pos = to_idx;
            else if (g_eng.req_pos >= to_idx && g_eng.req_pos < from_idx) g_eng.req_pos++;
        }
    }
    g_eng.order[to_idx] = val;
    /* Keep unshuffled base in sync with manual order when shuffle is off */
    if (!g_eng.shuffle_on && g_eng.nbase == g_eng.norder) {
        memcpy(g_eng.base, g_eng.order, (size_t)g_eng.norder * sizeof(int));
    }
    pthread_mutex_unlock(&g_eng.mu);
    return 0;
}

int engine_queue_remove(int order_idx) {
    pthread_mutex_lock(&g_eng.mu);
    if (order_idx < 0 || order_idx >= g_eng.norder) {
        pthread_mutex_unlock(&g_eng.mu);
        return -1;
    }
    int cur = engine_cur_order_pos_locked();
    int removed_cur = (order_idx == cur);
    int removed_song = g_eng.order[order_idx];
    if (order_idx + 1 < g_eng.norder) {
        memmove(&g_eng.order[order_idx], &g_eng.order[order_idx + 1],
                (size_t)(g_eng.norder - order_idx - 1) * sizeof(int));
    }
    g_eng.norder--;
    /* Remove one matching entry from base if present */
    for (int i = 0; i < g_eng.nbase; i++) {
        if (g_eng.base[i] == removed_song) {
            if (i + 1 < g_eng.nbase) {
                memmove(&g_eng.base[i], &g_eng.base[i + 1], (size_t)(g_eng.nbase - i - 1) * sizeof(int));
            }
            g_eng.nbase--;
            break;
        }
    }
    if (g_eng.norder <= 0) {
        g_eng.dec_pos = 0;
        g_eng.req_pending = 0;
        g_eng.ended = 1;
        g_eng.paused = 1;
    } else if (removed_cur) {
        int next_pos = (order_idx < g_eng.norder) ? order_idx : 0;
        engine_play_locked(next_pos, 0.0, g_eng.paused);
    } else {
        if (g_eng.dec_pos > order_idx) g_eng.dec_pos--;
        if (g_eng.req_pending && g_eng.req_pos > order_idx) g_eng.req_pos--;
    }
    pthread_mutex_unlock(&g_eng.mu);
    if (removed_cur) engine_apply_pause();
    return 0;
}

void engine_jump_queue(int order_idx) {
    pthread_mutex_lock(&g_eng.mu);
    if (order_idx >= 0 && order_idx < g_eng.norder) {
        engine_play_locked(order_idx, 0.0, 0);
    }
    pthread_mutex_unlock(&g_eng.mu);
    engine_apply_pause();
}

int engine_get_target_song(void) {
    pthread_mutex_lock(&g_eng.mu);
    int s = -1;
    if (g_eng.req_pending && g_eng.req_pos >= 0 && g_eng.req_pos < g_eng.norder) {
        s = g_eng.order[g_eng.req_pos];
    } else if (g_eng.cur_valid) {
        s = g_eng.cur.song;
    }
    pthread_mutex_unlock(&g_eng.mu);
    return s;
}

void engine_set_pause(int p) {
    pthread_mutex_lock(&g_eng.mu);
    if (!p && g_eng.ended && g_eng.cur_valid) {
        engine_play_locked(engine_find_pos_locked(g_eng.cur.song), 0, 0);
    } else {
        g_eng.paused = p;
    }
    p = g_eng.paused;
    if (p) {
        dsp_clear_vu();
    } else {
        /* Wake decoder if it was blocked on cv_space while paused ahead of a rate switch */
        pthread_cond_broadcast(&g_eng.cv_space);
    }
    pthread_mutex_unlock(&g_eng.mu);
    engine_apply_pause();
}

void engine_pause_silent(void) {
    pthread_mutex_lock(&g_eng.mu);
    g_eng.paused = 1;
    g_eng.fade.g = 0.0f;
    dsp_clear_vu();
    pthread_mutex_unlock(&g_eng.mu);
    engine_apply_pause();
}

void engine_toggle_pause(void) {
    pthread_mutex_lock(&g_eng.mu);
    int p = !g_eng.paused;
    pthread_mutex_unlock(&g_eng.mu);
    engine_set_pause(p);
}

void engine_next(void) {
    pthread_mutex_lock(&g_eng.mu);
    if (g_eng.norder) {
        int cs = g_eng.cur_valid ? g_eng.cur.song : g_eng.order[g_eng.dec_pos];
        engine_play_locked((engine_find_pos_locked(cs) + 1) % g_eng.norder, 0, 0);
    }
    pthread_mutex_unlock(&g_eng.mu);
    engine_apply_pause();
}

void engine_prev(void) {
    pthread_mutex_lock(&g_eng.mu);
    if (g_eng.norder) {
        int cs = g_eng.cur_valid ? g_eng.cur.song : g_eng.order[g_eng.dec_pos];
        int p = engine_find_pos_locked(cs);
        double el = g_eng.cur_valid
                        ? g_eng.cur.offset + (double)(g_eng.rd_pos - g_eng.cur.frame) / (double)g_eng.out_rate
                        : 0;
        engine_play_locked(el > 3.0 ? p : (p - 1 + g_eng.norder) % g_eng.norder, 0, 0);
    }
    pthread_mutex_unlock(&g_eng.mu);
    engine_apply_pause();
}

void engine_seek(double delta) {
    pthread_mutex_lock(&g_eng.mu);
    if (!g_eng.cur_valid || !g_eng.norder) {
        pthread_mutex_unlock(&g_eng.mu);
        return;
    }
    double el = g_eng.cur.offset + (double)(g_eng.rd_pos - g_eng.cur.frame) / (double)g_eng.out_rate;
    double t = el + delta;
    if (t < 0) t = 0;
    if (g_eng.cur.dur > 0 && t > g_eng.cur.dur - 1.0) {
        pthread_mutex_unlock(&g_eng.mu);
        engine_next();
        return;
    }

    if (ring_try_seek_locked(t)) {
        pthread_mutex_unlock(&g_eng.mu);
        return;
    }

    engine_play_locked(engine_find_pos_locked(g_eng.cur.song), t, 1);
    g_eng.cur.offset = t;
    g_eng.cur.frame = g_eng.rd_pos;
    pthread_mutex_unlock(&g_eng.mu);
}

#define RERENDER_KEEP_MS 120   /* old audio still played while the new render starts */
#define RERENDER_FADE_MS 12    /* fade-out at its end; the new render fades in as long */

/* Re-decode from the play position so switching decoder-side processing on (Tube H2, which
 * runs before SoC oversampling) is heard now instead of after the audio already buffered
 * in the ring. Unlike a seek it is declicked: the next ~120 ms already in the ring keep
 * playing and fade out over 12 ms, and the new render starts exactly where they end
 * (req_exact) with a 12 ms fade-in. DSD tracks are left alone. */
void engine_rerender_current(void) {
    pthread_mutex_lock(&g_eng.mu);
    int rate = g_eng.out_rate;
    if (!g_eng.cur_valid || !g_eng.norder || g_eng.ended || rate <= 0 || !g_eng.ring_buf ||
        g_eng.audio_reopening || g_eng.cur.is_dop || g_eng.cur.is_native_dsd ||
        g_eng.out_native_dsd_fmt != 0u) {
        pthread_mutex_unlock(&g_eng.mu);
        return;
    }
    int64_t keep = g_eng.paused ? 0 : (int64_t)rate * RERENDER_KEEP_MS / 1000;
    int64_t avail = g_eng.wr_pos - g_eng.rd_pos;
    if (keep > avail) keep = avail;
    if (g_eng.nmarks > 0 && g_eng.marks[0].frame - g_eng.rd_pos < keep) {
        keep = g_eng.marks[0].frame - g_eng.rd_pos;   /* never keep audio of the next track */
    }
    if (keep < 0) keep = 0;
    int64_t fade = (int64_t)rate * RERENDER_FADE_MS / 1000;
    if (fade > keep) fade = keep;
    int cap = g_eng.ring_cap_frames;
    for (int64_t i = 0; i < fade; i++) {
        int64_t p = g_eng.rd_pos + keep - fade + i;
        float g = (float)(fade - 1 - i) / (float)fade;
        float *s = g_eng.ring_buf + (size_t)(p & (cap - 1)) * 2u;
        s[0] *= g;
        s[1] *= g;
    }
    double t = g_eng.cur.offset + (double)(g_eng.rd_pos + keep - g_eng.cur.frame) / (double)rate;
    if (t < 0) t = 0;
    int song = g_eng.cur.song;
    int64_t rd = g_eng.rd_pos;
    g_eng.wr_pos = rd + keep;                 /* drop the rest, still play the faded part */
    request_locked(engine_find_pos_locked(song), t, 1);
    g_eng.req_exact = 1;
    pthread_mutex_unlock(&g_eng.mu);
}

void engine_set_ring_soft_limit(int frames) {
    pthread_mutex_lock(&g_eng.mu);
    if (frames < 0) frames = 0;
    if (g_eng.ring_soft_limit != frames) {
        g_eng.ring_soft_limit = frames;
        pthread_cond_broadcast(&g_eng.cv_space);
    }
    pthread_mutex_unlock(&g_eng.mu);
}

void engine_toggle_shuffle(void) {
    pthread_mutex_lock(&g_eng.mu);
    g_eng.shuffle_on = !g_eng.shuffle_on;
    if (g_eng.norder > 0 && g_eng.nbase > 0 && g_eng.order && g_eng.base) {
        int anchor = g_eng.cur_valid
                         ? g_eng.cur.song
                         : ((g_eng.dec_pos >= 0 && g_eng.dec_pos < g_eng.norder)
                                ? g_eng.order[g_eng.dec_pos]
                                : g_eng.order[0]);
        g_eng.norder = g_eng.nbase;
        memcpy(g_eng.order, g_eng.base, (size_t)g_eng.norder * sizeof(int));
        if (g_eng.shuffle_on) {
            shuffle_order_locked();
            int j = engine_find_pos_locked(anchor);
            int t = g_eng.order[0];
            g_eng.order[0] = g_eng.order[j];
            g_eng.order[j] = t;
            g_eng.dec_pos = 0;
        } else {
            g_eng.dec_pos = 0;
            for (int i = 0; i < g_eng.nbase; i++) {
                if (g_eng.base[i] == anchor) { g_eng.dec_pos = i; break; }
            }
        }
    }
    pthread_mutex_unlock(&g_eng.mu);
}

void engine_cycle_repeat(void) {
    pthread_mutex_lock(&g_eng.mu);
    g_eng.repeat_mode = (g_eng.repeat_mode + 1) % 3;
    pthread_mutex_unlock(&g_eng.mu);
}

void engine_snapshot(Snap *s) {
    pthread_mutex_lock(&g_eng.mu);
    s->valid = g_eng.cur_valid;
    s->song = g_eng.cur.song;
    s->dur = g_eng.cur.dur;
    double el = g_eng.cur_valid
                    ? g_eng.cur.offset + (double)(g_eng.rd_pos - g_eng.cur.frame) / (double)g_eng.out_rate
                    : 0;
    if (el < 0) el = 0;
    if (g_eng.cur.dur > 0 && el > g_eng.cur.dur) el = g_eng.cur.dur;
    s->elapsed = el;
    s->paused = g_eng.paused;
    s->ended = g_eng.ended;
    s->shuffle = g_eng.shuffle_on;
    s->repeat = g_eng.repeat_mode;
    pthread_mutex_unlock(&g_eng.mu);
}

/* ---------- sleep stop & diagnostics ---------- */

void engine_set_stop_after(int mode, const char *album_name) {
    pthread_mutex_lock(&g_eng.mu);
    g_eng.sleep_stop_mode = (mode >= 0 && mode <= 2) ? mode : 0;
    if (album_name && album_name[0]) {
        snprintf(g_eng.sleep_stop_album, sizeof(g_eng.sleep_stop_album), "%s", album_name);
    } else {
        g_eng.sleep_stop_album[0] = '\0';
    }
    __atomic_store_n(&g_eng.sleep_stop_fired, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_eng.mu);
}

int engine_consume_sleep_stop(void) {
    return __atomic_exchange_n(&g_eng.sleep_stop_fired, 0, __ATOMIC_ACQ_REL);
}

unsigned engine_underruns(void) {
    return __atomic_load_n(&g_eng.underruns_total, __ATOMIC_RELAXED);
}

int engine_diag(char *buf, size_t sz) {
    pthread_mutex_lock(&g_eng.mu);
    int u = g_eng.dbg_underruns;
    int l = g_eng.dbg_late;
    int lw = g_eng.dbg_lockwait;
    if (!u && !l && !lw) {
        pthread_mutex_unlock(&g_eng.mu);
        return 0;
    }
    int lmax = g_eng.dbg_late_max;
    int lwmax = g_eng.dbg_lock_max;
    int fmin = g_eng.dbg_fill_min;
    g_eng.dbg_underruns = g_eng.dbg_late = g_eng.dbg_lockwait = 0;
    g_eng.dbg_late_max = g_eng.dbg_lock_max = 0;
    g_eng.dbg_fill_min = 1 << 30;
    pthread_mutex_unlock(&g_eng.mu);

    snprintf(buf, sz,
             "underruns=%d  late_callbacks=%d (worst %d ms)  lock_waits=%d (worst %d ms)  min_ring_fill=%d frames",
             u, l, lmax, lw, lwmax, fmin);
    return 1;
}
