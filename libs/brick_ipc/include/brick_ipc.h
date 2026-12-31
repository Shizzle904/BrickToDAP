#ifndef BRICK_IPC_H
#define BRICK_IPC_H

/*
 * libbrick_ipc — Lock-free / Atomic Cross-Process State & Control Protocol
 *
 * Design invariants:
 * - ZERO <SDL.h> dependency (100% testable on host via host-tests).
 * - All runtime files reside strictly under /tmp/ (or overridden test dir via bi_set_runtime_dir).
 * - All writes use O_NONBLOCK | O_CLOEXEC + .tmp + rename() atomic replacement.
 * - All reads use stat.st_mtime caching to avoid redundant JSON parsing.
 * - Unified player state uses position_ms / duration_ms (Conflict Resolution D5).
 * - Shared static assets follow: Env Var -> /mnt/SDCARD/System/ -> Local fallback (D5).
 */

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BI_MAX_PATH 256

/* =========================================================================
 * 1. Runtime Directory Override & Shared Asset Path Resolution (D5)
 * ========================================================================= */

void        bi_set_runtime_dir(const char *dir); /* Default "/tmp"; tests may override */
const char *bi_get_runtime_dir(void);
uint64_t    bi_now_ms_monotonic(void);

typedef enum {
    BI_ASSET_FONT_PRIMARY = 0, /* $BRICK_FONT_DIR/font.otf -> /mnt/SDCARD/System/fonts/font.otf -> /usr/trimui/res/full.ttf */
    BI_ASSET_FONT_DIR,         /* $BRICK_FONT_DIR -> /mnt/SDCARD/System/fonts */
    BI_ASSET_CACERT,           /* $SSL_CERT_FILE -> /mnt/SDCARD/System/certs/cacert.pem */
    BI_ASSET_THEME_DIR,        /* $BRICK_THEME_DIR -> /mnt/SDCARD/System/bricktodap/themes */
    BI_ASSET_CONFIG_DIR        /* $BRICK_CONFIG_DIR -> /mnt/SDCARD/System/bricktodap */
} BiAssetKind;

int bi_resolve_asset_path(BiAssetKind kind, const char *local_fallback,
                          char *out_path, size_t out_sz);

/* =========================================================================
 * 2. Low-Level Atomic IO, Stat-Cached Read & Strict JSON Escaping
 * ========================================================================= */

typedef struct {
    int64_t mtime_sec;
    int64_t mtime_nsec;
    size_t  size;
    ino_t   ino;
    int     valid;
} BiFileCache;

size_t bi_json_escape(const char *src, char *dst, size_t dst_sz);
int    bi_write_file_atomic(const char *path, const void *data, size_t len);
int    bi_read_file_cached(const char *path, BiFileCache *cache,
                           char *out_buf, size_t buf_sz, size_t *out_len);
int    bi_send_ctl_cmd(const char *ctl_path, const char *cmd_line);

/* =========================================================================
 * 3. Desktop Shell PID & Theme Hot-Reload IPC
 * ========================================================================= */

int      bi_shell_write_pid(int pid);
void     bi_shell_clear_pid(void);
int      bi_is_shell_active(void); /* Checks bricktodap.pid (and legacy brick_shell.pid) + /proc/<pid>/cmdline */

uint32_t bi_theme_bump_rev(void);
uint32_t bi_theme_read_rev(void);

/* =========================================================================
 * 4. Unified Audio Route Arbitration (/tmp/audio_route)
 * ========================================================================= */

typedef enum {
    BI_ROUTE_BUILTIN = 0, /* "builtin" */
    BI_ROUTE_BT,          /* "bt" */
    BI_ROUTE_USB          /* "usb" */
} BiAudioRoute;

typedef struct {
    BiAudioRoute effective;
    BiAudioRoute auto_route;
    int          manual_override;
    BiAudioRoute manual_route;
    uint64_t     updated_ms;
} BiAudioRouteState;

const char  *bi_audio_route_name(BiAudioRoute r);
BiAudioRoute bi_audio_route_from_name(const char *s);
int          bi_audio_route_lock(void);
void         bi_audio_route_unlock(int lock_fd);
int          bi_audio_route_read(BiAudioRouteState *out, BiFileCache *cache);
int          bi_audio_route_write(const BiAudioRouteState *st);

/* =========================================================================
 * 5. Unified Media Player State & Control (Sonata & Kikoeru)
 * ========================================================================= */

