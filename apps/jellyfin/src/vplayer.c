#define _GNU_SOURCE
#include "vplayer.h"
#include "vplayer_err.h"
#include "cedar_dec.h"
#include "ts_demux.h"
#include "shader.h"
#include "http.h"
#include "jellyfin.h"
#include "brick_ipc.h"
#include "brick_audio.h"
#include "ba_fade.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define VP_DEFAULT_ARATE 44100
#define VP_ARING_FRAMES  (1 << 18) /* ~5.94 s stereo S16LE @ 44.1k, ~5.46 s @ 48k */
#define VP_VRING_N       12

typedef struct {
    uint8_t *data;
    int      valid;
    int      w;
    int      h;
    int64_t  frame_idx;
    double   pts;
} VFrameSlot;

static pthread_mutex_t mu        = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  cv_vspace;
static pthread_cond_t  cv_aspace;
static int             cv_inited = 0;

static int      inited       = 0;
static int      active       = 0;
static int      stop_flag    = 0;
static int      paused       = 0;
static int      ended        = 0;
static int      has_error    = 0;
static char     err_msg[160];

static pid_t    child_pid    = -1;
static int      vpipe_rd     = -1;
static int      apipe_rd     = -1;
static pthread_t video_thr;
static pthread_t audio_thr;
static int      vthr_up      = 0;
static int      athr_up      = 0;

static int      dec_w        = 960;
static int      dec_h        = 540;
static int      fps_val      = 24;
static size_t   frame_bytes  = 0;
static size_t   vring_cap    = 0;
static double   start_off    = 0.0;
static double   dur_sec      = 0.0;
static int      g_hw_codec   = 0;
static int      g_hw_src_w   = 0;
static int      g_hw_src_h   = 0;
static int      g_hw_scale_r = 0;
static double   g_hw_seek_sec = 0.0;
static int      g_hw_active  = 0;
static int      g_hw_fallback_req = 0;
static char     g_dec_label[24] = "SW";

/* Audio ring & clock */
static int16_t  aring[VP_ARING_FRAMES * 2];
static int64_t  ard_pos      = 0;
static int64_t  awr_pos      = 0;
static int64_t  aframes_play = 0;
static int      has_audio    = 0;
static int      audio_eof    = 0;
static int      audio_peak   = 0;
static SDL_AudioDeviceID adev = 0;
static OsAlsaBtDev      *bt_dev = NULL;
static int      g_vp_arate   = VP_DEFAULT_ARATE;
static BaFade   s_fade;                     /* pause / resume gain of the output (mu) */
static int      s_mute       = 0;           /* fading out before the device closes (mu) */
static int      g_audio_delay_ms = 0;
static BiAudioRoute g_opened_route = BI_ROUTE_BUILTIN;
static int      g_opened_bt_conn = 0;
static int      g_opened_bt_rate = 0;
static int      g_opened_bt_delay_ms = 0;
static char     g_opened_bt_mac[24] = "";
static int      g_opened_usb_conn = 0;
static int      g_opened_usb_card = -1;
static pthread_mutex_t env_mu = PTHREAD_MUTEX_INITIALIZER;

/* Video ring */
static VFrameSlot vring[VP_VRING_N];
static int      v_rd         = 0;
static int      v_wr         = 0;
static int      v_cnt        = 0;
static int      video_eof    = 0;
static int      first_shown      = 0;
static double   start_mono       = 0.0;
static double   mono_base        = 0.0;
static double   mono_accum       = 0.0;
static double   audio_eof_mono   = 0.0;
static double   audio_eof_sec    = 0.0;
static double   last_audio_cb_mono = 0.0;
static int      audio_clk_active = 0;
static CedarAvPll vclk_pll;
static double   last_clk_err     = 0.0;
static double   perf_last_mono   = 0.0;
static int      perf_ren_calls   = 0;
static int      perf_presented   = 0;
static int      perf_dropped     = 0;
static int      perf_v_cnt_min   = 999;
static uint64_t perf_copy_us     = 0;
static int      perf_copy_cnt    = 0;
static uint64_t perf_upload_us   = 0;
static int      perf_upload_cnt  = 0;
static int      is_http_stream   = 0;
static int      scale_mode       = VP_SCALE_FIT;
static char     err_log_path[128] = "";
static unsigned err_log_seq      = 0;

static SDL_Texture *yuv_tex  = NULL;
static int          tex_w    = 0;
static int          tex_h    = 0;
static int          tex_is_yv12 = 0;

static uint8_t     *last_yuv      = NULL;
static size_t       last_yuv_cap  = 0;
static int          last_yuv_w    = 0;
static int          last_yuv_h    = 0;
static uint64_t     frame_gen     = 0;
static uint32_t     render_fcnt   = 0;

static void redact_url(const char *src, char *out, size_t sz) {
    if (!out || sz == 0) return;
    if (!src) { out[0] = '\0'; return; }
    snprintf(out, sz, "%s", src);

    const char *keys[] = { "api_key=", "apikey=", "token=" };
    for (size_t ki = 0; ki < sizeof(keys) / sizeof(keys[0]); ki++) {
        size_t klen = strlen(keys[ki]);
        char *p = out;
        while (*p) {
            if (strncasecmp(p, keys[ki], klen) == 0 &&
                (p == out || p[-1] == '?' || p[-1] == '&')) {
                char *v = p + klen;
                char *amp = strchr(v, '&');
                size_t used = (size_t)(v - out);
                if (used + 1 >= sz) {
                    out[sz - 1] = '\0';
                    break;
                }
                if (amp) {
                    if (used + 3 >= sz) {
                        size_t rem = sz - used - 1;
                        if (rem > 0) memcpy(v, "***", rem);
                        v[rem] = '\0';
                        break;
                    }
                    size_t avail = sz - (used + 3) - 1;
                    size_t tlen = strlen(amp);
                    if (tlen > avail) tlen = avail;
                    memmove(v + 3, amp, tlen);
                    v[3 + tlen] = '\0';
                    memcpy(v, "***", 3);
                    p = v + 3;
                    continue;
                } else {
                    snprintf(v, sz - used, "***");
                    break;
                }
            }
            p++;
        }
    }
}

static void read_last_ffmpeg_err(const char *path, char *out, size_t out_sz) {
    if (!out || out_sz == 0) return;
    out[0] = '\0';
    if (!path || !path[0]) return;
    FILE *f = fopen(path, "r");
    if (!f) return;
    char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    if (n > 0) vplayer_parse_ffmpeg_err_text(buf, out, out_sz);
}

static double mono_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void perf_reset_locked(void) {
    perf_last_mono = 0.0;
    perf_ren_calls = 0;
    perf_presented = 0;
    perf_dropped = 0;
    perf_v_cnt_min = 999;
    perf_copy_us = 0;
    perf_copy_cnt = 0;
    perf_upload_us = 0;
    perf_upload_cnt = 0;
}

int vplayer_find_ffmpeg(char *out, size_t out_sz) {
    static const char *CANDS[] = {
        "./bin/ffmpeg",
        "/mnt/SDCARD/Apps/SonataBrick/bin/ffmpeg",
        "/mnt/SDCARD/Apps/Kikoeru/bin/ffmpeg",
        "/mnt/SDCARD/Apps/Vibe/bin/ffmpeg"
    };
    for (size_t i = 0; i < sizeof(CANDS) / sizeof(CANDS[0]); i++) {
        if (access(CANDS[i], X_OK) == 0) {
            if (out && out_sz) snprintf(out, out_sz, "%s", CANDS[i]);
            return 1;
        }
    }
    if (out && out_sz) snprintf(out, out_sz, "ffmpeg");
    return 0;
}

static void cond_wait_ms(pthread_cond_t *cv, int ms) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    pthread_cond_timedwait(cv, &mu, &ts);
}

static void audio_cb(void *userdata, Uint8 *stream, int len) {
    (void)userdata;
    int need = len / (int)(sizeof(int16_t) * 2);
    int16_t *out = (int16_t *)stream;

    pthread_mutex_lock(&mu);
    int muting = paused || s_mute;
    /* Bluetooth is not faded: its own latency hides the ramp, so it stops at once. */
    int left = muting ? (bt_dev ? 0 : ba_fade_frames_left(&s_fade, g_vp_arate)) : need;
    if (!active || stop_flag || !first_shown || (muting && left == 0)) {
        memset(out, 0, (size_t)len);
        s_fade.g = 0.0f;
        pthread_mutex_unlock(&mu);
        return;
    }

    int64_t avail = awr_pos - ard_pos;
    int take = (avail < (int64_t)need) ? (int)avail : need;
    if (take > left) take = left;          /* a pause consumes only what the fade needs */
    if (take > 0) {
        int ridx = (int)(ard_pos & (VP_ARING_FRAMES - 1));
        int first = VP_ARING_FRAMES - ridx;
        if (first > take) first = take;
        memcpy(out, &aring[ridx * 2], (size_t)first * 2 * sizeof(int16_t));
        if (take > first) {
            memcpy(out + first * 2, &aring[0], (size_t)(take - first) * 2 * sizeof(int16_t));
        }
        ard_pos += take;
        aframes_play += take;
        last_audio_cb_mono = mono_now();
        pthread_cond_signal(&cv_aspace);
        if (bt_dev) s_fade.g = 0.0f;
        else ba_fade_run_s16(&s_fade, out, take, muting ? 0.0f : 1.0f, g_vp_arate);
    }
    if (take < need && (!muting || take == 0)) s_fade.g = 0.0f;
    if (take < need) {
        memset(out + take * 2, 0, (size_t)(need - take) * 2 * sizeof(int16_t));
    }
    pthread_mutex_unlock(&mu);
}

