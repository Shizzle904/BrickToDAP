#ifndef VPLAYER_H
#define VPLAYER_H

#include <SDL.h>

typedef struct {
    int     active;
    int     paused;
    int     buffering;
    int     ended;
    int     has_error;
    int     has_audio;
    double  position_sec;
    double  duration_sec;
    int     dec_w;
    int     dec_h;
    int64_t audio_frames;
    int     audio_peak;
    int     hw_active;
    char    dec_label[24];
    char    error[160];
} VPlayerState;

typedef struct {
    int hw_codec;      /* 0 = SW, CDC_CODEC_H264 (277), CDC_CODEC_H265 (278) */
    int src_w;
    int src_h;
    int scale_ratio;   /* 0 = 1:1, 1 = 1/2, 2 = 1/4 */
    int audio_map_idx; /* >= 0: map 0:a:<idx>? (DirectPlay/offline); -1: default 0:a:0? */
} VPlayerStartParams;

typedef enum {
    VP_SCALE_FIT = 0,     /* 适配画面 */
    VP_SCALE_STRETCH,     /* 拉伸 */
    VP_SCALE_FILL,        /* 保持比例填满 */
    VP_SCALE_COUNT
} VpScaleMode;

/* Finds a full-featured ffmpeg binary (with rawvideo/s16le/mp4 support).
 * Returns 1 if full static/local ffmpeg found, 0 if only fallback found. */
int vplayer_find_ffmpeg(char *out, size_t out_sz);

int  vplayer_init(void);
void vplayer_shutdown(void);

void vplayer_set_scale_mode(int mode);
int  vplayer_get_scale_mode(void);
const char *vplayer_scale_mode_label(int mode);

void vplayer_set_audio_delay_ms(int ms);
int  vplayer_get_audio_delay_ms(void);

int  vplayer_start(const char *source, int is_http, int client_seek,
                   int dec_w, int dec_h, int fps, int exact_scale,
                   double start_sec, double seek_sec, double duration_sec);
int  vplayer_start_ex(const char *source, int is_http, int client_seek,
                      int dec_w, int dec_h, int fps, int exact_scale,
                      double start_sec, double seek_sec, double duration_sec,
                      const VPlayerStartParams *params);
int  vplayer_take_hw_fallback(void);
void vplayer_stop(void);
void vplayer_set_paused(int paused);
void vplayer_toggle_pause(void);

/* Suspend/reopen audio & reset GL/SDL textures around SettingsUI foreground jumps */
void vplayer_suspend_audio(void);
/* Returns 0 if reopened at same sample rate, 1 if sample rate changed (caller should re-seek), -1 on error */
int  vplayer_reopen_audio(void);
/* Returns 1 if active audio route/device changed and needs reopen (calls vplayer_reopen_audio) */
int  vplayer_sync_audio_route(int *out_rate_changed);
void vplayer_gfx_reset(void);

int  vplayer_set_shader(const char *preset_path, char *err_out, size_t err_sz);
int  vplayer_take_shader_error(char *out, size_t out_sz);

/* Call from main SDL loop to advance/upload YUV frames and draw to screen. */
void vplayer_render(SDL_Renderer *ren, int win_w, int win_h);
/* Advances A/V clock and drains expired frames without GPU upload/draw (screen-off mode). */
void vplayer_tick_headless(void);
void vplayer_get_state(VPlayerState *out);

#endif