typedef enum {
    BI_PLAYER_NONE = -1,  /* External app (e.g. Jellyfin) preempting all bg players */
    BI_PLAYER_SONATA = 0, /* /tmp/vibe_state.json + /tmp/vibe.ctl */
    BI_PLAYER_KIKOERU     /* /tmp/kikoeru_state.json + /tmp/kikoeru.ctl */
} BiPlayerId;

typedef enum {
    BI_PLAY_STOPPED = 0,
    BI_PLAY_PLAYING,
    BI_PLAY_PAUSED,
    BI_PLAY_BUFFERING
} BiPlayStatus;

typedef struct {
    BiPlayerId   player;
    BiPlayStatus status;
    char         title[192];
    char         artist[128];
    char         album[128];
    char         format[32];    /* e.g. "FLAC 96k/24b", "DSD256", "MP3" */
    char         output[32];    /* e.g. "USB-UAC2", "LDAC", "SPK" */
    int          sample_rate;
    int          bit_depth;
    uint64_t     position_ms;   /* Canonical field (D5) */
    uint64_t     duration_ms;   /* Canonical field (D5) */
    uint64_t     updated_ms;
    uint32_t     cover_rev;     /* 0 = no cover; else key of /tmp/<player>_cover.rgba (see bi_cover_*) */
} BiPlayerState;

typedef struct {
    uint64_t     last_publish_ms;
    BiPlayStatus last_status;
    char         last_title[192];
    uint32_t     last_cover_rev;
} BiStateThrottle;

static inline uint32_t bi_ms_to_sec(uint64_t ms) {
    return (uint32_t)(ms / 1000ULL);
}

/* Publishes state when >= 1000ms elapsed or on status/title change (force=1 bypasses throttle) */
int bi_player_state_publish(BiStateThrottle *thr, const BiPlayerState *st,
                            uint64_t now_ms, int force);
int bi_player_state_read(BiPlayerId id, BiPlayerState *out, BiFileCache *cache);
int bi_player_get_active(BiPlayerState *out_state); /* Returns 1 if playing/paused found, 0 if none */
int bi_player_send_cmd(BiPlayerId id, const char *cmd); /* "toggle","play","pause","next","prev","show","quit" */
int bi_player_preempt_others(BiPlayerId self); /* Quits competing background players; returns count preempted */
/* FN "pause" action, shared by every app: on=1 pauses the playing player and remembers it in
 * /tmp/brick_fn_paused; on=0 resumes only a player that FN itself paused (never one the user
 * paused by hand). Returns 1 if a command was sent, 0 otherwise. */
int bi_fn_pause_apply(int on);

/* -------------------------------------------------------------------------
 * 5b. Now-Playing Cover Export (player -> desktop shell)
 *
 * Players decode their current cover once per track/work change and export a
 * small square RGBA image to /tmp/<vibe|kikoeru>_cover.rgba (16-byte header
 * "BCV1" + w + h + rev, then w*h*4 pixels, written atomically). The same rev
 * is published as BiPlayerState.cover_rev, so readers only touch the file when
 * the rev changes. rev = bi_cover_key(stable id string), never 0.
 * Writers MUST call these from a worker thread (decode + ~256 KB write).
 * ------------------------------------------------------------------------- */
#define BI_COVER_SIZE    256   /* Recommended export edge (px) */
#define BI_COVER_MAX_DIM 512

uint32_t bi_cover_key(const char *stable_id); /* FNV-1a of id (e.g. song path / "RJ123"), never 0 */
int      bi_cover_publish(BiPlayerId id, uint32_t rev, const uint8_t *rgba, int w, int h);
void     bi_cover_clear(BiPlayerId id);
/* Reads the cover if its header rev == want_rev. Caller frees *out_rgba.
 * Returns 0 on success, 1 if the file holds another rev (try later), -1 if absent/invalid. */
int      bi_cover_read(BiPlayerId id, uint32_t want_rev, uint8_t **out_rgba, int *out_w, int *out_h);

/* =========================================================================
 * 6. Bluetooth Daemon IPC (/tmp/btaudio_state.json, /tmp/btaudio_cmd)
 * ========================================================================= */

#define BI_BT_MAX_PAIRED 8

typedef struct {
    char mac[24];
    char name[64];
    int  connected;
} BiBtPairedDev;