static void bt_audio_cb(void *userdata, uint8_t *stream, int len) {
    audio_cb(userdata, (Uint8 *)stream, len);
}

/* Fades out before the devices are closed. mu must not be held. */
static void fade_out_wait(void) {
    pthread_mutex_lock(&mu);
    int audible = active && !paused && !stop_flag && s_fade.g > 0.0f && (adev > 0 || bt_dev);
    s_mute = 1;
    pthread_mutex_unlock(&mu);
    if (!audible) return;
    for (int i = 0; i < 40; i++) {
        pthread_mutex_lock(&mu);
        float g = s_fade.g;
        pthread_mutex_unlock(&mu);
        if (g <= 0.0f) break;
        usleep(5000);
    }
    usleep(60000);                      /* let the faded block play */
}

static void close_audio_handles(SDL_AudioDeviceID ad, OsAlsaBtDev *bd) {
    if (ad > 0) {
        SDL_PauseAudioDevice(ad, 1);
        SDL_CloseAudioDevice(ad);
    }
    if (bd != NULL) {
        os_alsa_bt_pause(bd, 1);
        os_alsa_bt_close(bd);
    }
}

static void query_route_snapshot(BiAudioRoute *out_eff, BiBtState *out_bt, BiUsbAudioState *out_usb) {
    BiAudioRouteState rs;
    BiBtState bt;
    BiUsbAudioState usb;
    memset(&rs, 0, sizeof(rs));
    memset(&bt, 0, sizeof(bt));
    memset(&usb, 0, sizeof(usb));

    if (bi_audio_route_read(&rs, NULL) != 0) {
        rs.effective = BI_ROUTE_BUILTIN;
    }
    bi_bt_state_read(&bt, NULL);
    bi_usbaudio_state_read(&usb, NULL);

    if (out_eff) *out_eff = rs.effective;
    if (out_bt)  *out_bt = bt;
    if (out_usb) *out_usb = usb;
}

static SDL_AudioDeviceID open_sdl_audio_with_dev(const char *audiodev_val, int want_rate,
                                                 int allow_rate_change, int *out_rate) {
    SDL_AudioDeviceID ad = 0;
    SDL_AudioSpec want, have;
    SDL_zero(want);
    SDL_zero(have);
    want.freq = (want_rate > 0) ? want_rate : VP_DEFAULT_ARATE;
    want.format = AUDIO_S16LSB;
    want.channels = 2;
    want.samples = 1024;
    want.callback = audio_cb;

    pthread_mutex_lock(&env_mu);
    const char *prev_env = getenv("AUDIODEV");
    char saved_env[256];
    int had_env = 0;
    if (prev_env && prev_env[0]) {
        snprintf(saved_env, sizeof(saved_env), "%s", prev_env);
        had_env = 1;
    }
    if (audiodev_val && audiodev_val[0]) {
        setenv("AUDIODEV", audiodev_val, 1);
    } else {
        unsetenv("AUDIODEV");
    }

    if (!(SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO)) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
            fprintf(stderr, "[vplayer] SDL_InitSubSystem(AUDIO) failed: %s\n", SDL_GetError());
        }
    }
    ad = SDL_OpenAudioDevice(NULL, 0, &want, &have,
                             allow_rate_change ? SDL_AUDIO_ALLOW_FREQUENCY_CHANGE : 0);

    if (had_env) setenv("AUDIODEV", saved_env, 1);
    else unsetenv("AUDIODEV");
    pthread_mutex_unlock(&env_mu);

    if (out_rate) {
        *out_rate = (ad > 0 && have.freq > 0) ? have.freq : want.freq;
    }
    return ad;
}

/* Negotiates rate and opens audio sink in paused state BEFORE fork()ing ffmpeg. */
static void open_audio_sink(SDL_AudioDeviceID *out_ad, OsAlsaBtDev **out_bd, int *out_rate,
                            BiAudioRoute *out_route, BiBtState *out_bt, BiUsbAudioState *out_usb) {
    BiAudioRoute eff = BI_ROUTE_BUILTIN;
    BiBtState bt;
    BiUsbAudioState usb;
    query_route_snapshot(&eff, &bt, &usb);

    SDL_AudioDeviceID ad = 0;
    OsAlsaBtDev *bd = NULL;
    int rate = VP_DEFAULT_ARATE;

    if (eff == BI_ROUTE_BT && bt.connected) {
        int bt_rate = (bt.sample_rate == 44100 || bt.sample_rate == 48000) ? bt.sample_rate : 48000;
        bd = os_alsa_bt_open(bt_rate, 0, bt_audio_cb, NULL);
        if (bd != NULL) {
            int br = os_alsa_bt_rate(bd);
            rate = (br > 0) ? br : bt_rate;
            fprintf(stderr, "[vplayer] opened BT ALSA sink rate=%d mac=%s\n", rate, bt.dev_mac);
        } else {
            char dev_spec[192];
            if (bt.pcm_path[0]) {
                snprintf(dev_spec, sizeof(dev_spec), "%s", bt.pcm_path);
            } else if (bt.dev_mac[0]) {
                snprintf(dev_spec, sizeof(dev_spec),
                         "bluealsa:SRV=org.bluealsa,DEV=%s,PROFILE=a2dp", bt.dev_mac);
            } else {
                snprintf(dev_spec, sizeof(dev_spec), "bluealsa");
            }
            ad = open_sdl_audio_with_dev(dev_spec, bt_rate, 0, &rate);
            if (ad > 0) {
                fprintf(stderr, "[vplayer] opened BT SDL fallback rate=%d dev=%s\n", rate, dev_spec);
            }
        }
    } else if (eff == BI_ROUTE_USB && usb.connected && usb.card_index >= 0) {
        char usb_dev[48];
        snprintf(usb_dev, sizeof(usb_dev), "plughw:%d,0", usb.card_index);
        ad = open_sdl_audio_with_dev(usb_dev, 48000, 1, &rate);
        if (ad == 0) {
            ad = open_sdl_audio_with_dev(NULL, 48000, 1, &rate);
        }
        if (ad > 0) {
            fprintf(stderr, "[vplayer] opened USB SDL sink rate=%d card=%d\n", rate, usb.card_index);
        }
    }

    if (ad == 0 && bd == NULL) {
        ad = open_sdl_audio_with_dev(NULL, 44100, 1, &rate);
        if (ad == 0) {
            fprintf(stderr, "[vplayer] SDL_OpenAudioDevice failed: %s\n", SDL_GetError());
            rate = VP_DEFAULT_ARATE;
        } else {
            fprintf(stderr, "[vplayer] opened builtin SDL sink rate=%d\n", rate);
        }
    }

    if (out_ad)    *out_ad = ad;
    if (out_bd)    *out_bd = bd;
    if (out_rate)  *out_rate = rate;
    if (out_route) *out_route = eff;
    if (out_bt)    *out_bt = bt;
    if (out_usb)   *out_usb = usb;
}

static int read_exact_fd(int fd, uint8_t *buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        ssize_t n = read(fd, buf + got, len - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return 0;
        got += (size_t)n;
    }
    return 1;
}

