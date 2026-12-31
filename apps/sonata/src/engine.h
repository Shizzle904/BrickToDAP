#pragma once
#include <stdint.h>
#include <stddef.h>
#include "oversample/os_engine.h"

#define ENGINE_MAX_USB_RATES 16

#define ENGINE_DAC_FMT_S16        (1u << 0)
#define ENGINE_DAC_FMT_S24        (1u << 1)
#define ENGINE_DAC_FMT_S32        (1u << 2)
#define ENGINE_DAC_FMT_DSD_U32_BE (1u << 3)
#define ENGINE_DAC_FMT_DSD_U32_LE (1u << 4)
#define ENGINE_DAC_FMT_DSD_U16_BE (1u << 5)
#define ENGINE_DAC_FMT_DSD_U16_LE (1u << 6)
#define ENGINE_DAC_FMT_DSD_USBRAW (1u << 8)

typedef struct {
    int    valid;      /* a track has actually started playing */
    int    song;       /* index into g_songs */
    int    paused, ended, shuffle, repeat;   /* repeat: 0 off, 1 all, 2 one */
    double elapsed, dur;
} Snap;

typedef enum {
    ENGINE_ROUTE_DMIX = 0,
    ENGINE_ROUTE_BUILTIN_DIRECT = 1,
    ENGINE_ROUTE_USB = 2,
    ENGINE_ROUTE_BT = 3
} EngineAudioRoute;

typedef struct {
    EngineAudioRoute out_route;
    int          use_usb;
    int          allow_dsd;
    int          card_index;
    int          hi_res_32bit;
    int          native_rate;
    int          sw_vol_fallback;
    int          supported_rates[ENGINE_MAX_USB_RATES];
    int          num_supported_rates;
    unsigned int dac_fmt_mask; /* ENGINE_DAC_FMT_* probed from stream0 or built-in codec */
    int          max_native_dsd_osr; /* 0 = none, 64 / 128 / 256 */
    int          bt_hw_bits;   /* 24 for LDAC/aptX-HD, 16 for SBC/AAC/aptX */
    char         bt_codec[24];
    OsOutMode    oversample_out_mode;
    OsFilter     oversample_filter;
    OsMult       oversample_mult;
    int          oversample_avoid_352k; /* 1 = redirect 352.8k: REF->384k, CHAR->integer 4x */
    OsDsdMode    oversample_dsd_mode; /* OS_DSD_MODE_NATIVE (default) / OS_DSD_MODE_DOP */
    int          oversample_headroom; /* OsHeadroomMode: 0=off, 1=static -1.5dB, 2=dynamic True-Peak */
} EngineAudioConfig;

typedef struct {
    EngineAudioRoute out_route;
    int    using_usb;
    int    card_index;
    int    sample_rate;
    int    swr_rate;       /* Intermediate base rate fed to oversampler (Hz) */
    int    bit_depth;      /* SDL transport bit depth (16 or 32) */
    int    hw_bit_depth;   /* Effective DAC hardware bit depth (16, 24, or 32) */
    int    direct_hw;      /* 1 = opened hw:N,0 directly (bypassing ALSA plug) */
    int    is_float;
    int    playing_valid;
    char   bt_codec[24];
    int    src_sample_rate;
    int    src_bit_depth;
    int    src_channels;
    int    src_bitrate_kbps;
    char   src_codec[24];
    OsOutMode os_out_mode;   /* Effective active output engine */
    OsFilter  os_filter;     /* Effective active pre-filter */
    int       os_factor;     /* Effective factor (1/2/4/8 for PCM, 64/128/256 for DSD) */
    int    os_is_dop;      /* 1 = active DoP v1.1 DSD64/DSD128 transport */
    int    os_is_native_dsd; /* 1 = active ALSA direct Native DSD transport */
} EngineAudioInfo;

extern volatile int g_track_changed;

int  engine_init(void);
void engine_shutdown(void);
int  engine_has_open_device(void);
void engine_suspend_audio(void);

void engine_reconfigure_audio(const EngineAudioConfig *cfg, int force_pause);
void engine_get_audio_info(EngineAudioInfo *out);
void engine_get_vu(float *out_l, float *out_r);

void engine_start_queue(const int *songs, int n, int startpos); /* songs==NULL: whole library, startpos = song index */
int  engine_shuffle_queue(const int *songs, int n);              /* returns first song */
void engine_toggle_pause(void);
void engine_set_pause(int p);
void engine_pause_silent(void);
void engine_next(void);
void engine_prev(void);
void engine_seek(double delta_sec);
void engine_toggle_shuffle(void);
void engine_cycle_repeat(void);
void engine_snapshot(Snap *s);
int  engine_peek(int16_t *out, int frames);   /* upcoming samples, for the visualizer */
void engine_reset(void);     /* stop and clear the queue */
void engine_resize(void);    /* call after g_songs changed */
const char *engine_audio_info(void);          /* which SDL audio driver / format we actually got */
int  engine_diag(char *buf, size_t sz);       /* 1 if there were underruns / late callbacks since the last call */
unsigned engine_underruns(void);             /* underruns since start, never reset */
void engine_set_vis_sync(int ms);             /* visualizer timing offset (positive = later) */
void engine_start_queue_seek(const int *songs, int n, int startpos, double seek);
void engine_set_modes(int shuffle, int repeat);
void  engine_eq_set(int band, float db);      /* 10 bands (31 Hz .. 16 kHz), -12..+12 dB */
float engine_eq_get(int band);
void  engine_eq_reset(void);                  /* back to flat */
void  engine_set_eq_bypass(int bypass);       /* U8: bypass built-in EQ when USB global EQ is active */
int   engine_get_eq_bypass(void);
int   engine_has_active_eq(void);