typedef struct {
    int  daemon_running;
    int  connected;
    int  stream_running;
    char dev_mac[24];
    char dev_name[96];
    char pcm_path[160];
    char active_codec[32];
    int  sample_rate;
    int  vol_pct;
    int  soft_volume;
    int  delay_tenth_ms; /* BlueALSA A2DP delay in 0.1 ms units (0 if unknown) */
    int  bat_pct;       /* -1 = unavailable, 0..100 = headset battery percentage */
    BiBtPairedDev paired[BI_BT_MAX_PAIRED];
    int  paired_count;
} BiBtState;

int bi_bt_state_read(BiBtState *out, BiFileCache *cache);
int bi_bt_send_cmd(const char *cmd);

/* =========================================================================
 * 7. USB Audio, 10-Band EQ Shm & DSD Lock (/tmp/usbaudio_*, /tmp/usbeq_*)
 * ========================================================================= */

#define BI_USBEQ_MAGIC     0x55534245u
#define BI_USBEQ_ABI_VER   1u
#define BI_USBEQ_MAX_BANDS 10

typedef struct {
    int32_t type;    /* 0=PK, 1=LS, 2=HS */
    int32_t enabled;
    float   freq_hz;
    float   gain_db;
    float   q;
} BiEqBand;

typedef struct {
    uint32_t magic;
    uint32_t abi_ver;
    uint32_t version;
    int32_t  enabled;
    int32_t  eq_mode;
    int32_t  auto_preamp;
    int32_t  num_bands;
    float    preamp_db;
    BiEqBand bands[BI_USBEQ_MAX_BANDS];
    int32_t  sw_vol_active;
    float    sw_vol_gain;
} BiEqShm;

typedef struct {
    int  daemon_running;
    int  connected;
    int  card_index;
    char card_name[128];
    int  sys_vol;
    int  muted;
    int  eq_enabled;
    int  hp_plugged;
    int  usbdsd_locked;
} BiUsbAudioState;

int bi_usbaudio_state_read(BiUsbAudioState *out, BiFileCache *cache);
int bi_usbaudio_send_cmd(const char *cmd);
int bi_eq_shm_read(const char *shm_path, BiEqShm *out);
int bi_eq_shm_write(const char *shm_path, const BiEqShm *in, int preserve_sw_vol);

int bi_usbdsd_lock_acquire(int owner_pid);
int bi_usbdsd_lock_release(int owner_pid);
int bi_usbdsd_is_locked(void);

/* =========================================================================
 * 8. PowerTuner & DE2 Hardware OSD IPC (D4: /tmp/powertuner.ctl, trimui_osdd)
 * ========================================================================= */

int bi_powertuner_send_cmd(const char *cmd);
/* While audio plays: the least CPU this process needs to keep up (khz 0 = nothing special). Unlike an app's own
 * CPU mode it also holds in the background and with the screen off, and it never lowers anything.
 * Call it on every loop turn; it only sends on a change, plus a slow repeat for a restarted daemon. */
void bi_powertuner_audio_floor(int khz, int cores);
/* Adaptive clock mode: what this process needs right now (khz 0 = release) and whether it owns the
 * screen. Call on every loop turn; it sends on a change and repeats so the daemon does not expire it. */
void bi_powertuner_adapt(int khz, int cores, int fg);
/* Same, for an app that must not see the clock move mid-stream: applied at once, never boosted */
void bi_powertuner_adapt_steady(int khz, int cores, int fg);
/* total = underruns since this process started; only the increase is reported */
void bi_powertuner_adapt_xruns(unsigned total);
/* Short lift for bursts: key presses, track changes. Rate limited. */
void bi_powertuner_adapt_boost(int khz, int ms);
/* What the running daemon currently has applied (BpTunePreset / BpEcoMode values). The CPU settings belong
 * to the daemon, so a UI must not show its own process-local bp_*_get_*() while this succeeds.
 * Returns 0 on success; -1 (outputs untouched) when the daemon is not running or publishes no state. */
/* 1 = the adaptive clock is switched on, 0 = off, -1 = no daemon that has it */
int bi_powertuner_adaptive_read(void);
int bi_powertuner_state_read(int *preset, int *eco_mode);
int bi_osd_toast_send(const char *id, const char *text, const char *bg_png_path, int duration_ms);
int bi_osd_device_toast_send(const char *dev_kind, const char *dev_name,
                             int connected, int duration_ms);