static void *audio_thread_fn(void *arg) {
    (void)arg;
    int16_t tmp[2048 * 2];
    pthread_mutex_lock(&mu);
    int fd = apipe_rd;
    pthread_mutex_unlock(&mu);

    for (;;) {
        pthread_mutex_lock(&mu);
        if (stop_flag || fd < 0) {
            pthread_mutex_unlock(&mu);
            break;
        }
        pthread_mutex_unlock(&mu);

        ssize_t n = read(fd, tmp, sizeof(tmp));
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;

        size_t total_bytes = (size_t)n;
        /* Keep 4-byte stereo S16 alignment across reads */
        while ((total_bytes & 3U) != 0) {
            ssize_t m = read(fd, ((uint8_t *)tmp) + total_bytes, 4U - (total_bytes & 3U));
            if (m < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (m == 0) break;
            total_bytes += (size_t)m;
        }
        if ((total_bytes & 3U) != 0) break;
        int frames = (int)(total_bytes / 4U);
        if (frames <= 0) continue;

        int pk = 0;
        for (int i = 0; i < frames * 2; i++) {
            int v = tmp[i] < 0 ? -(int)tmp[i] : (int)tmp[i];
            if (v > pk) pk = v;
        }

        int pushed = 0;
        pthread_mutex_lock(&mu);
        has_audio = 1;
        if (pk > audio_peak) audio_peak = pk;
        while (pushed < frames && !stop_flag) {
            int64_t used = awr_pos - ard_pos;
            int64_t space = (int64_t)VP_ARING_FRAMES - used;
            if (space <= 0) {
                if (!first_shown) {
                    /* Drop oldest pre-roll audio while waiting for first video frame
                       so pipe:3 can never deadlock ffmpeg before video frame 0 arrives. */
                    int drop = frames - pushed;
                    if (drop > VP_ARING_FRAMES / 2) drop = VP_ARING_FRAMES / 2;
                    ard_pos += drop;
                    space = (int64_t)VP_ARING_FRAMES - (awr_pos - ard_pos);
                } else {
                    cond_wait_ms(&cv_aspace, 50);
                    continue;
                }
            }
            int chunk = frames - pushed;
            if ((int64_t)chunk > space) chunk = (int)space;
            int widx = (int)(awr_pos & (VP_ARING_FRAMES - 1));
            int first = VP_ARING_FRAMES - widx;
            if (first > chunk) first = chunk;
            memcpy(&aring[widx * 2], tmp + pushed * 2, (size_t)first * 2 * sizeof(int16_t));
            if (chunk > first) {
                memcpy(&aring[0], tmp + (pushed + first) * 2, (size_t)(chunk - first) * 2 * sizeof(int16_t));
            }
            awr_pos += chunk;
            pushed += chunk;
        }
        pthread_mutex_unlock(&mu);
    }

    pthread_mutex_lock(&mu);
    audio_eof = 1;
    pthread_mutex_unlock(&mu);
    return NULL;
}

typedef struct {
    CedarDec *dec;
    double    seek_sec;
    int64_t   pts_base_us;
    int       pts_base_set;
    int       drop_preroll;
    int       dropped_preroll;
    int       decoded_any;
    int       logged_sync;
    int64_t   fidx;
    int       fatal;
    int       unsupported;
    char      fail_reason[96];
} HwVideoCtx;

static void hw_drain_pics(HwVideoCtx *hc) {
    CedarFrame fr;
    while (cedar_dec_request_pic(hc->dec, &fr)) {
        hc->decoded_any = 1;
        pthread_mutex_lock(&mu);
        int sf = stop_flag;
        pthread_mutex_unlock(&mu);
        if (sf) {
            cedar_dec_return_pic(hc->dec, &fr);
            break;
        }

        double rel_pts = 0.0;
        int sync_rc = cedar_hw_sync_pts(fr.pts_us, hc->seek_sec,
                                        &hc->pts_base_set, &hc->pts_base_us,
                                        &hc->drop_preroll, &rel_pts);
        if (sync_rc == 1) {
            hc->dropped_preroll++;
            cedar_dec_return_pic(hc->dec, &fr);
            continue;
        }
        if (sync_rc < 0) {
            rel_pts = (double)hc->fidx / (double)(fps_val > 0 ? fps_val : 24);
        }
        if (!hc->logged_sync) {
            hc->logged_sync = 1;
            fprintf(stderr,
                    "[HW:Cedar] sync seek=%.2fs base=%.3fs first_pts=%.3fs rel=%.3fs dropped=%d\n",
                    hc->seek_sec, (double)hc->pts_base_us * 1e-6,
                    (fr.pts_us >= 0) ? ((double)fr.pts_us * 1e-6) : -1.0,
                    rel_pts, hc->dropped_preroll);
        }

        double cp_t0 = mono_now();
        cedar_dec_flush_pic_cache(hc->dec, &fr);

        pthread_mutex_lock(&mu);
        while (v_cnt >= VP_VRING_N && !stop_flag) {
            cond_wait_ms(&cv_vspace, 20);
        }
        if (stop_flag) {
            pthread_mutex_unlock(&mu);
            cedar_dec_return_pic(hc->dec, &fr);
            break;
        }
        VFrameSlot *slot = &vring[v_wr];
        size_t cap = vring_cap;
        pthread_mutex_unlock(&mu);

        int ow = 0, oh = 0;
        int crc = cedar_copy_picture_to_iyuv(fr.pix_fmt, fr.width, fr.height, fr.stride,
                                             fr.left, fr.top, fr.right, fr.bottom,
                                             fr.p0, fr.p1, fr.p2,
                                             slot->data, cap, &ow, &oh);
        double cp_dt = mono_now() - cp_t0;
        cedar_dec_return_pic(hc->dec, &fr);
        if (crc != 0) {
            hc->unsupported = 1;
            snprintf(hc->fail_reason, sizeof(hc->fail_reason),
                     "pic fmt=%d %dx%d exceeds slot/unsupported", fr.pix_fmt, fr.width, fr.height);
            return;
        }

        pthread_mutex_lock(&mu);
        if (cp_dt > 0.0) {
            perf_copy_us += (uint64_t)(cp_dt * 1e6);
            perf_copy_cnt++;
        }
        if (!stop_flag) {
            size_t nf = ((size_t)ow * (size_t)oh * 3U) / 2U;
            if (ow != dec_w || oh != dec_h || nf != frame_bytes) {
                dec_w = ow;
                dec_h = oh;
                frame_bytes = nf;
            }
            slot->valid = 1;
            slot->w = ow;
            slot->h = oh;
            slot->frame_idx = hc->fidx;
            slot->pts = start_off + rel_pts;
            v_wr = (v_wr + 1) % VP_VRING_N;
            v_cnt++;
            hc->fidx++;
        }
        pthread_mutex_unlock(&mu);
    }
}

static void hw_on_au(const uint8_t *data, size_t len, int64_t pts_us, void *ud) {
    HwVideoCtx *hc = (HwVideoCtx *)ud;
    if (!hc || hc->fatal || hc->unsupported) return;
    pthread_mutex_lock(&mu);
    int sf = stop_flag;
    pthread_mutex_unlock(&mu);
    if (sf) return;

    int src = CDC_RES_NO_FBUF;
    for (int tries = 0; tries < 400 && !sf; tries++) {
        src = cedar_dec_submit(hc->dec, data, len, pts_us);
        if (src == 0) break;
        if (src != CDC_RES_NO_FBUF) break;
        (void)cedar_dec_decode(hc->dec, 0);
        hw_drain_pics(hc);
        usleep(2000);
        pthread_mutex_lock(&mu);
        sf = stop_flag;
        pthread_mutex_unlock(&mu);
    }
    if (src != 0) {
        if (hc->fidx == 0) {
            hc->fatal = 1;
            snprintf(hc->fail_reason, sizeof(hc->fail_reason), "submit failed rc=%d", src);
        }
        return;
    }

    for (int steps = 0; steps < 16; steps++) {
        int dr = cedar_dec_decode(hc->dec, 0);
        hw_drain_pics(hc);
        if (hc->unsupported || hc->fatal) return;
        if (dr == CDC_RES_UNSUPPORTED) {
            hc->unsupported = 1;
            snprintf(hc->fail_reason, sizeof(hc->fail_reason), "cedar returned UNSUPPORTED");
            return;
        }
        if (dr == CDC_RES_NO_BS) break;
        if (dr == CDC_RES_OK && cedar_dec_valid_pics(hc->dec) == 0) break;
        if (dr == CDC_RES_NO_FBUF) usleep(2000);
    }
}

static void *video_thread_hw_fn(void *arg) {
    (void)arg;
    pthread_mutex_lock(&mu);
    int fd = vpipe_rd;
    int codec_id = g_hw_codec;
    int sw = g_hw_src_w, sh = g_hw_src_h, sd = g_hw_scale_r, fps = fps_val;
    double hw_seek_sec = g_hw_seek_sec;
    char lpath[128];
    snprintf(lpath, sizeof(lpath), "%s", err_log_path);
    pthread_mutex_unlock(&mu);

    char open_err[96] = "";
    CedarDec *dec = cedar_dec_open(codec_id, sw, sh, fps, sd, open_err, sizeof(open_err));
    if (!dec) {
        fprintf(stderr, "[vplayer] [HW:Cedar] fallback to [SW]: %s\n",
                open_err[0] ? open_err : "open failed");
        pthread_mutex_lock(&mu);
        g_hw_active = 0;
        if (!stop_flag) g_hw_fallback_req = 1;
        video_eof = 1;
        pthread_mutex_unlock(&mu);
        return NULL;
    }

    pthread_mutex_lock(&mu);
    g_hw_active = 1;
    snprintf(g_dec_label, sizeof(g_dec_label), "HW:Cedar");
    pthread_mutex_unlock(&mu);

    HwVideoCtx hc;
    memset(&hc, 0, sizeof(hc));
    hc.dec = dec;
    hc.seek_sec = hw_seek_sec;
    TsDemux demux;
    ts_demux_init(&demux, hw_on_au, &hc);

    uint8_t *rbuf = (uint8_t *)malloc(32768);
    double open_mono = mono_now();
    if (!rbuf) {
        hc.fatal = 1;
        snprintf(hc.fail_reason, sizeof(hc.fail_reason), "read buffer oom");
    }

    while (rbuf && !hc.fatal && !hc.unsupported) {
        pthread_mutex_lock(&mu);
        int sf = stop_flag;
        pthread_mutex_unlock(&mu);
        if (sf) break;

        ssize_t n = read(fd, rbuf, 32768);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        ts_demux_feed(&demux, rbuf, (size_t)n);
        double elapsed = mono_now() - open_mono;
        if ((!hc.decoded_any && elapsed > 5.0) || (hc.fidx == 0 && elapsed > 12.0)) {
            hc.fatal = 1;
            snprintf(hc.fail_reason, sizeof(hc.fail_reason),
                     hc.decoded_any ? "seek sync timeout (12s)" : "first-frame timeout (5s)");
            break;
        }
    }
    if (!hc.fatal && !hc.unsupported) {
        ts_demux_flush(&demux);
        for (int i = 0; i < 16; i++) {
            int dr = cedar_dec_decode(dec, 1);
            hw_drain_pics(&hc);
            if (dr == CDC_RES_NO_BS || dr == CDC_RES_UNSUPPORTED) break;
            if (dr == CDC_RES_NO_FBUF) usleep(2000);
        }
    }

    free(rbuf);
    ts_demux_free(&demux);
    cedar_dec_close(dec);

    char ff_err[160] = "";
    if (hc.fidx == 0) read_last_ffmpeg_err(lpath, ff_err, sizeof(ff_err));

    pthread_mutex_lock(&mu);
    if (!stop_flag && (hc.unsupported || hc.fatal || (hc.fidx == 0 && !ff_err[0]))) {
        const char *why = hc.fail_reason[0] ? hc.fail_reason : "0 decoded frames";
        fprintf(stderr, "[vplayer] [HW:Cedar] fallback to [SW]: %s\n", why);
        g_hw_active = 0;
        g_hw_fallback_req = 1;
    } else if (!stop_flag && hc.fidx == 0 && ff_err[0]) {
        has_error = 1;
        fprintf(stderr, "[vplayer] ffmpeg(hw) failed: %s\n", ff_err);
        snprintf(err_msg, sizeof(err_msg), "%.150s", ff_err);
    }
    video_eof = 1;
    pthread_mutex_unlock(&mu);
    return NULL;
}

static void *video_thread_fn(void *arg) {
    (void)arg;
    pthread_mutex_lock(&mu);
    int fd = vpipe_rd;
    size_t fsz = frame_bytes;
    char lpath[128];
    snprintf(lpath, sizeof(lpath), "%s", err_log_path);
    pthread_mutex_unlock(&mu);
    int64_t fidx = 0;
    uint8_t *scratch = (fsz > 0) ? (uint8_t *)malloc(fsz) : NULL;
    if (!scratch || fd < 0) {
        free(scratch);
        pthread_mutex_lock(&mu);
        has_error = 1;
        snprintf(err_msg, sizeof(err_msg), "视频帧缓冲分配失败");
        video_eof = 1;
        pthread_mutex_unlock(&mu);
        return NULL;
    }

    for (;;) {
        pthread_mutex_lock(&mu);
        int sf = stop_flag;
        pthread_mutex_unlock(&mu);
        if (sf) break;

        int r = read_exact_fd(fd, scratch, fsz);
        if (r <= 0) break;

        pthread_mutex_lock(&mu);
        while (v_cnt >= VP_VRING_N && !stop_flag) {
            cond_wait_ms(&cv_vspace, 30);
        }
        if (!stop_flag) {
            VFrameSlot *slot = &vring[v_wr];
            uint8_t *old = slot->data;
            slot->data = scratch;
            scratch = old;
            slot->valid = 1;
            slot->w = dec_w;
            slot->h = dec_h;
            slot->frame_idx = fidx;
            slot->pts = start_off + (double)fidx / (double)fps_val;
            v_wr = (v_wr + 1) % VP_VRING_N;
            v_cnt++;
            fidx++;
        }
        pthread_mutex_unlock(&mu);
    }

    free(scratch);
    char ff_err[160] = "";
    if (fidx == 0) {
        read_last_ffmpeg_err(lpath, ff_err, sizeof(ff_err));
    }
    pthread_mutex_lock(&mu);
    if (fidx == 0 && !stop_flag) {
        has_error = 1;
        if (ff_err[0]) {
            fprintf(stderr, "[vplayer] ffmpeg failed: %s\n", ff_err);
            snprintf(err_msg, sizeof(err_msg), "%.150s", ff_err);
        } else {
            fprintf(stderr, "[vplayer] ffmpeg exited with 0 video frames and empty stderr\n");
            snprintf(err_msg, sizeof(err_msg), "视频流打开失败或无法解码");
        }
    }
    video_eof = 1;
    pthread_mutex_unlock(&mu);
    return NULL;
}

int vplayer_init(void) {
    if (inited) return 0;
    if (!cv_inited) {
        pthread_condattr_t attr;
        pthread_condattr_init(&attr);
        pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
        pthread_cond_init(&cv_vspace, &attr);
        pthread_cond_init(&cv_aspace, &attr);
        pthread_condattr_destroy(&attr);
        cv_inited = 1;
    }
#if SDL_VERSION_ATLEAST(2, 0, 8)
    SDL_SetYUVConversionMode(SDL_YUV_CONVERSION_BT709);
#endif
    inited = 1;
    return 0;
}

void vplayer_shutdown(void) {
    vplayer_stop();
    shader_unload();
    free(last_yuv);
    last_yuv = NULL;
    last_yuv_cap = 0;
    last_yuv_w = last_yuv_h = 0;
    frame_gen = 0;
    render_fcnt = 0;
    if (yuv_tex) {
        SDL_DestroyTexture(yuv_tex);
        yuv_tex = NULL;
        tex_w = tex_h = 0;
        tex_is_yv12 = 0;
    }
    inited = 0;
}

void vplayer_gfx_reset(void) {
    if (yuv_tex) {
        SDL_DestroyTexture(yuv_tex);
        yuv_tex = NULL;
        tex_w = tex_h = 0;
        tex_is_yv12 = 0;
    }
    shader_gl_reset();
}

void vplayer_suspend_audio(void) {
    SDL_AudioDeviceID ad = 0;
    OsAlsaBtDev *bd = NULL;
    fade_out_wait();
    pthread_mutex_lock(&mu);
    ad = adev;
    adev = 0;
    bd = bt_dev;
    bt_dev = NULL;
    pthread_mutex_unlock(&mu);
    close_audio_handles(ad, bd);
}

int vplayer_reopen_audio(void) {
    fade_out_wait();
    pthread_mutex_lock(&mu);
    int is_act = active;
    int old_rate = g_vp_arate;
    int cur_paused = paused;
    SDL_AudioDeviceID old_ad = adev;
    OsAlsaBtDev *old_bd = bt_dev;
    adev = 0;
    bt_dev = NULL;
    pthread_mutex_unlock(&mu);

    close_audio_handles(old_ad, old_bd);
    pthread_mutex_lock(&mu);
    s_mute = 0;
    s_fade.g = 0.0f;                    /* the new device fades in */
    pthread_mutex_unlock(&mu);
    if (!is_act) return 0;

    SDL_AudioDeviceID new_ad = 0;
    OsAlsaBtDev *new_bd = NULL;
    int new_rate = VP_DEFAULT_ARATE;
    BiAudioRoute eff = BI_ROUTE_BUILTIN;
    BiBtState bt;
    BiUsbAudioState usb;
    open_audio_sink(&new_ad, &new_bd, &new_rate, &eff, &bt, &usb);

    pthread_mutex_lock(&mu);
    if (!active || stop_flag) {
        pthread_mutex_unlock(&mu);
        close_audio_handles(new_ad, new_bd);
        return 0;
    }
    adev = new_ad;
    bt_dev = new_bd;
    g_vp_arate = new_rate;
    g_opened_route = eff;
    g_opened_bt_conn = bt.connected ? 1 : 0;
    g_opened_bt_rate = (eff == BI_ROUTE_BT) ? bt.sample_rate : 0;
    g_opened_bt_delay_ms = (eff == BI_ROUTE_BT && bt.delay_tenth_ms > 0) ? (bt.delay_tenth_ms / 10) : 0;
    snprintf(g_opened_bt_mac, sizeof(g_opened_bt_mac), "%s", bt.dev_mac);
    g_opened_usb_conn = usb.connected ? 1 : 0;
    g_opened_usb_card = usb.card_index;
    memset(&vclk_pll, 0, sizeof(vclk_pll));
    last_clk_err = 0.0;
    if (new_rate != old_rate) {
        if (!paused) {
            if (!audio_clk_active && first_shown) {
                mono_accum += mono_now() - mono_base;
            }
            paused = 1;
        }
        cur_paused = 1;
    } else {
        cur_paused = paused;
    }
    pthread_mutex_unlock(&mu);

    if (!cur_paused && new_rate == old_rate) {
        if (new_ad > 0) SDL_PauseAudioDevice(new_ad, 0);
        if (new_bd != NULL) os_alsa_bt_pause(new_bd, 0);
    }
    return (new_rate != old_rate) ? 1 : 0;
}

int vplayer_sync_audio_route(int *out_rate_changed) {
    if (out_rate_changed) *out_rate_changed = 0;

    pthread_mutex_lock(&mu);
    int is_act = active;
    BiAudioRoute prev_route = g_opened_route;
    int prev_bt_conn = g_opened_bt_conn;
    int prev_bt_rate = g_opened_bt_rate;
    char prev_bt_mac[24];
    snprintf(prev_bt_mac, sizeof(prev_bt_mac), "%s", g_opened_bt_mac);
    int prev_usb_conn = g_opened_usb_conn;
    int prev_usb_card = g_opened_usb_card;
    pthread_mutex_unlock(&mu);

    if (!is_act) return 0;

    BiAudioRoute eff = BI_ROUTE_BUILTIN;
    BiBtState bt;
    BiUsbAudioState usb;
    query_route_snapshot(&eff, &bt, &usb);

    int changed = (eff != prev_route);
    if (!changed && eff == BI_ROUTE_BT) {
        if ((bt.connected ? 1 : 0) != prev_bt_conn ||
            bt.sample_rate != prev_bt_rate ||
            strcmp(bt.dev_mac, prev_bt_mac) != 0) {
            changed = 1;
        }
    } else if (!changed && eff == BI_ROUTE_USB) {
        if ((usb.connected ? 1 : 0) != prev_usb_conn ||
            usb.card_index != prev_usb_card) {
            changed = 1;
        }
    }
    if (!changed) return 0;

    int rc = vplayer_reopen_audio();
    if (rc < 0) return -1;
    if (out_rate_changed) *out_rate_changed = (rc > 0) ? 1 : 0;
    return 1;
}

void vplayer_stop(void) {
    pid_t pid_to_kill;
    int vr, ar;
    int vu, au;
    SDL_AudioDeviceID ad;
    OsAlsaBtDev *bd;

    fade_out_wait();
    pthread_mutex_lock(&mu);
    if (!active && child_pid <= 0 && !vthr_up && !athr_up) {
        ad = adev; adev = 0;
        bd = bt_dev; bt_dev = NULL;
        pthread_mutex_unlock(&mu);
        close_audio_handles(ad, bd);
        return;
    }
    stop_flag = 1;
    pid_to_kill = child_pid;
    child_pid = -1;
    vr = vpipe_rd; vpipe_rd = -1;
    ar = apipe_rd; apipe_rd = -1;
    vu = vthr_up;  vthr_up = 0;
    au = athr_up;  athr_up = 0;
    ad = adev;     adev = 0;
    bd = bt_dev;   bt_dev = NULL;
    pthread_cond_broadcast(&cv_vspace);
    pthread_cond_broadcast(&cv_aspace);
    pthread_mutex_unlock(&mu);

    close_audio_handles(ad, bd);
    if (pid_to_kill > 0) {
        if (kill(-pid_to_kill, SIGKILL) < 0 && errno == ESRCH) {
            kill(pid_to_kill, SIGKILL);
        }
    }
    if (vu) pthread_join(video_thr, NULL);
    if (au) pthread_join(audio_thr, NULL);
    if (vr >= 0) close(vr);
    if (ar >= 0) close(ar);
    if (pid_to_kill > 0) {
        int st = 0;
        while (waitpid(pid_to_kill, &st, 0) < 0 && errno == EINTR) {}
    }

    pthread_mutex_lock(&mu);
    if (err_log_path[0]) {
        unlink(err_log_path);
        err_log_path[0] = '\0';
    }
    for (int i = 0; i < VP_VRING_N; i++) {
        free(vring[i].data);
        vring[i].data = NULL;
        vring[i].valid = 0;
    }
    active = 0;
    stop_flag = 0;
    v_rd = v_wr = v_cnt = 0;
    ard_pos = awr_pos = aframes_play = 0;
    audio_peak = 0;
    audio_eof_mono = 0.0;
    audio_eof_sec = 0.0;
    last_audio_cb_mono = 0.0;
    memset(&vclk_pll, 0, sizeof(vclk_pll));
    last_clk_err = 0.0;
    perf_reset_locked();
    last_yuv_w = last_yuv_h = 0;
    frame_gen = 0;
    g_hw_active = 0;
    g_hw_fallback_req = 0;
    g_hw_seek_sec = 0.0;
    g_opened_bt_delay_ms = 0;
    vring_cap = 0;
    pthread_mutex_unlock(&mu);
}

void vplayer_set_scale_mode(int mode) {
    if (mode < 0 || mode >= VP_SCALE_COUNT) mode = VP_SCALE_FIT;
    pthread_mutex_lock(&mu);
    scale_mode = mode;
    pthread_mutex_unlock(&mu);
}

int vplayer_get_scale_mode(void) {
    pthread_mutex_lock(&mu);
    int m = scale_mode;
    pthread_mutex_unlock(&mu);
    return m;
}

const char *vplayer_scale_mode_label(int mode) {
    switch (mode) {
        case VP_SCALE_STRETCH: return "拉伸";
        case VP_SCALE_FILL:    return "保持比例填满";
        case VP_SCALE_FIT:
        default:               return "适配画面";
    }
}

void vplayer_set_audio_delay_ms(int ms) {
    int clamped = jf_clamp_audio_delay_ms(ms);
    pthread_mutex_lock(&mu);
    g_audio_delay_ms = clamped;
    pthread_mutex_unlock(&mu);
}

int vplayer_get_audio_delay_ms(void) {
    pthread_mutex_lock(&mu);
    int v = g_audio_delay_ms;
    pthread_mutex_unlock(&mu);
    return v;
}

int vplayer_take_hw_fallback(void) {
    pthread_mutex_lock(&mu);
    int f = g_hw_fallback_req;
    g_hw_fallback_req = 0;
    pthread_mutex_unlock(&mu);
    return f;
}

int vplayer_start(const char *source, int is_http, int client_seek, int w, int h, int fps,
                  int exact_scale, double start_sec, double seek_sec, double duration_sec) {
    return vplayer_start_ex(source, is_http, client_seek, w, h, fps, exact_scale,
                            start_sec, seek_sec, duration_sec, NULL);
}

int vplayer_start_ex(const char *source, int is_http, int client_seek, int w, int h, int fps,
                     int exact_scale, double start_sec, double seek_sec, double duration_sec,
                     const VPlayerStartParams *params) {
    if (!source || !source[0]) return -1;
    vplayer_init();
    vplayer_stop();

    int use_hw = (params && params->hw_codec > 0);
    int hw_codec = use_hw ? params->hw_codec : 0;
    int hw_src_w = use_hw ? params->src_w : 0;
    int hw_src_h = use_hw ? params->src_h : 0;
    int hw_sd    = use_hw ? params->scale_ratio : 0;
    int audio_map_idx = (params && params->audio_map_idx >= 0) ? params->audio_map_idx : -1;

    w &= ~1;
    h &= ~1;
    if (w < 160) w = 640;
    if (h < 120) h = 480;
    if (w > 1920) w = 1920;
    if (h > 1080) h = 1080;
    if (fps < 10 || fps > 60) fps = 24;
    if (start_sec < 0.0) start_sec = 0.0;
    if (seek_sec < 0.0) seek_sec = 0.0;

    char ff[256];
    int ff_found = vplayer_find_ffmpeg(ff, sizeof(ff));
    char redacted[512];
    redact_url(source, redacted, sizeof(redacted));
    fprintf(stderr, "[vplayer] start [%s] ff=%s (found=%d) %dx%d@%dfps ss=%.1f seek=%.2f amap=%d src=%.320s\n",
            use_hw ? "HW:Cedar" : "SW", ff, ff_found, w, h, fps, start_sec, seek_sec,
            audio_map_idx, redacted);

    int vp[2] = { -1, -1 };
    int ap[2] = { -1, -1 };
    int pipe_err = 0;
#ifdef O_CLOEXEC
    pipe_err = (pipe2(vp, O_CLOEXEC) < 0 || pipe2(ap, O_CLOEXEC) < 0);
#else
    pipe_err = (pipe(vp) < 0 || pipe(ap) < 0);
#endif
    if (pipe_err) {
        if (vp[0] >= 0) { close(vp[0]); close(vp[1]); }
        if (ap[0] >= 0) { close(ap[0]); close(ap[1]); }
        return -1;
    }
#ifndef O_CLOEXEC
    fcntl(vp[0], F_SETFD, FD_CLOEXEC);
    fcntl(vp[1], F_SETFD, FD_CLOEXEC);
    fcntl(ap[0], F_SETFD, FD_CLOEXEC);
    fcntl(ap[1], F_SETFD, FD_CLOEXEC);
#endif
#ifdef F_SETPIPE_SZ
    fcntl(vp[1], F_SETPIPE_SZ, 1048576);
    fcntl(ap[1], F_SETPIPE_SZ, 262144);
#endif

    if ((size_t)w > SIZE_MAX / 3U || ((size_t)w * 3U) > SIZE_MAX / (size_t)h) {
        close(vp[0]); close(vp[1]);
        close(ap[0]); close(ap[1]);
        return -1;
    }
    size_t fsz = ((size_t)w * (size_t)h * 3U) / 2U;
    size_t alloc_sz = fsz;
    if (use_hw) {
        size_t hw_floor = (1280U * 720U * 3U) / 2U;
        if (alloc_sz < hw_floor) alloc_sz = hw_floor;
    }
    for (int i = 0; i < VP_VRING_N; i++) {
        vring[i].data = (uint8_t *)malloc(alloc_sz);
        vring[i].valid = 0;
        if (!vring[i].data) {
            for (int j = 0; j < i; j++) { free(vring[j].data); vring[j].data = NULL; }
            close(vp[0]); close(vp[1]);
            close(ap[0]); close(ap[1]);
            return -1;
        }
    }

    if (last_yuv_cap != alloc_sz) { /* render swaps this buffer into the ring: it must match slot capacity */
        uint8_t *nb = (uint8_t *)realloc(last_yuv, alloc_sz);
        if (!nb) {
            for (int i = 0; i < VP_VRING_N; i++) { free(vring[i].data); vring[i].data = NULL; }
            close(vp[0]); close(vp[1]);
            close(ap[0]); close(ap[1]);
            return -1;
        }
        last_yuv = nb;
        last_yuv_cap = alloc_sz;
    }

    char log_path[128];
    snprintf(log_path, sizeof(log_path), "/tmp/jfb_ff_%ld_%u.log",
             (long)getpid(), ++err_log_seq);
    unlink(log_path);
    int errfd = open(log_path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);

    /* Negotiate audio rate & open paused sink BEFORE fork() so ffmpeg -ar matches hardware sink. */
    SDL_AudioDeviceID ad = 0;
    OsAlsaBtDev *bd = NULL;
    int neg_rate = VP_DEFAULT_ARATE;
    BiAudioRoute eff_route = BI_ROUTE_BUILTIN;
    BiBtState bt_st;
    BiUsbAudioState usb_st;
    open_audio_sink(&ad, &bd, &neg_rate, &eff_route, &bt_st, &usb_st);

    /* Ensure SSL_CERT_FILE is populated via BrickIPC asset resolver before spawning ffmpeg. */
    {
        char ca_path[256];
        pthread_mutex_lock(&env_mu);
        const char *cur_ca = getenv("SSL_CERT_FILE");
        if (!cur_ca || !cur_ca[0]) {
            if (http_resolve_cacert(ca_path, sizeof(ca_path)) == 0 && ca_path[0]) {
                setenv("SSL_CERT_FILE", ca_path, 1);
            }
        }
        pthread_mutex_unlock(&env_mu);
    }

    char ss_str[32];
    char vf_str[288];
    char fps_str[16];
    char arate_str[16];
    int is_hls_file = (!is_http && strstr(source, ".m3u8") != NULL);
    snprintf(ss_str, sizeof(ss_str), "%.2f", seek_sec);
    snprintf(arate_str, sizeof(arate_str), "%d", neg_rate);
    if (exact_scale) {
        snprintf(vf_str, sizeof(vf_str),
                 "setpts=PTS-STARTPTS,scale=w=%d:h=%d:flags=fast_bilinear:out_color_matrix=bt709:out_range=tv",
                 w, h);
    } else {
        snprintf(vf_str, sizeof(vf_str),
                 "setpts=PTS-STARTPTS,scale=w=%d:h=%d:force_original_aspect_ratio=decrease:flags=fast_bilinear:out_color_matrix=bt709:out_range=tv,"
                 "pad=%d:%d:(ow-iw)/2:(oh-ih)/2:black",
                 w, h, w, h);
    }
    snprintf(fps_str, sizeof(fps_str), "%d", fps);

    const char *ff_argv[56];
    int ac = 0;
    ff_argv[ac++] = ff;
    ff_argv[ac++] = "-hide_banner";
    ff_argv[ac++] = "-loglevel";
    ff_argv[ac++] = "error";
    ff_argv[ac++] = "-nostdin";
    if (is_hls_file) {
        ff_argv[ac++] = "-protocol_whitelist";
        ff_argv[ac++] = "file,http,https,tcp,tls,crypto";
    } else if (is_http) {
        ff_argv[ac++] = "-reconnect";
        ff_argv[ac++] = "1";
        ff_argv[ac++] = "-reconnect_streamed";
        ff_argv[ac++] = "1";
        ff_argv[ac++] = "-reconnect_delay_max";
        ff_argv[ac++] = "3";
        ff_argv[ac++] = "-analyzeduration";
        ff_argv[ac++] = "2000000";
        ff_argv[ac++] = "-probesize";
        ff_argv[ac++] = "2000000";
    }
    if (use_hw && client_seek && seek_sec > 0.25) {
        ff_argv[ac++] = "-copyts";
        ff_argv[ac++] = "-start_at_zero";
    }
    if (client_seek && seek_sec > 0.25) {
        ff_argv[ac++] = "-ss";
        ff_argv[ac++] = ss_str;
    }
    char amap_str[24];
    if (audio_map_idx >= 0) {
        snprintf(amap_str, sizeof(amap_str), "0:a:%d?", audio_map_idx);
    } else {
        snprintf(amap_str, sizeof(amap_str), "0:a:0?");
    }

    ff_argv[ac++] = "-i";
    ff_argv[ac++] = source;
    ff_argv[ac++] = "-map";
    ff_argv[ac++] = "0:v:0";
    if (use_hw) {
        ff_argv[ac++] = "-c:v";
        ff_argv[ac++] = "copy";
        ff_argv[ac++] = "-muxdelay";
        ff_argv[ac++] = "0";
        ff_argv[ac++] = "-muxpreload";
        ff_argv[ac++] = "0";
        ff_argv[ac++] = "-f";
        ff_argv[ac++] = "mpegts";
        ff_argv[ac++] = "pipe:1";
    } else {
        ff_argv[ac++] = "-f";
        ff_argv[ac++] = "rawvideo";
        ff_argv[ac++] = "-pix_fmt";
        ff_argv[ac++] = "yuv420p";
        ff_argv[ac++] = "-vf";
        ff_argv[ac++] = vf_str;
        ff_argv[ac++] = "-fps_mode";
        ff_argv[ac++] = "cfr";
        ff_argv[ac++] = "-r";
        ff_argv[ac++] = fps_str;
        ff_argv[ac++] = "pipe:1";
    }
    ff_argv[ac++] = "-map";
    ff_argv[ac++] = amap_str;
    ff_argv[ac++] = "-af";
    ff_argv[ac++] = "asetpts=PTS-STARTPTS,aresample=async=1:min_hard_comp=0.100000";
    ff_argv[ac++] = "-f";
    ff_argv[ac++] = "s16le";
    ff_argv[ac++] = "-ac";
    ff_argv[ac++] = "2";
    ff_argv[ac++] = "-ar";
    ff_argv[ac++] = arate_str;
    ff_argv[ac++] = "pipe:3";
    ff_argv[ac] = NULL;

    pid_t pid = fork();
    if (pid < 0) {
        close_audio_handles(ad, bd);
        if (errfd >= 0) { close(errfd); unlink(log_path); }
        for (int i = 0; i < VP_VRING_N; i++) { free(vring[i].data); vring[i].data = NULL; }
        close(vp[0]); close(vp[1]);
        close(ap[0]); close(ap[1]);
        return -1;
    }

    if (pid == 0) {
        setpgid(0, 0);
        int vfd = vp[1];
        int afd = ap[1];
        if (vfd <= 3) vfd = fcntl(vfd, F_DUPFD, 4);
        if (afd <= 3) afd = fcntl(afd, F_DUPFD, 4);
        if (errfd >= 0 && errfd <= 3) errfd = fcntl(errfd, F_DUPFD, 4);

        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) dup2(devnull, STDIN_FILENO);
        if (vfd >= 0) dup2(vfd, STDOUT_FILENO);
        if (errfd >= 0) dup2(errfd, STDERR_FILENO);
        if (afd >= 0) dup2(afd, 3);

        for (int fd = 4; fd < 256; fd++) close(fd);

        execvp(ff, (char *const *)ff_argv);
        _exit(127);
    }

    if (errfd >= 0) close(errfd);
    close(vp[1]);
    close(ap[1]);

    pthread_mutex_lock(&mu);
    active = 1;
    stop_flag = 0;
    paused = 0;
    ended = 0;
    has_error = 0;
    err_msg[0] = '\0';
    snprintf(err_log_path, sizeof(err_log_path), "%s", log_path);
    child_pid = pid;
    vpipe_rd = vp[0];
    apipe_rd = ap[0];
    dec_w = w;
    dec_h = h;
    fps_val = fps;
    frame_bytes = fsz;
    vring_cap = alloc_sz;
    g_hw_codec = hw_codec;
    g_hw_src_w = hw_src_w;
    g_hw_src_h = hw_src_h;
    g_hw_scale_r = hw_sd;
    g_hw_seek_sec = (use_hw && client_seek && seek_sec > 0.25) ? seek_sec : 0.0;
    g_hw_active = 0;
    g_hw_fallback_req = 0;
    snprintf(g_dec_label, sizeof(g_dec_label), "%s", use_hw ? "HW:Cedar" : "SW");
    start_off = start_sec;
    dur_sec = duration_sec;
    ard_pos = awr_pos = aframes_play = 0;
    s_mute = 0;
    s_fade.g = 0.0f;
    has_audio = 0;
    audio_eof = 0;
    audio_peak = 0;
    v_rd = v_wr = v_cnt = 0;
    video_eof = 0;
    first_shown = 0;
    start_mono = mono_now();
    mono_base = start_mono;
    mono_accum = 0.0;
    audio_eof_mono = 0.0;
    audio_eof_sec = 0.0;
    last_audio_cb_mono = 0.0;
    audio_clk_active = 0;
    memset(&vclk_pll, 0, sizeof(vclk_pll));
    last_clk_err = 0.0;
    perf_reset_locked();
    is_http_stream = is_http;
    adev = ad;
    bt_dev = bd;
    g_vp_arate = neg_rate;
    g_opened_route = eff_route;
    g_opened_bt_conn = bt_st.connected ? 1 : 0;
    g_opened_bt_rate = (eff_route == BI_ROUTE_BT) ? bt_st.sample_rate : 0;
    g_opened_bt_delay_ms = (eff_route == BI_ROUTE_BT && bt_st.delay_tenth_ms > 0) ? (bt_st.delay_tenth_ms / 10) : 0;
    snprintf(g_opened_bt_mac, sizeof(g_opened_bt_mac), "%s", bt_st.dev_mac);
    g_opened_usb_conn = usb_st.connected ? 1 : 0;
    g_opened_usb_card = usb_st.card_index;

    int aok = (pthread_create(&audio_thr, NULL, audio_thread_fn, NULL) == 0);
    if (aok) athr_up = 1;
    int vok = (pthread_create(&video_thr, NULL, use_hw ? video_thread_hw_fn : video_thread_fn, NULL) == 0);
    if (vok) vthr_up = 1;
    pthread_mutex_unlock(&mu);

    if (!aok || !vok) {
        vplayer_stop();
        return -1;
    }
    if (ad > 0) SDL_PauseAudioDevice(ad, 0);
    if (bd != NULL) os_alsa_bt_pause(bd, 0);
    return 0;
}