/* U1: Sleep timer master gain fade-out & end-of-track / end-of-album stop */
void  engine_set_master_gain(float gain);     /* 0.0 .. 4.0 (soft-clipped > 1.0) */
void  engine_set_stop_after(int mode, const char *album_name); /* 0=off, 1=after track, 2=after album */
int   engine_consume_sleep_stop(void);        /* returns 1 once when boundary sleep stop fired */

/* U3: Queue inspection, editing & direct jump */
int   engine_get_queue(int *out_songs, int max, int *out_cur_idx);
int   engine_get_queue_all(int **out_songs, int *out_cur_idx);
int   engine_queue_insert_next(int song_idx);
int   engine_queue_append(int song_idx);
int   engine_queue_move(int from_idx, int to_idx);
int   engine_queue_remove(int order_idx);
void  engine_jump_queue(int order_idx);

/* U7: ReplayGain loudness normalization */
typedef enum {
    RG_OFF = 0,
    RG_TRACK = 1,
    RG_ALBUM = 2,
    RG_COUNT = 3
} ReplayGainMode;

void           engine_set_replaygain_mode(ReplayGainMode mode);
ReplayGainMode engine_get_replaygain_mode(void);

/* U8: Exact target song index (even before decoder finishes opening next track) */
int   engine_get_target_song(void);

/* Tube H2: second-harmonic tube glow, rendered in the decoder on the resampler output,
 * before SoC oversampling (so at the source-family rate, not the oversampled one).
 * Preset / parameter / match changes and switching off apply live and gaplessly (10 ms
 * parameter glide, 20 ms crossfade); while it is on the decoder stays at most ~1.5 s
 * ahead so they are heard quickly. Switching on re-renders from the play position with a
 * short fade. DoP / Native DSD untouched.
 * Presets: 0 Initial, 1 Transparent, 2 Warm, 3 Rich, 4 = custom parameters. */
#define ENGINE_TUBE_PRESET_COUNT 4            /* built-in presets */
#define ENGINE_TUBE_CUSTOM       4            /* preset index of the custom parameter set */
#define ENGINE_TUBE_NPARAM       5            /* 0 voice dB, 1 even, 2 knee dB, 3 soft %, 4 output dB */
void  engine_set_tube(int on);
int   engine_get_tube(void);
void  engine_set_tube_preset(int k);          /* 0..ENGINE_TUBE_CUSTOM */
int   engine_get_tube_preset(void);
void  engine_set_tube_match(int on);          /* automatic K-weighted loudness match (+/-3 dB) */
int   engine_get_tube_match(void);
void  engine_get_tube_params(double v[ENGINE_TUBE_NPARAM]);       /* values in effect (preset or custom) */
void  engine_set_tube_custom(const double v[ENGINE_TUBE_NPARAM]); /* store custom set (no preset switch) */
void  engine_get_tube_custom(double v[ENGINE_TUBE_NPARAM]);
void  engine_tube_param_range(int i, double *lo, double *hi, double *step);
int   engine_tube_active(void);               /* on, and the track now playing was rendered with it */

/* Headphone crossfeed (see libs/brick_audio/include/crossfeed.h for ranges). */
void  engine_set_crossfeed(int on);
int   engine_get_crossfeed(void);
void  engine_set_crossfeed_params(int fcut_hz, int feed_db10);
void  engine_get_crossfeed_params(int *fcut_hz, int *feed_db10);
/* Tape / vinyl / sampler colouring (libs/brick_audio/include/style_fx.h), in Tube H2's place in
 * the chain. Tube and style exclude each other: switching one on switches the other off. */
void  engine_set_style(int kind);                      /* STYLE_OFF .. */
void  engine_get_style(int *kind, int *level, int *opt1, int *opt2);
void  engine_set_style_params(int level, int opt1, int opt2);
/* Convolver with an impulse response from <config dir>/ir/ (libs/brick_audio/include/ir_fx.h);
 * the file name has no path. Off or no file = not in the signal path. */
void  engine_set_ir(int on);
int   engine_get_ir(void);
void  engine_set_ir_file(const char *name);
void  engine_get_ir_file(char *out, size_t n);
void  engine_set_ir_mix(int percent);
int   engine_get_ir_mix(void);