int bi_osd_wifi_toast_send(const char *state, const char *message, int duration_ms);

/* =========================================================================
 * 9. Tailscale IPC (/tmp/tailscale_state.json)
 * ========================================================================= */

typedef struct {
    int  daemon_running;
    char backend_state[32];
    char self_ip[64];
    char self_host[128];
    int  online_peers;
    int  total_peers;
} BiTailscaleState;

int bi_tailscale_state_read(BiTailscaleState *out, BiFileCache *cache);
int bi_tailscale_state_write(const BiTailscaleState *in);

/* =========================================================================
 * 10. Loosely Coupled Common-Module Helpers (EQ, BT, Route, SettingsUI)
 * ========================================================================= */

#define BI_EQ_MAX_PRESETS        11 /* 7 built-in + 4 custom slots */
#define BI_BT_CODEC_PRESET_COUNT 6

typedef enum {
    BI_EQ_TGT_USB = 0,
    BI_EQ_TGT_BUILTIN = 1,
    BI_EQ_TGT_BT = 2
} BiEqTarget;

typedef struct {
    char id[32];
    char name_zh[64];
    char name_en[64];
    int  is_custom;
} BiEqPresetSummary;

typedef struct {
    int  idx;
    char token[24];
    char label_zh[48];
    char label_en[48];
} BiBtCodecPreset;

BiEqTarget bi_common_eq_active_target(void);
int bi_common_eq_get_summary(BiEqTarget tgt, int *out_enabled,
                             char *out_preset_id, size_t id_sz,
                             char *out_preset_name, size_t nm_sz, int is_zh);
int bi_common_eq_set_enabled(BiEqTarget tgt, int enabled);
int bi_common_eq_set_preset(BiEqTarget tgt, const char *preset_id);
/* Builds an EQ block for one app without touching the shared one: starts from the target's
 * current settings, then applies preset_id (NULL/"" = keep the bands) and force_on (-1 = keep).
 * Write it with bi_eq_shm_write() to the file named by $BRICK_EQ_OVERRIDE; the usbeq ALSA plugin
 * in that process uses it in place of the shared EQ. Returns -1 when the preset does not exist. */
int bi_common_eq_compose(BiEqTarget tgt, int force_on, const char *preset_id, BiEqShm *out);
int bi_common_eq_list_presets(BiEqPresetSummary *out, int max_n, int is_zh);

int bi_common_bt_codec_presets(BiBtCodecPreset *out, int max_n);
int bi_common_bt_set_codec(int idx);
int bi_common_bt_switch_mac(const char *mac);
int bi_common_bt_toggle_connect(void);

int bi_common_route_set(int manual_override, BiAudioRoute manual_route);

int bi_settings_ui_launch_path(char *out_path, size_t out_sz);
int bi_settings_ui_available(void);

/* =========================================================================
 * App-launch transition (drawn by brick_osd over the gap between two windows)
 * =========================================================================
 * Desktop: bi_splash_set_face + bi_splash_open before closing its window, bi_splash_arm_close
 * before the first frame after it is back. Apps: bi_splash_cover as soon as they decide to give
 * the screen up. bu_gfx_* (and the apps' own equivalents) do the rest: arm_ready after creating
 * a window, frame_done after each present, wait before destroying the window. */

typedef struct {
    int x, y, w, h, radius;            /* the card or list row on the desktop */
    int icon_x, icon_y, icon_size;     /* its icon, size 0 = none */
} BiSplashFrom;

void bi_splash_set_face(const char *glyph, const char *title); /* inherited by child processes */
void bi_splash_open(const BiSplashFrom *from, const char *glyph, const char *title, int hold_ms);
void bi_splash_cover(const char *glyph, const char *title, int hold_ms); /* NULL title = inherited face */
void bi_splash_wait(void);             /* until the window may go; at most 450 ms, once */
void bi_splash_arm_ready(void);
void bi_splash_arm_close(const BiSplashFrom *to);
void bi_splash_frame_done(void);       /* a no-op unless armed */
int  bi_splash_is_active(void);

#define BI_SPLASH_HOLD_APP    8000     /* apps that report their first frame */
#define BI_SPLASH_HOLD_OTHER   900     /* anything else: just hide the start */
#define BI_SPLASH_HOLD_RETURN 3000

#ifdef __cplusplus
}
#endif

#endif /* BRICK_IPC_H */