void vplayer_set_paused(int p) {
    SDL_AudioDeviceID ad = 0;
    OsAlsaBtDev *bd = NULL;
    pthread_mutex_lock(&mu);
    if (active && paused != p) {
        if (p) {
            if (!audio_clk_active && first_shown) {
                mono_accum += mono_now() - mono_base;
            }
            if (audio_eof_mono > 0.0) {
                audio_eof_sec += mono_now() - audio_eof_mono;
                audio_eof_mono = mono_now();
            }
        } else {
            double nm = mono_now();
            mono_base = nm;
            if (vclk_pll.inited) vclk_pll.last_mono = nm;
            if (audio_eof_mono > 0.0) {
                audio_eof_mono = nm;
            }
        }
        paused = p;
        ad = adev;
        bd = bt_dev;
    }
    pthread_mutex_unlock(&mu);
    /* The SDL device keeps running while paused so the callback can fade out. */
    if (ad > 0 && !p) SDL_PauseAudioDevice(ad, 0);
    if (bd != NULL) os_alsa_bt_pause(bd, p ? 1 : 0);
}

void vplayer_toggle_pause(void) {
    pthread_mutex_lock(&mu);
    int np = !paused;
    pthread_mutex_unlock(&mu);
    vplayer_set_paused(np);
}

static double current_clock_locked(void) {
    if (!first_shown) return start_off;
    double delay_sec = (double)g_audio_delay_ms / 1000.0;
    int ar = (g_vp_arate > 0) ? g_vp_arate : VP_DEFAULT_ARATE;
    if (has_audio && (adev > 0 || bt_dev != NULL) && aframes_play > 0) {
        int bt_dly = g_opened_bt_delay_ms;
        if (bt_dly < 0) bt_dly = 0;
        else if (bt_dly > 500) bt_dly = 500;
        double sink_lat = (bt_dev != NULL) ? (0.480 + (double)bt_dly / 1000.0) : 0.012;
        audio_clk_active = 1;
        double now_m = mono_now();
        double raw_clk;
        if (audio_eof && (awr_pos - ard_pos) <= 0) {
            if (audio_eof_mono <= 0.0) {
                double asec = (double)aframes_play / (double)ar - sink_lat;
                if (asec < 0.0) asec = 0.0;
                audio_eof_sec = asec;
                audio_eof_mono = now_m;
            }
            double extra = paused ? 0.0 : (now_m - audio_eof_mono);
            if (extra < 0.0) extra = 0.0;
            raw_clk = start_off + audio_eof_sec + extra + delay_sec;
        } else {
            double asec = (double)aframes_play / (double)ar - sink_lat;
            /* Bluetooth refills in bursty 2048/4096-frame periods: feed raw frames to the PLL
               without sawtooth interpolation so playback glides at a steady 1.0x rate. */
            if (bt_dev == NULL && !paused && last_audio_cb_mono > 0.0) {
                double interp = now_m - last_audio_cb_mono;
                if (interp > 0.0) {
                    if (interp > 0.024) interp = 0.024;
                    asec += interp;
                }
            }
            if (asec < 0.0) asec = 0.0;
            raw_clk = start_off + asec + delay_sec;
        }
        if (raw_clk < start_off) raw_clk = start_off;
        double sm = cedar_av_pll_step(&vclk_pll, raw_clk, now_m, paused, &last_clk_err);
        return (sm < start_off) ? start_off : sm;
    }
    double elapsed = mono_accum + (paused ? 0.0 : (mono_now() - mono_base));
    return start_off + elapsed;
}

static int advance_video_clock_locked(int *out_got_frame) {
    int upload = 0;
    if (!first_shown) {
        int64_t pre_roll = is_http_stream ? 4096 : 1;
        if (v_cnt > 0 && ((awr_pos - ard_pos) >= pre_roll || audio_eof ||
                          (adev == 0 && bt_dev == NULL) ||
                          v_cnt >= (VP_VRING_N - 3) || (mono_now() - start_mono) > 4.0)) {
            double nm = mono_now();
            first_shown = 1;
            mono_base = nm;
            mono_accum = 0.0;
            memset(&vclk_pll, 0, sizeof(vclk_pll));
            last_clk_err = 0.0;
            perf_last_mono = nm;
            upload = 1;
        }
    } else if (!paused && v_cnt > 0) {
        if (audio_clk_active && (awr_pos - ard_pos) == 0 && !audio_eof &&
            v_cnt >= (VP_VRING_N * 3 / 4)) {
            if (v_cnt >= VP_VRING_N - 2) {
                vring[v_rd].valid = 0;
                v_rd = (v_rd + 1) % VP_VRING_N;
                v_cnt--;
                perf_dropped++;
                pthread_cond_signal(&cv_vspace);
            }
            upload = 1;
        } else {
            double clk = current_clock_locked();
            while (v_cnt > 1) {
                int next_idx = (v_rd + 1) % VP_VRING_N;
                if (vring[next_idx].pts <= clk) {
                    vring[v_rd].valid = 0;
                    v_rd = next_idx;
                    v_cnt--;
                    perf_dropped++;
                    pthread_cond_signal(&cv_vspace);
                } else {
                    break;
                }
            }
            /* Snap presentation to the nearest 60 Hz VSync boundary (8.3 ms half-period) */
            if (vring[v_rd].pts <= clk + 0.0083) {
                upload = 1;
            }
        }
    }
    if (out_got_frame) *out_got_frame = (upload && v_cnt > 0) ? 1 : 0;
    return upload;
}

void vplayer_tick_headless(void) {
    pthread_mutex_lock(&mu);
    if (!active) {
        pthread_mutex_unlock(&mu);
        return;
    }
    int got_frame = 0;
    advance_video_clock_locked(&got_frame);
    if (got_frame) {
        vring[v_rd].valid = 0;
        v_rd = (v_rd + 1) % VP_VRING_N;
        v_cnt--;
        pthread_cond_signal(&cv_vspace);
    }
    if (video_eof && v_cnt == 0 && (audio_eof || (awr_pos - ard_pos) <= 0)) {
        ended = 1;
    }
    pthread_mutex_unlock(&mu);
}

void vplayer_render(SDL_Renderer *ren, int win_w, int win_h) {
    if (!ren || win_w <= 0 || win_h <= 0) return;

    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    SDL_RenderClear(ren);

    pthread_mutex_lock(&mu);
    if (!active) {
        pthread_mutex_unlock(&mu);
        return;
    }

    int w = dec_w;
    int h = dec_h;
    int got_frame = 0;
    if (first_shown && !paused && v_cnt < perf_v_cnt_min) perf_v_cnt_min = v_cnt;
    advance_video_clock_locked(&got_frame);
    if (first_shown && !paused) {
        perf_ren_calls++;
        if (got_frame) perf_presented++;
    }

    if (got_frame && last_yuv && last_yuv_cap >= frame_bytes) {
        int sw = (vring[v_rd].w > 0) ? vring[v_rd].w : w;
        int sh = (vring[v_rd].h > 0) ? vring[v_rd].h : h;
        uint8_t *old = vring[v_rd].data;
        vring[v_rd].data = last_yuv;
        last_yuv = old;
        last_yuv_w = sw;
        last_yuv_h = sh;
        w = sw;
        h = sh;
        frame_gen++;
        vring[v_rd].valid = 0;
        v_rd = (v_rd + 1) % VP_VRING_N;
        v_cnt--;
        pthread_cond_signal(&cv_vspace);
    } else if (last_yuv_w > 0 && last_yuv_h > 0) {
        w = last_yuv_w;
        h = last_yuv_h;
    }

    if (video_eof && v_cnt == 0 && (audio_eof || (awr_pos - ard_pos) <= 0)) {
        ended = 1;
    }

    int draw_tex = first_shown && (w > 0) && (h > 0) && (last_yuv != NULL) && (last_yuv_w == w) && (last_yuv_h == h);
    int sm = scale_mode;
    const uint8_t *ly = last_yuv;
    uint64_t fgen = frame_gen;
    int use_shader = shader_is_active();
    pthread_mutex_unlock(&mu);

    if (draw_tex) {
        SDL_Rect src = { 0, 0, w, h };
        SDL_Rect dst = { 0, 0, win_w, win_h };
        int use_src = 0;
        if (sm == VP_SCALE_STRETCH) {
            /* full dst */
        } else if (sm == VP_SCALE_FILL) {
            use_src = 1;
            float sx = (float)win_w / (float)w;
            float sy = (float)win_h / (float)h;
            if (sx > sy) {
                int ch = (int)((float)win_h / sx + 0.5f);
                if (ch < 2) ch = 2;
                if (ch > h) ch = h;
                src.y = (h - ch) / 2;
                src.h = ch;
            } else {
                int cw = (int)((float)win_w / sy + 0.5f);
                if (cw < 2) cw = 2;
                if (cw > w) cw = w;
                src.x = (w - cw) / 2;
                src.w = cw;
            }
        } else {
            float sx = (float)win_w / (float)w;
            float sy = (float)win_h / (float)h;
            float s = (sx < sy) ? sx : sy;
            int dw = (int)((float)w * s + 0.5f);
            int dh = (int)((float)h * s + 0.5f);
            dst.x = (win_w - dw) / 2;
            dst.y = (win_h - dh) / 2;
            dst.w = dw;
            dst.h = dh;
        }

        int used_shader = 0;
        if (use_shader) {
            used_shader = shader_render_yuv_to_target(ren, ly, w, h, fgen,
                                                      &src, &dst, ++render_fcnt);
        }
        if (!used_shader) {
            int tex_recreated = 0;
            if (!yuv_tex || tex_w != w || tex_h != h) {
                if (yuv_tex) SDL_DestroyTexture(yuv_tex);
                tex_is_yv12 = 0;
#if SDL_VERSION_ATLEAST(2, 0, 8)
                SDL_SetYUVConversionMode(SDL_YUV_CONVERSION_BT709);
#endif
                yuv_tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_IYUV,
                                            SDL_TEXTUREACCESS_STREAMING, w, h);
                if (!yuv_tex) {
                    yuv_tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_YV12,
                                                SDL_TEXTUREACCESS_STREAMING, w, h);
                    if (yuv_tex) tex_is_yv12 = 1;
                    else fprintf(stderr, "[vplayer] SDL_CreateTexture YUV failed: %s\n", SDL_GetError());
                }
                tex_w = w;
                tex_h = h;
                tex_recreated = (yuv_tex != NULL);
            }
            if (yuv_tex && (got_frame || tex_recreated)) {
                double up_t0 = mono_now();
                const uint8_t *y_ptr = ly;
                const uint8_t *u_ptr = y_ptr + (size_t)w * (size_t)h;
                const uint8_t *v_ptr = u_ptr + ((size_t)w * (size_t)h) / 4U;
                if (tex_is_yv12) {
                    SDL_UpdateYUVTexture(yuv_tex, NULL, y_ptr, w, v_ptr, w / 2, u_ptr, w / 2);
                } else {
                    SDL_UpdateYUVTexture(yuv_tex, NULL, y_ptr, w, u_ptr, w / 2, v_ptr, w / 2);
                }
                double up_dt = mono_now() - up_t0;
                if (up_dt > 0.0) {
                    pthread_mutex_lock(&mu);
                    perf_upload_us += (uint64_t)(up_dt * 1e6);
                    perf_upload_cnt++;
                    pthread_mutex_unlock(&mu);
                }
            }
            if (yuv_tex) {
                SDL_RenderCopy(ren, yuv_tex, use_src ? &src : NULL, &dst);
            }
        }
    }

    pthread_mutex_lock(&mu);
    if (active && !paused && first_shown) {
        double nm = mono_now();
        if (perf_last_mono <= 0.0) {
            perf_last_mono = nm;
        } else if (nm - perf_last_mono >= 3.0) {
            double dt = nm - perf_last_mono;
            double ren_fps = (double)perf_ren_calls / dt;
            double vid_fps = (double)perf_presented / dt;
            double avg_copy = (perf_copy_cnt > 0) ? ((double)perf_copy_us / (double)perf_copy_cnt / 1000.0) : 0.0;
            double avg_up = (perf_upload_cnt > 0) ? ((double)perf_upload_us / (double)perf_upload_cnt / 1000.0) : 0.0;
            int vqm = (perf_v_cnt_min == 999) ? v_cnt : perf_v_cnt_min;
            char mode_s[24];
            snprintf(mode_s, sizeof(mode_s), "%s", g_dec_label[0] ? g_dec_label : "SW");
            int drp = perf_dropped;
            double err_ms = last_clk_err * 1000.0;
            perf_last_mono = nm;
            perf_ren_calls = 0;
            perf_presented = 0;
            perf_dropped = 0;
            perf_v_cnt_min = 999;
            perf_copy_us = 0;
            perf_copy_cnt = 0;
            perf_upload_us = 0;
            perf_upload_cnt = 0;
            pthread_mutex_unlock(&mu);
            fprintf(stderr,
                    "[vplayer] perf mode=%s %dx%d ren_fps=%.1f vid_fps=%.1f drop=%d vq_min=%d copy=%.2fms up=%.2fms err=%.1fms\n",
                    mode_s, w, h, ren_fps, vid_fps, drp, vqm, avg_copy, avg_up, err_ms);
            return;
        }
    }
    pthread_mutex_unlock(&mu);
}

int vplayer_set_shader(const char *preset_path, char *err_out, size_t err_sz) {
    return shader_load(preset_path, err_out, err_sz);
}

int vplayer_take_shader_error(char *out, size_t out_sz) {
    return shader_take_error(out, out_sz);
}

void vplayer_get_state(VPlayerState *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    pthread_mutex_lock(&mu);
    out->active = active;
    out->paused = paused;
    out->buffering = active && !first_shown && !has_error && !ended;
    out->ended = ended;
    out->has_error = has_error;
    out->has_audio = has_audio;
    out->position_sec = current_clock_locked();
    out->duration_sec = dur_sec;
    out->dec_w = dec_w;
    out->dec_h = dec_h;
    out->audio_frames = aframes_play;
    out->audio_peak = audio_peak;
    out->hw_active = g_hw_active;
    snprintf(out->dec_label, sizeof(out->dec_label), "%s", g_dec_label);
    snprintf(out->error, sizeof(out->error), "%s", err_msg);
    pthread_mutex_unlock(&mu);
}
