#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "platform_brick.h"
#include "ui_bridge.h"
#include "kikoeru.h"
#include "engine.h"
#include "download.h"
#include "audio_ipc.h"
#include "brick_platform.h"
#include "brick_ipc.h"
#include "brick_file.h"
#include "brick_ui.h"
#include "brick_audio.h"
#include "ui_opt_popup.h"
#include "scr_hw.h"
#include "cJSON.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static inline const char *eq_preset_label(const BiEqPresetSummary *p) {
    if (!p) return "";
    const char *s = (bu_lang_get() == BU_LANG_ZH)
        ? (p->name_zh[0] ? p->name_zh : p->name_en)
        : (p->name_en[0] ? p->name_en : p->name_zh);
    return s[0] ? s : p->id;
}

static inline const char *bt_codec_label(const BiBtCodecPreset *p) {
    if (!p) return "";
    const char *s = (bu_lang_get() == BU_LANG_ZH)
        ? (p->label_zh[0] ? p->label_zh : p->label_en)
        : (p->label_en[0] ? p->label_en : p->label_zh);
    return s[0] ? s : p->token;
}

#define KIKOERU_PID_PATH   "/tmp/kikoeru.pid"
#define KIKOERU_UI_PATH    "/tmp/kikoeru.ui"
#define KIKOERU_CTL_PATH   "/tmp/kikoeru.ctl"
#define KIKOERU_STATE_PATH "/tmp/kikoeru_state.json"

typedef enum {
    SCR_WORKS = 0,
    SCR_TRACKS,
    SCR_NOW,
    SCR_DL_QUEUE,
    SCR_USB_AUDIO,
    SCR_USB_DAC_DETAIL,
    SCR_HW,
    SCR_EQ_QUICK,
    SCR_BT_QUICK
} ScreenMode;

typedef enum {
    UI_TAB_LATEST = 0,
    UI_TAB_RELEASE,
    UI_TAB_RANDOM,
    UI_TAB_HISTORY,
    UI_TAB_REVIEW,
    UI_TAB_LOCAL,
    UI_TAB_COUNT
} UiTab;

static KikoeruStyle g_st;

/* Skinned now-playing pages: UP cycles the lyric layout, DOWN the lyric language */
enum { LYR_OFF = 0, LYR_BAR, LYR_CTX, LYR_FULL, LYR_MODE_COUNT };
enum { LYR_LANG_BOTH = 0, LYR_LANG_SRC, LYR_LANG_TR, LYR_LANG_COUNT };
static int g_lyr_mode = LYR_CTX;
static int g_lyr_lang = LYR_LANG_BOTH;
static void kk_theme_changed(void);
static int  kk_works_dir(int bt);
static int  kk_now_dir(int bt);
static const SDL_Color COL_BG_DIM = { 0, 0, 0, 255 };
#define COL_PURP     (g_st.accent2)
#define COL_BG       (g_st.bg)
#define COL_BAR      (g_st.bar)
#define COL_CARD     (g_st.card)
#define COL_CARD_SEL (g_st.card_sel)
#define COL_PANEL    (g_st.bg_alt)
#define COL_WHITE    (g_st.text)
#define COL_GRAY     (g_st.text_dim)
#define COL_DIM      (g_st.text_muted)
#define COL_ACCENT   (g_st.accent)
#define COL_BADGE    (g_st.pill_bg)
#define COL_BLUE     (g_st.accent2)
#define COL_BLUE_BG  (g_st.pill_bg)
#define COL_ERR      (g_st.err)
#define COL_ERR_BG   ((SDL_Color){ (uint8_t)(g_st.err.r / 3 + 22), (uint8_t)(g_st.err.g / 4 + 6), (uint8_t)(g_st.err.b / 4 + 8), 255 })
#define COL_PURP_BG  (g_st.pill_bg)

static const char *tab_name(int idx) {
    switch (idx) {
    case UI_TAB_LATEST:  return TR("最新", "Latest");
    case UI_TAB_RELEASE: return TR("发售", "Release");
    case UI_TAB_RANDOM:  return TR("随机", "Random");
    case UI_TAB_HISTORY: return TR("历史", "History");
    case UI_TAB_REVIEW:  return TR("收藏", "Favs");
    case UI_TAB_LOCAL:   return TR("本地", "Local");
    default:             return "";
    }
}

/* ---------------- Toast & Dirty Flag ---------------- */
static char     g_toast[160];
static Uint32   g_toast_until = 0;
static int      g_ui_dirty = 1;
static int      g_bg = 0;
static BiStateThrottle g_state_thr = {0};

static void show_toast(const char *msg) {
    if (!msg) return;
    snprintf(g_toast, sizeof(g_toast), "%s", msg);
    g_toast_until = bp_now_ms() + 2400u;
    g_ui_dirty = 1;
}

/* ---------------- Settings Persistence (LED, CPU, Eco, Sleep Action) ---------------- */
typedef enum {
    SLEEP_ACT_PAUSE = 0,
    SLEEP_ACT_POWEROFF,
    SLEEP_ACT_COUNT
} SleepAction;

static SleepAction   g_sleep_action = SLEEP_ACT_PAUSE;
static int           g_offline_mode = 0;
static int           g_net_fail_streak = 0;
static int           g_want_poweroff = 0;
static int           g_keep_awake_cfg = 1; /* Prevent Stock OS suspend & grab Power key (default ON) */

/* Audio linkage & SoC Oversampling settings & state */
#define USB_OPT_COUNT 8
typedef enum {
    HOTPLUG_FULL = 0,
    HOTPLUG_CONNECT_ONLY,
    HOTPLUG_OFF,
    HOTPLUG_COUNT
} HotplugMode;

typedef enum {
    DIM_EQ_NONE = 0,
    DIM_EQ_NIGHT,
    DIM_EQ_VOCAL_SOFT,
    DIM_EQ_WARM,
    DIM_EQ_COUNT
} DimEqPreset;

typedef struct {
    int enabled;
    int hi_res_32bit;
    int native_rate;
    int hotplug_mode;
    int dim_eq_preset;
} AudioPrefConfig;

static AudioPrefConfig g_usb_cfg = { 1, 1, 1, HOTPLUG_FULL, DIM_EQ_NONE };
static ScreenMode      g_usb_prev_scr = SCR_WORKS;
static ScreenMode      g_hw_prev_scr = SCR_WORKS;
static ScreenMode      g_dac_detail_prev_scr = SCR_USB_AUDIO;
static ScreenMode      g_eq_prev_scr = SCR_WORKS;
static ScreenMode      g_bt_prev_scr = SCR_WORKS;
static int             g_usb_sel = 0;
static int             g_eq_sel = 0;
static BiEqTarget      g_eq_tgt = BI_EQ_TGT_USB;
static int             g_bt_sel = 0;
static AudioDacDetail  g_dac_detail;
static int             g_dac_detail_scroll = 0;
static int             g_dim_eq_applied = 0;
static BiEqTarget      g_dim_eq_saved_tgt = BI_EQ_TGT_BUILTIN;
static char            g_dim_eq_saved_id[64] = "";
static OsOutMode       g_os_out_mode = OS_OUT_OFF;
static OsFilter        g_os_filter = OS_FLT_SOXR_LIN;
static OsMult          g_os_mult = OS_MULT_MAX;
static OsDsdMode       g_os_dsd_mode = OS_DSD_MODE_NATIVE;
static int             g_os_headroom = OS_HR_TRUE_PEAK;
static int             g_dop_saved_eq = -1;

static const char *hotplug_mode_label(int m) {
    switch (m) {
    case HOTPLUG_CONNECT_ONLY: return TR("仅自动切换设备", "Auto Switch Only");
    case HOTPLUG_OFF:          return TR("手动切换", "Manual Only");
    default:                   return TR("自动切换 + 拔出暂停", "Auto Switch + Pause");
    }
}

static const char *dim_eq_label(int p) {
    switch (p) {
    case DIM_EQ_NIGHT:      return TR("深夜护耳 (Late Night)", "Late Night");
    case DIM_EQ_VOCAL_SOFT: return TR("柔和人声 (Soft Vocal)", "Soft Vocal");
    case DIM_EQ_WARM:       return TR("温和防刺 (Warm)", "Warm");
    default:                return TR("不自动切换", "Disabled");
    }
}

static const char *dim_eq_preset_id(int p) {
    switch (p) {
    case DIM_EQ_NIGHT:      return "late_night";
    case DIM_EQ_VOCAL_SOFT: return "vocal";
    case DIM_EQ_WARM:       return "warm";
    default:                return NULL;
    }
}

static const char *audio_route_mode_label(const AudioLinkState *ust) {
    if (!ust || !ust->manual_override) return TR("自动仲裁 (USB > 蓝牙 > 内置)", "Auto (USB > BT > Built-in)");
    switch (ust->manual_route) {
    case BI_ROUTE_USB: return TR("锁定 USB DAC", "Locked: USB DAC");
    case BI_ROUTE_BT:  return TR("锁定 蓝牙音频", "Locked: Bluetooth");
    default:           return TR("锁定 内置声卡", "Locked: Built-in");
    }
}

static int kikoeru_need_bg_audio_yield(void) {
#ifdef BRICK_STANDALONE_STOCK
    return 1;
#else
    return (access("/tmp/bricktodap.pid", F_OK) != 0);
#endif
}

static void apply_usb_audio_route(int force_pause) {
    EngineAudioConfig ecfg;
    memset(&ecfg, 0, sizeof(ecfg));
    audio_ipc_poll(1);
    AudioLinkState ust;
    audio_ipc_get_state(&ust);

    int want_usb = (ust.active_route == BI_ROUTE_USB && ust.usb_connected && ust.usb_card >= 0 && g_usb_cfg.enabled);
    int want_bt  = (!want_usb && ust.active_route == BI_ROUTE_BT && ust.bt_connected);

    if (want_usb) {
        /* Priority 1: External USB DAC exclusive direct (PCM up to 384 kHz + Native DSD / DoP) */
        ecfg.out_route = ENGINE_ROUTE_USB;
        ecfg.use_usb = 1;
        ecfg.allow_dsd = 1;
        ecfg.card_index = ust.usb_card;
        ecfg.hi_res_32bit = g_usb_cfg.hi_res_32bit ? 1 : 0;
        ecfg.native_rate = g_usb_cfg.native_rate ? 1 : 0;
        ecfg.num_supported_rates = ust.usb_num_rates;
        if (ecfg.num_supported_rates > 16) ecfg.num_supported_rates = 16;
        for (int i = 0; i < ecfg.num_supported_rates; i++) {
            ecfg.supported_rates[i] = ust.usb_supported_rates[i];
        }
        ecfg.dac_fmt_mask = ust.usb_dac_fmt_mask;
        ecfg.max_native_dsd_osr = ust.usb_max_native_dsd_osr;
        ecfg.sw_vol_fallback = 0;
        ecfg.oversample_out_mode = g_os_out_mode;
        ecfg.oversample_filter = g_os_filter;
        ecfg.oversample_mult = g_os_mult;
        ecfg.oversample_dsd_mode = g_os_dsd_mode;
        ecfg.oversample_headroom = g_os_headroom;

        /* DoP/Native DSD requires bit-exact passthrough: auto-bypass USB EQ while DSD is active */
        int want_dsd = (os_out_meta(g_os_out_mode)->is_dsd && g_usb_cfg.hi_res_32bit);
        if (want_dsd) {
            if (g_dop_saved_eq < 0 && ust.usb_eq_enabled) {
                g_dop_saved_eq = 1;
                (void)bi_common_eq_set_enabled(BI_EQ_TGT_USB, 0);
            }
        } else if (g_dop_saved_eq >= 0) {
            int restore = g_dop_saved_eq;
            g_dop_saved_eq = -1;
            if (restore) (void)bi_common_eq_set_enabled(BI_EQ_TGT_USB, 1);
        }
    } else if (want_bt) {
        /* Priority 2: Bluetooth BlueALSA direct (LDAC 96k/88.2k 24-bit S32_LE, aptX-HD 24-bit, AAC/SBC 16-bit) */
        if (g_dop_saved_eq >= 0) {
            int restore = g_dop_saved_eq;
            g_dop_saved_eq = -1;
            if (restore) (void)bi_common_eq_set_enabled(BI_EQ_TGT_USB, 1);
        }
        ecfg.out_route = ENGINE_ROUTE_BT;
        ecfg.use_usb = 0;
        ecfg.allow_dsd = 0;
        ecfg.card_index = -1;
        ecfg.hi_res_32bit = (ust.bt_bit_depth >= 24) ? 1 : 0;
        ecfg.native_rate = 1;
        ecfg.supported_rates[0] = (ust.bt_sample_rate >= 8000) ? ust.bt_sample_rate : 48000;
        ecfg.num_supported_rates = 1;
        ecfg.dac_fmt_mask = (ust.bt_bit_depth >= 24) ? (ENGINE_DAC_FMT_S16 | ENGINE_DAC_FMT_S24) : ENGINE_DAC_FMT_S16;
        ecfg.bt_hw_bits = (ust.bt_bit_depth >= 24) ? 24 : 16;
        snprintf(ecfg.bt_codec, sizeof(ecfg.bt_codec), "%s", ust.bt_codec);
        ecfg.oversample_out_mode = OS_OUT_OFF;
        ecfg.oversample_filter = OS_FLT_SOXR_LIN;
        ecfg.oversample_mult = OS_MULT_MAX;
        ecfg.oversample_dsd_mode = OS_DSD_MODE_NATIVE;
        ecfg.oversample_headroom = g_os_headroom;
    } else {
        if (g_dop_saved_eq >= 0) {
            int restore = g_dop_saved_eq;
            g_dop_saved_eq = -1;
            if (restore) (void)bi_common_eq_set_enabled(BI_EQ_TGT_USB, 1);
        }
        if (g_bg && kikoeru_need_bg_audio_yield()) {
            /* Background release: yield hw:0,0 (audiocodec) to DMIX so BrickToDAP / other apps never hit EBUSY */
            ecfg.out_route = ENGINE_ROUTE_DMIX;
            ecfg.use_usb = 0;
            ecfg.allow_dsd = 0;
            ecfg.card_index = -1;
            ecfg.hi_res_32bit = 0;
            ecfg.native_rate = 0;
            ecfg.num_supported_rates = 0;
            ecfg.oversample_out_mode = OS_OUT_OFF;
        } else {
            /* Priority 3 (Foreground): Built-in audiocodec exclusive 24-bit lossless direct */
            static const int BUILTIN_RATES[6] = { 44100, 48000, 88200, 96000, 176400, 192000 };
            ecfg.out_route = ENGINE_ROUTE_BUILTIN_DIRECT;
            ecfg.use_usb = 0;
            ecfg.allow_dsd = 0;
            ecfg.card_index = 0;
            ecfg.hi_res_32bit = g_usb_cfg.hi_res_32bit ? 1 : 0;
            ecfg.native_rate = g_usb_cfg.native_rate ? 1 : 0;
            ecfg.num_supported_rates = 6;
            for (int i = 0; i < 6; i++) ecfg.supported_rates[i] = BUILTIN_RATES[i];
            ecfg.dac_fmt_mask = ENGINE_DAC_FMT_S16 | ENGINE_DAC_FMT_S24;
            ecfg.max_native_dsd_osr = 0;
            ecfg.sw_vol_fallback = 0;
            ecfg.oversample_out_mode = g_os_out_mode;
            ecfg.oversample_filter = g_os_filter;
            ecfg.oversample_mult = g_os_mult;
            ecfg.oversample_dsd_mode = OS_DSD_MODE_NATIVE;
            ecfg.oversample_headroom = g_os_headroom;
        }
    }
    engine_reconfigure_audio(&ecfg, force_pause);
}

static void set_dim_mode_with_eq(int on) {
    int was_dim = platform_is_dim_mode();
    platform_set_dim_mode(on);
    if (on && !was_dim) {
        if (g_usb_cfg.dim_eq_preset != DIM_EQ_NONE) {
            const char *target_id = dim_eq_preset_id(g_usb_cfg.dim_eq_preset);
            if (target_id) {
                BiEqTarget tgt = bi_common_eq_active_target();
                g_dim_eq_saved_tgt = tgt;
                if (bi_common_eq_get_summary(tgt, NULL, g_dim_eq_saved_id, sizeof(g_dim_eq_saved_id), NULL, 0, 1) == 0) {
                    if (bi_common_eq_set_preset(tgt, target_id) == 0) {
                        (void)bi_common_eq_set_enabled(tgt, 1);
                        g_dim_eq_applied = 1;
                    }
                }
            }
        }
    } else if (!on && was_dim) {
        if (g_dim_eq_applied) {
            g_dim_eq_applied = 0;
            if (g_dim_eq_saved_id[0]) {
                (void)bi_common_eq_set_preset(g_dim_eq_saved_tgt, g_dim_eq_saved_id);
            }
            g_dim_eq_saved_id[0] = '\0';
        }
    }
}

static void settings_load(void) {
    FILE *f = fopen("kikoeru.cfg", "r");
    if (!f) f = fopen("led.cfg", "r");
    if (!f) return;
    char line[64];
    int has_os_v2 = 0;
    int legacy_os_algo = -1;
    int has_cpu_mode = 0, cfg_cpu_mode = 0;
    int has_uv_mode = 0, cfg_uv_mode = 0;
    while (fgets(line, sizeof(line), f)) {
        int v = 0;
        if (sscanf(line, "led_override=%d", &v) == 1) {
            platform_led_set_override(v != 0);
        } else if (sscanf(line, "cpu_uv_mode=%d", &v) == 1) {
            if (v >= 0 && v < CPU_UV_COUNT) {
                has_uv_mode = 1;
                cfg_uv_mode = v;
            }
        } else if (sscanf(line, "cpu_mode=%d", &v) == 1) {
            if (v >= 0 && v < CPU_MODE_COUNT) {
                has_cpu_mode = 1;
                cfg_cpu_mode = v;
            }
        } else if (sscanf(line, "eco_mode=%d", &v) == 1) {
            if (v >= 0 && v < ECO_MODE_COUNT) {
                platform_eco_load_saved((EcoMode)v);
            }
        } else if (sscanf(line, "sleep_action=%d", &v) == 1) {
            if (v >= 0 && v < SLEEP_ACT_COUNT) {
                g_sleep_action = (SleepAction)v;
            }
        } else if (sscanf(line, "usb_link_enabled=%d", &v) == 1) {
            g_usb_cfg.enabled = (v != 0);
        } else if (sscanf(line, "usb_hi_res_32bit=%d", &v) == 1) {
            g_usb_cfg.hi_res_32bit = (v != 0);
        } else if (sscanf(line, "usb_native_rate=%d", &v) == 1) {
            g_usb_cfg.native_rate = (v != 0);
        } else if (sscanf(line, "usb_hotplug_mode=%d", &v) == 1) {
            if (v >= 0 && v < HOTPLUG_COUNT) g_usb_cfg.hotplug_mode = v;
        } else if (sscanf(line, "usb_dim_eq_preset=%d", &v) == 1) {
            if (v >= 0 && v < DIM_EQ_COUNT) g_usb_cfg.dim_eq_preset = v;
        } else if (strncmp(line, "ui_skin=", 8) == 0) {
            char id[48] = "";
            if (sscanf(line + 8, "%47s", id) != 1) id[0] = '\0';
            ui_skin_ovr_set_id(id);
        } else if (strncmp(line, "ui_pal=", 7) == 0) {
            char id[48] = "";
            if (sscanf(line + 7, "%47s", id) != 1) id[0] = '\0';
            ui_pal_ovr_set_id(id);
        } else if (sscanf(line, "lyr_mode=%d", &v) == 1) {
            if (v >= 0 && v < LYR_MODE_COUNT) g_lyr_mode = v;
        } else if (sscanf(line, "lyr_lang=%d", &v) == 1) {
            if (v >= 0 && v < LYR_LANG_COUNT) g_lyr_lang = v;
        } else if (sscanf(line, "keep_awake=%d", &v) == 1) {
            g_keep_awake_cfg = (v != 0);
        } else if (sscanf(line, "os_out_mode=%d", &v) == 1) {
            if (v >= 0 && v < OS_OUT_COUNT) { g_os_out_mode = (OsOutMode)v; has_os_v2 = 1; }
        } else if (sscanf(line, "os_filter=%d", &v) == 1) {
            if (v >= 0 && v < OS_FLT_COUNT) { g_os_filter = (OsFilter)v; has_os_v2 = 1; }
        } else if (sscanf(line, "os_algo=%d", &v) == 1) {
            legacy_os_algo = v;
        } else if (sscanf(line, "os_mult=%d", &v) == 1) {
            if (v >= 0 && v < OS_MULT_COUNT) g_os_mult = (OsMult)v;
        } else if (sscanf(line, "os_dsd_mode=%d", &v) == 1) {
            if (v >= 0 && v < OS_DSD_MODE_COUNT) g_os_dsd_mode = (OsDsdMode)v;
        } else if (sscanf(line, "os_headroom=%d", &v) == 1) {
            if (v >= 0 && v < OS_HR_COUNT) g_os_headroom = v;
        }
    }
    fclose(f);
    if (has_cpu_mode) platform_cpu_set_mode((CpuMode)cfg_cpu_mode);
    if (has_uv_mode)  platform_cpu_uv_set_mode((CpuUvMode)cfg_uv_mode);
    if (!has_os_v2 && legacy_os_algo >= 0) {
        os_migrate_legacy_algo(legacy_os_algo, &g_os_out_mode, &g_os_filter);
    }
    g_os_filter = os_normalize_filter_for_out(g_os_filter, g_os_out_mode);
}

static void settings_save(void) {
    FILE *f = fopen("kikoeru.cfg.tmp", "w");
    if (!f) return;
    fprintf(f,
            "led_override=%d\ncpu_uv_mode=%d\ncpu_mode=%d\neco_mode=%d\nsleep_action=%d\n"
            "usb_link_enabled=%d\nusb_hi_res_32bit=%d\nusb_native_rate=%d\n"
            "usb_hotplug_mode=%d\nusb_dim_eq_preset=%d\nkeep_awake=%d\n"
            "os_out_mode=%d\nos_filter=%d\nos_mult=%d\nos_dsd_mode=%d\nos_headroom=%d\n"
            "ui_skin=%s\nui_pal=%s\nlyr_mode=%d\nlyr_lang=%d\n",
            platform_led_get_override() ? 1 : 0,
            (int)platform_cpu_uv_get_mode(),
            (int)platform_cpu_get_mode(),
            (int)platform_eco_get_mode(),
            (int)g_sleep_action,
            g_usb_cfg.enabled ? 1 : 0,
            g_usb_cfg.hi_res_32bit ? 1 : 0,
            g_usb_cfg.native_rate ? 1 : 0,
            g_usb_cfg.hotplug_mode,
            g_usb_cfg.dim_eq_preset,
            g_keep_awake_cfg ? 1 : 0,
            (int)g_os_out_mode,
            (int)g_os_filter,
            (int)g_os_mult,
            (int)g_os_dsd_mode,
            g_os_headroom,
            ui_skin_ovr_id(),
            ui_pal_ovr_id(),
            g_lyr_mode,
            g_lyr_lang);
    bi_file_commit(f, "kikoeru.cfg.tmp", "kikoeru.cfg");
}

/* ---------------- Time formatting ---------------- */
static void fmt_time(double sec, char *buf, size_t sz) {
    if (sec < 0) sec = 0;
    int s = (int)(sec + 0.5);
    int h = s / 3600;
    int m = (s % 3600) / 60;
    int r = s % 60;
    if (h > 0) snprintf(buf, sz, "%d:%02d:%02d", h, m, r);
    else       snprintf(buf, sz, "%02d:%02d", m, r);
}

/* ---------------- Cover LRU Cache + 2x Async Loader + Disk Thumb Cache (P5) ---------------- */
#define COVER_CACHE_N 48
#define COVER_QUEUE_N 32
#define COVER_WORKERS 2

typedef struct {
    int work_id;
    int is_main;
    int valid;
    int failed;
    Uint32 last_used;
    uint8_t *rgba;
    uint8_t *blur_rgba;
    int w, h;
    SDL_Color accent;
    SDL_Texture *tex;
    SDL_Texture *blur_tex;
} CoverSlot;

typedef struct {
    int work_id;
    int is_main;
} CoverReq;

static CoverSlot g_covers[COVER_CACHE_N];
static CoverReq  g_cqueue[COVER_QUEUE_N];
static int       g_cq_count = 0;
static SDL_Texture *g_dead_tex[96];
static int       g_dead_tex_n = 0;
static pthread_mutex_t g_cmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_ccv = PTHREAD_COND_INITIALIZER;
static pthread_t g_cover_thr[COVER_WORKERS];
static int       g_cover_quit = 0;
static volatile uint32_t g_cover_gen = 0;
static KikoeruClient g_cover_cli;

static int cover_disk_cache_read(int work_id, uint8_t **data, size_t *len) {
    char p[128];
    snprintf(p, sizeof(p), "./cache/covers/%d_thumb.img", work_id);
    struct stat st;
    if (stat(p, &st) != 0 || st.st_size <= 0 || st.st_size > 2 * 1024 * 1024) return -1;
    FILE *f = fopen(p, "rb");
    if (!f) return -1;
    uint8_t *buf = malloc((size_t)st.st_size);
    if (!buf) { fclose(f); return -1; }
    size_t nr = fread(buf, 1, (size_t)st.st_size, f);
    fclose(f);
    if (nr != (size_t)st.st_size) { free(buf); return -1; }
    *data = buf;
    *len = nr;
    return 0;
}

typedef struct {
    char   name[64];
    time_t mt;
    off_t  sz;
} CoverDiskEntry;

static int cmp_cover_disk_entry(const void *a, const void *b) {
    const CoverDiskEntry *ea = (const CoverDiskEntry *)a;
    const CoverDiskEntry *eb = (const CoverDiskEntry *)b;
    if (ea->mt < eb->mt) return -1;
    if (ea->mt > eb->mt) return 1;
    return 0;
}

static void cover_disk_cache_prune(int force) {
    static uint32_t s_prune_cnt = 0;
    if (!force && (__atomic_add_fetch(&s_prune_cnt, 1, __ATOMIC_RELAXED) % 24u) != 0u) return;

    DIR *d = opendir("./cache/covers");
    if (!d) return;
    CoverDiskEntry *ents = malloc(512 * sizeof(CoverDiskEntry));
    int n = 0;
    off_t total_sz = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        if (strstr(de->d_name, ".tmp.") != NULL || strcmp(de->d_name + strlen(de->d_name) - (strlen(de->d_name) >= 4 ? 4 : 0), ".tmp") == 0) {
            if (force) {
                char tp[192];
                snprintf(tp, sizeof(tp), "./cache/covers/%.128s", de->d_name);
                unlink(tp);
            }
            continue;
        }
        if (strstr(de->d_name, "_thumb.img") == NULL) continue;
        char p[192];
        snprintf(p, sizeof(p), "./cache/covers/%.128s", de->d_name);
        struct stat st;
        if (stat(p, &st) == 0) {
            total_sz += st.st_size;
            if (ents && n < 512) {
                snprintf(ents[n].name, sizeof(ents[n].name), "%.63s", de->d_name);
                ents[n].mt = st.st_mtime;
                ents[n].sz = st.st_size;
                n++;
            }
        }
    }
    closedir(d);

    const off_t max_bytes = 24LL * 1024LL * 1024LL;
    if (ents && (n > 200 || total_sz > max_bytes)) {
        qsort(ents, (size_t)n, sizeof(CoverDiskEntry), cmp_cover_disk_entry);
        int i = 0;
        while (i < n && ((n - i) > 160 || total_sz > (20LL * 1024LL * 1024LL))) {
            char dp[192];
            snprintf(dp, sizeof(dp), "./cache/covers/%.63s", ents[i].name);
            if (unlink(dp) == 0) {
                total_sz -= ents[i].sz;
            }
            i++;
        }
    }
    free(ents);
}

static void cover_disk_cache_write(int work_id, const uint8_t *data, size_t len) {
    if (!data || len == 0 || len > 2 * 1024 * 1024) return;
    mkdir("./cache", 0755);
    mkdir("./cache/covers", 0755);
    static uint32_t s_cov_tmp_seq = 0;
    uint32_t seq = __atomic_add_fetch(&s_cov_tmp_seq, 1, __ATOMIC_RELAXED);
    char tmp[160], dst[128];
    snprintf(dst, sizeof(dst), "./cache/covers/%d_thumb.img", work_id);
    snprintf(tmp, sizeof(tmp), "./cache/covers/%d_thumb.tmp.%u", work_id, (unsigned)seq);
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    size_t nw = fwrite(data, 1, len, f);
    int fok = (nw == len && fflush(f) == 0);
    int crc = fclose(f);
    if (fok && crc == 0) {
        rename(tmp, dst);
        cover_disk_cache_prune(0);
    } else {
        unlink(tmp);
    }
}

static void cover_clear_queue(void) {
    pthread_mutex_lock(&g_cmu);
    g_cq_count = 0;
    pthread_mutex_unlock(&g_cmu);
}

static void cover_drain_dead_textures(void) {
    SDL_Texture *local[96];
    int n = 0;
    pthread_mutex_lock(&g_cmu);
    if (g_dead_tex_n > 0) {
        n = g_dead_tex_n;
        memcpy(local, g_dead_tex, (size_t)n * sizeof(SDL_Texture *));
        g_dead_tex_n = 0;
    }
    pthread_mutex_unlock(&g_cmu);
    for (int i = 0; i < n; i++) {
        if (local[i]) SDL_DestroyTexture(local[i]);
    }
}

static int cover_find_slot_locked(int work_id, int is_main) {
    for (int i = 0; i < COVER_CACHE_N; i++) {
        if (g_covers[i].valid && g_covers[i].work_id == work_id && g_covers[i].is_main == is_main)
            return i;
    }
    return -1;
}

static int cover_alloc_slot_locked(int for_main) {
    if (for_main) {
        int main_cnt = 0;
        int oldest_main = -1;
        Uint32 oldest_m_ts = 0;
        for (int i = 0; i < COVER_CACHE_N; i++) {
            if (g_covers[i].valid && g_covers[i].is_main) {
                main_cnt++;
                if (oldest_main < 0 || g_covers[i].last_used < oldest_m_ts) {
                    oldest_main = i;
                    oldest_m_ts = g_covers[i].last_used;
                }
            }
        }
        if (main_cnt >= 4 && oldest_main >= 0) {
            if (g_covers[oldest_main].tex && g_dead_tex_n < 96) {
                g_dead_tex[g_dead_tex_n++] = g_covers[oldest_main].tex;
            }
            if (g_covers[oldest_main].blur_tex && g_dead_tex_n < 96) {
                g_dead_tex[g_dead_tex_n++] = g_covers[oldest_main].blur_tex;
            }
            free(g_covers[oldest_main].rgba);
            free(g_covers[oldest_main].blur_rgba);
            memset(&g_covers[oldest_main], 0, sizeof(CoverSlot));
            return oldest_main;
        }
    }
    for (int i = 0; i < COVER_CACHE_N; i++) {
        if (!g_covers[i].valid) return i;
    }
    int best = 0;
    Uint32 oldest = g_covers[0].last_used;
    for (int i = 1; i < COVER_CACHE_N; i++) {
        if (g_covers[i].last_used < oldest) {
            oldest = g_covers[i].last_used;
            best = i;
        }
    }
    if (g_covers[best].tex) {
        if (g_dead_tex_n < 96) {
            g_dead_tex[g_dead_tex_n++] = g_covers[best].tex;
        }
    }
    if (g_covers[best].blur_tex) {
        if (g_dead_tex_n < 96) {
            g_dead_tex[g_dead_tex_n++] = g_covers[best].blur_tex;
        }
    }
    free(g_covers[best].rgba);
    free(g_covers[best].blur_rgba);
    memset(&g_covers[best], 0, sizeof(CoverSlot));
    return best;
}

/* ---- Now-playing cover export for the BrickToDAP desktop (bi_cover_*) ----
 * Runs on a cover worker as a pseudo request kind so it shares the existing
 * local/disk/network fallbacks. Pixels go to /tmp/kikoeru_cover.rgba; the rev
 * is published as "cover_rev" in kikoeru_state.json. Styling stays with the
 * desktop theme engine (reserved hook: adopt bu_theme_get_active() in the UI
 * layer later; this path must remain UI-agnostic). */
#define COVER_KIND_EXPORT 2
static volatile int      g_cx_want_id = 0;  /* work id requested by the main thread */
static volatile uint32_t g_cx_rev = 0;      /* rev of the cover currently exported */

static void cover_export_run(KikoeruClient *cli, int work_id) {
    if (__atomic_load_n(&g_cx_want_id, __ATOMIC_ACQUIRE) != work_id) return;
    uint8_t *raw = NULL;
    size_t raw_len = 0;
    int rc = dl_read_local_cover(work_id, 1, &raw, &raw_len);
    if (rc != 0) rc = dl_read_local_cover(work_id, 0, &raw, &raw_len);
    if (rc != 0) rc = cover_disk_cache_read(work_id, &raw, &raw_len);
    if (rc != 0 && !g_offline_mode) {
        rc = kikoeru_fetch_cover(cli, work_id, "240x240", &raw, &raw_len);
        if (rc == 0 && raw && raw_len > 0) cover_disk_cache_write(work_id, raw, raw_len);
    }
    uint8_t *rgba = NULL;
    int iw = 0, ih = 0;
    if (rc == 0 && raw && raw_len > 0) {
        rgba = ui_decode_image_rgba(raw, raw_len, BI_COVER_SIZE, 0, &iw, &ih, NULL);
    }
    free(raw);
    if (__atomic_load_n(&g_cx_want_id, __ATOMIC_ACQUIRE) == work_id) {
        char key[32];
        snprintf(key, sizeof(key), "RJ%d", work_id);
        uint32_t rev = bi_cover_key(key);
        if (rgba && bi_cover_publish(BI_PLAYER_KIKOERU, rev, rgba, iw, ih) == 0) {
            __atomic_store_n(&g_cx_rev, rev, __ATOMIC_RELEASE);
        } else {
            bi_cover_clear(BI_PLAYER_KIKOERU);
            __atomic_store_n(&g_cx_rev, 0u, __ATOMIC_RELEASE);
        }
    }
    free(rgba);
}

static void cover_enqueue(int work_id, int is_main);

/* Main thread: request export when the playing work changes; returns current rev */
static uint32_t cover_export_sync(int work_id) {
    if (work_id != __atomic_load_n(&g_cx_want_id, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&g_cx_want_id, work_id, __ATOMIC_RELEASE);
        __atomic_store_n(&g_cx_rev, 0u, __ATOMIC_RELEASE);
        if (work_id > 0) cover_enqueue(work_id, COVER_KIND_EXPORT);
        else bi_cover_clear(BI_PLAYER_KIKOERU);
    }
    return __atomic_load_n(&g_cx_rev, __ATOMIC_ACQUIRE);
}

static void *cover_thread_fn(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_cmu);
        while (g_cq_count == 0 && !g_cover_quit) {
            pthread_cond_wait(&g_ccv, &g_cmu);
        }
        if (g_cover_quit) {
            pthread_mutex_unlock(&g_cmu);
            break;
        }
        CoverReq req = g_cqueue[0];
        memmove(&g_cqueue[0], &g_cqueue[1], (size_t)(g_cq_count - 1) * sizeof(CoverReq));
        g_cq_count--;
        int already = cover_find_slot_locked(req.work_id, req.is_main);
        KikoeruClient local_cli = g_cover_cli;
        pthread_mutex_unlock(&g_cmu);

        if (already >= 0) continue;

        if (req.is_main == COVER_KIND_EXPORT) {
            cover_export_run(&local_cli, req.work_id);
            continue;
        }

        uint8_t *raw = NULL;
        size_t raw_len = 0;
        const char *type = req.is_main ? "main" : "240x240";
        int from_net = 0;
        int rc = dl_read_local_cover(req.work_id, req.is_main, &raw, &raw_len);
        if (rc != 0 && !req.is_main) {
            rc = cover_disk_cache_read(req.work_id, &raw, &raw_len);
        }
        if (rc != 0 && !g_offline_mode) {
            rc = kikoeru_fetch_cover(&local_cli, req.work_id, type, &raw, &raw_len);
            if (rc == 0) from_net = 1;
        }
        if (from_net && !req.is_main && raw && raw_len > 0) {
            cover_disk_cache_write(req.work_id, raw, raw_len);
        }
        uint8_t *rgba = NULL;
        uint8_t *blur_rgba = NULL;
        int iw = 0, ih = 0;
        SDL_Color accent = COL_ACCENT;
        if (rc == 0 && raw && raw_len > 0) {
            /* Covers keep their own aspect (DLsite mains are 560x420, 4:3); layouts crop or
             * letterbox at draw time, so nothing is cut away here */
            rgba = req.is_main ? ui_decode_image_fit(raw, raw_len, 400, 300, &iw, &ih, &accent)
                               : ui_decode_image_fit(raw, raw_len, 200, 150, &iw, &ih, &accent);
            if (rgba && req.is_main) {
                blur_rgba = ui_make_blur_rgba(rgba, iw, ih, 40);
            }
        }
        free(raw);

        pthread_mutex_lock(&g_cmu);
        if (cover_find_slot_locked(req.work_id, req.is_main) < 0) {
            int idx = cover_alloc_slot_locked(req.is_main);
            CoverSlot *s = &g_covers[idx];
            s->work_id = req.work_id;
            s->is_main = req.is_main;
            s->valid = 1;
            s->failed = (rgba == NULL);
            s->rgba = rgba;
            s->blur_rgba = blur_rgba;
            s->w = iw;
            s->h = ih;
            s->accent = accent;
            s->last_used = bp_now_ms();
            g_cover_gen++;
        } else {
            free(rgba);
            free(blur_rgba);
        }
        pthread_mutex_unlock(&g_cmu);
    }
    return NULL;
}

static void cover_enqueue(int work_id, int is_main) {
    if (work_id <= 0) return;
    pthread_mutex_lock(&g_cmu);
    if (cover_find_slot_locked(work_id, is_main) >= 0) {
        pthread_mutex_unlock(&g_cmu);
        return;
    }
    for (int i = 0; i < g_cq_count; i++) {
        if (g_cqueue[i].work_id == work_id && g_cqueue[i].is_main == is_main) {
            pthread_mutex_unlock(&g_cmu);
            return;
        }
    }
    /* LIFO / visible-first: insert at head so current visible covers always load first */
    if (g_cq_count >= COVER_QUEUE_N) {
        g_cq_count = COVER_QUEUE_N - 1;
    }
    if (g_cq_count > 0) {
        memmove(&g_cqueue[1], &g_cqueue[0], (size_t)g_cq_count * sizeof(CoverReq));
    }
    g_cqueue[0] = (CoverReq){ work_id, is_main };
    g_cq_count++;
    pthread_cond_signal(&g_ccv);
    pthread_mutex_unlock(&g_cmu);
}

static SDL_Texture *cover_get_tex(int work_id, int is_main, SDL_Color *out_accent) {
    SDL_Texture *ret = NULL;
    pthread_mutex_lock(&g_cmu);
    int idx = cover_find_slot_locked(work_id, is_main);
    if (idx >= 0) {
        CoverSlot *s = &g_covers[idx];
        s->last_used = bp_now_ms();
        if (!s->failed) {
            if (!s->tex && s->rgba) {
                s->tex = ui_tex_from_rgba(s->rgba, s->w, s->h);
                free(s->rgba);
                s->rgba = NULL;
            }
            ret = s->tex;
            if (out_accent) *out_accent = s->accent;
        }
    }
    pthread_mutex_unlock(&g_cmu);
    if (idx < 0) cover_enqueue(work_id, is_main);
    return ret;
}

static SDL_Texture *cover_get_blur_tex(int work_id) {
    SDL_Texture *ret = NULL;
    pthread_mutex_lock(&g_cmu);
    int idx = cover_find_slot_locked(work_id, 1);
    if (idx >= 0) {
        CoverSlot *s = &g_covers[idx];
        s->last_used = bp_now_ms();
        if (!s->failed) {
            if (!s->blur_tex && s->blur_rgba) {
                s->blur_tex = ui_tex_from_rgba(s->blur_rgba, 40, 40);
                free(s->blur_rgba);
                s->blur_rgba = NULL;
            }
            ret = s->blur_tex;
        }
    }
    pthread_mutex_unlock(&g_cmu);
    return ret;
}

static int cover_peek_accent(int work_id, SDL_Color *out_accent) {
    int found = 0;
    pthread_mutex_lock(&g_cmu);
    int idx = cover_find_slot_locked(work_id, 1);
    if (idx < 0) idx = cover_find_slot_locked(work_id, 0);
    if (idx >= 0 && !g_covers[idx].failed) {
        if (out_accent) *out_accent = g_covers[idx].accent;
        found = 1;
    }
    pthread_mutex_unlock(&g_cmu);
    return found;
}

static void cover_invalidate_failed(void) {
    pthread_mutex_lock(&g_cmu);
    for (int i = 0; i < COVER_CACHE_N; i++) {
        if (g_covers[i].valid && g_covers[i].failed) {
            free(g_covers[i].rgba);
            memset(&g_covers[i], 0, sizeof(CoverSlot));
        }
    }
    pthread_mutex_unlock(&g_cmu);
}

static void cover_release_sdl_textures(void) {
    pthread_mutex_lock(&g_cmu);
    for (int i = 0; i < g_dead_tex_n; i++) {
        if (g_dead_tex[i]) SDL_DestroyTexture(g_dead_tex[i]);
    }
    g_dead_tex_n = 0;
    for (int i = 0; i < COVER_CACHE_N; i++) {
        if (g_covers[i].tex) {
            SDL_DestroyTexture(g_covers[i].tex);
            g_covers[i].tex = NULL;
        }
        if (g_covers[i].blur_tex) {
            SDL_DestroyTexture(g_covers[i].blur_tex);
            g_covers[i].blur_tex = NULL;
        }
        free(g_covers[i].rgba);
        free(g_covers[i].blur_rgba);
        memset(&g_covers[i], 0, sizeof(CoverSlot));
    }
    pthread_mutex_unlock(&g_cmu);
}

static void cover_shutdown(void) {
    pthread_mutex_lock(&g_cmu);
    g_cover_quit = 1;
    pthread_cond_broadcast(&g_ccv);
    pthread_mutex_unlock(&g_cmu);
    for (int i = 0; i < COVER_WORKERS; i++) {
        pthread_join(g_cover_thr[i], NULL);
    }
    cover_drain_dead_textures();
    for (int i = 0; i < COVER_CACHE_N; i++) {
        if (g_covers[i].tex) SDL_DestroyTexture(g_covers[i].tex);
        if (g_covers[i].blur_tex) SDL_DestroyTexture(g_covers[i].blur_tex);
        free(g_covers[i].rgba);
        free(g_covers[i].blur_rgba);
    }
    memset(g_covers, 0, sizeof(g_covers));
}

/* Draw a cover into a box. COVER_FILL crops the centre to the box aspect (classic square
 * art); COVER_FIT shows the whole picture and fills the spare bars with a dimmed, blurred
 * copy of itself. Nearly matching aspects (within 3%) are simply stretched. */
enum { COVER_FILL = 0, COVER_FIT = 1 };
static void cover_draw(SDL_Texture *t, int work_id, int x, int y, int w, int h, int r, int mode, int alpha) {
    if (w <= 0 || h <= 0) return;
    if (alpha > 255) alpha = 255;
    if (alpha <= 0) return;
    if (!t) {
        SDL_Color c = g_st.card_sel;
        c.a = (Uint8)alpha;
        ui_fill_round(x, y, w, h, r, c);
        int g = (w < h ? w : h) / 3;
        if (g >= 12) {
            SDL_Color n = g_st.text_muted;
            n.a = (Uint8)(alpha * 2 / 3);
            ui_draw_text(F_M, "\xE2\x99\xAA", x + w / 2, y + h / 2 - ui_font_height(F_M) / 2, w, ALIGN_CENTER, n);
        }
        return;
    }
    int tw = 0, th = 0;
    SDL_QueryTexture(t, NULL, NULL, &tw, &th);
    if (tw <= 0 || th <= 0) return;
    float ta = (float)tw / (float)th, ba = (float)w / (float)h;
    float diff = ta > ba ? ta / ba : ba / ta;
    if (mode == COVER_FILL || diff < 1.03f) {
        float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
        if (diff >= 1.03f) {
            if (ta > ba) { float k = ba / ta; u0 = (1 - k) * 0.5f; u1 = 1 - u0; }
            else         { float k = ta / ba; v0 = (1 - k) * 0.5f; v1 = 1 - v0; }
        }
        ui_draw_tex_round(t, u0, v0, u1, v1, x, y, w, h, r, (SDL_Color){ 255, 255, 255, (Uint8)alpha });
        return;
    }
    SDL_Texture *bl = work_id > 0 ? cover_get_blur_tex(work_id) : NULL;
    if (bl) ui_draw_tex_round(bl, 0.15f, 0.15f, 0.85f, 0.85f, x, y, w, h, r, (SDL_Color){ 150, 150, 150, (Uint8)alpha });
    else {
        float u0 = 0.2f, v0 = 0.2f;
        ui_draw_tex_round(t, u0, v0, 1 - u0, 1 - v0, x, y, w, h, r, (SDL_Color){ 70, 70, 70, (Uint8)alpha });
    }
    int dw = w, dh = h;
    if (ta > ba) dh = (int)(w / ta + 0.5f);
    else         dw = (int)(h * ta + 0.5f);
    ui_draw_tex_round(t, 0, 0, 1, 1, x + (w - dw) / 2, y + (h - dh) / 2, dw, dh, 0, (SDL_Color){ 255, 255, 255, (Uint8)alpha });
}

/* ---------------- Async API Worker (P5: separate slots + generation guards) ---------------- */
static pthread_mutex_t g_amu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_acv = PTHREAD_COND_INITIALIZER;
static pthread_t       g_api_thr;
static int             g_api_quit = 0;

static int            g_pend_works = 0; /* 0=none, 1=works, 2=login_works */
static KikoeruTab     g_req_tab = TAB_LATEST;
static int            g_req_page = 1;
static int            g_req_seed = 0;
static WorkFilterKind g_req_fkind = WORK_FILTER_NONE;
static char           g_req_fid[96] = "";
static int            g_works_req_gen = 0;

static int         g_pend_tracks = 0;
static int         g_req_tracks_wid = 0;
static int         g_tracks_req_gen = 0;

static int                g_pend_lrc = 0;
static int                g_req_lrc_wid = 0;
static int                g_req_lrc_tidx = 0;
static int                g_lrc_req_gen = 0;

static int                g_pend_hist = 0;
static HistorySyncPayload g_req_hist;

/* Completed results delivered to main thread */
static KikoeruClient g_api_cli;
static int         g_works_ready = 0;
static int         g_works_res_gen = 0;
static int         g_works_rc = 0;
static KikoeruTab  g_res_tab = TAB_LATEST;
static WorkPage    g_res_works;
static char        g_res_works_err[256];

static int         g_tracks_ready = 0;
static int         g_tracks_res_gen = 0;
static int         g_tracks_rc = 0;
static TrackTree   g_res_tracks;
static char        g_res_tracks_err[256];

static int         g_lrc_ready = 0;
static int         g_lrc_res_gen = 0;
static int         g_lrc_work_id = 0;
static int         g_lrc_track_idx = -1;
static LyricList   g_res_lrc;

static volatile int g_api_busy_works = 0;
static volatile int g_api_busy_tracks = 0;
static volatile int g_api_busy_lrc = 0;

static void api_post_login_works(KikoeruTab tab, int page) {
    cover_clear_queue();
    pthread_mutex_lock(&g_amu);
    g_pend_works = 2;
    g_works_ready = 0;
    kikoeru_work_page_free(&g_res_works);
    g_req_tab = tab;
    g_req_page = page;
    g_req_seed = 0;
    g_req_fkind = WORK_FILTER_NONE;
    g_req_fid[0] = '\0';
    g_works_req_gen++;
    g_api_busy_works = 1;
    pthread_cond_signal(&g_acv);
    pthread_mutex_unlock(&g_amu);
}

static void api_post_works_ex(KikoeruTab tab, int page, int seed, WorkFilterKind fkind, const char *fid) {
    cover_clear_queue();
    pthread_mutex_lock(&g_amu);
    g_pend_works = 1;
    g_works_ready = 0;
    kikoeru_work_page_free(&g_res_works);
    g_req_tab = tab;
    g_req_page = page;
    g_req_seed = seed;
    g_req_fkind = fkind;
    snprintf(g_req_fid, sizeof(g_req_fid), "%s", fid ? fid : "");
    g_works_req_gen++;
    g_api_busy_works = 1;
    pthread_cond_signal(&g_acv);
    pthread_mutex_unlock(&g_amu);
}

static void api_post_works(KikoeruTab tab, int page) {
    api_post_works_ex(tab, page, 0, WORK_FILTER_NONE, NULL);
}

static void api_post_tracks(int work_id) {
    pthread_mutex_lock(&g_amu);
    g_pend_tracks = 1;
    g_tracks_ready = 0;
    kikoeru_track_tree_free(&g_res_tracks);
    g_req_tracks_wid = work_id;
    g_tracks_req_gen++;
    g_api_busy_tracks = 1;
    pthread_cond_signal(&g_acv);
    pthread_mutex_unlock(&g_amu);
}

static void api_post_lrc(int work_id, int track_idx) {
    pthread_mutex_lock(&g_amu);
    g_pend_lrc = 1;
    g_lrc_ready = 0;
    kikoeru_lyric_list_free(&g_res_lrc);
    g_req_lrc_wid = work_id;
    g_req_lrc_tidx = track_idx;
    g_lrc_req_gen++;
    g_api_busy_lrc = 1;
    pthread_cond_signal(&g_acv);
    pthread_mutex_unlock(&g_amu);
}

static void api_post_history(const HistorySyncPayload *p) {
    if (!p || p->work_id <= 0) return;
    pthread_mutex_lock(&g_amu);
    g_req_hist = *p;
    g_pend_hist = 1;
    pthread_cond_signal(&g_acv);
    pthread_mutex_unlock(&g_amu);
}

static void *api_thread_fn(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_amu);
        while (!g_pend_works && !g_pend_tracks && !g_pend_lrc && !g_pend_hist && !g_api_quit) {
            pthread_cond_wait(&g_acv, &g_amu);
        }
        if (g_api_quit) {
            pthread_mutex_unlock(&g_amu);
            break;
        }

        if (g_pend_hist) {
            HistorySyncPayload hp = g_req_hist;
            g_pend_hist = 0;
            pthread_mutex_unlock(&g_amu);

            int hrc = kikoeru_update_history(&g_api_cli, &hp);
            if (hrc != 0 && g_api_cli.last_http_status == 401 && kikoeru_login(&g_api_cli) == 0) {
                pthread_mutex_lock(&g_cmu);
                snprintf(g_cover_cli.token, sizeof(g_cover_cli.token), "%s", g_api_cli.token);
                pthread_mutex_unlock(&g_cmu);
                dl_set_token(g_api_cli.token);
                kikoeru_update_history(&g_api_cli, &hp);
            }
            continue;
        }

        if (g_pend_works) {
            int mode = g_pend_works;
            KikoeruTab tab = g_req_tab;
            int page = g_req_page;
            int seed = g_req_seed;
            WorkFilterKind fkind = g_req_fkind;
            char fid[96];
            snprintf(fid, sizeof(fid), "%s", g_req_fid);
            int gen = g_works_req_gen;
            g_pend_works = 0;
            pthread_mutex_unlock(&g_amu);

            WorkPage wp = {0};
            int wrc = -1;
            if (mode == 2) {
                int lrc = kikoeru_login(&g_api_cli);
                if (lrc == 0) {
                    pthread_mutex_lock(&g_cmu);
                    snprintf(g_cover_cli.token, sizeof(g_cover_cli.token), "%s", g_api_cli.token);
                    pthread_mutex_unlock(&g_cmu);
                    dl_set_token(g_api_cli.token);
                    wrc = kikoeru_fetch_works_seed(&g_api_cli, tab, page, seed, &wp);
                }
            } else {
                wrc = (fkind != WORK_FILTER_NONE)
                      ? kikoeru_fetch_works_filtered(&g_api_cli, fkind, fid, page, &wp)
                      : kikoeru_fetch_works_seed(&g_api_cli, tab, page, seed, &wp);
                if (wrc != 0 && g_api_cli.last_http_status == 401 && kikoeru_login(&g_api_cli) == 0) {
                    pthread_mutex_lock(&g_cmu);
                    snprintf(g_cover_cli.token, sizeof(g_cover_cli.token), "%s", g_api_cli.token);
                    pthread_mutex_unlock(&g_cmu);
                    dl_set_token(g_api_cli.token);
                    kikoeru_work_page_free(&wp);
                    wrc = (fkind != WORK_FILTER_NONE)
                          ? kikoeru_fetch_works_filtered(&g_api_cli, fkind, fid, page, &wp)
                          : kikoeru_fetch_works_seed(&g_api_cli, tab, page, seed, &wp);
                }
            }

            pthread_mutex_lock(&g_amu);
            if (gen == g_works_req_gen) {
                kikoeru_work_page_free(&g_res_works);
                g_res_works = wp;
                g_res_tab = tab;
                g_works_rc = wrc;
                g_works_res_gen = gen;
                snprintf(g_res_works_err, sizeof(g_res_works_err), "%s", g_api_cli.last_error);
                g_works_ready = 1;
                g_api_busy_works = 0;
            } else {
                kikoeru_work_page_free(&wp);
            }
            pthread_mutex_unlock(&g_amu);
        } else if (g_pend_tracks) {
            int work_id = g_req_tracks_wid;
            int gen = g_tracks_req_gen;
            g_pend_tracks = 0;
            pthread_mutex_unlock(&g_amu);

            TrackTree tt = {0};
            int trc = kikoeru_fetch_tracks(&g_api_cli, work_id, &tt);
            if (trc != 0 && g_api_cli.last_http_status == 401 && kikoeru_login(&g_api_cli) == 0) {
                pthread_mutex_lock(&g_cmu);
                snprintf(g_cover_cli.token, sizeof(g_cover_cli.token), "%s", g_api_cli.token);
                pthread_mutex_unlock(&g_cmu);
                dl_set_token(g_api_cli.token);
                kikoeru_track_tree_free(&tt);
                trc = kikoeru_fetch_tracks(&g_api_cli, work_id, &tt);
            }

            pthread_mutex_lock(&g_amu);
            if (gen == g_tracks_req_gen) {
                kikoeru_track_tree_free(&g_res_tracks);
                g_res_tracks = tt;
                g_tracks_rc = trc;
                g_tracks_res_gen = gen;
                snprintf(g_res_tracks_err, sizeof(g_res_tracks_err), "%s", g_api_cli.last_error);
                g_tracks_ready = 1;
                g_api_busy_tracks = 0;
            } else {
                kikoeru_track_tree_free(&tt);
            }
            pthread_mutex_unlock(&g_amu);
        } else if (g_pend_lrc) {
            int work_id = g_req_lrc_wid;
            int track_idx = g_req_lrc_tidx;
            int gen = g_lrc_req_gen;
            g_pend_lrc = 0;
            pthread_mutex_unlock(&g_amu);

            LyricList ll = {0};
            int lrc_rc = kikoeru_fetch_lrc(&g_api_cli, work_id, track_idx, &ll);
            if (lrc_rc != 0 && g_api_cli.last_http_status == 401 && kikoeru_login(&g_api_cli) == 0) {
                pthread_mutex_lock(&g_cmu);
                snprintf(g_cover_cli.token, sizeof(g_cover_cli.token), "%s", g_api_cli.token);
                pthread_mutex_unlock(&g_cmu);
                dl_set_token(g_api_cli.token);
                kikoeru_lyric_list_free(&ll);
                kikoeru_fetch_lrc(&g_api_cli, work_id, track_idx, &ll);
            }

            pthread_mutex_lock(&g_amu);
            if (gen == g_lrc_req_gen) {
                kikoeru_lyric_list_free(&g_res_lrc);
                g_res_lrc = ll;
                g_lrc_work_id = work_id;
                g_lrc_track_idx = track_idx;
                g_lrc_res_gen = gen;
                g_lrc_ready = 1;
                g_api_busy_lrc = 0;
            } else {
                kikoeru_lyric_list_free(&ll);
            }
            pthread_mutex_unlock(&g_amu);
        } else {
            pthread_mutex_unlock(&g_amu);
        }
    }
    return NULL;
}

/* ---------------- App UI State ---------------- */
static KikoeruConfig g_cfg = {0};
static ScreenMode g_scr = SCR_WORKS;
static volatile sig_atomic_t g_want_quit = 0;
static int        g_logged_in = 0;
static int        g_startup_first_fetch = 1;

/* Works view */
static UiTab          g_tab = UI_TAB_LATEST;
static int            g_page = 1;
static int            g_random_seed = 0;
static WorkFilterKind g_filter_kind = WORK_FILTER_NONE;
static char           g_filter_id[96] = "";
static char           g_filter_label[128] = "";
static int            g_jump_page = 1;
static WorkPage       g_works = {0};
static int            g_works_sel = 0;
static int            g_works_scroll = 0;
static int            g_works_nav_tail = 0;
static char           g_works_err[256] = "";

/* Local works manager */
#define LOCAL_WORKS_MAX 512
static DlWorkEntry g_local_works[LOCAL_WORKS_MAX];
static int         g_local_count = 0;
static int         g_local_sel = 0;
static int         g_local_scroll = 0;
static int         g_local_sort = 0; /* 0=recent, 1=size desc, 2=RJ id desc */
static DlStats     g_dl_stats = {0};
static uint32_t    g_last_dl_gen = 0;

static int next_random_seed(void) {
    int s = (rand() % 999999) + 1;
    if (s == g_random_seed) s = (s % 999999) + 1;
    g_random_seed = s;
    return s;
}

static void kikoeru_preempt_bg_streams(void) {
    if (bi_player_preempt_others(BI_PLAYER_KIKOERU) > 0 || !engine_has_open_device()) {
        audio_ipc_poll(1);
        apply_usb_audio_route(0);
    }
}

static void clear_works_for_loading(void) {
    kikoeru_work_page_free(&g_works);
    g_works_sel = 0;
    g_works_scroll = 0;
    g_works_err[0] = '\0';
    cover_clear_queue();
    g_ui_dirty = 1;
}

static void post_current_works(void) {
    if (g_offline_mode) {
        snprintf(g_works_err, sizeof(g_works_err), "当前处于离线模式（可在功能菜单关闭恢复联网）");
        g_ui_dirty = 1;
        return;
    }
    clear_works_for_loading();
    if (g_filter_kind != WORK_FILTER_NONE) {
        api_post_works_ex((KikoeruTab)g_tab, g_page, 0, g_filter_kind, g_filter_id);
    } else {
        int seed = (g_tab == UI_TAB_RANDOM) ? (g_random_seed > 0 ? g_random_seed : next_random_seed()) : 0;
        api_post_works_ex((KikoeruTab)g_tab, g_page, seed, WORK_FILTER_NONE, NULL);
    }
}

static const char *local_sort_label(int mode) {
    if (mode == 1) return "占用空间";
    if (mode == 2) return "RJ 编号";
    return "最近下载";
}

static int cmp_local_size(const void *a, const void *b) {
    const DlWorkEntry *ea = (const DlWorkEntry *)a;
    const DlWorkEntry *eb = (const DlWorkEntry *)b;
    if (eb->total_bytes > ea->total_bytes) return 1;
    if (eb->total_bytes < ea->total_bytes) return -1;
    return (eb->work.id > ea->work.id) - (eb->work.id < ea->work.id);
}

static int cmp_local_id(const void *a, const void *b) {
    const DlWorkEntry *ea = (const DlWorkEntry *)a;
    const DlWorkEntry *eb = (const DlWorkEntry *)b;
    return (eb->work.id > ea->work.id) - (eb->work.id < ea->work.id);
}

/* Download queue view */
#define DL_QUEUE_MAX 64
static ScreenMode  g_dl_prev_scr = SCR_WORKS;
static DlJobSnap   g_dl_jobs[DL_QUEUE_MAX];
static int         g_dl_job_n = 0;
static int         g_dl_sel = 0;
static int         g_dl_scroll = 0;

/* Tracks view */
typedef struct {
    int parent_idx;
    int sel;
    int scroll;
} DirStackFrame;

static int           g_tracks_local_mode = 0;
static WorkItem      g_browse_work = {0};
static TrackTree     g_tree = {0};
static DirStackFrame g_parent_stack[16];
static int           g_stack_depth = 0;
static int           g_cur_parent = -1;
static int        g_disp_nodes[512];
static int        g_disp_count = 0;
static int        g_track_sel = 0;
static int        g_track_scroll = 0;
static char       g_tracks_err[256] = "";

/* Now playing view */
static WorkItem   g_now_work = {0};
static EngineTrack *g_queue = NULL;
static int        g_queue_n = 0;
static LyricList  g_now_lrc = {0};
static int        g_now_lrc_wid = 0;
static int        g_now_lrc_tidx = -1;
static int        g_last_snap_wid = 0;
static int        g_last_snap_tidx = -1;

/* Smooth LED accent */
static float      g_led_rgb[3] = { 100.0f, 210.0f, 150.0f };

/* ---------------- Resume Persistence (U2) ---------------- */
#define RESUME_MAX 48
typedef struct {
    int     work_id;
    int     track_index;
    double  position_sec;
    int64_t updated_at;
    int     is_local;
    char    title[256];
} ResumeEntry;

static ResumeEntry g_resumes[RESUME_MAX];
static int         g_resume_count = 0;
static Uint32      g_last_resume_save_ms = 0;
static int         g_resume_prompt_active = 0;
static double      g_resume_prompt_sec = 0.0;
static Uint32      g_resume_prompt_until = 0;

static void resume_load(void) {
    g_resume_count = 0;
    FILE *f = fopen("resume.json", "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz <= 0) { fclose(f); return; }
    /* An unreadable history is set aside, not overwritten by the next save. */
    if (sz > 256 * 1024) { fclose(f); rename("resume.json", "resume.json.bad"); return; }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return; }
    size_t nr = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[nr] = '\0';

    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (!root) { rename("resume.json", "resume.json.bad"); return; }
    cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "records");
    if (cJSON_IsArray(arr)) {
        int n = cJSON_GetArraySize(arr);
        for (int i = 0; i < n && g_resume_count < RESUME_MAX; i++) {
            cJSON *it = cJSON_GetArrayItem(arr, i);
            if (!cJSON_IsObject(it)) continue;
            cJSON *wid = cJSON_GetObjectItemCaseSensitive(it, "work_id");
            cJSON *tidx = cJSON_GetObjectItemCaseSensitive(it, "track_index");
            cJSON *pos = cJSON_GetObjectItemCaseSensitive(it, "position_sec");
            cJSON *upd = cJSON_GetObjectItemCaseSensitive(it, "updated_at");
            cJSON *loc = cJSON_GetObjectItemCaseSensitive(it, "is_local");
            cJSON *ttl = cJSON_GetObjectItemCaseSensitive(it, "title");
            if (!cJSON_IsNumber(wid) || (int)wid->valuedouble <= 0) continue;
            ResumeEntry *e = &g_resumes[g_resume_count++];
            memset(e, 0, sizeof(*e));
            e->work_id = (int)wid->valuedouble;
            e->track_index = cJSON_IsNumber(tidx) ? (int)tidx->valuedouble : 0;
            e->position_sec = cJSON_IsNumber(pos) ? pos->valuedouble : 0.0;
            e->updated_at = cJSON_IsNumber(upd) ? (int64_t)upd->valuedouble : 0;
            e->is_local = cJSON_IsNumber(loc) ? (int)loc->valuedouble : 0;
            if (cJSON_IsString(ttl) && ttl->valuestring) {
                snprintf(e->title, sizeof(e->title), "%s", ttl->valuestring);
            }
        }
    }
    cJSON_Delete(root);
}

static void resume_save(void) {
    cJSON *root = cJSON_CreateObject();
    if (!root) return;
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < g_resume_count; i++) {
        const ResumeEntry *e = &g_resumes[i];
        cJSON *it = cJSON_CreateObject();
        cJSON_AddNumberToObject(it, "work_id", e->work_id);
        cJSON_AddNumberToObject(it, "track_index", e->track_index);
        cJSON_AddNumberToObject(it, "position_sec", e->position_sec);
        cJSON_AddNumberToObject(it, "updated_at", (double)e->updated_at);
        cJSON_AddNumberToObject(it, "is_local", e->is_local);
        cJSON_AddStringToObject(it, "title", e->title);
        cJSON_AddItemToArray(arr, it);
    }
    cJSON_AddItemToObject(root, "records", arr);
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!s) return;
    FILE *f = fopen("resume.json.tmp", "wb");
    if (f) {
        fputs(s, f);
        bi_file_commit(f, "resume.json.tmp", "resume.json");
    }
    free(s);
}

static const ResumeEntry *resume_find(int work_id) {
    if (work_id <= 0) return NULL;
    for (int i = 0; i < g_resume_count; i++) {
        if (g_resumes[i].work_id == work_id) return &g_resumes[i];
    }
    return NULL;
}

static void resume_record(int work_id, int track_index, double pos_sec, double dur_sec,
                          const char *title, int is_local, int save_now) {
    if (work_id <= 0 || track_index < 0) return;
    double save_pos = pos_sec;
    if (dur_sec > 20.0 && pos_sec >= dur_sec - 12.0) save_pos = 0.0;
    if (save_pos < 8.0) save_pos = 0.0;

    int idx = -1;
    for (int i = 0; i < g_resume_count; i++) {
        if (g_resumes[i].work_id == work_id) { idx = i; break; }
    }
    ResumeEntry e;
    memset(&e, 0, sizeof(e));
    e.work_id = work_id;
    e.track_index = track_index;
    e.position_sec = save_pos;
    e.updated_at = (int64_t)time(NULL);
    e.is_local = is_local;
    snprintf(e.title, sizeof(e.title), "%s", title ? title : "");

    if (idx >= 0) {
        if (idx > 0) memmove(&g_resumes[1], &g_resumes[0], (size_t)idx * sizeof(ResumeEntry));
        g_resumes[0] = e;
    } else {
        int move_n = g_resume_count < RESUME_MAX ? g_resume_count : (RESUME_MAX - 1);
        if (move_n > 0) memmove(&g_resumes[1], &g_resumes[0], (size_t)move_n * sizeof(ResumeEntry));
        g_resumes[0] = e;
        if (g_resume_count < RESUME_MAX) g_resume_count++;
    }
    if (save_now) resume_save();
}

static void annotate_tree_resume_marks(TrackTree *tree) {
    if (!tree || !tree->nodes || tree->count <= 0) return;
    for (int i = 0; i < tree->count; i++) {
        tree->nodes[i].is_resume = 0;
    }
    const ResumeEntry *re = resume_find(tree->work_id);
    if (!re || re->position_sec < 8.0) return;
    for (int i = 0; i < tree->count; i++) {
        if (tree->nodes[i].type == NODE_AUDIO && tree->nodes[i].track_index == re->track_index) {
            tree->nodes[i].is_resume = 1;
            int p = tree->nodes[i].parent_idx;
            int guard = 0;
            while (p >= 0 && p < tree->count && guard++ < 64) {
                tree->nodes[p].is_resume = 1;
                p = tree->nodes[p].parent_idx;
            }
            break;
        }
    }
}

static void sync_history_current(const EngineSnap *sn) {
    if (g_offline_mode || !g_logged_in || !sn || !sn->valid || sn->work_id <= 0) return;
    HistorySyncPayload hp;
    memset(&hp, 0, sizeof(hp));
    hp.work_id = sn->work_id;
    hp.track_index = sn->api_track_index;
    hp.queue_index = sn->track_idx;
    hp.play_time = sn->elapsed;
    hp.total_time = sn->dur;
    snprintf(hp.work_title, sizeof(hp.work_title), "%.255s", g_now_work.title);
    if (g_queue && sn->track_idx >= 0 && sn->track_idx < g_queue_n) {
        snprintf(hp.file_name, sizeof(hp.file_name), "%.255s", g_queue[sn->track_idx].title);
    }
    api_post_history(&hp);
}

static void resume_capture_current(int save_now) {
    if (g_resume_prompt_active && bp_now_ms() < g_resume_prompt_until) return;
    EngineSnap sn;
    engine_snapshot(&sn);
    if (!sn.valid || sn.work_id <= 0) return;
    int is_loc = 0;
    if (g_queue && sn.track_idx >= 0 && sn.track_idx < g_queue_n) {
        const char *u = g_queue[sn.track_idx].stream_url;
        is_loc = (strncmp(u, "http://", 7) != 0 && strncmp(u, "https://", 8) != 0);
    }
    resume_record(sn.work_id, sn.api_track_index, sn.elapsed, sn.dur,
                  g_now_work.title, is_loc, save_now);
    if (g_tree.count > 0 && g_tree.work_id == sn.work_id) {
        annotate_tree_resume_marks(&g_tree);
    }
    if (save_now) {
        sync_history_current(&sn);
    }
}

/* ---------------- Sleep Timer (U1) ---------------- */
typedef enum {
    SLEEP_OFF = 0,
    SLEEP_15M,
    SLEEP_30M,
    SLEEP_45M,
    SLEEP_60M,
    SLEEP_END_TRACK,
    SLEEP_END_QUEUE,
    SLEEP_COUNT
} SleepMode;

static SleepMode g_sleep_mode = SLEEP_OFF;
static Uint32    g_sleep_deadline_ms = 0;
static int       g_sleep_start_tidx = -1;

static const char *sleep_mode_label(SleepMode m) {
    switch (m) {
    case SLEEP_15M:       return "15 分钟";
    case SLEEP_30M:       return "30 分钟";
    case SLEEP_45M:       return "45 分钟";
    case SLEEP_60M:       return "60 分钟";
    case SLEEP_END_TRACK: return "播完本轨";
    case SLEEP_END_QUEUE: return "播完本作";
    default:              return "关闭";
    }
}

static void format_sleep_status(char *buf, size_t sz, Uint32 now) {
    if (g_sleep_mode == SLEEP_OFF) {
        snprintf(buf, sz, "关闭");
    } else if (g_sleep_mode == SLEEP_END_TRACK) {
        snprintf(buf, sz, "播完本轨");
    } else if (g_sleep_mode == SLEEP_END_QUEUE) {
        snprintf(buf, sz, "播完本作");
    } else {
        int rem_s = (g_sleep_deadline_ms > now) ? (int)((g_sleep_deadline_ms - now + 999u) / 1000u) : 0;
        snprintf(buf, sz, "%02d:%02d", rem_s / 60, rem_s % 60);
    }
}

static void step_sleep_mode(int delta) {
    int next = ((int)g_sleep_mode + delta + SLEEP_COUNT) % SLEEP_COUNT;
    g_sleep_mode = (SleepMode)next;
    engine_set_gain(1.0f);
    Uint32 now = bp_now_ms();
    if (g_sleep_mode == SLEEP_15M)      g_sleep_deadline_ms = now + 15u * 60u * 1000u;
    else if (g_sleep_mode == SLEEP_30M) g_sleep_deadline_ms = now + 30u * 60u * 1000u;
    else if (g_sleep_mode == SLEEP_45M) g_sleep_deadline_ms = now + 45u * 60u * 1000u;
    else if (g_sleep_mode == SLEEP_60M) g_sleep_deadline_ms = now + 60u * 60u * 1000u;
    else g_sleep_deadline_ms = 0;

    EngineSnap sn;
    engine_snapshot(&sn);
    g_sleep_start_tidx = sn.valid ? sn.track_idx : -1;

    char msg[64];
    snprintf(msg, sizeof(msg), "睡眠定时: %s", sleep_mode_label(g_sleep_mode));
    show_toast(msg);
}

static const char *sleep_action_label(SleepAction a) {
    return (a == SLEEP_ACT_POWEROFF) ? "保存并关机" : "暂停播放";
}

static void step_sleep_action(int delta) {
    int next = ((int)g_sleep_action + delta + SLEEP_ACT_COUNT) % SLEEP_ACT_COUNT;
    g_sleep_action = (SleepAction)next;
    settings_save();
    char msg[64];
    snprintf(msg, sizeof(msg), "到时操作: %s", sleep_action_label(g_sleep_action));
    show_toast(msg);
}

static void trigger_sleep_done(const char *pause_msg) {
    engine_set_pause(1);
    engine_set_gain(1.0f);
    g_sleep_mode = SLEEP_OFF;
    g_sleep_deadline_ms = 0;
    resume_capture_current(1);
    if (g_sleep_action == SLEEP_ACT_POWEROFF) {
        g_want_poweroff = 1;
        g_want_quit = 1;
        show_toast("睡眠定时已到，正在保存并关机...");
    } else {
        show_toast(pause_msg);
    }
    g_ui_dirty = 1;
}

static void sleep_timer_tick(const EngineSnap *sn, Uint32 now) {
    if (g_sleep_mode == SLEEP_OFF) return;

    if (g_sleep_mode >= SLEEP_15M && g_sleep_mode <= SLEEP_60M) {
        if (now >= g_sleep_deadline_ms) {
            trigger_sleep_done("睡眠定时已到，已自动暂停");
        } else {
            Uint32 rem = g_sleep_deadline_ms - now;
            if (rem <= 15000u) {
                engine_set_gain((float)rem / 15000.0f);
            } else {
                engine_set_gain(1.0f);
            }
        }
    } else if (g_sleep_mode == SLEEP_END_TRACK) {
        if (sn->valid && ((g_sleep_start_tidx >= 0 && sn->track_idx != g_sleep_start_tidx) || sn->ended)) {
            trigger_sleep_done("本轨已播完，已自动暂停");
        }
    } else if (g_sleep_mode == SLEEP_END_QUEUE) {
        if (sn->valid && sn->ended) {
            trigger_sleep_done("队列已播完，已自动暂停");
        }
    }
}

/* ---------------- Seek Debounce (P6) & Now-Playing Extras (U4/V3) ---------------- */
static int    g_seek_pending = 0;
static double g_seek_target = 0.0;
static double g_seek_delta_acc = 0.0;
static Uint32 g_seek_commit_ms = 0;
static int    g_lrc_offset_ms = 0;
static Uint32 g_dim_last_a_ms = 0;
static Uint32 g_track_sel_ms = 0;
static int    g_marquee_active = 0;

/* Queue quick-picker overlay (U4) */
static int g_qpick_open = 0;
static int g_qpick_sel = 0;
static int g_qpick_scroll = 0;

static const char *repeat_mode_label(RepeatMode m) {
    switch (m) {
    case REPEAT_ONE: return "单曲循环";
    case REPEAT_ALL: return "列表循环";
    default:         return "顺序播放";
    }
}

static void queue_seek_delta(double delta) {
    EngineSnap sn;
    engine_snapshot(&sn);
    if (!sn.valid) return;
    if (!g_seek_pending) {
        g_seek_target = sn.elapsed;
        g_seek_delta_acc = 0.0;
        g_seek_pending = 1;
    }
    g_seek_target += delta;
    g_seek_delta_acc += delta;
    if (g_seek_target < 0.0) g_seek_target = 0.0;
    if (sn.dur > 1.0 && g_seek_target > sn.dur - 1.0) g_seek_target = sn.dur - 1.0;
    g_seek_commit_ms = bp_now_ms() + 300u;
    g_ui_dirty = 1;
}

/* Two-column categorized menu modal */
#define MENU_LEFT_ITEMS  7
#define MENU_RIGHT_ITEMS 7
static int g_menu_open = 0;
static int g_menu_col = 0; /* 0 = Audio/Content (Left), 1 = System/Hardware (Right) */
static int g_menu_sel = 0;

/* Action / Confirmation modal */
typedef enum {
    ACT_NONE = 0,
    ACT_CANCEL,
    ACT_DL_WORK,
    ACT_DL_FOLDER,
    ACT_DL_CUR_FOLDER,
    ACT_DL_TRACK,
    ACT_OPEN_DL_QUEUE,
    ACT_REFRESH_WORKS,
    ACT_OPEN_LOCAL_WORK,
    ACT_RESCAN_LOCAL,
    ACT_ASK_DEL_WORK,
    ACT_ASK_DEL_FOLDER,
    ACT_ASK_DEL_CUR_FOLDER,
    ACT_ASK_DEL_TRACK,
    ACT_CONFIRM_DEL_WORK,
    ACT_CONFIRM_DEL_FOLDER,
    ACT_CONFIRM_DEL_TRACK,
    ACT_CONFIRM_CANCEL_JOB,
    ACT_CONFIRM_DEEP_SLEEP,
    ACT_CONFIRM_POWEROFF,
    ACT_NOW_REPEAT,
    ACT_NOW_SLEEP,
    ACT_NOW_SLEEP_ACT,
    ACT_NOW_LRC_OFF,
    ACT_NOW_USB_EQ,
    ACT_NOW_HW_OS,
    ACT_NOW_QUEUE_PICK,
    ACT_FILTER_CIRCLE,
    ACT_FILTER_VA,
    ACT_JUMP_PAGE,
    ACT_LOCAL_SORT,
    ACT_REFRESH_RANDOM
} ModalAction;

#define MODAL_MAX_ITEMS 10

/* OptPopup tags for main.c menus / modals / USB screen */
enum {
    POP_MENU_SLEEP = 1,
    POP_MENU_SLEEP_ACT,
    POP_NOW_REPEAT,
    POP_NOW_SLEEP,
    POP_NOW_SLEEP_ACT,
    POP_NOW_USB_EQ,
    POP_LOCAL_SORT,
    POP_USB_HOTPLUG,
    POP_USB_EQ_PRESET,
    POP_USB_DIM_EQ,
    POP_EQ_PRESET,
    POP_BT_DEVICE,
    POP_BT_CODEC,
    POP_AUDIO_ROUTE,
    POP_THEME,
    POP_PALETTE,
    POP_LANG
};
static int         g_modal_open = 0;
static char        g_modal_title[96];
static char        g_modal_sub[256];
static char        g_modal_labels[MODAL_MAX_ITEMS][128];
static ModalAction g_modal_actions[MODAL_MAX_ITEMS];
static int         g_modal_danger[MODAL_MAX_ITEMS];
static int         g_modal_count = 0;
static int         g_modal_sel = 0;
static WorkItem    g_modal_work = {0};
static int         g_modal_node_idx = -1;
static int         g_modal_job_id = 0;

static void rebuild_track_display(void) {
    g_disp_count = 0;
    for (int i = 0; i < g_tree.count && g_disp_count < 512; i++) {
        if (g_tree.nodes[i].parent_idx == g_cur_parent &&
            (g_tree.nodes[i].type == NODE_FOLDER || g_tree.nodes[i].type == NODE_AUDIO)) {
            g_disp_nodes[g_disp_count++] = i;
        }
    }
    g_track_sel = 0;
    g_track_scroll = 0;
}

static void ensure_works_visible(void) {
    if (g_works_sel < g_works_scroll) g_works_scroll = g_works_sel;
    if (g_works_sel >= g_works_scroll + 4) g_works_scroll = g_works_sel - 3;
    if (g_works_scroll < 0) g_works_scroll = 0;
}

static void ensure_local_visible(void) {
    if (g_local_sel < g_local_scroll) g_local_scroll = g_local_sel;
    if (g_local_sel >= g_local_scroll + 4) g_local_scroll = g_local_sel - 3;
    if (g_local_scroll < 0) g_local_scroll = 0;
}

static void ensure_dl_visible(void) {
    if (g_dl_sel < g_dl_scroll) g_dl_scroll = g_dl_sel;
    if (g_dl_sel >= g_dl_scroll + 4) g_dl_scroll = g_dl_sel - 3;
    if (g_dl_scroll < 0) g_dl_scroll = 0;
}

static void ensure_tracks_visible(void) {
    const int vis = 9;
    if (g_track_sel < g_track_scroll) g_track_scroll = g_track_sel;
    if (g_track_sel >= g_track_scroll + vis) g_track_scroll = g_track_sel - (vis - 1);
    if (g_track_scroll < 0) g_track_scroll = 0;
}

static void refresh_local_cache(void) {
    int prev_wid = (g_local_sel >= 0 && g_local_sel < g_local_count)
                   ? g_local_works[g_local_sel].work.id : 0;
    int prev_jid = (g_dl_sel >= 0 && g_dl_sel < g_dl_job_n)
                   ? g_dl_jobs[g_dl_sel].job_id : 0;

    g_local_count = dl_list_works(g_local_works, LOCAL_WORKS_MAX);
    if (g_local_count > 1) {
        if (g_local_sort == 1) qsort(g_local_works, (size_t)g_local_count, sizeof(DlWorkEntry), cmp_local_size);
        else if (g_local_sort == 2) qsort(g_local_works, (size_t)g_local_count, sizeof(DlWorkEntry), cmp_local_id);
    }
    dl_get_stats(&g_dl_stats);
    g_dl_job_n = dl_get_jobs(g_dl_jobs, DL_QUEUE_MAX);

    if (prev_wid > 0 && g_local_count > 0) {
        for (int i = 0; i < g_local_count; i++) {
            if (g_local_works[i].work.id == prev_wid) {
                g_local_sel = i;
                break;
            }
        }
    }
    if (g_local_sel >= g_local_count) g_local_sel = g_local_count > 0 ? g_local_count - 1 : 0;
    if (g_local_scroll > g_local_sel) g_local_scroll = g_local_sel;
    if (g_local_scroll > 0 && g_local_scroll + 4 > g_local_count) {
        g_local_scroll = g_local_count > 4 ? g_local_count - 4 : 0;
    }

    if (prev_jid > 0 && g_dl_job_n > 0) {
        for (int i = 0; i < g_dl_job_n; i++) {
            if (g_dl_jobs[i].job_id == prev_jid) {
                g_dl_sel = i;
                break;
            }
        }
    }
    if (g_dl_sel >= g_dl_job_n) g_dl_sel = g_dl_job_n > 0 ? g_dl_job_n - 1 : 0;
    if (g_dl_scroll > g_dl_sel) g_dl_scroll = g_dl_sel;
    if (g_dl_scroll > 0 && g_dl_scroll + 4 > g_dl_job_n) {
        g_dl_scroll = g_dl_job_n > 4 ? g_dl_job_n - 4 : 0;
    }
}

static void start_playing_from_current_folder(int selected_node_idx) {
    int count = 0;
    for (int i = 0; i < g_disp_count; i++) {
        if (g_tree.nodes[g_disp_nodes[i]].type == NODE_AUDIO) count++;
    }
    if (count == 0) return;

    EngineTrack *q = calloc((size_t)count, sizeof(EngineTrack));
    if (!q) return;

    int qi = 0, start_pos = 0;
    int work_has_local = 0;
    if (!g_tracks_local_mode) {
        int dl_n = 0;
        if (dl_get_work_status(g_tree.work_id, &dl_n, NULL) == 0 && dl_n > 0) {
            work_has_local = 1;
        }
    }
    for (int i = 0; i < g_disp_count; i++) {
        int ni = g_disp_nodes[i];
        TrackNode *n = &g_tree.nodes[ni];
        if (n->type != NODE_AUDIO) continue;
        q[qi].work_id = g_tree.work_id;
        q[qi].api_track_index = n->track_index;
        q[qi].duration = n->duration;
        snprintf(q[qi].title, sizeof(q[qi].title), "%s", n->title);
        char local_path[768];
        if (work_has_local &&
            dl_get_local_track_path(g_tree.work_id, n->track_index, local_path, sizeof(local_path)) == 0) {
            snprintf(q[qi].stream_url, sizeof(q[qi].stream_url), "%s", local_path);
        } else {
            snprintf(q[qi].stream_url, sizeof(q[qi].stream_url), "%s", n->stream_url);
        }
        if (ni == selected_node_idx) start_pos = qi;
        qi++;
    }

    resume_capture_current(1);

    free(g_queue);
    g_queue = q;
    g_queue_n = count;
    g_now_work = g_browse_work;
    g_last_snap_wid = 0;
    g_last_snap_tidx = -1;
    g_seek_pending = 0;
    g_lrc_offset_ms = 0;
    kikoeru_lyric_list_free(&g_now_lrc);
    g_now_lrc_wid = 0;
    g_now_lrc_tidx = -1;

    g_resume_prompt_active = 0;
    const ResumeEntry *re = resume_find(g_tree.work_id);
    if (re && re->track_index == q[start_pos].api_track_index && re->position_sec >= 8.0) {
        if (q[start_pos].duration <= 0.0 || re->position_sec < q[start_pos].duration - 12.0) {
            g_resume_prompt_active = 1;
            g_resume_prompt_sec = re->position_sec;
            g_resume_prompt_until = bp_now_ms() + 8000u;
        }
    }

    /* Always start from 0:00 by default; user presses A to confirm jumping to saved position */
    kikoeru_preempt_bg_streams();
    engine_start_queue(g_queue, g_queue_n, start_pos, 0.0);
    if (g_sleep_mode == SLEEP_END_TRACK) g_sleep_start_tidx = start_pos;
    cover_enqueue(g_now_work.id, 1);
    g_scr = SCR_NOW;
}

static int open_local_work_by_id(const WorkItem *w) {
    if (!w || w->id <= 0) return -1;
    TrackTree tt = {0};
    if (dl_load_local_tree(w->id, &tt) != 0 || tt.count == 0) {
        kikoeru_track_tree_free(&tt);
        show_toast("本地未找到可播音轨");
        return -1;
    }
    g_browse_work = *w;
    g_tracks_local_mode = 1;
    pthread_mutex_lock(&g_amu);
    g_tracks_req_gen++;
    g_pend_tracks = 0;
    g_tracks_ready = 0;
    g_api_busy_tracks = 0;
    kikoeru_track_tree_free(&g_res_tracks);
    pthread_mutex_unlock(&g_amu);
    g_tracks_err[0] = '\0';
    kikoeru_track_tree_free(&g_tree);
    g_tree = tt;
    annotate_tree_resume_marks(&g_tree);
    g_stack_depth = 0;
    g_cur_parent = -1;
    rebuild_track_display();
    g_scr = SCR_TRACKS;
    return 0;
}

static void safe_stop_if_playing_work(int work_id) {
    EngineSnap sn;
    engine_snapshot(&sn);
    if (sn.valid && sn.work_id == work_id) {
        engine_stop();
        free(g_queue);
        g_queue = NULL;
        g_queue_n = 0;
        g_last_snap_wid = 0;
        g_last_snap_tidx = -1;
        kikoeru_lyric_list_free(&g_now_lrc);
        g_now_lrc_wid = 0;
        g_now_lrc_tidx = -1;
    }
}

/* ---------------- Modal Helpers ---------------- */
static void modal_begin(const char *title, const char *sub, const WorkItem *w, int node_idx, int job_id) {
    g_modal_open = 1;
    g_modal_count = 0;
    g_modal_sel = 0;
    snprintf(g_modal_title, sizeof(g_modal_title), "%s", title ? title : "");
    snprintf(g_modal_sub, sizeof(g_modal_sub), "%s", sub ? sub : "");
    if (w) g_modal_work = *w;
    else memset(&g_modal_work, 0, sizeof(g_modal_work));
    g_modal_node_idx = node_idx;
    g_modal_job_id = job_id;
}

static void modal_add(const char *label, ModalAction act, int danger) {
    if (g_modal_count >= MODAL_MAX_ITEMS) return;
    snprintf(g_modal_labels[g_modal_count], sizeof(g_modal_labels[g_modal_count]), "%s", label ? label : "");
    g_modal_actions[g_modal_count] = act;
    g_modal_danger[g_modal_count] = danger;
    g_modal_count++;
}

static void open_online_work_modal(const WorkItem *w) {
    char sub[256], lbl[128];
    snprintf(sub, sizeof(sub), "RJ%d  ·  %.180s", w->id, w->title);
    modal_begin("作品操作", sub, w, -1, 0);
    if (g_tab == UI_TAB_RANDOM && g_filter_kind == WORK_FILTER_NONE) {
        modal_add("换一批随机作品", ACT_REFRESH_RANDOM, 0);
    }
    int dl_n = 0, tot_n = 0;
    if (dl_get_work_status(w->id, &dl_n, &tot_n) == 0 && dl_n > 0) {
        snprintf(lbl, sizeof(lbl), "下载/补全整部作品 (已下 %d/%d)", dl_n, tot_n > 0 ? tot_n : dl_n);
        modal_add(lbl, ACT_DL_WORK, 0);
    } else {
        modal_add("下载整部作品到本地", ACT_DL_WORK, 0);
    }
    modal_add("查看下载队列", ACT_OPEN_DL_QUEUE, 0);
    if (w->circle_id > 0 && w->circle[0]) {
        snprintf(lbl, sizeof(lbl), "同社团作品: %.64s", w->circle);
        modal_add(lbl, ACT_FILTER_CIRCLE, 0);
    }
    if (w->first_va_id[0] && w->first_va_name[0]) {
        snprintf(lbl, sizeof(lbl), "同声优作品: %.64s", w->first_va_name);
        modal_add(lbl, ACT_FILTER_VA, 0);
    }
    int total_pages = g_works.page_size > 0 ? (g_works.total_count + g_works.page_size - 1) / g_works.page_size : 1;
    if (total_pages > 1 && g_tab != UI_TAB_RANDOM) {
        if (g_jump_page < 1 || g_jump_page > total_pages) g_jump_page = g_page;
        snprintf(lbl, sizeof(lbl), "跳转页码: 第 %d / %d 页  (左右调节)", g_jump_page, total_pages);
        modal_add(lbl, ACT_JUMP_PAGE, 0);
    }
    modal_add("取消", ACT_CANCEL, 0);
}

static void open_local_work_modal(const DlWorkEntry *e) {
    char sz[32], sub[256], del_lbl[96], sort_lbl[96];
    dl_fmt_bytes(e->total_bytes, sz, sizeof(sz));
    snprintf(sub, sizeof(sub), "RJ%d  ·  %d 轨  ·  %s", e->work.id, e->downloaded_tracks, sz);
    modal_begin("本地作品管理", sub, &e->work, -1, 0);
    modal_add("离线浏览 / 播放", ACT_OPEN_LOCAL_WORK, 0);
    snprintf(sort_lbl, sizeof(sort_lbl), "排序方式: %s  ›", local_sort_label(g_local_sort));
    modal_add(sort_lbl, ACT_LOCAL_SORT, 0);
    modal_add("查看下载队列", ACT_OPEN_DL_QUEUE, 0);
    modal_add("重新扫描本地文件", ACT_RESCAN_LOCAL, 0);
    snprintf(del_lbl, sizeof(del_lbl), "删除整部作品 (释放 %s)", sz);
    modal_add(del_lbl, ACT_ASK_DEL_WORK, 1);
    modal_add("取消", ACT_CANCEL, 0);
}

static void open_online_track_modal(void) {
    if (g_track_sel < 0 || g_track_sel >= g_disp_count) return;
    dl_annotate_tree_local_status(&g_tree);
    int ni = g_disp_nodes[g_track_sel];
    const TrackNode *nd = &g_tree.nodes[ni];
    int work_tot = 0, work_loc = 0;
    for (int i = 0; i < g_tree.count; i++) {
        if (g_tree.nodes[i].type == NODE_AUDIO) {
            work_tot++;
            if (g_tree.nodes[i].is_local) work_loc++;
        }
    }

    char sub[256];
    snprintf(sub, sizeof(sub), "RJ%d  ·  %s", g_browse_work.id, nd->title);
    modal_begin("选择下载范围", sub, &g_browse_work, ni, 0);

    char lbl[128];
    if (nd->type == NODE_FOLDER) {
        int ftot = nd->total_track_count;
        int floc = nd->local_track_count;
        snprintf(lbl, sizeof(lbl), "下载所选文件夹 (%d轨, 已下%d)", ftot, floc);
        modal_add(lbl, ACT_DL_FOLDER, 0);
    } else {
        modal_add("仅下载此音轨", ACT_DL_TRACK, 0);
        if (g_cur_parent >= 0 && g_cur_parent < g_tree.count) {
            int ctot = g_tree.nodes[g_cur_parent].total_track_count;
            int cloc = g_tree.nodes[g_cur_parent].local_track_count;
            snprintf(lbl, sizeof(lbl), "下载当前文件夹 (%d轨, 已下%d)", ctot, cloc);
            modal_add(lbl, ACT_DL_CUR_FOLDER, 0);
        }
    }

    snprintf(lbl, sizeof(lbl), "下载整部作品 (%d轨, 已下%d)", work_tot, work_loc);
    modal_add(lbl, ACT_DL_WORK, 0);
    modal_add("查看下载队列", ACT_OPEN_DL_QUEUE, 0);
    modal_add("取消", ACT_CANCEL, 0);
}

static void open_local_track_modal(void) {
    if (g_track_sel < 0 || g_track_sel >= g_disp_count) return;
    int ni = g_disp_nodes[g_track_sel];
    const TrackNode *nd = &g_tree.nodes[ni];
    char sz[32], sub[256], lbl[128];
    dl_fmt_bytes(nd->local_size, sz, sizeof(sz));
    snprintf(sub, sizeof(sub), "RJ%d  ·  %s", g_browse_work.id, nd->title);
    modal_begin("本地内容管理", sub, &g_browse_work, ni, 0);

    if (nd->type == NODE_FOLDER) {
        snprintf(lbl, sizeof(lbl), "删除所选文件夹 (%d轨 · %s)", nd->local_track_count, sz);
        modal_add(lbl, ACT_ASK_DEL_FOLDER, 1);
    } else {
        snprintf(lbl, sizeof(lbl), "删除此音轨 (%s)", sz);
        modal_add(lbl, ACT_ASK_DEL_TRACK, 1);
        if (g_cur_parent >= 0 && g_cur_parent < g_tree.count) {
            char fsz[32];
            dl_fmt_bytes(g_tree.nodes[g_cur_parent].local_size, fsz, sizeof(fsz));
            snprintf(lbl, sizeof(lbl), "删除当前文件夹 (%d轨 · %s)",
                     g_tree.nodes[g_cur_parent].local_track_count, fsz);
            modal_add(lbl, ACT_ASK_DEL_CUR_FOLDER, 1);
        }
    }
    modal_add("删除整部作品", ACT_ASK_DEL_WORK, 1);
    modal_add("取消", ACT_CANCEL, 0);
}

static void open_confirm_modal(const char *title, const char *sub,
                               const WorkItem *w, int node_idx, int job_id,
                               const char *confirm_lbl, ModalAction confirm_act) {
    modal_begin(title, sub, w, node_idx, job_id);
    modal_add("取消", ACT_CANCEL, 0);
    modal_add(confirm_lbl, confirm_act, 1);
}

static void open_now_quick_modal(int keep_sel) {
    EngineSnap sn;
    engine_snapshot(&sn);
    char sub[256], lbl[128], slp[32];
    int prev_sel = keep_sel ? g_modal_sel : 0;
    snprintf(sub, sizeof(sub), "RJ%d  ·  %.180s", g_now_work.id, g_now_work.title);
    modal_begin("播放快捷控制", sub, &g_now_work, -1, 0);

    /* Group 1: Playback & lyric controls (most frequent) */
    if (g_queue && g_queue_n > 1) {
        snprintf(lbl, sizeof(lbl), "队列选轨 (%d / %d)", sn.valid ? (sn.track_idx + 1) : 1, g_queue_n);
        modal_add(lbl, ACT_NOW_QUEUE_PICK, 0);
    }
    snprintf(lbl, sizeof(lbl), "播放模式: %s  ›", repeat_mode_label(engine_get_repeat()));
    modal_add(lbl, ACT_NOW_REPEAT, 0);

    snprintf(lbl, sizeof(lbl), "字幕偏移: %+.1fs  (左右微调 / A归零)", (double)g_lrc_offset_ms / 1000.0);
    modal_add(lbl, ACT_NOW_LRC_OFF, 0);

    {
        BiEqTarget tgt = bi_common_eq_active_target();
        int eq_on = 0;
        char pnm[64] = "";
        if (bi_common_eq_get_summary(tgt, &eq_on, NULL, 0, pnm, sizeof(pnm), ui_lang_is_zh()) == 0) {
            const char *tname = (tgt == BI_EQ_TGT_USB) ? "USB EQ"
                              : (tgt == BI_EQ_TGT_BT)  ? TR("蓝牙 EQ", "BT EQ")
                                                       : TR("内置 EQ", "Built-in EQ");
            if (eq_on) {
                snprintf(lbl, sizeof(lbl), "%s: %s  \xE2\x80\xBA", tname, pnm[0] ? pnm : TR("开启", "ON"));
            } else {
                snprintf(lbl, sizeof(lbl), "%s: %s  \xE2\x80\xBA", tname, TR("旁路", "Bypass"));
            }
            modal_add(lbl, ACT_NOW_USB_EQ, 0);
        }
    }

    {
        char cb[48];
        os_combo_badge(g_os_out_mode, g_os_filter, cb, sizeof(cb));
        snprintf(lbl, sizeof(lbl), "SoC 超采样: %s  ›", cb[0] ? cb : "关闭");
        modal_add(lbl, ACT_NOW_HW_OS, 0);
    }

    /* Group 2: Sleep timer & expiration action */
    format_sleep_status(slp, sizeof(slp), bp_now_ms());
    snprintf(lbl, sizeof(lbl), "睡眠定时: %s  ›", slp);
    modal_add(lbl, ACT_NOW_SLEEP, 0);

    snprintf(lbl, sizeof(lbl), "到时操作: %s  ›", sleep_action_label(g_sleep_action));
    modal_add(lbl, ACT_NOW_SLEEP_ACT, 0);

    /* Group 3: Offline download & close */
    if (g_now_work.id > 0) {
        modal_add("下载当前作品到本地", ACT_DL_WORK, 0);
    }
    modal_add("关闭", ACT_CANCEL, 0);
    if (prev_sel >= 0 && prev_sel < g_modal_count) g_modal_sel = prev_sel;
}

static void handle_enqueue_result(int jid, const char *label) {
    char msg[160];
    if (jid > 0) {
        snprintf(msg, sizeof(msg), "已加入下载队列: %.110s", label ? label : "作品");
        show_toast(msg);
    } else if (jid == 0) {
        show_toast("该内容已在下载队列中");
    } else {
        show_toast("加入下载队列失败");
    }
    refresh_local_cache();
}

static void reload_local_tracks_after_delete(int work_id) {
    TrackTree tt = {0};
    if (dl_load_local_tree(work_id, &tt) == 0 && tt.count > 0) {
        kikoeru_track_tree_free(&g_tree);
        g_tree = tt;
        annotate_tree_resume_marks(&g_tree);
        g_stack_depth = 0;
        g_cur_parent = -1;
        rebuild_track_display();
    } else {
        kikoeru_track_tree_free(&tt);
        kikoeru_track_tree_free(&g_tree);
        g_stack_depth = 0;
        g_cur_parent = -1;
        g_disp_count = 0;
        g_scr = SCR_WORKS;
        g_tab = UI_TAB_LOCAL;
    }
    refresh_local_cache();
}

static void execute_modal_action(ModalAction act) {
    WorkItem w = g_modal_work;
    int ni = g_modal_node_idx;
    int jid = g_modal_job_id;
    g_modal_open = 0;

    switch (act) {
    case ACT_CANCEL:
    case ACT_NONE:
        break;
    case ACT_DL_WORK:
        if (g_scr == SCR_TRACKS && !g_tracks_local_mode && g_tree.work_id == w.id && g_tree.count > 0) {
            handle_enqueue_result(dl_enqueue_work_with_tree(&w, &g_tree), "整部作品");
        } else {
            handle_enqueue_result(dl_enqueue_work(&w), w.title);
        }
        break;
    case ACT_DL_FOLDER:
        if (ni >= 0 && ni < g_tree.count) {
            handle_enqueue_result(dl_enqueue_folder(&w, &g_tree, ni), g_tree.nodes[ni].title);
        }
        break;
    case ACT_DL_CUR_FOLDER:
        if (g_cur_parent >= 0 && g_cur_parent < g_tree.count) {
            handle_enqueue_result(dl_enqueue_folder(&w, &g_tree, g_cur_parent),
                                  g_tree.nodes[g_cur_parent].title);
        }
        break;
    case ACT_DL_TRACK:
        if (ni >= 0 && ni < g_tree.count) {
            handle_enqueue_result(dl_enqueue_track(&w, &g_tree, ni), g_tree.nodes[ni].title);
        }
        break;
    case ACT_OPEN_DL_QUEUE:
        g_dl_prev_scr = g_scr;
        g_scr = SCR_DL_QUEUE;
        refresh_local_cache();
        break;
    case ACT_REFRESH_WORKS:
        if (g_tab < UI_TAB_LOCAL) {
            api_post_works((KikoeruTab)g_tab, g_page);
            show_toast("正在刷新...");
        }
        break;
    case ACT_OPEN_LOCAL_WORK:
        open_local_work_by_id(&w);
        break;
    case ACT_RESCAN_LOCAL:
        dl_rescan();
        refresh_local_cache();
        show_toast("已重新扫描本地作品");
        break;
    case ACT_ASK_DEL_WORK: {
        char sub[256];
        snprintf(sub, sizeof(sub), "确定删除 RJ%d (%s) 的所有本地文件？", w.id, w.title);
        open_confirm_modal("确认删除作品", sub, &w, -1, 0, "确认删除", ACT_CONFIRM_DEL_WORK);
        break;
    }
    case ACT_ASK_DEL_FOLDER:
        if (ni >= 0 && ni < g_tree.count) {
            char sub[256];
            snprintf(sub, sizeof(sub), "确定删除文件夹「%.140s」下的 %d 个本地音轨？",
                     g_tree.nodes[ni].title, g_tree.nodes[ni].local_track_count);
            open_confirm_modal("确认删除文件夹", sub, &w, g_tree.nodes[ni].meta_idx, 0,
                               "确认删除", ACT_CONFIRM_DEL_FOLDER);
        }
        break;
    case ACT_ASK_DEL_CUR_FOLDER:
        if (g_cur_parent >= 0 && g_cur_parent < g_tree.count) {
            char sub[256];
            snprintf(sub, sizeof(sub), "确定删除当前文件夹「%.140s」下的 %d 个本地音轨？",
                     g_tree.nodes[g_cur_parent].title, g_tree.nodes[g_cur_parent].local_track_count);
            open_confirm_modal("确认删除文件夹", sub, &w, g_tree.nodes[g_cur_parent].meta_idx, 0,
                               "确认删除", ACT_CONFIRM_DEL_FOLDER);
        }
        break;
    case ACT_ASK_DEL_TRACK:
        if (ni >= 0 && ni < g_tree.count) {
            char sub[256];
            snprintf(sub, sizeof(sub), "确定删除音轨「%.160s」？", g_tree.nodes[ni].title);
            open_confirm_modal("确认删除音轨", sub, &w, g_tree.nodes[ni].track_index, 0,
                               "确认删除", ACT_CONFIRM_DEL_TRACK);
        }
        break;
    case ACT_CONFIRM_DEL_WORK: {
        if (dl_is_work_downloading(w.id)) {
            show_toast("该作品正在下载中，请先取消下载任务");
            break;
        }
        safe_stop_if_playing_work(w.id);
        int rc = dl_delete_work(w.id);
        if (rc == 0) {
            show_toast("已删除本地作品");
            if (g_scr == SCR_TRACKS && g_tracks_local_mode && g_browse_work.id == w.id) {
                reload_local_tracks_after_delete(w.id);
            } else {
                refresh_local_cache();
            }
        } else {
            show_toast(rc == -2 ? "作品正在下载中" : "删除失败");
        }
        break;
    }
    case ACT_CONFIRM_DEL_FOLDER: {
        if (dl_is_work_downloading(w.id)) {
            show_toast("该作品正在下载中，请先取消下载任务");
            break;
        }
        safe_stop_if_playing_work(w.id);
        int rc = dl_delete_folder(w.id, ni);
        if (rc == 0) {
            show_toast("已删除本地文件夹");
            reload_local_tracks_after_delete(w.id);
        } else {
            show_toast(rc == -2 ? "作品正在下载中" : "删除文件夹失败");
        }
        break;
    }
    case ACT_CONFIRM_DEL_TRACK: {
        if (dl_is_work_downloading(w.id)) {
            show_toast("该作品正在下载中，请先取消下载任务");
            break;
        }
        safe_stop_if_playing_work(w.id);
        int rc = dl_delete_track(w.id, ni);
        if (rc == 0) {
            show_toast("已删除本地音轨");
            reload_local_tracks_after_delete(w.id);
        } else {
            show_toast(rc == -2 ? "作品正在下载中" : "删除音轨失败");
        }
        break;
    }
    case ACT_CONFIRM_CANCEL_JOB:
        if (dl_cancel_job(jid) == 0) {
            show_toast("已请求取消下载");
            refresh_local_cache();
        }
        break;
    case ACT_CONFIRM_DEEP_SLEEP: {
        resume_capture_current(1);
        settings_save();
        engine_suspend_audio();
        bi_player_preempt_others(BI_PLAYER_KIKOERU);
        SDL_Renderer *kr = ui_renderer();
        if (kr) {
            SDL_SetRenderDrawColor(kr, 0, 0, 0, 255);
            SDL_RenderClear(kr);
            SDL_RenderPresent(kr);
        }
        (void)bp_system_deep_sleep();
        platform_drain_buttons();
        (void)bp_led_claim_owner("kikoeru", 40);
        audio_ipc_poll(1);
        apply_usb_audio_route(1);
        show_toast(TR("已从深度休眠唤醒", "Woke from Deep Sleep"));
        break;
    }
    case ACT_CONFIRM_POWEROFF:
        resume_capture_current(1);
        g_want_poweroff = 1;
        g_want_quit = 1;
        break;
    case ACT_NOW_REPEAT: {
        g_modal_open = 1;
        const char *opts[REPEAT_COUNT];
        for (int i = 0; i < REPEAT_COUNT; i++) opts[i] = repeat_mode_label((RepeatMode)i);
        opt_popup_open(POP_NOW_REPEAT, "播放循环模式", opts, REPEAT_COUNT, (int)engine_get_repeat());
        break;
    }
    case ACT_NOW_SLEEP: {
        g_modal_open = 1;
        const char *opts[SLEEP_COUNT];
        for (int i = 0; i < SLEEP_COUNT; i++) opts[i] = sleep_mode_label((SleepMode)i);
        opt_popup_open(POP_NOW_SLEEP, "睡眠定时", opts, SLEEP_COUNT, (int)g_sleep_mode);
        break;
    }
    case ACT_NOW_SLEEP_ACT: {
        g_modal_open = 1;
        const char *opts[SLEEP_ACT_COUNT];
        for (int i = 0; i < SLEEP_ACT_COUNT; i++) opts[i] = sleep_action_label((SleepAction)i);
        opt_popup_open(POP_NOW_SLEEP_ACT, "定时结束动作", opts, SLEEP_ACT_COUNT, (int)g_sleep_action);
        break;
    }
    case ACT_NOW_LRC_OFF:
        g_lrc_offset_ms = 0;
        show_toast("字幕偏移已归零");
        open_now_quick_modal(1);
        break;
    case ACT_NOW_USB_EQ: {
        g_modal_open = 1;
        BiEqTarget tgt = bi_common_eq_active_target();
        int eq_on = 0;
        char cur_id[48] = "";
        (void)bi_common_eq_get_summary(tgt, &eq_on, cur_id, sizeof(cur_id), NULL, 0, ui_lang_is_zh());
        BiEqPresetSummary list[OPT_POPUP_MAX - 1];
        int n = bi_common_eq_list_presets(list, OPT_POPUP_MAX - 1, ui_lang_is_zh());
        const char *opts[OPT_POPUP_MAX];
        int cnt = 0;
        int cur = 0;
        opts[cnt++] = TR("直通关闭 (Bypass)", "Bypass (OFF)");
        for (int i = 0; i < n && cnt < OPT_POPUP_MAX; i++) {
            if (eq_on && cur_id[0] && strcmp(list[i].id, cur_id) == 0) cur = cnt;
            opts[cnt++] = eq_preset_label(&list[i]);
        }
        const char *tname = (tgt == BI_EQ_TGT_USB) ? TR("USB DAC 独立 EQ", "USB DAC EQ")
                          : (tgt == BI_EQ_TGT_BT)  ? TR("蓝牙音频 EQ", "Bluetooth EQ")
                                                   : TR("内置声卡 EQ", "Built-in EQ");
        opt_popup_open(POP_NOW_USB_EQ, tname, opts, cnt, cur);
        break;
    }
    case ACT_NOW_HW_OS:
        if (g_scr != SCR_HW && g_scr != SCR_USB_AUDIO && g_scr != SCR_USB_DAC_DETAIL) {
            g_hw_prev_scr = g_scr;
        }
        scr_hw_open(HW_TAB_OS);
        g_scr = SCR_HW;
        audio_ipc_poll(1);
        break;
    case ACT_NOW_QUEUE_PICK:
        if (g_queue && g_queue_n > 0) {
            EngineSnap sn;
            engine_snapshot(&sn);
            g_qpick_open = 1;
            g_qpick_sel = (sn.valid && sn.track_idx >= 0 && sn.track_idx < g_queue_n) ? sn.track_idx : 0;
            g_qpick_scroll = g_qpick_sel > 3 ? g_qpick_sel - 3 : 0;
            if (g_qpick_scroll + 7 > g_queue_n) g_qpick_scroll = g_queue_n > 7 ? g_queue_n - 7 : 0;
        }
        break;
    case ACT_FILTER_CIRCLE:
        if (w.circle_id > 0) {
            g_filter_kind = WORK_FILTER_CIRCLE;
            snprintf(g_filter_id, sizeof(g_filter_id), "%d", w.circle_id);
            snprintf(g_filter_label, sizeof(g_filter_label), "社团: %.96s", w.circle);
            g_page = 1;
            g_works_nav_tail = 0;
            post_current_works();
        }
        break;
    case ACT_FILTER_VA:
        if (w.first_va_id[0]) {
            g_filter_kind = WORK_FILTER_VA;
            snprintf(g_filter_id, sizeof(g_filter_id), "%s", w.first_va_id);
            snprintf(g_filter_label, sizeof(g_filter_label), "声优: %.96s", w.first_va_name);
            g_page = 1;
            g_works_nav_tail = 0;
            post_current_works();
        }
        break;
    case ACT_JUMP_PAGE:
        if (g_jump_page >= 1) {
            g_page = g_jump_page;
            g_works_nav_tail = 0;
            post_current_works();
        }
        break;
    case ACT_LOCAL_SORT: {
        g_modal_open = 1;
        const char *opts[3] = { local_sort_label(0), local_sort_label(1), local_sort_label(2) };
        opt_popup_open(POP_LOCAL_SORT, "本地作品排序方式", opts, 3, g_local_sort);
        break;
    }
    case ACT_REFRESH_RANDOM:
        g_page = 1;
        g_works_nav_tail = 0;
        next_random_seed();
        post_current_works();
        show_toast("正在换一批随机作品...");
        break;
    }
}

/* ---------------- Actions ---------------- */
static void set_offline_mode(int on, const char *toast_msg) {
    int want = (on != 0);
    g_offline_mode = want;
    if (want) {
        g_net_fail_streak = 0;
        g_filter_kind = WORK_FILTER_NONE;
        g_filter_id[0] = '\0';
        g_filter_label[0] = '\0';
        g_tab = UI_TAB_LOCAL;
        pthread_mutex_lock(&g_amu);
        g_works_req_gen++;
        g_pend_works = 0;
        g_works_ready = 0;
        g_api_busy_works = 0;
        kikoeru_work_page_free(&g_res_works);
        pthread_mutex_unlock(&g_amu);
        refresh_local_cache();
        for (int i = 0; i < g_local_count && i < 6; i++) {
            cover_enqueue(g_local_works[i].work.id, 0);
        }
        if (!g_dl_stats.has_active && g_dl_stats.queued_jobs == 0) {
            bp_wifi_set_blocked(1);
        }
        show_toast(toast_msg ? toast_msg : TR("已开启离线模式（仅本地）", "Offline Mode ON (Local Only)"));
    } else {
        g_net_fail_streak = 0;
        bp_wifi_set_blocked(0);
        cover_invalidate_failed();
        g_works_err[0] = '\0';
        if (g_tab == UI_TAB_LOCAL) {
            g_tab = UI_TAB_LATEST;
            g_page = 1;
        }
        show_toast(toast_msg ? toast_msg : TR("已关闭离线模式，正在重新连接...", "Offline Mode OFF, reconnecting..."));
        api_post_login_works((KikoeruTab)g_tab, g_page);
    }
    g_ui_dirty = 1;
}

static const char *eq_target_label(BiEqTarget tgt) {
    switch (tgt) {
    case BI_EQ_TGT_USB: return TR("USB DAC", "USB DAC");
    case BI_EQ_TGT_BT:  return TR("蓝牙音频", "Bluetooth");
    default:            return TR("内置声卡", "Built-in");
    }
}

static void publish_player_state(uint64_t now_ms, int force) {
    EngineSnap sn;
    engine_snapshot(&sn);
    EngineAudioInfo ainfo;
    engine_get_audio_info(&ainfo);
    AudioLinkState ust;
    audio_ipc_get_state(&ust);

    BiPlayerState ps;
    memset(&ps, 0, sizeof(ps));
    ps.player = BI_PLAYER_KIKOERU;
    if (!sn.valid || sn.ended) ps.status = BI_PLAY_STOPPED;
    else if (sn.buffering)     ps.status = BI_PLAY_BUFFERING;
    else if (sn.paused)        ps.status = BI_PLAY_PAUSED;
    else                       ps.status = BI_PLAY_PLAYING;

    if (sn.valid && g_queue && sn.track_idx >= 0 && sn.track_idx < g_queue_n) {
        snprintf(ps.title, sizeof(ps.title), "%s", g_queue[sn.track_idx].title);
    }
    snprintf(ps.artist, sizeof(ps.artist), "%s", g_now_work.circle);
    snprintf(ps.album, sizeof(ps.album), "%s", g_now_work.title);

    if (ainfo.os_is_native_dsd && ainfo.os_factor >= 64) {
        snprintf(ps.format, sizeof(ps.format), "DSD%d", ainfo.os_factor);
    } else if (ainfo.src_codec[0]) {
        int sr = ainfo.src_sample_rate > 0 ? ainfo.src_sample_rate : ainfo.sample_rate;
        if (sr > 0 && ainfo.src_bit_depth > 0) {
            if ((sr % 1000) == 0) {
                snprintf(ps.format, sizeof(ps.format), "%s %dk/%db", ainfo.src_codec, sr / 1000, ainfo.src_bit_depth);
            } else {
                snprintf(ps.format, sizeof(ps.format), "%s %.1fk/%db", ainfo.src_codec, (double)sr / 1000.0, ainfo.src_bit_depth);
            }
        } else {
            snprintf(ps.format, sizeof(ps.format), "%s", ainfo.src_codec);
        }
    }

    if (ainfo.out_route == ENGINE_ROUTE_USB) {
        snprintf(ps.output, sizeof(ps.output), "USB-DAC");
    } else if (ainfo.out_route == ENGINE_ROUTE_BT) {
        snprintf(ps.output, sizeof(ps.output), "%s", ainfo.bt_codec[0] ? ainfo.bt_codec : "BT");
    } else if (ainfo.out_route == ENGINE_ROUTE_BUILTIN_DIRECT) {
        snprintf(ps.output, sizeof(ps.output), "%s", ust.usb_hp_plugged ? "3.5mm" : "SPK");
    } else {
        snprintf(ps.output, sizeof(ps.output), "DMIX");
    }

    ps.sample_rate = ainfo.sample_rate;
    ps.bit_depth   = ainfo.hw_bit_depth > 0 ? ainfo.hw_bit_depth : ainfo.bit_depth;
    ps.position_ms = sn.valid ? (uint64_t)(sn.elapsed * 1000.0) : 0ULL;
    ps.duration_ms = (sn.valid && sn.dur > 0.0) ? (uint64_t)(sn.dur * 1000.0) : 0ULL;
    ps.cover_rev   = (ps.status != BI_PLAY_STOPPED) ? cover_export_sync(g_now_work.id) : 0u;
    (void)bi_player_state_publish(&g_state_thr, &ps, now_ms, force);
}

static void set_bluealsa_bg_yield(int enable) {
    if (!kikoeru_need_bg_audio_yield()) {
        (void)enable;
        return;
    }
    const char *src = enable ? "/tmp/btaudio_rt/20-bluealsa.bg.conf"
                             : "/tmp/btaudio_rt/20-bluealsa.normal.conf";
    const char *dst = "/tmp/btaudio_rt/20-bluealsa.conf";
    FILE *in = fopen(src, "rb");
    if (!in) return;
    char buf[16384];
    size_t n = fread(buf, 1, sizeof(buf), in);
    fclose(in);
    if (n == 0 || n >= sizeof(buf)) return;
    FILE *out = fopen(dst, "wb");
    if (!out) return;
    (void)fwrite(buf, 1, n, out);
    fflush(out);
    fclose(out);
}

static int g_bg_yielded_dmix = 0;
#define BG_IDLE_RELEASE_MS 60000u
static Uint32 g_bg_idle_since_ms = 0;

/* Playing with no open PCM (EBUSY while Sonata was still releasing the card, or a failed
 * per-track reopen) would sit at a frozen position forever. Re-open with backoff; after
 * ~20 s give up and pause so the state matches what the user hears. */
#define AUDIO_REOPEN_MAX_TRIES 8
static Uint32 g_reopen_next_ms = 0;
static int    g_reopen_tries = 0;

static void audio_reopen_watchdog(Uint32 now) {
    EngineSnap sn;
    engine_snapshot(&sn);
    if (!sn.valid || sn.paused || sn.ended || engine_has_open_device()) {
        g_reopen_next_ms = 0;
        g_reopen_tries = 0;
        return;
    }
    if (g_reopen_next_ms == 0) {
        g_reopen_next_ms = now + 400u; /* play paths re-open on their own; only step in if that failed */
        return;
    }
    if ((int32_t)(now - g_reopen_next_ms) < 0) return;
    if (g_reopen_tries >= AUDIO_REOPEN_MAX_TRIES) {
        fprintf(stderr, "[AUDIO] sound card still busy after %d re-open attempts, pausing\n", g_reopen_tries);
        engine_set_pause(1);
        g_reopen_next_ms = 0;
        g_reopen_tries = 0;
        if (!g_bg) show_toast(TR("声卡被占用，已暂停播放", "Sound card busy, playback paused"));
        return;
    }
    g_reopen_tries++;
    fprintf(stderr, "[AUDIO] playing without an open device, re-open attempt %d\n", g_reopen_tries);
    kikoeru_preempt_bg_streams();
    Uint32 delay = 400u << (g_reopen_tries < 3 ? g_reopen_tries : 3); /* 0.8, 1.6, 3.2, 3.2 ... s */
    g_reopen_next_ms = bp_now_ms() + delay;
}

static void enter_bg(void) {
    if (g_bg) return;
    resume_capture_current(1);
    set_dim_mode_with_eq(0);
    g_menu_open = 0;
    g_modal_open = 0;
    g_qpick_open = 0;
    opt_popup_close();
    g_bg = 1;
    g_bg_yielded_dmix = 0;

    EngineAudioInfo ainfo;
    engine_get_audio_info(&ainfo);
    if (ainfo.out_route == ENGINE_ROUTE_BUILTIN_DIRECT && kikoeru_need_bg_audio_yield()) {
        g_bg_yielded_dmix = 1;
        apply_usb_audio_route(0);
    } else if (ainfo.out_route == ENGINE_ROUTE_BT) {
        set_bluealsa_bg_yield(1);
    }

    platform_fg_leave();
    platform_sampler_set_view(0, 1);
    g_bg_idle_since_ms = 0;
    cover_clear_queue();
    cover_release_sdl_textures();
    ui_shutdown();
    unlink(KIKOERU_UI_PATH);
    publish_player_state((uint64_t)bp_now_ms(), 1);
}

static void leave_bg(void) {
    if (!g_bg) return;
    int need_reclaim = g_bg_yielded_dmix;
    g_bg_yielded_dmix = 0;
    int fd = open(KIKOERU_UI_PATH, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd >= 0) close(fd);

    if (ui_init() != 0) {
        fprintf(stderr, "[KIKOERU] leave_bg: ui_init failed\n");
    }
    (void)ui_theme_poll(bp_now_ms(), 0);
    platform_fg_enter();
    g_bg = 0;
    set_bluealsa_bg_yield(0);

    if (need_reclaim) {
        EngineAudioInfo cur_ai;
        engine_get_audio_info(&cur_ai);
        if (cur_ai.out_route == ENGINE_ROUTE_DMIX) {
            audio_ipc_poll(1);
            apply_usb_audio_route(0);
        }
    }
    g_ui_dirty = 1;
}

static void launch_settings_ui(const char *page) {
    char exe_path[512] = "";
    if (!bi_settings_ui_available() || bi_settings_ui_launch_path(exe_path, sizeof(exe_path)) != 0 || !exe_path[0]) {
        show_toast(TR("未检测到 SettingsUI", "SettingsUI not installed"));
        return;
    }

    char arg_page[64];
    snprintf(arg_page, sizeof(arg_page), "--page=%s", (page && page[0]) ? page : "equalizer");

    platform_fg_leave();
    cover_release_sdl_textures();
    ui_shutdown();

    pid_t pid = fork();
    if (pid == 0) {
        const char *argv_sh[4] = { "sh", exe_path, arg_page, NULL };
        const char *argv_bin[3] = { exe_path, arg_page, NULL };
        size_t len = strlen(exe_path);
        for (int fd = 3; fd < 256; fd++) close(fd);
        if (len >= 3 && strcmp(exe_path + len - 3, ".sh") == 0) {
            execv("/bin/sh", (char *const *)argv_sh);
        } else {
            execv(exe_path, (char *const *)argv_bin);
        }
        _exit(127);
    }
    if (pid > 0) {
        int status = 0;
        for (;;) {
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid || (w < 0 && errno != EINTR)) break;
            if (g_want_quit) {
                kill(pid, SIGTERM);
                struct timespec ts = { 0, 80000000L };
                nanosleep(&ts, NULL);
                if (waitpid(pid, &status, WNOHANG) != pid) {
                    kill(pid, SIGKILL);
                    (void)waitpid(pid, &status, 0);
                }
                break;
            }
            struct timespec ts = { 0, 50000000L };
            nanosleep(&ts, NULL);
        }
    }

    if (ui_init() != 0) {
        fprintf(stderr, "[KIKOERU] launch_settings_ui: ui_init restore failed\n");
    }
    (void)ui_theme_poll(bp_now_ms(), 1);
    platform_fg_enter();
    audio_ipc_poll(1);
    apply_usb_audio_route(0);
    g_ui_dirty = 1;
}

static int menu_right_count(void) {
    return MENU_RIGHT_ITEMS;
}

static void open_hw_screen_tab(int tab) {
    if (g_scr != SCR_HW && g_scr != SCR_USB_AUDIO && g_scr != SCR_USB_DAC_DETAIL &&
        g_scr != SCR_EQ_QUICK && g_scr != SCR_BT_QUICK) {
        g_hw_prev_scr = g_scr;
    }
    scr_hw_open(tab);
    g_scr = SCR_HW;
    audio_ipc_poll(1);
    g_ui_dirty = 1;
}

static void open_eq_quick_screen(void) {
    if (g_scr != SCR_EQ_QUICK && g_scr != SCR_BT_QUICK && g_scr != SCR_USB_AUDIO &&
        g_scr != SCR_USB_DAC_DETAIL && g_scr != SCR_HW) {
        g_eq_prev_scr = g_scr;
    }
    g_eq_tgt = bi_common_eq_active_target();
    g_eq_sel = 0;
    g_scr = SCR_EQ_QUICK;
    audio_ipc_poll(1);
    g_ui_dirty = 1;
}

static void open_bt_quick_screen(void) {
    if (g_scr != SCR_EQ_QUICK && g_scr != SCR_BT_QUICK && g_scr != SCR_USB_AUDIO &&
        g_scr != SCR_USB_DAC_DETAIL && g_scr != SCR_HW) {
        g_bt_prev_scr = g_scr;
    }
    g_bt_sel = 0;
    g_scr = SCR_BT_QUICK;
    audio_ipc_poll(1);
    g_ui_dirty = 1;
}

static void open_usb_audio_screen(void) {
    if (g_scr != SCR_USB_AUDIO && g_scr != SCR_USB_DAC_DETAIL &&
        g_scr != SCR_EQ_QUICK && g_scr != SCR_BT_QUICK) {
        g_usb_prev_scr = g_scr;
    }
    g_usb_sel = 0;
    g_scr = SCR_USB_AUDIO;
    audio_ipc_poll(1);
    g_ui_dirty = 1;
}

static void apply_sleep_mode_exact(SleepMode next) {
    int delta = ((int)next - (int)g_sleep_mode + SLEEP_COUNT) % SLEEP_COUNT;
    if (delta == 0) {
        g_sleep_mode = next;
        char msg[64];
        snprintf(msg, sizeof(msg), "睡眠定时: %s", sleep_mode_label(g_sleep_mode));
        show_toast(msg);
        return;
    }
    step_sleep_mode(delta);
}

static void handle_opt_popup_result(int tag, int picked) {
    if (scr_hw_handle_popup_result(tag, picked)) return;
    char msg[128];
    switch (tag) {
    case POP_MENU_SLEEP:
    case POP_NOW_SLEEP:
        if (picked >= 0 && picked < SLEEP_COUNT) {
            apply_sleep_mode_exact((SleepMode)picked);
        }
        if (tag == POP_NOW_SLEEP && g_modal_open) open_now_quick_modal(1);
        break;
    case POP_MENU_SLEEP_ACT:
    case POP_NOW_SLEEP_ACT:
        if (picked >= 0 && picked < SLEEP_ACT_COUNT) {
            g_sleep_action = (SleepAction)picked;
            settings_save();
            snprintf(msg, sizeof(msg), "到时操作: %s", sleep_action_label(g_sleep_action));
            show_toast(msg);
        }
        if (tag == POP_NOW_SLEEP_ACT && g_modal_open) open_now_quick_modal(1);
        break;
    case POP_NOW_REPEAT:
        if (picked >= 0 && picked < REPEAT_COUNT) {
            engine_set_repeat((RepeatMode)picked);
            snprintf(msg, sizeof(msg), "播放模式: %s", repeat_mode_label((RepeatMode)picked));
            show_toast(msg);
        }
        if (g_modal_open) open_now_quick_modal(1);
        break;
    case POP_NOW_USB_EQ: {
        BiEqTarget tgt = bi_common_eq_active_target();
        const char *tname = eq_target_label(tgt);
        if (picked == 0) {
            if (bi_common_eq_set_enabled(tgt, 0) == 0) {
                snprintf(msg, sizeof(msg), "%s EQ %s", tname, TR("已旁路", "Bypassed"));
                show_toast(msg);
            }
        } else {
            BiEqPresetSummary list[OPT_POPUP_MAX - 1];
            int n = bi_common_eq_list_presets(list, OPT_POPUP_MAX - 1, ui_lang_is_zh());
            int pidx = picked - 1;
            if (pidx >= 0 && pidx < n) {
                (void)bi_common_eq_set_enabled(tgt, 1);
                if (bi_common_eq_set_preset(tgt, list[pidx].id) == 0) {
                    snprintf(msg, sizeof(msg), "%s EQ: %s", tname, eq_preset_label(&list[pidx]));
                    show_toast(msg);
                }
            }
        }
        if (g_modal_open) open_now_quick_modal(1);
        break;
    }
    case POP_LOCAL_SORT:
        if (picked >= 0 && picked < 3) {
            g_local_sort = picked;
            refresh_local_cache();
            snprintf(msg, sizeof(msg), TR("本地排序: %s", "Local Sort: %s"), local_sort_label(g_local_sort));
            show_toast(msg);
        }
        if (g_modal_open && g_local_sel >= 0 && g_local_sel < g_local_count) {
            open_local_work_modal(&g_local_works[g_local_sel]);
            g_modal_sel = 1;
        }
        break;
    case POP_USB_HOTPLUG:
        if (picked >= 0 && picked < HOTPLUG_COUNT) {
            g_usb_cfg.hotplug_mode = picked;
            settings_save();
            snprintf(msg, sizeof(msg), TR("热插拔响应: %s", "Hotplug: %s"), hotplug_mode_label(g_usb_cfg.hotplug_mode));
            show_toast(msg);
        }
        break;
    case POP_USB_EQ_PRESET:
    case POP_EQ_PRESET: {
        BiEqPresetSummary list[OPT_POPUP_MAX];
        int n = bi_common_eq_list_presets(list, OPT_POPUP_MAX, ui_lang_is_zh());
        if (picked >= 0 && picked < n) {
            (void)bi_common_eq_set_enabled(g_eq_tgt, 1);
            if (bi_common_eq_set_preset(g_eq_tgt, list[picked].id) == 0) {
                snprintf(msg, sizeof(msg), "%s EQ: %s", eq_target_label(g_eq_tgt), eq_preset_label(&list[picked]));
                show_toast(msg);
            }
        }
        break;
    }
    case POP_USB_DIM_EQ:
        if (picked >= 0 && picked < DIM_EQ_COUNT) {
            g_usb_cfg.dim_eq_preset = picked;
            settings_save();
            snprintf(msg, sizeof(msg), TR("暗夜自动切 EQ: %s", "Dim Auto EQ: %s"), dim_eq_label(g_usb_cfg.dim_eq_preset));
            show_toast(msg);
        }
        break;
    case POP_AUDIO_ROUTE: {
        if (picked == 0) {
            (void)audio_ipc_set_route_mode(0, BI_ROUTE_BUILTIN);
            show_toast(TR("音频路由: 自动仲裁", "Audio Route: Auto"));
        } else if (picked == 1) {
            (void)audio_ipc_set_route_mode(1, BI_ROUTE_USB);
            show_toast(TR("音频路由: 强制 USB DAC", "Audio Route: USB DAC"));
        } else if (picked == 2) {
            (void)audio_ipc_set_route_mode(1, BI_ROUTE_BT);
            show_toast(TR("音频路由: 强制蓝牙", "Audio Route: Bluetooth"));
        } else if (picked == 3) {
            (void)audio_ipc_set_route_mode(1, BI_ROUTE_BUILTIN);
            show_toast(TR("音频路由: 强制内置声卡", "Audio Route: Built-in"));
        }
        apply_usb_audio_route(0);
        break;
    }
    case POP_BT_DEVICE: {
        AudioLinkState ust;
        audio_ipc_get_state(&ust);
        if (picked >= 0 && picked < ust.bt_paired_count) {
            if (audio_ipc_bt_switch_mac(ust.bt_paired[picked].mac) == 0) {
                snprintf(msg, sizeof(msg), TR("正在切换蓝牙: %s", "Switching BT: %s"),
                         ust.bt_paired[picked].name[0] ? ust.bt_paired[picked].name : ust.bt_paired[picked].mac);
                show_toast(msg);
                apply_usb_audio_route(0);
            }
        }
        break;
    }
    case POP_BT_CODEC: {
        BiBtCodecPreset presets[12];
        int n = bi_common_bt_codec_presets(presets, 12);
        if (picked >= 0 && picked < n) {
            if (audio_ipc_bt_set_codec(picked) == 0) {
                snprintf(msg, sizeof(msg), TR("蓝牙编码预设: %s", "BT Codec: %s"), bt_codec_label(&presets[picked]));
                show_toast(msg);
                apply_usb_audio_route(0);
            }
        }
        break;
    }
    case POP_THEME:
        if (picked >= 0 && picked < ui_skin_opt_count()) {
            ui_skin_opt_set(picked);
            settings_save();
            kk_theme_changed();
            /* Second step: the colour palette, mixed freely with any layout */
            const char *opts[OPT_POPUP_MAX];
            int cnt = ui_palette_count();
            if (cnt > OPT_POPUP_MAX) cnt = OPT_POPUP_MAX;
            for (int i = 0; i < cnt; i++) opts[i] = ui_palette_name(i);
            opt_popup_open(POP_PALETTE, TR("配色", "Palette"), opts, cnt, ui_palette_get());
        }
        break;
    case POP_PALETTE:
        if (picked >= 0 && picked < ui_palette_count()) {
            ui_palette_set(picked);
            settings_save();
            kk_theme_changed();
            snprintf(msg, sizeof(msg), TR("主题: %s · %s", "Theme: %s · %s"), ui_skin_name(ui_skin()), ui_palette_name(picked));
            show_toast(msg);
        }
        break;
    case POP_LANG:
        ui_lang_set(picked == 0 ? 1 : 0);
        show_toast(ui_lang_is_zh() ? "语言已切换为 简体中文" : "Language set to English");
        break;
    default:
        break;
    }
}

static int menu_col_count(int col) {
    return (col == 0) ? MENU_LEFT_ITEMS : menu_right_count();
}

static void toggle_keep_awake_opt(void) {
    g_keep_awake_cfg = !g_keep_awake_cfg;
    platform_keep_awake(g_keep_awake_cfg);
    settings_save();
    show_toast(g_keep_awake_cfg
               ? TR("防休眠接管已开启 (短按电源黑屏 / 长按关机)", "Keep-Awake ON")
               : TR("防休眠接管已关闭 (恢复原厂电源键休眠)", "Keep-Awake OFF"));
}

static void open_usb_dac_detail(void) {
    audio_ipc_poll(1);
    AudioLinkState ust;
    audio_ipc_get_state(&ust);
    int card = (ust.usb_connected && ust.usb_card >= 0) ? ust.usb_card : 0;
    if (audio_ipc_query_dac_detail(card, &g_dac_detail) != 0) {
        show_toast(TR("无法读取声卡硬件详情", "Failed to probe audio hardware"));
        return;
    }
    if (g_scr != SCR_USB_DAC_DETAIL) g_dac_detail_prev_scr = g_scr;
    g_dac_detail_scroll = 0;
    g_scr = SCR_USB_DAC_DETAIL;
    g_ui_dirty = 1;
}

static void step_usb_audio_option(int opt, int d) {
    AudioLinkState ust;
    audio_ipc_get_state(&ust);
    char msg[128];
    switch (opt) {
    case 0: { /* Audio Route Mode: Auto -> USB -> BT -> Builtin */
        int cur_idx = 0;
        if (ust.manual_override) {
            if (ust.manual_route == BI_ROUTE_USB) cur_idx = 1;
            else if (ust.manual_route == BI_ROUTE_BT) cur_idx = 2;
            else cur_idx = 3;
        }
        int next = (cur_idx + d + 4) % 4;
        if (next == 0)      (void)audio_ipc_set_route_mode(0, BI_ROUTE_BUILTIN);
        else if (next == 1) (void)audio_ipc_set_route_mode(1, BI_ROUTE_USB);
        else if (next == 2) (void)audio_ipc_set_route_mode(1, BI_ROUTE_BT);
        else                (void)audio_ipc_set_route_mode(1, BI_ROUTE_BUILTIN);
        apply_usb_audio_route(0);
        audio_ipc_get_state(&ust);
        snprintf(msg, sizeof(msg), "%s: %s", TR("音频路由", "Route"), audio_route_mode_label(&ust));
        show_toast(msg);
        break;
    }
    case 1: /* High-Res 32/24-bit */
        g_usb_cfg.hi_res_32bit = !g_usb_cfg.hi_res_32bit;
        settings_save();
        apply_usb_audio_route(0);
        show_toast(g_usb_cfg.hi_res_32bit ? TR("高位深管线: 32/24-bit 无损直通", "Hi-Res: 32/24-bit")
                                          : TR("高位深管线: 标准 16-bit", "Hi-Res: Standard 16-bit"));
        break;
    case 2: /* Native Rate */
        g_usb_cfg.native_rate = !g_usb_cfg.native_rate;
        settings_save();
        apply_usb_audio_route(0);
        show_toast(g_usb_cfg.native_rate ? TR("采样率策略: 原生自适应直通", "Rate: Native Adaptive")
                                         : TR("采样率策略: 固定 48 kHz", "Rate: Fixed 48 kHz"));
        break;
    case 3: /* Hotplug Policy */
        g_usb_cfg.hotplug_mode = (g_usb_cfg.hotplug_mode + d + HOTPLUG_COUNT) % HOTPLUG_COUNT;
        settings_save();
        snprintf(msg, sizeof(msg), "%s: %s", TR("热插拔响应", "Hotplug"), hotplug_mode_label(g_usb_cfg.hotplug_mode));
        show_toast(msg);
        break;
    case 4: /* Dim Night Auto EQ */
        g_usb_cfg.dim_eq_preset = (g_usb_cfg.dim_eq_preset + d + DIM_EQ_COUNT) % DIM_EQ_COUNT;
        settings_save();
        snprintf(msg, sizeof(msg), "%s: %s", TR("暗夜自动 EQ", "Dim Auto EQ"), dim_eq_label(g_usb_cfg.dim_eq_preset));
        show_toast(msg);
        break;
    case 5:
        open_usb_dac_detail();
        break;
    case 6:
        open_hw_screen_tab(HW_TAB_OS);
        break;
    case 7:
        launch_settings_ui("equalizer");
        break;
    default:
        break;
    }
}

static void step_eq_quick_option(int opt, int d) {
    char msg[128];
    if (opt == 0) {
        g_eq_tgt = (BiEqTarget)(((int)g_eq_tgt + d + 3) % 3);
        snprintf(msg, sizeof(msg), "%s: %s", TR("EQ 目标", "EQ Target"), eq_target_label(g_eq_tgt));
        show_toast(msg);
    } else if (opt == 1) {
        int en = 0;
        (void)bi_common_eq_get_summary(g_eq_tgt, &en, NULL, 0, NULL, 0, ui_lang_is_zh());
        if (bi_common_eq_set_enabled(g_eq_tgt, !en) == 0) {
            snprintf(msg, sizeof(msg), "%s EQ: %s", eq_target_label(g_eq_tgt),
                     !en ? TR("已开启", "ON") : TR("已旁路", "Bypassed"));
            show_toast(msg);
        }
    } else if (opt == 2) {
        BiEqPresetSummary list[OPT_POPUP_MAX];
        int n = bi_common_eq_list_presets(list, OPT_POPUP_MAX, ui_lang_is_zh());
        if (n > 0) {
            char cur_id[48] = "";
            (void)bi_common_eq_get_summary(g_eq_tgt, NULL, cur_id, sizeof(cur_id), NULL, 0, ui_lang_is_zh());
            int cur_i = 0;
            for (int i = 0; i < n; i++) {
                if (cur_id[0] && strcmp(list[i].id, cur_id) == 0) { cur_i = i; break; }
            }
            int next = (cur_i + d + n) % n;
            (void)bi_common_eq_set_enabled(g_eq_tgt, 1);
            if (bi_common_eq_set_preset(g_eq_tgt, list[next].id) == 0) {
                snprintf(msg, sizeof(msg), "%s EQ: %s", eq_target_label(g_eq_tgt), eq_preset_label(&list[next]));
                show_toast(msg);
            }
        }
    } else if (opt == 3) {
        launch_settings_ui("equalizer");
    }
}

static void step_bt_quick_option(int opt, int d) {
    AudioLinkState ust;
    audio_ipc_get_state(&ust);
    char msg[128];
    if (opt == 0) {
        (void)audio_ipc_bt_toggle_connect();
        show_toast(ust.bt_connected ? TR("正在断开蓝牙音频...", "Disconnecting BT...")
                                    : TR("正在连接蓝牙音频...", "Connecting BT..."));
        apply_usb_audio_route(0);
    } else if (opt == 1) {
        if (ust.bt_paired_count > 0) {
            int cur_i = 0;
            for (int i = 0; i < ust.bt_paired_count; i++) {
                if (ust.bt_mac[0] && strcasecmp(ust.bt_paired[i].mac, ust.bt_mac) == 0) { cur_i = i; break; }
            }
            int next = (cur_i + d + ust.bt_paired_count) % ust.bt_paired_count;
            if (audio_ipc_bt_switch_mac(ust.bt_paired[next].mac) == 0) {
                snprintf(msg, sizeof(msg), TR("正在切换蓝牙: %s", "Switching BT: %s"),
                         ust.bt_paired[next].name[0] ? ust.bt_paired[next].name : ust.bt_paired[next].mac);
                show_toast(msg);
                apply_usb_audio_route(0);
            }
        } else {
            show_toast(TR("暂无已配对设备", "No paired devices"));
        }
    } else if (opt == 2) {
        BiBtCodecPreset presets[12];
        int n = bi_common_bt_codec_presets(presets, 12);
        if (n > 0) {
            int cur_i = 0;
            for (int i = 0; i < n; i++) {
                if (ust.bt_codec[0] && strcasestr(ust.bt_codec, presets[i].token) != NULL) { cur_i = i; break; }
            }
            int next = (cur_i + d + n) % n;
            if (audio_ipc_bt_set_codec(next) == 0) {
                snprintf(msg, sizeof(msg), TR("蓝牙编码预设: %s", "BT Codec: %s"), bt_codec_label(&presets[next]));
                show_toast(msg);
                apply_usb_audio_route(0);
            }
        }
    } else if (opt == 3) {
        launch_settings_ui("bluetooth");
    }
}

static void handle_dir(int bt) {
    if (platform_is_dim_mode()) return;

    if (opt_popup_is_open()) {
        int picked = -1;
        opt_popup_input(bt, &picked);
        return;
    }

    if (g_qpick_open) {
        if (g_queue_n > 0) {
            if (bt == BT_UP) g_qpick_sel = (g_qpick_sel > 0) ? g_qpick_sel - 1 : g_queue_n - 1;
            else if (bt == BT_DOWN) g_qpick_sel = (g_qpick_sel + 1 < g_queue_n) ? g_qpick_sel + 1 : 0;
            if (g_qpick_sel < g_qpick_scroll) g_qpick_scroll = g_qpick_sel;
            if (g_qpick_sel >= g_qpick_scroll + 7) g_qpick_scroll = g_qpick_sel - 6;
            if (g_qpick_scroll < 0) g_qpick_scroll = 0;
        }
        return;
    }

    if (g_modal_open) {
        if (g_modal_count > 0) {
            if (bt == BT_UP) g_modal_sel = (g_modal_sel + g_modal_count - 1) % g_modal_count;
            else if (bt == BT_DOWN) g_modal_sel = (g_modal_sel + 1) % g_modal_count;
            else if (bt == BT_LEFT || bt == BT_RIGHT) {
                int d = (bt == BT_RIGHT) ? 1 : -1;
                ModalAction act = g_modal_actions[g_modal_sel];
                if (act == ACT_NOW_REPEAT) {
                    RepeatMode next = (RepeatMode)(((int)engine_get_repeat() + d + REPEAT_COUNT) % REPEAT_COUNT);
                    engine_set_repeat(next);
                    open_now_quick_modal(1);
                } else if (act == ACT_NOW_SLEEP) {
                    step_sleep_mode(d);
                    open_now_quick_modal(1);
                } else if (act == ACT_NOW_SLEEP_ACT) {
                    step_sleep_action(d);
                    open_now_quick_modal(1);
                } else if (act == ACT_NOW_LRC_OFF) {
                    g_lrc_offset_ms += d * 500;
                    if (g_lrc_offset_ms < -15000) g_lrc_offset_ms = -15000;
                    if (g_lrc_offset_ms > 15000) g_lrc_offset_ms = 15000;
                    open_now_quick_modal(1);
                } else if (act == ACT_NOW_USB_EQ) {
                    BiEqTarget tgt = bi_common_eq_active_target();
                    BiEqPresetSummary list[OPT_POPUP_MAX];
                    int n = bi_common_eq_list_presets(list, OPT_POPUP_MAX, ui_lang_is_zh());
                    if (n > 0) {
                        char cur_id[48] = "";
                        (void)bi_common_eq_get_summary(tgt, NULL, cur_id, sizeof(cur_id), NULL, 0, ui_lang_is_zh());
                        int cur_idx = 0;
                        for (int i = 0; i < n; i++) {
                            if (cur_id[0] && strcmp(list[i].id, cur_id) == 0) { cur_idx = i; break; }
                        }
                        int next = (cur_idx + d + n) % n;
                        (void)bi_common_eq_set_enabled(tgt, 1);
                        if (bi_common_eq_set_preset(tgt, list[next].id) == 0) {
                            char msg[96];
                            snprintf(msg, sizeof(msg), "%s EQ: %s", eq_target_label(tgt), eq_preset_label(&list[next]));
                            show_toast(msg);
                        }
                    }
                    open_now_quick_modal(1);
                } else if (act == ACT_JUMP_PAGE) {
                    int total_pages = g_works.page_size > 0 ? (g_works.total_count + g_works.page_size - 1) / g_works.page_size : 1;
                    if (total_pages < 1) total_pages = 1;
                    g_jump_page += d;
                    if (g_jump_page < 1) g_jump_page = total_pages;
                    if (g_jump_page > total_pages) g_jump_page = 1;
                    snprintf(g_modal_labels[g_modal_sel], sizeof(g_modal_labels[g_modal_sel]),
                             "跳转页码: 第 %d / %d 页  (左右调节)", g_jump_page, total_pages);
                } else if (act == ACT_LOCAL_SORT) {
                    g_local_sort = (g_local_sort + d + 3) % 3;
                    refresh_local_cache();
                    snprintf(g_modal_labels[g_modal_sel], sizeof(g_modal_labels[g_modal_sel]),
                             "排序方式: %s  ›", local_sort_label(g_local_sort));
                }
            }
        }
        return;
    }

    if (g_menu_open) {
        int rcnt = menu_col_count(g_menu_col);
        if (g_menu_sel >= rcnt) g_menu_sel = rcnt - 1;
        if (bt == BT_UP) g_menu_sel = (g_menu_sel + rcnt - 1) % rcnt;
        else if (bt == BT_DOWN) g_menu_sel = (g_menu_sel + 1) % rcnt;
        else if (bt == BT_LEFT || bt == BT_RIGHT) {
            /* D-pad defaults to pure navigation mode; Left/Right switches columns */
            g_menu_col = 1 - g_menu_col;
            int nc = menu_col_count(g_menu_col);
            if (g_menu_sel >= nc) g_menu_sel = nc - 1;
        }
        return;
    }

    if (g_scr == SCR_WORKS && kk_works_dir(bt)) return;
    if (g_scr == SCR_NOW && (bt == BT_UP || bt == BT_DOWN) && kk_now_dir(bt)) return;

    if (g_scr == SCR_WORKS) {
        if (g_tab == UI_TAB_LOCAL) {
            if (g_local_count == 0) return;
            if (bt == BT_UP) {
                g_local_sel = (g_local_sel > 0) ? g_local_sel - 1 : g_local_count - 1;
                ensure_local_visible();
            } else if (bt == BT_DOWN) {
                g_local_sel = (g_local_sel + 1 < g_local_count) ? g_local_sel + 1 : 0;
                ensure_local_visible();
            }
            return;
        }
        if (g_works.count == 0) return;
        if (bt == BT_UP) {
            if (g_works_sel > 0) {
                g_works_sel--;
                ensure_works_visible();
            } else if (g_page > 1 && !g_api_busy_works) {
                g_page--;
                g_works_nav_tail = 1;
                post_current_works();
            }
        } else if (bt == BT_DOWN) {
            if (g_works_sel + 1 < g_works.count) {
                g_works_sel++;
                ensure_works_visible();
            } else if (g_works.page_size > 0 && g_page * g_works.page_size < g_works.total_count && !g_api_busy_works) {
                g_page++;
                g_works_nav_tail = 0;
                post_current_works();
            }
        }
    } else if (g_scr == SCR_TRACKS) {
        if (g_disp_count == 0) return;
        if (bt == BT_UP) {
            g_track_sel = (g_track_sel > 0) ? g_track_sel - 1 : g_disp_count - 1;
            g_track_sel_ms = bp_now_ms();
            ensure_tracks_visible();
        } else if (bt == BT_DOWN) {
            g_track_sel = (g_track_sel + 1 < g_disp_count) ? g_track_sel + 1 : 0;
            g_track_sel_ms = bp_now_ms();
            ensure_tracks_visible();
        }
    } else if (g_scr == SCR_DL_QUEUE) {
        if (g_dl_job_n == 0) return;
        if (bt == BT_UP) {
            g_dl_sel = (g_dl_sel > 0) ? g_dl_sel - 1 : g_dl_job_n - 1;
            ensure_dl_visible();
        } else if (bt == BT_DOWN) {
            g_dl_sel = (g_dl_sel + 1 < g_dl_job_n) ? g_dl_sel + 1 : 0;
            ensure_dl_visible();
        }
    } else if (g_scr == SCR_USB_AUDIO) {
        if (bt == BT_UP) g_usb_sel = (g_usb_sel + USB_OPT_COUNT - 1) % USB_OPT_COUNT;
        else if (bt == BT_DOWN) g_usb_sel = (g_usb_sel + 1) % USB_OPT_COUNT;
        else if (bt == BT_LEFT || bt == BT_RIGHT) {
            if (g_usb_sel <= 4) {
                step_usb_audio_option(g_usb_sel, (bt == BT_RIGHT) ? 1 : -1);
            }
        }
    } else if (g_scr == SCR_EQ_QUICK) {
        if (bt == BT_UP) g_eq_sel = (g_eq_sel + 3) % 4;
        else if (bt == BT_DOWN) g_eq_sel = (g_eq_sel + 1) % 4;
        else if (bt == BT_LEFT || bt == BT_RIGHT) {
            if (g_eq_sel < 3) step_eq_quick_option(g_eq_sel, (bt == BT_RIGHT) ? 1 : -1);
        }
    } else if (g_scr == SCR_BT_QUICK) {
        if (bt == BT_UP) g_bt_sel = (g_bt_sel + 3) % 4;
        else if (bt == BT_DOWN) g_bt_sel = (g_bt_sel + 1) % 4;
        else if (bt == BT_LEFT || bt == BT_RIGHT) {
            if (g_bt_sel == 1 || g_bt_sel == 2) step_bt_quick_option(g_bt_sel, (bt == BT_RIGHT) ? 1 : -1);
        }
    } else if (g_scr == SCR_USB_DAC_DETAIL) {
        int max_scroll = g_dac_detail.num_altsets > 4 ? g_dac_detail.num_altsets - 4 : 0;
        if (bt == BT_UP && g_dac_detail_scroll > 0) g_dac_detail_scroll--;
        else if (bt == BT_DOWN && g_dac_detail_scroll < max_scroll) g_dac_detail_scroll++;
    } else if (g_scr == SCR_HW) {
        scr_hw_handle_dir(bt);
    } else if (g_scr == SCR_NOW) {
        if (bt == BT_LEFT) { g_resume_prompt_active = 0; queue_seek_delta(-10.0); }
        else if (bt == BT_RIGHT) { g_resume_prompt_active = 0; queue_seek_delta(10.0); }
    }
}

static void handle_press(int bt) {
    if (bt == BT_FN) {
        BpInputConfig icfg;
        bp_input_get_config(&icfg);
        int fn_on = bp_input_fn_state();
        bp_input_set_hold(bp_fn_action_holds(icfg.fn_action) ? fn_on : 0);
        if (bp_fn_action_blanks(icfg.fn_action)) {
            if (fn_on && !platform_is_screen_off()) platform_screen_off(ui_renderer());
            else if (!fn_on && platform_is_screen_off()) { platform_screen_wake(); g_ui_dirty = 1; }
        } else if (bp_fn_action_pauses(icfg.fn_action)) {
            /* Shared helper: pauses whichever player is playing (normally us, via our own ctl) */
            if (bi_fn_pause_apply(fn_on) && !fn_on) show_toast(TR("继续播放 (FN)", "Resumed (FN)"));
            else if (fn_on) show_toast(TR("已暂停播放 (FN)", "Paused (FN)"));
        } else if (bp_fn_action_dims(icfg.fn_action)) {
            set_dim_mode_with_eq(fn_on ? 1 : 0);
            if (fn_on) {
                show_toast(icfg.fn_action == BP_FN_BOTH
                               ? TR("暗屏 + 锁键已开启 (FN)", "Dim + Hold ON (FN)")
                               : TR("暗屏模式已开启 (FN)", "Dim Mode ON (FN)"));
            } else {
                show_toast(TR("暗屏模式已关闭 (FN)", "Dim Mode OFF (FN)"));
            }
        } else if (icfg.fn_action == BP_FN_HOLD) {
            show_toast(fn_on ? TR("已锁定按键 (FN ON)", "Hold Locked (FN ON)")
                             : TR("已解锁按键 (FN OFF)", "Hold Unlocked (FN OFF)"));
        }
        return;
    }
    if (bt == BT_SELECT) {
        g_dim_last_a_ms = 0;
        int on = !platform_is_dim_mode();
        set_dim_mode_with_eq(on);
        show_toast(on ? TR("暗屏模式已开启 (SELECT/B 退出)", "Dim Mode ON (SELECT/B Exit)")
                      : TR("暗屏模式已关闭", "Dim Mode OFF"));
        return;
    }
    if (platform_is_screen_off()) return;

    if (platform_is_dim_mode()) {
        if (bt == BT_B || bt == BT_MENU) {
            g_dim_last_a_ms = 0;
            set_dim_mode_with_eq(0);
            show_toast(TR("暗屏模式已关闭", "Dim Mode OFF"));
        } else if (bt == BT_A) {
            Uint32 now = bp_now_ms();
            if (g_dim_last_a_ms != 0 && (now - g_dim_last_a_ms) <= 450u) {
                g_dim_last_a_ms = 0;
                EngineSnap sn_pre;
                engine_snapshot(&sn_pre);
                if (sn_pre.valid && sn_pre.paused) kikoeru_preempt_bg_streams();
                engine_toggle_pause();
                resume_capture_current(1);
                EngineSnap sn;
                engine_snapshot(&sn);
                show_toast(sn.paused ? "已暂停" : "继续播放");
            } else {
                g_dim_last_a_ms = now;
                show_toast("再按一次 A 暂停/继续");
            }
        }
        return;
    }

    if (bt == BT_F1 || bt == BT_F2) {
        BpInputConfig icfg;
        bp_input_get_config(&icfg);
        BpQuickKeyAction act = (bt == BT_F1) ? icfg.f1_action : icfg.f2_action;
        if (act == BP_QK_PLAY_TOGGLE) {
            EngineSnap sn_pre;
            engine_snapshot(&sn_pre);
            if (sn_pre.valid && sn_pre.paused) kikoeru_preempt_bg_streams();
            engine_toggle_pause();
            resume_capture_current(1);
            publish_player_state(bp_now_ms(), 1);
        } else if (act == BP_QK_NEXT_TRACK) {
            kikoeru_preempt_bg_streams();
            engine_next();
            publish_player_state(bp_now_ms(), 1);
        } else if (act == BP_QK_PREV_TRACK) {
            kikoeru_preempt_bg_streams();
            engine_prev();
            publish_player_state(bp_now_ms(), 1);
        } else if (act == BP_QK_DIM_TOGGLE) {
            g_dim_last_a_ms = 0;
            set_dim_mode_with_eq(1);
            show_toast(TR("暗屏模式已开启 (SELECT/B 退出)", "Dim Mode ON (SELECT/B Exit)"));
        } else if (act == BP_QK_SCREEN_OFF) {
            platform_screen_off(ui_renderer());
        }
        return;
    }

    if (opt_popup_is_open()) {
        int tag = opt_popup_tag();
        int picked = -1;
        int rc = opt_popup_input(bt, &picked);
        if (rc == 1) handle_opt_popup_result(tag, picked);
        return;
    }

    if (g_qpick_open) {
        if (bt == BT_B || bt == BT_X || bt == BT_MENU) {
            g_qpick_open = 0;
        } else if (bt == BT_A && g_queue && g_qpick_sel >= 0 && g_qpick_sel < g_queue_n) {
            g_qpick_open = 0;
            g_seek_pending = 0;
            g_lrc_offset_ms = 0;
            kikoeru_preempt_bg_streams();
            engine_jump_track(g_qpick_sel, 0.0);
            if (g_sleep_mode == SLEEP_END_TRACK) g_sleep_start_tidx = g_qpick_sel;
        }
        return;
    }

    if (g_modal_open) {
        if (bt == BT_B || bt == BT_MENU) {
            g_modal_open = 0;
        } else if (bt == BT_A && g_modal_sel >= 0 && g_modal_sel < g_modal_count) {
            execute_modal_action(g_modal_actions[g_modal_sel]);
        }
        return;
    }

    if (bt == BT_MENU) {
        if (g_scr == SCR_HW && scr_hw_has_modal()) {
            scr_hw_handle_press(bt);
            return;
        }
        g_menu_open = !g_menu_open;
        g_menu_col = 0;
        g_menu_sel = 0;
        return;
    }

    if (!g_menu_open && bt == BT_START) {
        if (g_scr != SCR_NOW) {
            EngineSnap sn_st;
            engine_snapshot(&sn_st);
            if (sn_st.valid) g_scr = SCR_NOW;
            else show_toast(TR("暂无正在播放的音轨", "Nothing playing"));
        }
        return;
    }

    if (g_menu_open) {
        if (bt == BT_B) {
            g_menu_open = 0;
        } else if (bt == BT_L1 || bt == BT_R1) {
            /* L1/R1 quick-steps the currently focused option in-place */
            int d = (bt == BT_R1) ? 1 : -1;
            if (g_menu_col == 0) {
                if (g_menu_sel == 1) {
                    step_sleep_mode(d);
                } else if (g_menu_sel == 2) {
                    step_sleep_action(d);
                } else if (g_menu_sel == 5) {
                    if (g_scr == SCR_NOW) {
                        g_menu_open = 0;
                        set_dim_mode_with_eq(0);
                        g_scr = SCR_WORKS;
                    } else if (g_offline_mode) {
                        set_offline_mode(0, TR("正在退出离线模式并重新登录...", "Reconnecting..."));
                    } else {
                        set_offline_mode(1, NULL);
                    }
                } else if (g_menu_sel == 6) {
                    g_menu_open = 0;
                    g_want_quit = 1;
                }
            }
        } else if (bt == BT_A) {
            if (g_menu_col == 0) {
                if (g_menu_sel == 0) {
                    g_menu_open = 0;
                    EngineSnap sn_bg;
                    engine_snapshot(&sn_bg);
                    if (sn_bg.valid && !sn_bg.ended) {
                        enter_bg();
                    } else {
                        resume_capture_current(1);
                        g_want_quit = 1;
                    }
                } else if (g_menu_sel == 1) {
                    const char *opts[SLEEP_COUNT];
                    for (int i = 0; i < SLEEP_COUNT; i++) opts[i] = sleep_mode_label((SleepMode)i);
                    opt_popup_open(POP_MENU_SLEEP, TR("睡眠定时", "Sleep Timer"), opts, SLEEP_COUNT, (int)g_sleep_mode);
                } else if (g_menu_sel == 2) {
                    const char *opts[SLEEP_ACT_COUNT];
                    for (int i = 0; i < SLEEP_ACT_COUNT; i++) opts[i] = sleep_action_label((SleepAction)i);
                    opt_popup_open(POP_MENU_SLEEP_ACT, TR("定时结束动作", "Sleep Action"), opts, SLEEP_ACT_COUNT, (int)g_sleep_action);
                } else if (g_menu_sel == 3) {
                    g_menu_open = 0;
                    if (g_scr != SCR_DL_QUEUE) g_dl_prev_scr = g_scr;
                    g_scr = SCR_DL_QUEUE;
                    refresh_local_cache();
                } else if (g_menu_sel == 4) {
                    g_menu_open = 0;
                    if (g_scr == SCR_TRACKS && !g_tracks_local_mode && g_browse_work.id > 0) {
                        api_post_tracks(g_browse_work.id);
                    } else if (g_scr == SCR_TRACKS && g_tracks_local_mode && g_browse_work.id > 0) {
                        dl_rescan();
                        reload_local_tracks_after_delete(g_browse_work.id);
                        show_toast(TR("已刷新本地目录", "Local directory refreshed"));
                    } else if (g_scr == SCR_WORKS && g_tab == UI_TAB_LOCAL) {
                        dl_rescan();
                        refresh_local_cache();
                        show_toast(TR("已重新扫描本地作品", "Local works rescanned"));
                    } else if (g_scr == SCR_DL_QUEUE) {
                        refresh_local_cache();
                        show_toast(TR("已刷新下载队列", "Download queue refreshed"));
                    } else {
                        if (g_tab == UI_TAB_RANDOM && g_filter_kind == WORK_FILTER_NONE) {
                            g_page = 1;
                            next_random_seed();
                            show_toast(TR("正在换一批随机作品...", "Loading random works..."));
                        }
                        post_current_works();
                    }
                } else if (g_menu_sel == 5) {
                    set_offline_mode(!g_offline_mode, NULL);
                } else if (g_menu_sel == 6) {
                    g_menu_open = 0;
                    g_want_quit = 1;
                }
            } else {
                if (g_menu_sel == 0) {
                    g_menu_open = 0;
                    open_eq_quick_screen();
                } else if (g_menu_sel == 1) {
                    g_menu_open = 0;
                    open_bt_quick_screen();
                } else if (g_menu_sel == 2) {
                    g_menu_open = 0;
                    open_usb_audio_screen();
                } else if (g_menu_sel == 3) {
                    g_menu_open = 0;
                    open_hw_screen_tab(HW_TAB_POWER);
                } else if (g_menu_sel == 4) {
                    const char *opts[OPT_POPUP_MAX];
                    int cnt = ui_skin_opt_count();
                    if (cnt > OPT_POPUP_MAX) cnt = OPT_POPUP_MAX;
                    for (int i = 0; i < cnt; i++) opts[i] = ui_skin_opt_name(i);
                    opt_popup_open(POP_THEME, TR("布局主题", "Layout"), opts, cnt, ui_skin_opt_get());
                } else if (g_menu_sel == 5) {
                    const char *opts[2] = { "简体中文", "English" };
                    opt_popup_open(POP_LANG, TR("界面语言 / Language", "Language"), opts, 2, ui_lang_is_zh() ? 0 : 1);
                } else if (g_menu_sel == 6) {
                    g_menu_open = 0;
                    if (g_scr == SCR_NOW) {
                        set_dim_mode_with_eq(0);
                        g_scr = SCR_WORKS;
                    } else if (g_offline_mode) {
                        set_offline_mode(0, TR("正在退出离线模式并重新登录...", "Reconnecting..."));
                    } else {
                        KikoeruTab target = (g_tab < UI_TAB_LOCAL) ? (KikoeruTab)g_tab : TAB_LATEST;
                        show_toast(TR("重新连接服务器...", "Reconnecting..."));
                        api_post_login_works(target, g_page);
                    }
                }
            }
        }
        return;
    }

    if (g_scr == SCR_WORKS) {
        if (bt == BT_B) {
            if (g_tab < UI_TAB_LOCAL && g_filter_kind != WORK_FILTER_NONE) {
                g_filter_kind = WORK_FILTER_NONE;
                g_filter_id[0] = '\0';
                g_filter_label[0] = '\0';
                g_page = 1;
                g_works_nav_tail = 0;
                post_current_works();
            } else {
                EngineSnap sn_bg;
                engine_snapshot(&sn_bg);
                if (sn_bg.valid && !sn_bg.ended) {
                    enter_bg();
                } else {
                    resume_capture_current(1);
                    g_want_quit = 1;
                }
            }
        } else if (bt == BT_L1 || bt == BT_R1) {
            int d = (bt == BT_R1) ? 1 : -1;
            g_filter_kind = WORK_FILTER_NONE;
            g_filter_id[0] = '\0';
            g_filter_label[0] = '\0';
            g_tab = (UiTab)(((int)g_tab + d + UI_TAB_COUNT) % UI_TAB_COUNT);
            if (g_tab == UI_TAB_LOCAL) {
                pthread_mutex_lock(&g_amu);
                g_works_req_gen++;
                g_pend_works = 0;
                g_works_ready = 0;
                g_api_busy_works = 0;
                kikoeru_work_page_free(&g_res_works);
                pthread_mutex_unlock(&g_amu);
                clear_works_for_loading();
                refresh_local_cache();
                for (int i = 0; i < g_local_count && i < 6; i++) {
                    cover_enqueue(g_local_works[i].work.id, 0);
                }
            } else {
                g_page = 1;
                g_works_nav_tail = 0;
                if (g_tab == UI_TAB_RANDOM) next_random_seed();
                post_current_works();
            }
        } else if (bt == BT_L2 || bt == BT_R2) {
            if (g_tab == UI_TAB_LOCAL) {
                g_dl_prev_scr = SCR_WORKS;
                g_scr = SCR_DL_QUEUE;
                refresh_local_cache();
            } else if (g_tab == UI_TAB_RANDOM && g_filter_kind == WORK_FILTER_NONE) {
                if (!g_api_busy_works) {
                    g_page = 1;
                    g_works_nav_tail = 0;
                    next_random_seed();
                    post_current_works();
                    show_toast("正在换一批随机作品...");
                }
            } else if (bt == BT_L2) {
                if (g_page > 1 && !g_api_busy_works) {
                    g_page--;
                    g_works_nav_tail = 0;
                    post_current_works();
                }
            } else {
                int total_pages = g_works.page_size > 0 ? (g_works.total_count + g_works.page_size - 1) / g_works.page_size : 1;
                if (g_page < total_pages && !g_api_busy_works) {
                    g_page++;
                    g_works_nav_tail = 0;
                    post_current_works();
                }
            }
        } else if (bt == BT_X) {
            if (g_tab == UI_TAB_LOCAL) {
                if (g_local_sel >= 0 && g_local_sel < g_local_count) {
                    open_local_work_modal(&g_local_works[g_local_sel]);
                } else {
                    dl_rescan();
                    refresh_local_cache();
                    show_toast("已重新扫描本地目录");
                }
            } else {
                if (g_works_sel >= 0 && g_works_sel < g_works.count) {
                    g_jump_page = g_page;
                    open_online_work_modal(&g_works.items[g_works_sel]);
                } else {
                    post_current_works();
                    show_toast("正在刷新...");
                }
            }
        } else if (bt == BT_Y) {
            g_dl_prev_scr = g_scr;
            g_scr = SCR_DL_QUEUE;
            refresh_local_cache();
        } else if (bt == BT_A) {
            if (g_tab == UI_TAB_LOCAL) {
                if (g_local_sel >= 0 && g_local_sel < g_local_count) {
                    open_local_work_by_id(&g_local_works[g_local_sel].work);
                }
            } else if (g_works_sel >= 0 && g_works_sel < g_works.count) {
                g_browse_work = g_works.items[g_works_sel];
                g_tracks_local_mode = 0;
                kikoeru_track_tree_free(&g_tree);
                g_stack_depth = 0;
                g_cur_parent = -1;
                g_disp_count = 0;
                g_tracks_err[0] = '\0';
                g_scr = SCR_TRACKS;
                api_post_tracks(g_browse_work.id);
            }
        }
    } else if (g_scr == SCR_TRACKS) {
        if (bt == BT_B) {
            if (g_stack_depth > 0) {
                DirStackFrame fr = g_parent_stack[--g_stack_depth];
                g_cur_parent = fr.parent_idx;
                rebuild_track_display();
                if (fr.sel >= 0 && fr.sel < g_disp_count) g_track_sel = fr.sel;
                if (fr.scroll >= 0 && fr.scroll < g_disp_count) g_track_scroll = fr.scroll;
                ensure_tracks_visible();
            } else {
                pthread_mutex_lock(&g_amu);
                g_tracks_req_gen++;
                g_pend_tracks = 0;
                g_tracks_ready = 0;
                g_api_busy_tracks = 0;
                kikoeru_track_tree_free(&g_res_tracks);
                pthread_mutex_unlock(&g_amu);
                g_scr = SCR_WORKS;
            }
        } else if (bt == BT_X) {
            if (g_tracks_local_mode) {
                if (g_disp_count > 0) open_local_track_modal();
            } else {
                if (!g_api_busy_tracks && g_disp_count > 0) open_online_track_modal();
            }
        } else if (bt == BT_Y) {
            g_dl_prev_scr = g_scr;
            g_scr = SCR_DL_QUEUE;
            refresh_local_cache();
        } else if (bt == BT_A) {
            if (g_track_sel >= 0 && g_track_sel < g_disp_count) {
                int ni = g_disp_nodes[g_track_sel];
                if (g_tree.nodes[ni].type == NODE_FOLDER) {
                    if (g_stack_depth < 16) {
                        g_parent_stack[g_stack_depth].parent_idx = g_cur_parent;
                        g_parent_stack[g_stack_depth].sel = g_track_sel;
                        g_parent_stack[g_stack_depth].scroll = g_track_scroll;
                        g_stack_depth++;
                        g_cur_parent = ni;
                        rebuild_track_display();
                    }
                } else if (g_tree.nodes[ni].type == NODE_AUDIO) {
                    start_playing_from_current_folder(ni);
                }
            }
        }
    } else if (g_scr == SCR_DL_QUEUE) {
        if (bt == BT_B) {
            g_scr = g_dl_prev_scr;
        } else if (bt == BT_L2) {
            dl_clear_finished_jobs();
            refresh_local_cache();
            show_toast("已清理已完成任务");
        } else if (bt == BT_Y) {
            dl_clear_finished_jobs();
            refresh_local_cache();
            show_toast("已清理已完成任务");
        } else if (bt == BT_A && g_dl_sel >= 0 && g_dl_sel < g_dl_job_n) {
            const DlJobSnap *j = &g_dl_jobs[g_dl_sel];
            if (j->state == DL_ST_DONE) {
                WorkItem wi = {0};
                wi.id = j->work_id;
                snprintf(wi.title, sizeof(wi.title), "%s", j->work_title);
                for (int k = 0; k < g_local_count; k++) {
                    if (g_local_works[k].work.id == j->work_id) {
                        wi = g_local_works[k].work;
                        break;
                    }
                }
                open_local_work_by_id(&wi);
            } else if (j->state == DL_ST_FAILED || j->state == DL_ST_CANCELLED) {
                if (dl_retry_job(j->job_id) == 0) {
                    show_toast("已重新加入下载队列");
                    refresh_local_cache();
                }
            } else {
                WorkItem wi = {0};
                wi.id = j->work_id;
                char sub[256];
                snprintf(sub, sizeof(sub), "确定取消「%.160s」的下载任务？", j->work_title);
                open_confirm_modal("确认取消下载", sub, &wi, -1, j->job_id,
                                   "确认取消", ACT_CONFIRM_CANCEL_JOB);
            }
        } else if (bt == BT_X && g_dl_sel >= 0 && g_dl_sel < g_dl_job_n) {
            const DlJobSnap *j = &g_dl_jobs[g_dl_sel];
            if (j->state == DL_ST_QUEUED || j->state == DL_ST_RUNNING) {
                WorkItem wi = {0};
                wi.id = j->work_id;
                char sub[256];
                snprintf(sub, sizeof(sub), "确定取消「%.160s」的下载任务？", j->work_title);
                open_confirm_modal("确认取消下载", sub, &wi, -1, j->job_id,
                                   "确认取消", ACT_CONFIRM_CANCEL_JOB);
            } else if (j->state == DL_ST_FAILED || j->state == DL_ST_CANCELLED) {
                if (dl_retry_job(j->job_id) == 0) {
                    show_toast("已重新加入下载队列");
                    refresh_local_cache();
                }
            } else {
                dl_clear_finished_jobs();
                refresh_local_cache();
                show_toast("已清理已完成任务");
            }
        }
    } else if (g_scr == SCR_USB_AUDIO) {
        if (bt == BT_B) {
            g_scr = (g_usb_prev_scr == SCR_USB_AUDIO || g_usb_prev_scr == SCR_USB_DAC_DETAIL) ? SCR_WORKS : g_usb_prev_scr;
        } else if (bt == BT_A) {
            if (g_usb_sel == 0) {
                AudioLinkState ust;
                audio_ipc_get_state(&ust);
                int cur = 0;
                if (ust.manual_override) {
                    if (ust.manual_route == BI_ROUTE_USB) cur = 1;
                    else if (ust.manual_route == BI_ROUTE_BT) cur = 2;
                    else cur = 3;
                }
                const char *opts[4] = {
                    TR("自动仲裁 (USB > 蓝牙 > 内置)", "Auto (USB > BT > Built-in)"),
                    TR("强制 USB DAC", "Force USB DAC"),
                    TR("强制 蓝牙音频", "Force Bluetooth"),
                    TR("强制 内置声卡", "Force Built-in")
                };
                opt_popup_open(POP_AUDIO_ROUTE, TR("音频输出路由", "Audio Output Route"), opts, 4, cur);
            } else if (g_usb_sel == 3) {
                const char *opts[HOTPLUG_COUNT];
                for (int i = 0; i < HOTPLUG_COUNT; i++) opts[i] = hotplug_mode_label(i);
                opt_popup_open(POP_USB_HOTPLUG, TR("热插拔自动响应", "Hotplug Policy"), opts, HOTPLUG_COUNT, g_usb_cfg.hotplug_mode);
            } else if (g_usb_sel == 4) {
                const char *opts[DIM_EQ_COUNT];
                for (int i = 0; i < DIM_EQ_COUNT; i++) opts[i] = dim_eq_label(i);
                opt_popup_open(POP_USB_DIM_EQ, TR("暗夜模式自动切 EQ", "Dim Mode Auto EQ"), opts, DIM_EQ_COUNT, g_usb_cfg.dim_eq_preset);
            } else {
                step_usb_audio_option(g_usb_sel, 1);
            }
        }
    } else if (g_scr == SCR_EQ_QUICK) {
        if (bt == BT_B) {
            g_scr = (g_eq_prev_scr == SCR_EQ_QUICK || g_eq_prev_scr == SCR_BT_QUICK) ? SCR_WORKS : g_eq_prev_scr;
        } else if (bt == BT_L1 || bt == BT_R1) {
            step_eq_quick_option(0, (bt == BT_R1) ? 1 : -1);
        } else if (bt == BT_A) {
            if (g_eq_sel == 2) {
                BiEqPresetSummary list[OPT_POPUP_MAX];
                int n = bi_common_eq_list_presets(list, OPT_POPUP_MAX, ui_lang_is_zh());
                if (n > 0) {
                    char cur_id[48] = "";
                    (void)bi_common_eq_get_summary(g_eq_tgt, NULL, cur_id, sizeof(cur_id), NULL, 0, ui_lang_is_zh());
                    const char *opts[OPT_POPUP_MAX];
                    int cur = 0;
                    for (int i = 0; i < n; i++) {
                        opts[i] = eq_preset_label(&list[i]);
                        if (cur_id[0] && strcmp(list[i].id, cur_id) == 0) cur = i;
                    }
                    opt_popup_open(POP_EQ_PRESET, TR("选择 EQ 预设", "Select EQ Preset"), opts, n, cur);
                }
            } else {
                step_eq_quick_option(g_eq_sel, 1);
            }
        }
    } else if (g_scr == SCR_BT_QUICK) {
        if (bt == BT_B) {
            g_scr = (g_bt_prev_scr == SCR_EQ_QUICK || g_bt_prev_scr == SCR_BT_QUICK) ? SCR_WORKS : g_bt_prev_scr;
        } else if (bt == BT_A) {
            AudioLinkState ust;
            audio_ipc_get_state(&ust);
            if (g_bt_sel == 1) {
                if (ust.bt_paired_count > 0) {
                    const char *opts[BI_BT_MAX_PAIRED];
                    int cur = 0;
                    for (int i = 0; i < ust.bt_paired_count; i++) {
                        opts[i] = ust.bt_paired[i].name[0] ? ust.bt_paired[i].name : ust.bt_paired[i].mac;
                        if (ust.bt_mac[0] && strcasecmp(ust.bt_paired[i].mac, ust.bt_mac) == 0) cur = i;
                    }
                    opt_popup_open(POP_BT_DEVICE, TR("切换已配对蓝牙设备", "Switch Paired Device"), opts, ust.bt_paired_count, cur);
                } else {
                    show_toast(TR("暂无已配对蓝牙设备", "No paired Bluetooth devices"));
                }
            } else if (g_bt_sel == 2) {
                BiBtCodecPreset presets[12];
                int n = bi_common_bt_codec_presets(presets, 12);
                if (n > 0) {
                    const char *opts[12];
                    int cur = 0;
                    for (int i = 0; i < n; i++) {
                        opts[i] = bt_codec_label(&presets[i]);
                        if (ust.bt_codec[0] && strcasestr(ust.bt_codec, presets[i].token) != NULL) cur = i;
                    }
                    opt_popup_open(POP_BT_CODEC, TR("蓝牙编码预设", "Bluetooth Codec Preset"), opts, n, cur);
                }
            } else {
                step_bt_quick_option(g_bt_sel, 1);
            }
        }
    } else if (g_scr == SCR_USB_DAC_DETAIL) {
        if (bt == BT_B) {
            g_scr = (g_dac_detail_prev_scr == SCR_USB_DAC_DETAIL) ? SCR_USB_AUDIO : g_dac_detail_prev_scr;
        } else if (bt == BT_A) {
            audio_ipc_poll(1);
            AudioLinkState ust;
            audio_ipc_get_state(&ust);
            int card = (ust.usb_connected && ust.usb_card >= 0) ? ust.usb_card : 0;
            if (audio_ipc_query_dac_detail(card, &g_dac_detail) == 0) {
                show_toast(TR("已刷新声卡硬件参数", "Hardware params refreshed"));
            } else {
                show_toast(TR("无法读取声卡硬件参数", "Failed to read hardware params"));
                g_scr = SCR_USB_AUDIO;
            }
        }
    } else if (g_scr == SCR_HW) {
        scr_hw_handle_press(bt);
    } else if (g_scr == SCR_NOW) {
        if (bt == BT_A) {
            if (g_resume_prompt_active && bp_now_ms() < g_resume_prompt_until) {
                double target = g_resume_prompt_sec;
                g_resume_prompt_active = 0;
                engine_seek_to(target);
                EngineSnap sn2;
                engine_snapshot(&sn2);
                sync_history_current(&sn2);
                char tbuf[24], msg[64];
                fmt_time(target, tbuf, sizeof(tbuf));
                snprintf(msg, sizeof(msg), "已跳转至 %s 续播", tbuf);
                show_toast(msg);
            } else {
                g_resume_prompt_active = 0;
                EngineSnap sn_pre;
                engine_snapshot(&sn_pre);
                if (sn_pre.valid && sn_pre.paused) kikoeru_preempt_bg_streams();
                engine_toggle_pause();
                resume_capture_current(1);
            }
        } else if (bt == BT_X) {
            g_resume_prompt_active = 0;
            open_now_quick_modal(0);
        } else if (bt == BT_Y) {
            g_resume_prompt_active = 0;
            RepeatMode next = (RepeatMode)(((int)engine_get_repeat() + 1) % REPEAT_COUNT);
            engine_set_repeat(next);
            show_toast(next == REPEAT_ONE ? TR("单曲循环", "Repeat One")
                     : (next == REPEAT_ALL ? TR("列表循环", "Repeat All") : TR("顺序播放", "Repeat Off")));
        } else if (bt == BT_B) {
            g_resume_prompt_active = 0;
            if (platform_is_dim_mode()) {
                set_dim_mode_with_eq(0);
            } else {
                resume_capture_current(1);
                g_scr = (g_tree.count > 0) ? SCR_TRACKS : SCR_WORKS;
            }
        } else if (bt == BT_L1) {
            g_resume_prompt_active = 0;
            g_seek_pending = 0;
            g_lrc_offset_ms = 0;
            kikoeru_preempt_bg_streams();
            engine_prev();
        } else if (bt == BT_R1) {
            g_resume_prompt_active = 0;
            g_seek_pending = 0;
            g_lrc_offset_ms = 0;
            kikoeru_preempt_bg_streams();
            engine_next();
        } else if (bt == BT_L2) {
            g_resume_prompt_active = 0;
            queue_seek_delta(-60.0);
        } else if (bt == BT_R2) {
            g_resume_prompt_active = 0;
            queue_seek_delta(60.0);
        }
    }
}

/* ---------------- Rendering Helpers ---------------- */
static void draw_card_frame(int x, int y, int w, int h, int r, int sel,
                            SDL_Color bg, SDL_Color border_col) {
    if (sel) {
        SDL_Color glow = { border_col.r, border_col.g, border_col.b, 34 };
        ui_fill_round(x - 2, y - 2, w + 4, h + 4, r + 2, glow);
    }
    ui_fill_round(x, y, w, h, r, bg);
    if (sel) {
        ui_round_outline(x, y, w, h, r, 2, border_col);
        int pill_h = h - 24;
        if (pill_h >= 16) {
            ui_fill_round(x + 3, y + 12, 4, pill_h, 2, border_col);
        }
    }
}

static int draw_badge(int x, int y, const char *txt, SDL_Color bg, SDL_Color fg) {
    int fh = ui_font_height(F_XS);
    int h = fh + 4;
    if (h < 26) h = 26;
    int w = ui_text_width(F_XS, txt) + 18;
    if (w < 54) w = 54;
    ui_fill_round(x, y, w, h, 6, bg);
    ui_draw_text(F_XS, txt, x + w / 2, y + (h - fh) / 2, w - 6, ALIGN_CENTER, fg);
    return w;
}

/* 18x16 WiFi signal icon (bars bottom-aligned at y + 16) */
static void draw_wifi_icon(int x, int y, int up) {
    SDL_Color col = up ? COL_ACCENT : COL_DIM;
    SDL_Color off = { g_st.text_muted.r, g_st.text_muted.g, g_st.text_muted.b, 110 };
    ui_fill_round(x,      y + 10, 4, 6,  1, col);
    ui_fill_round(x + 7,  y + 5,  4, 11, 1, up ? col : off);
    ui_fill_round(x + 14, y,      4, 16, 1, up ? col : off);
}

/* 29x16 battery icon (body 26x16 + cap 3x6) */
static void draw_battery_icon(int x, int y, int pct, int charging) {
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    SDL_Color border = charging ? COL_ACCENT : (pct <= 15 ? COL_ERR : COL_GRAY);
    SDL_Color fill   = charging ? COL_ACCENT : (pct <= 15 ? COL_ERR : (pct <= 30 ? g_st.warn : COL_ACCENT));
    ui_round_outline(x, y, 26, 16, 3, 1, border);
    ui_fill(x + 26, y + 5, 3, 6, border);
    int fw = (20 * pct + 50) / 100;
    if (fw < 2 && pct > 0) fw = 2;
    if (fw > 20) fw = 20;
    if (fw > 0) ui_fill_round(x + 3, y + 3, fw, 10, 1, fill);
}

static void draw_status_right_bounded(const PlatformStatus *st, const char *extra, int min_left_x) {
    const int bar_cy = 32;
    const int fh     = ui_font_height(F_XS);
    const int text_y = bar_cy - fh / 2;
    const int pill_h = (fh + 4 > 26) ? (fh + 4) : 26;
    const int pill_y = bar_cy - pill_h / 2;
    const int icon_y = bar_cy - 8; /* 16px icon height */
    const int gap    = 14;
    if (min_left_x < 280) min_left_x = 280;

    int rx = WIN_W - 24;

    /* 1. Clock */
    if (st->clock_str[0]) {
        int cw = ui_text_width(F_XS, st->clock_str);
        if (cw > 100) cw = 100;
        (void)ui_draw_text(F_XS, st->clock_str, rx, text_y, 100, ALIGN_RIGHT, COL_WHITE);
        rx -= cw + gap;
    }

    /* 2. Battery percentage + icon (tightly paired with 6px inner gap) */
    char bat_s[16];
    snprintf(bat_s, sizeof(bat_s), "%d%%%s", st->bat_pct >= 0 ? st->bat_pct : 0, st->charging ? "+" : "");
    int bw = ui_text_width(F_XS, bat_s);
    if (bw > 64) bw = 64;
    (void)ui_draw_text(F_XS, bat_s, rx, text_y, 64, ALIGN_RIGHT,
                       st->charging ? COL_ACCENT : (st->bat_pct >= 0 && st->bat_pct <= 15 ? COL_ERR : COL_GRAY));
    rx -= bw + 6 + 29;
    draw_battery_icon(rx, icon_y, st->bat_pct, st->charging);
    rx -= gap;

    /* 3. WiFi signal icon (18x16) */
    rx -= 18;
    draw_wifi_icon(rx, icon_y, st->wifi_on);
    rx -= gap;

    /* 4. Active audio output pill (USB DAC / BT Codec / 3.5mm) */
    {
        AudioLinkState ust_bar;
        audio_ipc_get_state(&ust_bar);
        if (ust_bar.active_route == BI_ROUTE_USB && ust_bar.usb_connected) {
            const char *dac_lbl = "DAC";
            int dw = ui_text_width(F_XS, dac_lbl) + 16;
            if (dw < 48) dw = 48;
            if (rx - dw > min_left_x) {
                rx -= dw;
                ui_fill_round(rx, pill_y, dw, pill_h, 6, COL_BADGE);
                ui_round_outline(rx, pill_y, dw, pill_h, 6, 1, COL_ACCENT);
                ui_draw_text(F_XS, dac_lbl, rx + dw / 2, pill_y + (pill_h - fh) / 2, dw - 4, ALIGN_CENTER, COL_ACCENT);
                rx -= gap;
            }
        } else if (ust_bar.active_route == BI_ROUTE_BT && ust_bar.bt_connected) {
            const char *bt_lbl = ust_bar.bt_codec[0] ? ust_bar.bt_codec : "BT";
            int dw = ui_text_width(F_XS, bt_lbl) + 16;
            if (dw < 48) dw = 48;
            if (rx - dw > min_left_x) {
                rx -= dw;
                ui_fill_round(rx, pill_y, dw, pill_h, 6, COL_PURP_BG);
                ui_round_outline(rx, pill_y, dw, pill_h, 6, 1, COL_PURP);
                ui_draw_text(F_XS, bt_lbl, rx + dw / 2, pill_y + (pill_h - fh) / 2, dw - 4, ALIGN_CENTER, COL_PURP);
                rx -= gap;
            }
        } else if (ust_bar.usb_hp_plugged) {
            const char *hp_lbl = "3.5mm";
            int dw = ui_text_width(F_XS, hp_lbl) + 16;
            if (dw < 56) dw = 56;
            if (rx - dw > min_left_x) {
                rx -= dw;
                ui_fill_round(rx, pill_y, dw, pill_h, 6, COL_BLUE_BG);
                ui_round_outline(rx, pill_y, dw, pill_h, 6, 1, COL_BLUE);
                ui_draw_text(F_XS, hp_lbl, rx + dw / 2, pill_y + (pill_h - fh) / 2, dw - 4, ALIGN_CENTER, COL_BLUE);
                rx -= gap;
            }
        }
    }

    /* 5. Sleep timer pill if active */
    if (g_sleep_mode != SLEEP_OFF) {
        char slp[32], slp_tag[44];
        format_sleep_status(slp, sizeof(slp), bp_now_ms());
        snprintf(slp_tag, sizeof(slp_tag), "定时 %s", slp);
        int sw = ui_text_width(F_XS, slp_tag) + 16;
        if (rx - sw > min_left_x) {
            rx -= sw;
            ui_fill_round(rx, pill_y, sw, pill_h, 6, COL_BLUE_BG);
            ui_draw_text(F_XS, slp_tag, rx + sw / 2, pill_y + (pill_h - fh) / 2, sw - 4, ALIGN_CENTER, COL_BLUE);
            rx -= gap;
        }
    }

    /* 6. Extra page/index + active download progress */
    char dl_part[48] = "";
    if (g_dl_stats.has_active) {
        const DlJobSnap *aj = &g_dl_stats.active_snap;
        int idx = aj->done_tracks + 1;
        if (aj->total_tracks > 0 && idx > aj->total_tracks) idx = aj->total_tracks;
        if (aj->cur_total_bytes > 0) {
            int pct = (int)(aj->cur_bytes * 100ULL / aj->cur_total_bytes);
            if (pct > 100) pct = 100;
            snprintf(dl_part, sizeof(dl_part), "↓%d/%d %d%%", idx, aj->total_tracks, pct);
        } else {
            snprintf(dl_part, sizeof(dl_part), "↓%d/%d", idx, aj->total_tracks);
        }
    }

    char left_info[112] = "";
    if (dl_part[0] && extra && extra[0]) {
        snprintf(left_info, sizeof(left_info), "%s  ·  %s", dl_part, extra);
    } else if (dl_part[0]) {
        snprintf(left_info, sizeof(left_info), "%s", dl_part);
    } else if (extra && extra[0]) {
        snprintf(left_info, sizeof(left_info), "%s", extra);
    }
    int avail_w = rx - min_left_x;
    if (left_info[0] && avail_w >= 48) {
        ui_draw_text(F_XS, left_info, rx, text_y, avail_w, ALIGN_RIGHT,
                     dl_part[0] ? COL_ACCENT : COL_GRAY);
    }
}

static void draw_status_right(const PlatformStatus *st, const char *extra) {
    draw_status_right_bounded(st, extra, 360);
}

static void draw_footer(const char *hint) {
    ui_fill(0, WIN_H - 46, WIN_W, 46, COL_BAR);
    ui_fill(0, WIN_H - 46, WIN_W, 1, g_st.card_border);
    if (!hint || !hint[0]) return;

    int x = 22;
    const int fh_xs = ui_font_height(F_XS);
    const int y_pill = WIN_H - 36;
    const int y_txt = y_pill + (25 - fh_xs) / 2;
    const char *p = hint;
    while (*p && x < WIN_W - 40) {
        while (*p == ' ') p++;
        if (!*p) break;
        const char *sep = strstr(p, "  ");
        size_t seg_len = sep ? (size_t)(sep - p) : strlen(p);
        char seg[96];
        if (seg_len >= sizeof(seg)) seg_len = sizeof(seg) - 1;
        memcpy(seg, p, seg_len);
        seg[seg_len] = '\0';

        char *sp = strchr(seg, ' ');
        if (sp) {
            *sp = '\0';
            const char *key = seg;
            const char *desc = sp + 1;
            while (*desc == ' ') desc++;

            int kw = ui_text_width(F_XS, key) + 14;
            if (kw < 26) kw = 26;
            int dw = ui_text_width(F_XS, desc);
            if (x + kw + 6 + dw > WIN_W - 18) break;

            ui_fill_round(x, y_pill, kw, 25, 6, g_st.pill_bg);
            ui_round_outline(x, y_pill, kw, 25, 6, 1, g_st.card_border);
            ui_draw_text(F_XS, key, x + kw / 2, y_txt, kw - 4, ALIGN_CENTER, COL_WHITE);
            x += kw + 6;
            ui_draw_text(F_XS, desc, x, y_txt, WIN_W - x - 18, ALIGN_LEFT, COL_GRAY);
            x += dw + 16;
        } else {
            int maxw = WIN_W - x - 18;
            int sw = ui_text_width(F_XS, seg);
            if (sw > maxw) sw = maxw;
            (void)ui_draw_text(F_XS, seg, x, y_txt, maxw, ALIGN_LEFT, COL_GRAY);
            x += sw + 16;
        }

        if (!sep) break;
        p = sep + 2;
    }
}

static void draw_mini_player(const EngineSnap *sn) {
    if (!sn || !sn->valid || !g_queue || sn->track_idx < 0 || sn->track_idx >= g_queue_n) return;
    SDL_Color acc = COL_ACCENT;
    if (g_now_work.id > 0) cover_peek_accent(g_now_work.id, &acc);

    const int mx = 24, my = 682, mw = WIN_W - 48, mh = 34;
    ui_fill_round(mx, my, mw, mh, 8, COL_CARD);
    ui_round_outline(mx, my, mw, mh, 8, 1, (SDL_Color){ acc.r, acc.g, acc.b, 90 });

    const char *icon = sn->paused ? "⏸" : (sn->buffering ? "…" : "♪");
    ui_draw_text(F_XS, icon, mx + 14, my + 5, 24, ALIGN_LEFT, sn->paused ? COL_GRAY : acc);

    char t_cur[24], t_dur[24], rtxt[80];
    fmt_time(sn->elapsed, t_cur, sizeof(t_cur));
    fmt_time(sn->dur, t_dur, sizeof(t_dur));
    snprintf(rtxt, sizeof(rtxt), "%s / %s  ·  Y 展开", t_cur, sn->dur > 0 ? t_dur : "--:--");
    int rw = ui_text_width(F_XS, rtxt);
    ui_draw_text(F_XS, rtxt, mx + mw - 14, my + 5, 260, ALIGN_RIGHT, COL_GRAY);

    const char *title = g_queue[sn->track_idx].title;
    int tw = mw - rw - 64;
    if (tw > 80) {
        ui_draw_text(F_XS, title, mx + 38, my + 5, tw, ALIGN_LEFT, COL_WHITE);
    }

    /* Thin progress accent line along bottom edge */
    double frac = (sn->dur > 0.0) ? (sn->elapsed / sn->dur) : 0.0;
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    int px = mx + 8, pw = mw - 16;
    ui_fill(px, my + mh - 3, pw, 2, g_st.card_border);
    int fw = (int)(pw * frac);
    if (fw > 0) ui_fill(px, my + mh - 3, fw, 2, acc);
}

static void draw_scrollbar(int x, int y, int w, int h, int scroll, int visible, int total, SDL_Color accent) {
    if (total <= visible || visible <= 0 || h <= 0) return;
    ui_fill_round(x, y, w, h, w / 2, g_st.pill_bg);
    int thumb_h = h * visible / total;
    if (thumb_h < 28) thumb_h = 28;
    if (thumb_h > h) thumb_h = h;
    int max_scroll = total - visible;
    int travel = h - thumb_h;
    int thumb_y = y + (max_scroll > 0 ? (travel * scroll / max_scroll) : 0);
    ui_fill_round(x, thumb_y, w, thumb_h, w / 2, accent);
}

static void draw_local_works_body(const EngineSnap *sn) {
    char used_s[32], free_s[32], info_l[128], info_r[64];
    dl_fmt_bytes(g_dl_stats.used_bytes, used_s, sizeof(used_s));
    dl_fmt_bytes(g_dl_stats.free_bytes, free_s, sizeof(free_s));
    snprintf(info_l, sizeof(info_l), "已下载 %d 部  ·  已用 %s  ·  SD卡剩余 %s",
             g_local_count, used_s, free_s);

    ui_fill(0, 64, WIN_W, 42, COL_PANEL);
    ui_draw_text(F_XS, info_l, 24, 73, 680, ALIGN_LEFT, COL_GRAY);
    if (g_dl_stats.has_active || g_dl_stats.queued_jobs > 0) {
        snprintf(info_r, sizeof(info_r), "↓ 下载中(%d) · L2/R2 队列",
                 g_dl_stats.active_jobs + g_dl_stats.queued_jobs);
        ui_draw_text(F_XS, info_r, WIN_W - 24, 73, 280, ALIGN_RIGHT, COL_ACCENT);
    } else {
        ui_draw_text(F_XS, "L2/R2 下载队列", WIN_W - 24, 73, 240, ALIGN_RIGHT, COL_DIM);
    }

    if (g_local_count == 0) {
        ui_draw_text(F_M, "暂无已下载作品", WIN_W / 2, 315, 600, ALIGN_CENTER, COL_GRAY);
        ui_draw_text(F_S, "在作品列表或目录中按 X 即可下载到本地", WIN_W / 2, 368, 760, ALIGN_CENTER, COL_DIM);
    } else {
        const int card_w = WIN_W - 60;
        const int has_mini = (sn && sn->valid) ? 1 : 0;
        const int row_step = has_mini ? 142 : 148;
        const int card_h = has_mini ? 134 : 138;
        const int base_y = has_mini ? 111 : 114;
        const int cov_sz = has_mini ? 116 : 120;
        /* Two-pass Z-order: draw unselected rows first, selected row last so popped cover & glow layer cleanly above neighbors */
        for (int pass = 0; pass < 2; pass++) {
            for (int row = 0; row < 4; row++) {
                int idx = g_local_scroll + row;
                if (idx >= g_local_count) break;
                int sel = (idx == g_local_sel);
                if (sel != pass) continue;
                const DlWorkEntry *e = &g_local_works[idx];
                const WorkItem *w = &e->work;
                int y = base_y + row * row_step;

                draw_card_frame(24, y, card_w, card_h, 14, sel, sel ? COL_CARD_SEL : COL_CARD, COL_ACCENT);

                SDL_Color acc = COL_ACCENT;
                SDL_Texture *cov = cover_get_tex(w->id, 0, &acc);
                int draw_sz = sel ? (cov_sz + 26) : cov_sz;
                int cov_x = sel ? 17 : 34;
                int cov_y = y + (card_h - draw_sz) / 2;
                int cov_r = (draw_sz * 12 + 80) / 160;
                if (sel) {
                    ui_draw_cover_glow(cov_x, cov_y, draw_sz, cov_r, 38, acc, 0.45f, 0.45f, 1.38f);
                }
                if (cov) cover_draw(cov, w->id, cov_x, cov_y, draw_sz, draw_sz, cov_r, COVER_FILL, 255);
                else ui_draw_placeholder(cov_x, cov_y, draw_sz, 0);
                if (sel) {
                    ui_draw_cover_rim(cov_x, cov_y, draw_sz, cov_r, acc, 0.45f, 0.45f, 1.38f);
                } else {
                    ui_round_outline(cov_x, cov_y, draw_sz, draw_sz, cov_r, 1, (SDL_Color){ 255, 255, 255, 24 });
                }

                int cx = sel ? 186 : 170;
                int cw = card_w - 176; /* Constant wrap width keeps WC/TC texture cache 100% warm across selection */
                ui_draw_text_wrap(F_S, w->title, cx, y + 8, cw, 58, COL_WHITE);

                char meta[384];
                if (w->vas[0]) {
                    snprintf(meta, sizeof(meta), "%.140s  ·  %.220s",
                             w->circle[0] ? w->circle : "未知社团", w->vas);
                } else {
                    snprintf(meta, sizeof(meta), "%.255s",
                             w->circle[0] ? w->circle : "未知社团");
                }
                ui_draw_text(F_XS, meta, cx, y + 72, cw, ALIGN_LEFT, COL_GRAY);

                int bx = cx;
                if (e->is_downloading) {
                    bx += draw_badge(bx, y + 102, "下载中", COL_BADGE, COL_ACCENT) + 10;
                } else if (e->total_work_tracks > 0 && e->downloaded_tracks >= e->total_work_tracks) {
                    bx += draw_badge(bx, y + 102, "完整", COL_BADGE, COL_ACCENT) + 10;
                } else {
                    char part_s[32];
                    snprintf(part_s, sizeof(part_s), "部分 %d/%d",
                             e->downloaded_tracks,
                             e->total_work_tracks > 0 ? e->total_work_tracks : e->downloaded_tracks);
                    bx += draw_badge(bx, y + 102, part_s, COL_BLUE_BG, COL_BLUE) + 10;
                }
                if (e->has_local_lrc) {
                    bx += draw_badge(bx, y + 102, "字幕", COL_BADGE, COL_ACCENT) + 10;
                }
                {
                    const ResumeEntry *re = resume_find(w->id);
                    if (re && re->position_sec >= 8.0) {
                        char rtm[20], rlbl[32];
                        fmt_time(re->position_sec, rtm, sizeof(rtm));
                        snprintf(rlbl, sizeof(rlbl), "续播 %s", rtm);
                        bx += draw_badge(bx, y + 102, rlbl, COL_BLUE_BG, COL_BLUE) + 10;
                    }
                }

                char sz[32], sub[128];
                dl_fmt_bytes(e->total_bytes, sz, sizeof(sz));
                snprintf(sub, sizeof(sub), "RJ%d  ·  %d轨  ·  %s", w->id, e->downloaded_tracks, sz);
                ui_draw_text(F_XS, sub, bx, y + 103, cw - (bx - cx), ALIGN_LEFT, COL_DIM);
            }
        }
        draw_scrollbar(WIN_W - 22, base_y, 8, row_step * 3 + card_h, g_local_scroll, 4, g_local_count, COL_ACCENT);
    }

    draw_mini_player(sn);
    draw_footer(sn->valid
        ? "A 离线打开  X 管理/删除  Y 下载队列  L1/R1 切页签  START 回播放页  SELECT 暗屏"
        : "A 离线打开  X 管理/删除  Y 下载队列  L1/R1 切页签  SELECT 暗屏  MENU 菜单");
}

#include "kik_skin.inc"

static void draw_works(const PlatformStatus *st, const EngineSnap *sn) {
    if (kk_draw_works(st, sn)) return;
    ui_fill(0, 0, WIN_W, 64, COL_BAR);
    const int top_fh = ui_font_height(F_S);
    const int top_ty = 32 - top_fh / 2;
    int badge_h = ui_font_height(F_XS) + 4;
    if (badge_h < 26) badge_h = 26;
    const int badge_y = 32 - badge_h / 2;
    int left_end = 24;
    if (g_tab < UI_TAB_LOCAL && g_filter_kind != WORK_FILTER_NONE) {
        int fx = 24 + draw_badge(24, badge_y, "筛选", COL_BLUE_BG, COL_BLUE) + 12;
        int fw = ui_text_width(F_S, g_filter_label);
        if (fw > 420) fw = 420;
        ui_draw_text(F_S, g_filter_label, fx, top_ty, 420, ALIGN_LEFT, COL_WHITE);
        left_end = fx + fw;
    } else {
        int tx = 24;
        for (int i = 0; i < UI_TAB_COUNT; i++) {
            int active = ((int)g_tab == i);
            const char *tnm = tab_name(i);
            int w = ui_text_width(F_S, tnm);
            ui_draw_text(F_S, tnm, tx, top_ty, 100, ALIGN_LEFT, active ? COL_WHITE : COL_DIM);
            if (active) ui_fill_round(tx, 56, w, 4, 2, COL_ACCENT);
            tx += w + 24;
        }
        left_end = tx - 12;
    }

    if (g_tab == UI_TAB_LOCAL) {
        char loc_str[48];
        if (g_local_count > 0) snprintf(loc_str, sizeof(loc_str), "本地 %d/%d", g_local_sel + 1, g_local_count);
        else snprintf(loc_str, sizeof(loc_str), "本地 0部");
        draw_status_right_bounded(st, loc_str, left_end + 12);
        draw_local_works_body(sn);
        return;
    }

    int total_pages = g_works.page_size > 0 ? (g_works.total_count + g_works.page_size - 1) / g_works.page_size : 1;
    if (total_pages < 1) total_pages = 1;
    char pg_str[64];
    if (g_api_busy_works) {
        snprintf(pg_str, sizeof(pg_str), "%s", TR("加载中", "Loading"));
    } else if (g_works.count > 0) {
        if (g_tab == UI_TAB_RANDOM) {
            snprintf(pg_str, sizeof(pg_str), "随机 %d/%d", g_works_sel + 1, g_works.count);
        } else {
            snprintf(pg_str, sizeof(pg_str), "%d/%d页 · %d/%d", g_page, total_pages, g_works_sel + 1, g_works.count);
        }
    } else {
        if (g_tab == UI_TAB_RANDOM) snprintf(pg_str, sizeof(pg_str), "随机 %d部", g_works.total_count);
        else snprintf(pg_str, sizeof(pg_str), "%d/%d页", g_page, total_pages);
    }
    draw_status_right_bounded(st, pg_str, left_end + 12);

    if (g_api_busy_works) {
        int dots = (int)((bp_now_ms() / 350u) % 3u) + 1;
        char ltxt[32];
        snprintf(ltxt, sizeof(ltxt), "%s%.*s", TR("加载中", "Loading"), dots, "...");
        ui_draw_text(F_M, ltxt, WIN_W / 2, 340, 600, ALIGN_CENTER, COL_GRAY);
    } else if (g_works_err[0] && g_works.count == 0) {
        ui_draw_text(F_M, g_works_err, WIN_W / 2, 305, 880, ALIGN_CENTER, COL_ERR);
        ui_draw_text(F_S, "按 X 刷新重试，或按 L1/R1 切换到「本地」离线收听", WIN_W / 2, 360, 820, ALIGN_CENTER, COL_GRAY);
    } else if (g_works.count == 0) {
        ui_draw_text(F_M, "当前分类暂无作品", WIN_W / 2, 340, 600, ALIGN_CENTER, COL_GRAY);
    } else {
        const int card_w = WIN_W - 60;
        const int has_mini = (sn && sn->valid) ? 1 : 0;
        const int row_step = has_mini ? 151 : 158;
        const int card_h = has_mini ? 142 : 146;
        const int base_y = has_mini ? 74 : 78;
        const int cov_sz = has_mini ? 124 : 128;
        /* Two-pass Z-order: draw unselected rows first, selected row last so popped cover & glow layer cleanly above neighbors */
        for (int pass = 0; pass < 2; pass++) {
            for (int row = 0; row < 4; row++) {
                int idx = g_works_scroll + row;
                if (idx >= g_works.count) break;
                int sel = (idx == g_works_sel);
                if (sel != pass) continue;
                const WorkItem *w = &g_works.items[idx];
                int y = base_y + row * row_step;

                draw_card_frame(24, y, card_w, card_h, 14, sel, sel ? COL_CARD_SEL : COL_CARD, COL_ACCENT);

                SDL_Color acc = COL_ACCENT;
                SDL_Texture *cov = cover_get_tex(w->id, 0, &acc);
                int draw_sz = sel ? (cov_sz + 28) : cov_sz;
                int cov_x = sel ? 16 : 34;
                int cov_y = y + (card_h - draw_sz) / 2;
                int cov_r = (draw_sz * 12 + 80) / 160;
                if (sel) {
                    ui_draw_cover_glow(cov_x, cov_y, draw_sz, cov_r, 38, acc, 0.45f, 0.45f, 1.38f);
                }
                if (cov) cover_draw(cov, w->id, cov_x, cov_y, draw_sz, draw_sz, cov_r, COVER_FILL, 255);
                else ui_draw_placeholder(cov_x, cov_y, draw_sz, 0);
                if (sel) {
                    ui_draw_cover_rim(cov_x, cov_y, draw_sz, cov_r, acc, 0.45f, 0.45f, 1.38f);
                } else {
                    ui_round_outline(cov_x, cov_y, draw_sz, draw_sz, cov_r, 1, (SDL_Color){ 255, 255, 255, 24 });
                }

                int cx = sel ? 196 : 180;
                int cw = card_w - 186; /* Constant wrap width keeps WC/TC texture cache 100% warm across selection */
                ui_draw_text_wrap(F_S, w->title, cx, y + 10, cw, 62, COL_WHITE);

                char meta[384];
                if (w->vas[0]) {
                    snprintf(meta, sizeof(meta), "%.140s  ·  %.220s",
                             w->circle[0] ? w->circle : "未知社团", w->vas);
                } else {
                    snprintf(meta, sizeof(meta), "%.255s",
                             w->circle[0] ? w->circle : "未知社团");
                }
                ui_draw_text(F_XS, meta, cx, y + 78, cw, ALIGN_LEFT, COL_GRAY);

                int bx = cx;
                if (w->has_lyric) {
                    bx += draw_badge(bx, y + 108, "字幕", COL_BADGE, COL_ACCENT) + 10;
                }
                int dl_n = 0, tot_n = 0;
                if (dl_get_work_status(w->id, &dl_n, &tot_n) == 0 && dl_n > 0) {
                    if (tot_n > 0 && dl_n >= tot_n) {
                        bx += draw_badge(bx, y + 108, "已下载", COL_BADGE, COL_ACCENT) + 10;
                    } else {
                        bx += draw_badge(bx, y + 108, "部分下", COL_BLUE_BG, COL_BLUE) + 10;
                    }
                }
                {
                    const ResumeEntry *re = resume_find(w->id);
                    if (re && re->position_sec >= 8.0) {
                        char rtm[20], rlbl[32];
                        fmt_time(re->position_sec, rtm, sizeof(rtm));
                        snprintf(rlbl, sizeof(rlbl), "续播 %s", rtm);
                        bx += draw_badge(bx, y + 108, rlbl, COL_BLUE_BG, COL_BLUE) + 10;
                    }
                }
                char dur[32];
                fmt_time(w->total_duration, dur, sizeof(dur));
                char sub[128];
                snprintf(sub, sizeof(sub), "RJ%d   %s   %s", w->id, w->release[0] ? w->release : "", w->total_duration > 0 ? dur : "");
                ui_draw_text(F_XS, sub, bx, y + 109, cw - (bx - cx), ALIGN_LEFT, COL_DIM);
            }
        }
        draw_scrollbar(WIN_W - 22, base_y, 8, row_step * 3 + card_h, g_works_scroll, 4, g_works.count, COL_ACCENT);
    }

    draw_mini_player(sn);
    if (g_filter_kind != WORK_FILTER_NONE) {
        draw_footer("A 打开  B 返回全部  X 操作  Y 下载队列  L2/R2 翻页  START 播放页  SELECT 暗屏");
    } else if (g_tab == UI_TAB_RANDOM) {
        draw_footer(sn->valid
            ? "A 打开  X 操作/换一批  Y 下载队列  L1/R1 切页签  START 播放页  SELECT 暗屏"
            : "A 打开  X 操作/换一批  Y 下载队列  L1/R1 切页签  SELECT 暗屏  MENU 菜单");
    } else {
        draw_footer(sn->valid
            ? "A 打开  X 操作/跳页  Y 下载队列  L1/R1 切页签  START 播放页  SELECT 暗屏"
            : "A 打开  X 操作/跳页  Y 下载队列  L1/R1 切页签  L2/R2 翻页  SELECT 暗屏");
    }
}

static void draw_tracks(const PlatformStatus *st, const EngineSnap *sn) {
    ui_fill(0, 0, WIN_W, 64, COL_BAR);
    const int top_ty = 32 - ui_font_height(F_S) / 2;
    int badge_h = ui_font_height(F_XS) + 4;
    if (badge_h < 26) badge_h = 26;
    const int badge_y = 32 - badge_h / 2;
    int hx = 24;
    if (g_tracks_local_mode) {
        hx += draw_badge(24, badge_y, "本地", COL_BADGE, COL_ACCENT) + 12;
    }

    char head[160];
    if (g_cur_parent >= 0 && g_cur_parent < g_tree.count) {
        snprintf(head, sizeof(head), "RJ%d  /  %.120s", g_browse_work.id, g_tree.nodes[g_cur_parent].title);
    } else {
        snprintf(head, sizeof(head), "RJ%d  目录与音轨", g_browse_work.id);
    }
    int max_head_w = 460 - (hx - 24);
    if (max_head_w < 180) max_head_w = 180;
    int hw = ui_text_width(F_S, head);
    if (hw > max_head_w) hw = max_head_w;
    ui_draw_text(F_S, head, hx, top_ty, max_head_w, ALIGN_LEFT, COL_WHITE);

    char pos_str[32] = "";
    if (g_disp_count > 0) snprintf(pos_str, sizeof(pos_str), "%d/%d", g_track_sel + 1, g_disp_count);
    draw_status_right_bounded(st, pos_str, hx + hw + 12);

    ui_fill(0, 64, WIN_W, 46, COL_PANEL);
    ui_draw_text(F_XS, g_browse_work.title, 24, 75, WIN_W - 48, ALIGN_LEFT, COL_GRAY);

    if (g_api_busy_tracks) {
        ui_draw_text(F_M, "正在加载音轨目录...", WIN_W / 2, 360, 600, ALIGN_CENTER, COL_GRAY);
    } else if (g_tracks_err[0] && g_disp_count == 0) {
        ui_draw_text(F_M, g_tracks_err, WIN_W / 2, 360, 880, ALIGN_CENTER, COL_ERR);
    } else if (g_disp_count == 0) {
        ui_draw_text(F_M, "该目录下暂无可播音频", WIN_W / 2, 360, 600, ALIGN_CENTER, COL_GRAY);
    } else {
        const int vis = 9;
        const int row_w = WIN_W - 60;
        const int has_mini = (sn && sn->valid) ? 1 : 0;
        const int row_step = has_mini ? 62 : 64;
        const int row_h = has_mini ? 54 : 56;
        const int base_y = has_mini ? 118 : 122;
        for (int r = 0; r < vis; r++) {
            int i = g_track_scroll + r;
            if (i >= g_disp_count) break;
            int ni = g_disp_nodes[i];
            const TrackNode *n = &g_tree.nodes[ni];
            int sel = (i == g_track_sel);
            int y = base_y + r * row_step;
            int playing = (n->type == NODE_AUDIO && sn->valid && sn->work_id == g_tree.work_id && sn->api_track_index == n->track_index);

            draw_card_frame(24, y, row_w, row_h, 10, sel, sel ? COL_CARD_SEL : COL_CARD, COL_ACCENT);

            if (n->type == NODE_FOLDER) {
                ui_fill_round(38, y + 12, 64, 30, 6, COL_BADGE);
                ui_draw_text(F_XS, "目录", 70, y + 14, 60, ALIGN_CENTER, COL_ACCENT);
                int right_x = 24 + row_w - 14;
                if (g_tracks_local_mode) {
                    char rinfo[48], sz[24];
                    dl_fmt_bytes(n->local_size, sz, sizeof(sz));
                    snprintf(rinfo, sizeof(rinfo), "%d轨 · %s", n->local_track_count, sz);
                    int rw = ui_text_width(F_XS, rinfo);
                    if (rw > 170) rw = 170;
                    (void)ui_draw_text(F_XS, rinfo, right_x, y + 15, 170, ALIGN_RIGHT, COL_GRAY);
                    right_x -= rw + 10;
                } else {
                    int ftot = n->total_track_count;
                    int floc = n->local_track_count;
                    if (floc > 0) {
                        int full = (ftot > 0 && floc >= ftot);
                        const char *dl_txt = full ? "已下" : "部分";
                        int bw = ui_text_width(F_XS, dl_txt) + 18;
                        if (bw < 54) bw = 54;
                        right_x -= bw;
                        draw_badge(right_x, y + 14, dl_txt,
                                   full ? COL_BADGE : COL_BLUE_BG, full ? COL_ACCENT : COL_BLUE);
                        right_x -= 8;
                    }
                }
                if (n->is_resume) {
                    int bw = ui_text_width(F_XS, "续播") + 18;
                    if (bw < 54) bw = 54;
                    right_x -= bw;
                    draw_badge(right_x, y + 14, "续播", COL_BLUE_BG, COL_BLUE);
                    right_x -= 8;
                }
                int title_w = right_x - 116;
                if (title_w < 80) title_w = 80;
                if (sel) {
                    if (ui_draw_text_marquee(F_S, n->title, 116, y + 12, title_w, COL_WHITE, bp_now_ms() - g_track_sel_ms)) {
                        g_marquee_active = 1;
                    }
                } else {
                    ui_draw_text(F_S, n->title, 116, y + 12, title_w, ALIGN_LEFT, COL_WHITE);
                }
            } else {
                char dur[24];
                fmt_time(n->duration, dur, sizeof(dur));
                ui_draw_text(F_S, playing ? "♪" : "•", 40, y + 12, 30, ALIGN_LEFT, playing ? COL_ACCENT : COL_DIM);
                SDL_Color tcol = playing ? COL_ACCENT : COL_WHITE;
                int right_x = 24 + row_w - 14;
                if (g_tracks_local_mode) {
                    char rinfo[48], sz[24];
                    dl_fmt_bytes(n->local_size, sz, sizeof(sz));
                    snprintf(rinfo, sizeof(rinfo), "%s · %s", dur, sz);
                    int rw = ui_text_width(F_XS, rinfo);
                    if (rw > 190) rw = 190;
                    (void)ui_draw_text(F_XS, rinfo, right_x, y + 15, 190, ALIGN_RIGHT, COL_GRAY);
                    right_x -= rw + 10;
                } else {
                    int dw = ui_text_width(F_XS, dur);
                    if (dw > 110) dw = 110;
                    (void)ui_draw_text(F_XS, dur, right_x, y + 15, 110, ALIGN_RIGHT, COL_GRAY);
                    right_x -= dw + 10;
                    if (n->is_local) {
                        int bw = ui_text_width(F_XS, "已下") + 18;
                        if (bw < 54) bw = 54;
                        right_x -= bw;
                        draw_badge(right_x, y + 14, "已下", COL_BADGE, COL_ACCENT);
                        right_x -= 8;
                    }
                }
                if (n->is_resume) {
                    const ResumeEntry *re = resume_find(g_tree.work_id);
                    char rlbl[32] = "续播";
                    if (re && re->position_sec >= 8.0) {
                        char rtm[20];
                        fmt_time(re->position_sec, rtm, sizeof(rtm));
                        snprintf(rlbl, sizeof(rlbl), "续播 %s", rtm);
                    }
                    int bw = ui_text_width(F_XS, rlbl) + 18;
                    if (bw < 54) bw = 54;
                    right_x -= bw;
                    draw_badge(right_x, y + 14, rlbl, COL_BLUE_BG, COL_BLUE);
                    right_x -= 8;
                }
                int title_w = right_x - 76;
                if (title_w < 80) title_w = 80;
                if (sel) {
                    if (ui_draw_text_marquee(F_S, n->title, 76, y + 12, title_w, tcol, bp_now_ms() - g_track_sel_ms)) {
                        g_marquee_active = 1;
                    }
                } else {
                    ui_draw_text(F_S, n->title, 76, y + 12, title_w, ALIGN_LEFT, tcol);
                }
            }
        }
        draw_scrollbar(WIN_W - 22, base_y, 8, row_step * (vis - 1) + row_h, g_track_scroll, vis, g_disp_count, COL_ACCENT);
    }

    draw_mini_player(sn);
    if (g_tracks_local_mode) {
        draw_footer("A 离线播放  B 返回  X 删除管理  Y 下载队列  START 回播放页  SELECT 暗屏");
    } else {
        draw_footer("A 播放  B 返回  X 下载管理  Y 下载队列  START 回播放页  SELECT 暗屏");
    }
}

static void draw_dl_queue(const PlatformStatus *st) {
    ui_fill(0, 0, WIN_W, 64, COL_BAR);
    char head[96];
    snprintf(head, sizeof(head), "下载任务管理  (%d 运行 / %d 排队)",
             g_dl_stats.active_jobs, g_dl_stats.queued_jobs);
    int hw = ui_text_width(F_S, head);
    if (hw > 500) hw = 500;
    ui_draw_text(F_S, head, 24, 32 - ui_font_height(F_S) / 2, 500, ALIGN_LEFT, COL_WHITE);
    draw_status_right_bounded(st, NULL, 24 + hw + 12);

    char used_s[32], free_s[32], sub_info[384];
    dl_fmt_bytes(g_dl_stats.used_bytes, used_s, sizeof(used_s));
    dl_fmt_bytes(g_dl_stats.free_bytes, free_s, sizeof(free_s));
    snprintf(sub_info, sizeof(sub_info), "目录: %.120s   ·   已用 %s   ·   SD卡剩余 %s",
             g_cfg.download_dir[0] ? g_cfg.download_dir : "./downloads", used_s, free_s);
    ui_fill(0, 64, WIN_W, 42, COL_PANEL);
    ui_draw_text(F_XS, sub_info, 24, 73, WIN_W - 48, ALIGN_LEFT, COL_GRAY);

    if (g_dl_job_n == 0) {
        ui_draw_text(F_M, "暂无下载任务", WIN_W / 2, 315, 600, ALIGN_CENTER, COL_GRAY);
        ui_draw_text(F_S, "在作品列表或目录中按 X 即可添加到下载队列", WIN_W / 2, 368, 760, ALIGN_CENTER, COL_DIM);
    } else {
        const int card_w = WIN_W - 60;
        for (int r = 0; r < 4; r++) {
            int i = g_dl_scroll + r;
            if (i >= g_dl_job_n) break;
            const DlJobSnap *j = &g_dl_jobs[i];
            int sel = (i == g_dl_sel);
            int y = 114 + r * 148;
            int card_h = 138;

            draw_card_frame(24, y, card_w, card_h, 14, sel, sel ? COL_CARD_SEL : COL_CARD, COL_ACCENT);

            const char *st_txt = "排队中";
            SDL_Color st_bg = COL_BLUE_BG, st_fg = COL_BLUE;
            if (j->state == DL_ST_RUNNING) {
                st_txt = "下载中";
                st_bg = COL_BADGE; st_fg = COL_ACCENT;
            } else if (j->state == DL_ST_DONE) {
                st_txt = "已完成";
                st_bg = COL_BADGE; st_fg = COL_ACCENT;
            } else if (j->state == DL_ST_FAILED) {
                st_txt = "失败";
                st_bg = COL_ERR_BG; st_fg = COL_ERR;
            } else if (j->state == DL_ST_CANCELLED) {
                st_txt = "已取消";
                st_bg = g_st.pill_bg; st_fg = COL_GRAY;
            }

            int bw = draw_badge(38, y + 12, st_txt, st_bg, st_fg);
            char title_line[300];
            snprintf(title_line, sizeof(title_line), "RJ%d  ·  %.220s", j->work_id, j->work_title);
            ui_draw_text(F_S, title_line, 38 + bw + 12, y + 11, card_w - bw - 48, ALIGN_LEFT, COL_WHITE);

            const char *scope_tag = (j->scope == DL_SCOPE_WORK) ? "整部作品"
                                  : (j->scope == DL_SCOPE_FOLDER ? "文件夹" : "单曲");
            char mid_line[384];
            if (j->state == DL_ST_FAILED && j->error[0]) {
                snprintf(mid_line, sizeof(mid_line), "[%s] %.120s  ·  错误: %.140s",
                         scope_tag, j->scope_label, j->error);
                ui_draw_text(F_XS, mid_line, 38, y + 52, card_w - 40, ALIGN_LEFT, COL_ERR);
            } else if (j->state == DL_ST_RUNNING && j->cur_track_title[0]) {
                snprintf(mid_line, sizeof(mid_line), "[%s] %.100s  ·  正在: %.160s",
                         scope_tag, j->scope_label, j->cur_track_title);
                ui_draw_text(F_XS, mid_line, 38, y + 52, card_w - 40, ALIGN_LEFT, COL_GRAY);
            } else {
                snprintf(mid_line, sizeof(mid_line), "[%s] %.200s", scope_tag, j->scope_label);
                ui_draw_text(F_XS, mid_line, 38, y + 52, card_w - 40, ALIGN_LEFT, COL_GRAY);
            }

            /* Progress bar + stats */
            int bar_x = 38, bar_y = y + 98, bar_w = card_w - 360, bar_h = 12;
            ui_fill_round(bar_x, bar_y, bar_w, bar_h, 6, g_st.card_border);
            double frac = 0.0;
            if (j->state == DL_ST_DONE) {
                frac = 1.0;
            } else if (j->total_tracks > 0) {
                double sub = (j->cur_total_bytes > 0)
                           ? ((double)j->cur_bytes / (double)j->cur_total_bytes) : 0.0;
                frac = ((double)j->done_tracks + sub) / (double)j->total_tracks;
            }
            if (frac < 0.0) frac = 0.0;
            if (frac > 1.0) frac = 1.0;
            int fw = (int)(bar_w * frac);
            if (fw > 0) {
                if (fw < 12) fw = 12;
                SDL_Color bar_col = (j->state == DL_ST_FAILED) ? COL_ERR : COL_ACCENT;
                ui_fill_round(bar_x, bar_y, fw, bar_h, 6, bar_col);
            }

            char rstat[128];
            if (j->state == DL_ST_RUNNING) {
                char cb[24], tb[24], sp[24];
                dl_fmt_bytes(j->cur_bytes, cb, sizeof(cb));
                dl_fmt_bytes(j->cur_total_bytes, tb, sizeof(tb));
                dl_fmt_bytes((uint64_t)(j->speed_bps > 0 ? j->speed_bps : 0), sp, sizeof(sp));
                if (j->cur_total_bytes > 0) {
                    snprintf(rstat, sizeof(rstat), "%d/%d轨 · %s/%s · %s/s",
                             j->done_tracks, j->total_tracks, cb, tb, sp);
                } else {
                    snprintf(rstat, sizeof(rstat), "%d/%d轨 · %s · %s/s",
                             j->done_tracks, j->total_tracks, cb, sp);
                }
            } else if (j->state == DL_ST_DONE) {
                char wb[24];
                dl_fmt_bytes(j->job_bytes_written, wb, sizeof(wb));
                snprintf(rstat, sizeof(rstat), "%d/%d轨完成 · 写入 %s",
                         j->done_tracks, j->total_tracks, wb);
            } else {
                snprintf(rstat, sizeof(rstat), "%d/%d轨", j->done_tracks, j->total_tracks);
            }
            ui_draw_text(F_XS, rstat, 24 + card_w - 16, y + 92, 320, ALIGN_RIGHT, COL_GRAY);
        }
        draw_scrollbar(WIN_W - 22, 114, 8, 582, g_dl_scroll, 4, g_dl_job_n, COL_ACCENT);
    }

    draw_footer("A 打开/重试/取消  X 取消/重试  Y/L2 清理已完成  B 返回  START 回播放页  SELECT 暗屏");
}

static int find_lrc_index(const LyricList *ll, int ms) {
    if (!ll || ll->count <= 0) return -1;
    int lo = 0, hi = ll->count - 1, ans = -1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (ll->lines[mid].time_ms <= ms) {
            ans = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return ans;
}

static void draw_lyric_block(int bx, int by, int bw, int bh,
                             int f_side, int f_main, int gap, int max_main_h,
                             SDL_Color c_prev, SDL_Color c_curr, SDL_Color c_next, SDL_Color c_empty,
                             const EngineSnap *sn) {
    if (g_api_busy_lrc) {
        ui_draw_text(f_side, "正在加载字幕...", bx + bw / 2, by + bh / 2 - 16, bw, ALIGN_CENTER, c_empty);
        return;
    }
    if (g_now_lrc.count <= 0) {
        ui_draw_text(f_side, "当前音轨无字幕", bx + bw / 2, by + bh / 2 - 16, bw, ALIGN_CENTER, c_empty);
        return;
    }

    double disp_el = g_seek_pending ? g_seek_target : sn->elapsed;
    int ms = (int)(disp_el * 1000.0) + g_lrc_offset_ms;
    int li = find_lrc_index(&g_now_lrc, ms);
    int cur_i = (li >= 0) ? li : 0;
    const char *prev_t = (li > 0) ? g_now_lrc.lines[li - 1].text : "";
    const char *curr_t = g_now_lrc.lines[cur_i].text;
    const char *curr_tr = g_now_lrc.lines[cur_i].trans;
    const char *next_t = (cur_i + 1 < g_now_lrc.count) ? g_now_lrc.lines[cur_i + 1].text : "";

    int pad_x = 24;
    int tw = bw - pad_x * 2;
    int side_max_h = 44;
    int main_h_cap = (curr_tr && curr_tr[0]) ? 86 : max_main_h;
    SDL_Color c_trans = { 172, 206, 232, 255 };

    int h_prev = (prev_t && prev_t[0]) ? ui_measure_text_wrap(f_side, prev_t, tw, side_max_h, c_prev) : 0;
    int h_curr = (curr_t && curr_t[0]) ? ui_measure_text_wrap(f_main, curr_t, tw, main_h_cap, c_curr) : 0;
    int h_tr   = (curr_tr && curr_tr[0]) ? ui_measure_text_wrap(F_S, curr_tr, tw, 56, c_trans) : 0;
    int h_next = (next_t && next_t[0]) ? ui_measure_text_wrap(f_side, next_t, tw, side_max_h, c_next) : 0;

    int total_h = h_prev + h_curr + h_tr + h_next;
    if (h_prev > 0 && h_curr > 0) total_h += gap;
    if (h_curr > 0 && h_tr > 0)   total_h += 6;
    if ((h_curr > 0 || h_tr > 0) && h_next > 0) total_h += gap;

    int y = by + (bh - total_h) / 2;
    if (y < by + 8) y = by + 8;

    if (h_prev > 0) {
        ui_draw_text_wrap_align(f_side, prev_t, bx + pad_x, y, tw, side_max_h, ALIGN_CENTER, c_prev);
        y += h_prev + gap;
    }
    if (h_curr > 0) {
        ui_draw_text_wrap_align(f_main, curr_t, bx + pad_x, y, tw, main_h_cap, ALIGN_CENTER, c_curr);
        y += h_curr + (h_tr > 0 ? 6 : gap);
    }
    if (h_tr > 0) {
        ui_draw_text_wrap_align(F_S, curr_tr, bx + pad_x, y, tw, 56, ALIGN_CENTER, c_trans);
        y += h_tr + gap;
    }
    if (h_next > 0) {
        ui_draw_text_wrap_align(f_side, next_t, bx + pad_x, y, tw, side_max_h, ALIGN_CENTER, c_next);
    }
}

static void draw_lyric_multi(int bx, int by, int bw, int bh, const EngineSnap *sn) {
    SDL_Color c_empty = { 120, 128, 144, 255 };
    if (g_api_busy_lrc) {
        ui_draw_text(F_S, "正在加载字幕...", bx + bw / 2, by + bh / 2 - 14, bw, ALIGN_CENTER, c_empty);
        return;
    }
    if (g_now_lrc.count <= 0) {
        ui_draw_text(F_S, "当前音轨无字幕", bx + bw / 2, by + bh / 2 - 14, bw, ALIGN_CENTER, c_empty);
        return;
    }

    double disp_el = g_seek_pending ? g_seek_target : sn->elapsed;
    int ms = (int)(disp_el * 1000.0) + g_lrc_offset_ms;
    int li = find_lrc_index(&g_now_lrc, ms);
    int cur_idx = (li >= 0) ? li : 0;

    static const int OFFSETS[6] = { -2, -1, 0, 1, 2, 3 };
    static const SDL_Color COLS[6] = {
        { 112, 118, 134, 255 }, /* -2 */
        { 158, 165, 182, 255 }, /* -1 */
        { 245, 248, 255, 255 }, /*  0 (current) */
        { 158, 165, 182, 255 }, /* +1 */
        { 112, 118, 134, 255 }, /* +2 */
        {  84,  90, 106, 255 }  /* +3 */
    };
    /* Drop order when content exceeds panel height: +3 (slot 5), -2 (slot 0), +2 (slot 4) */
    static const int DROP_ORDER[3] = { 5, 0, 4 };

    const char *texts[6] = { NULL, NULL, NULL, NULL, NULL, NULL };
    int fonts[6];
    int maxhs[6];
    int hs[6] = { 0, 0, 0, 0, 0, 0 };
    int active[6] = { 0, 0, 0, 0, 0, 0 };

    int pad_x = 12;
    int tw = bw - pad_x * 2;
    int gap = 14;

    for (int s = 0; s < 6; s++) {
        int idx = cur_idx + OFFSETS[s];
        if (idx < 0 || idx >= g_now_lrc.count) continue;
        const char *txt = g_now_lrc.lines[idx].text;
        if (!txt || !txt[0]) continue;
        texts[s] = txt;
        fonts[s] = (OFFSETS[s] == 0) ? F_L : F_S;
        maxhs[s] = (OFFSETS[s] == 0) ? 156 : 72;
        hs[s] = ui_measure_text_wrap(fonts[s], txt, tw, maxhs[s], COLS[s]);
        if (hs[s] > 0) active[s] = 1;
    }

    int usable_h = bh - 16;
    for (int d = 0; d < 4; d++) {
        int tot = 0, cnt = 0;
        for (int s = 0; s < 6; s++) {
            if (active[s]) {
                tot += hs[s];
                cnt++;
            }
        }
        if (cnt > 1) tot += (cnt - 1) * gap;
        if (tot <= usable_h || d == 3) break;
        active[DROP_ORDER[d]] = 0;
    }

    int tot = 0, cnt = 0;
    for (int s = 0; s < 6; s++) {
        if (active[s]) {
            tot += hs[s];
            cnt++;
        }
    }
    if (cnt > 1) tot += (cnt - 1) * gap;

    int y = by + (bh - tot) / 2;
    if (y < by + 8) y = by + 8;

    for (int s = 0; s < 6; s++) {
        if (!active[s]) continue;
        if (y + hs[s] > by + bh) break;
        ui_draw_text_wrap_align(fonts[s], texts[s], bx + pad_x, y, tw, maxhs[s], ALIGN_CENTER, COLS[s]);
        y += hs[s] + gap;
    }
}

static void draw_now_dim(const PlatformStatus *st, const EngineSnap *sn) {
    SDL_Color accent = COL_ACCENT;
    SDL_Texture *cov = cover_get_tex(g_now_work.id, 1, &accent);

    int cov_sz = 340;
    int cov_x = 46;
    int cov_y = 64;

    float vu_l = 0.0f, vu_r = 0.0f;
    engine_get_vu(&vu_l, &vu_r);
    int playing_now = (sn->valid && !sn->paused && !sn->buffering && !sn->ended);
    float dim_avg_vu = playing_now ? 0.5f * (vu_l + vu_r) : 0.0f;
    int dim_spread = 42 + (int)(24.0f * dim_avg_vu + 0.5f);
    float dim_glow_int = playing_now ? 1.15f : 0.55f;
    ui_draw_cover_glow(cov_x, cov_y, cov_sz, 16, dim_spread, accent,
                       playing_now ? vu_l : 0.0f, playing_now ? vu_r : 0.0f, dim_glow_int);

    if (cov) {
        cover_draw(cov, g_now_work.id, cov_x, cov_y, cov_sz, cov_sz, 16, COVER_FILL, 255);
    } else {
        ui_draw_placeholder(cov_x, cov_y, cov_sz, 1);
    }
    ui_draw_cover_rim(cov_x, cov_y, cov_sz, 16, accent,
                      playing_now ? vu_l : 0.0f, playing_now ? vu_r : 0.0f, dim_glow_int);

    /* V4: Soft bedside clock, battery, track index & sleep timer below cover */
    int cx = cov_x + cov_sz / 2;
    SDL_Color c_clk = { 198, 206, 222, 255 };
    SDL_Color c_sub = { 138, 146, 166, 255 };
    if (st && st->clock_str[0]) {
        ui_draw_text(F_XL, st->clock_str, cx, 434, 340, ALIGN_CENTER, c_clk);
    }
    char sub_info[64];
    if (sn->valid && g_queue_n > 0) {
        snprintf(sub_info, sizeof(sub_info), "第 %d/%d 轨  ·  电量 %d%%%s",
                 sn->track_idx + 1, g_queue_n,
                 (st && st->bat_pct >= 0) ? st->bat_pct : 0,
                 (st && st->charging) ? "+" : "");
    } else {
        snprintf(sub_info, sizeof(sub_info), "电量 %d%%%s",
                 (st && st->bat_pct >= 0) ? st->bat_pct : 0,
                 (st && st->charging) ? "+" : "");
    }
    ui_draw_text(F_S, sub_info, cx, 494, 360, ALIGN_CENTER, c_sub);

    if (g_sleep_mode != SLEEP_OFF) {
        char slp[32], slp_lbl[64];
        format_sleep_status(slp, sizeof(slp), bp_now_ms());
        snprintf(slp_lbl, sizeof(slp_lbl), "睡眠定时 · %s", slp);
        ui_draw_text(F_S, slp_lbl, cx, 536, 360, ALIGN_CENTER, COL_BLUE);
    }

    /* Right column: multi-line context lyrics */
    draw_lyric_multi(428, 24, 568, 616, sn);

    /* Bottom progress bar + exit hint */
    double disp_el = g_seek_pending ? g_seek_target : sn->elapsed;
    char t_cur[24], t_dur[24];
    fmt_time(disp_el, t_cur, sizeof(t_cur));
    fmt_time(sn->dur, t_dur, sizeof(t_dur));

    SDL_Color c_time = { 170, 178, 194, 255 };
    SDL_Color c_hint = {
        (uint8_t)(accent.r * 75 / 100),
        (uint8_t)(accent.g * 75 / 100),
        (uint8_t)(accent.b * 75 / 100),
        255
    };
    const char *state = sn->paused ? "已暂停 · 双击A继续 · SELECT/B退出"
                      : (sn->buffering ? "缓冲中 · SELECT/B退出" : "暗屏专注 · 双击A暂停 · SELECT/B退出");
    ui_draw_text(F_S, t_cur, 40, 668, 140, ALIGN_LEFT, c_time);
    ui_draw_text(F_S, state, WIN_W / 2, 668, 520, ALIGN_CENTER, sn->paused ? c_time : c_hint);
    ui_draw_text(F_S, sn->dur > 0 ? t_dur : "--:--", WIN_W - 40, 668, 140, ALIGN_RIGHT, c_time);

    int bar_x = 40, bar_y = 714, bar_w = WIN_W - 80, bar_h = 12;
    ui_fill_round(bar_x, bar_y, bar_w, bar_h, 6, g_st.card_border);
    double frac = (sn->dur > 0.0) ? (disp_el / sn->dur) : 0.0;
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    int fw = (int)(bar_w * frac);
    if (fw > 0) {
        if (fw < 12) fw = 12;
        ui_fill_round(bar_x, bar_y, fw, bar_h, 6, c_hint);
    }

    /* Full-screen dark dimming veil so even bright artwork is comfortable in a dark room */
    int alpha = platform_dim_overlay_alpha();
    if (alpha > 0) {
        ui_fill(0, 0, WIN_W, WIN_H, (SDL_Color){ 0, 0, 0, (uint8_t)alpha });
    }
}

static void draw_vu_bars(int cx, int cy, float vu_l, float vu_r, SDL_Color col, int active) {
    static const float WEIGHTS[5] = { 1.0f, 0.85f, 0.70f, 0.52f, 0.36f };
    SDL_Color dim = { col.r, col.g, col.b, 50 };
    for (int i = 0; i < 5; i++) {
        float lv = active ? (vu_l * WEIGHTS[i]) : 0.0f;
        float rv = active ? (vu_r * WEIGHTS[i]) : 0.0f;
        int hl = 4 + (int)(lv * 18.0f + 0.5f);
        int hr = 4 + (int)(rv * 18.0f + 0.5f);
        if (hl > 22) hl = 22;
        if (hr > 22) hr = 22;
        int lx = cx - 72 - i * 8;
        int rx = cx + 68 + i * 8;
        ui_fill_round(lx, cy - hl / 2, 4, hl, 2, (active && lv > 0.04f) ? col : dim);
        ui_fill_round(rx, cy - hr / 2, 4, hr, 2, (active && rv > 0.04f) ? col : dim);
    }
}

static void fmt_rate_khz(int rate, char *buf, size_t sz);

/* Now-page top bar: position, local / repeat / output-chain badges, status icons */
static void draw_now_topbar(const PlatformStatus *st, const EngineSnap *sn) {
    ui_fill(0, 0, WIN_W, 64, (SDL_Color){ g_st.bar.r, g_st.bar.g, g_st.bar.b, 224 });
    char idx_str[48] = "";
    if (sn->valid && g_queue_n > 0) snprintf(idx_str, sizeof(idx_str), "正在播放  (%d / %d)", sn->track_idx + 1, g_queue_n);
    else snprintf(idx_str, sizeof(idx_str), "正在播放");
    const int top_ty = 32 - ui_font_height(F_S) / 2;
    int badge_h = ui_font_height(F_XS) + 4;
    if (badge_h < 26) badge_h = 26;
    const int badge_y = 32 - badge_h / 2;
    int tw = ui_text_width(F_S, idx_str);
    if (tw > 360) tw = 360;
    (void)ui_draw_text(F_S, idx_str, 24, top_ty, 360, ALIGN_LEFT, COL_WHITE);
    int hx = 24 + tw + 12;

    if (g_queue && sn->valid && sn->track_idx >= 0 && sn->track_idx < g_queue_n) {
        const char *u = g_queue[sn->track_idx].stream_url;
        if (strncmp(u, "http://", 7) != 0 && strncmp(u, "https://", 8) != 0) {
            hx += draw_badge(hx, badge_y, "本地", COL_BADGE, COL_ACCENT) + 8;
        }
    }
    RepeatMode rmode = engine_get_repeat();
    if (rmode != REPEAT_NONE) {
        hx += draw_badge(hx, badge_y, rmode == REPEAT_ONE ? "单曲" : "循环", COL_BLUE_BG, COL_BLUE) + 8;
    }
    {
        EngineAudioInfo ainfo;
        engine_get_audio_info(&ainfo);
        AudioLinkState ust_h;
        audio_ipc_get_state(&ust_h);
        if (ainfo.using_usb && ainfo.os_is_native_dsd && hx < 540) {
            char cb[48], dsd_lbl[64];
            os_combo_badge(ainfo.os_out_mode, ainfo.os_filter, cb, sizeof(cb));
            snprintf(dsd_lbl, sizeof(dsd_lbl), "Native %s", cb);
            hx += draw_badge(hx, badge_y, dsd_lbl, COL_PURP_BG, COL_PURP) + 8;
        } else if (ainfo.using_usb && ainfo.os_is_dop && hx < 540) {
            char cb[48], dop_lbl[64];
            os_combo_badge(ainfo.os_out_mode, ainfo.os_filter, cb, sizeof(cb));
            snprintf(dop_lbl, sizeof(dop_lbl), "DoP %s", cb);
            hx += draw_badge(hx, badge_y, dop_lbl, COL_PURP_BG, COL_PURP) + 8;
        } else if (ainfo.out_route == ENGINE_ROUTE_BT && hx < 560) {
            char bt_lbl[48];
            snprintf(bt_lbl, sizeof(bt_lbl), "%s", ainfo.bt_codec[0] ? ainfo.bt_codec : "BT");
            hx += draw_badge(hx, badge_y, bt_lbl, COL_PURP_BG, COL_PURP) + 8;
        } else if (ainfo.out_route != ENGINE_ROUTE_DMIX && ainfo.os_out_mode != OS_OUT_OFF && ainfo.os_factor > 1 && hx < 540) {
            char os_b[48];
            int cross_44_48 = (ainfo.out_route == ENGINE_ROUTE_BUILTIN_DIRECT &&
                               ainfo.src_sample_rate > 0 && (ainfo.src_sample_rate % 44100) == 0 &&
                               (ainfo.sample_rate % 48000) == 0);
            if (cross_44_48) snprintf(os_b, sizeof(os_b), "48k\xC3\x97%d %s", ainfo.os_factor, os_filter_meta(ainfo.os_filter)->short_badge);
            else snprintf(os_b, sizeof(os_b), "%dx %s", ainfo.os_factor, os_filter_meta(ainfo.os_filter)->short_badge);
            hx += draw_badge(hx, badge_y, os_b, COL_BADGE, COL_ACCENT) + 8;
        } else if (ainfo.out_route == ENGINE_ROUTE_BUILTIN_DIRECT && hx < 560) {
            hx += draw_badge(hx, badge_y, ainfo.hw_bit_depth == 24 ? TR("内置 24-bit", "Built-in 24b") : TR("内置直通", "Built-in"), COL_BLUE_BG, COL_BLUE) + 8;
        }
        int eq_on_h = (ainfo.out_route == ENGINE_ROUTE_USB) ? ust_h.usb_eq_enabled
                    : (ainfo.out_route == ENGINE_ROUTE_BT)  ? ust_h.bt_eq_enabled
                                                            : ust_h.builtin_eq_enabled;
        if (eq_on_h && hx < 580) {
            const char *eq_tag = (ainfo.out_route == ENGINE_ROUTE_USB) ? "USB EQ"
                               : (ainfo.out_route == ENGINE_ROUTE_BT)  ? "BT EQ"
                                                                       : "内置 EQ";
            hx += draw_badge(hx, badge_y, eq_tag, COL_BLUE_BG, COL_BLUE) + 8;
        }
    }
    draw_status_right_bounded(st, NULL, hx + 8);
}

/* Seek preview bubble above the scrubber and the resume prompt banner */
static void draw_now_overlays(const EngineSnap *sn, SDL_Color accent, int bar_y, int thumb_x) {
    (void)sn;
    if (g_seek_pending) {
        char pbuf[48];
        int ds = (int)(g_seek_delta_acc + (g_seek_delta_acc >= 0 ? 0.5 : -0.5));
        char t_cur[24];
        fmt_time(g_seek_target, t_cur, sizeof(t_cur));
        snprintf(pbuf, sizeof(pbuf), "%s (%+ds)", t_cur, ds);
        int pw = ui_text_width(F_XS, pbuf) + 22;
        int px = thumb_x - pw / 2;
        if (px < 24) px = 24;
        if (px + pw > WIN_W - 24) px = WIN_W - 24 - pw;
        ui_fill_round(px, bar_y - 38, pw, 28, 8, (SDL_Color){ g_st.modal_bg.r, g_st.modal_bg.g, g_st.modal_bg.b, 240 });
        ui_round_outline(px, bar_y - 38, pw, 28, 8, 1, accent);
        ui_draw_text(F_XS, pbuf, px + pw / 2, bar_y - 35, pw - 8, ALIGN_CENTER, COL_WHITE);
    }

    /* Resume confirmation prompt banner (press A within 8s to jump) */
    {
        Uint32 now_ms = bp_now_ms();
        if (g_resume_prompt_active && now_ms < g_resume_prompt_until) {
            int rem_s = (int)((g_resume_prompt_until - now_ms + 999u) / 1000u);
            char rtm[24], rmsg[96];
            fmt_time(g_resume_prompt_sec, rtm, sizeof(rtm));
            snprintf(rmsg, sizeof(rmsg), "上次听到 %s  ·  按 A 跳转续播 (%ds)", rtm, rem_s);
            int bw = ui_text_width(F_S, rmsg) + 48;
            if (bw > WIN_W - 96) bw = WIN_W - 96;
            int bx = (WIN_W - bw) / 2;
            int by = 548;
            ui_fill_round(bx, by, bw, 42, 12, (SDL_Color){ g_st.modal_bg.r, g_st.modal_bg.g, g_st.modal_bg.b, 242 });
            ui_round_outline(bx, by, bw, 42, 12, 2, COL_BLUE);
            ui_draw_text(F_S, rmsg, WIN_W / 2, by + 7, bw - 20, ALIGN_CENTER, COL_WHITE);
        }
    }
}

static void draw_now(const PlatformStatus *st, const EngineSnap *sn) {
    if (platform_is_dim_mode()) {
        draw_now_dim(st, sn);
        return;
    }
    if (kk_draw_now(st, sn)) return;

    SDL_Color accent = COL_ACCENT;
    SDL_Texture *cov = cover_get_tex(g_now_work.id, 1, &accent);

    /* V2: Ambient blurred cover background with dark scrim for high legibility */
    SDL_Texture *blur = cover_get_blur_tex(g_now_work.id);
    if (blur) {
        SDL_SetTextureAlphaMod(blur, 125);
        SDL_Rect full = { 0, 0, WIN_W, WIN_H };
        SDL_RenderCopy(ui_renderer(), blur, NULL, &full);
        ui_fill(0, 0, WIN_W, WIN_H, (SDL_Color){ g_st.bg.r, g_st.bg.g, g_st.bg.b, 185 });
    }

    draw_now_topbar(st, sn);

    float vu_l = 0.0f, vu_r = 0.0f;
    engine_get_vu(&vu_l, &vu_r);
    int playing_now = (sn->valid && !sn->paused && !sn->buffering && !sn->ended);
    float avg_vu = playing_now ? 0.5f * (vu_l + vu_r) : 0.0f;
    int glow_spread = 46 + (int)(28.0f * avg_vu + 0.5f); /* Option B: 46px idle -> 74px peak */
    float glow_int = playing_now ? 1.48f : 0.88f;

    /* Audio-reactive gradient rounded edge glow around cover artwork */
    ui_draw_cover_glow(36, 86, 250, 12, glow_spread, accent,
                       playing_now ? vu_l : 0.0f, playing_now ? vu_r : 0.0f, glow_int);

    if (cov) {
        cover_draw(cov, g_now_work.id, 36, 86, 250, 250, 12, COVER_FILL, 255);
    } else {
        ui_draw_placeholder(36, 86, 250, 1);
    }
    ui_draw_cover_rim(36, 86, 250, 12, accent,
                      playing_now ? vu_l : 0.0f, playing_now ? vu_r : 0.0f, glow_int);

    int rx = 312;
    int rw = WIN_W - rx - 32;
    const char *track_title = (sn->valid && sn->track_idx >= 0 && sn->track_idx < g_queue_n)
                              ? g_queue[sn->track_idx].title : "";

    ui_draw_text_wrap(F_M, g_now_work.title, rx, 90, rw, 78, COL_WHITE);
    ui_draw_text_wrap(F_S, track_title, rx, 182, rw, 68, accent);

    char meta[384];
    if (g_now_work.vas[0]) snprintf(meta, sizeof(meta), "%.140s  ·  %.220s", g_now_work.circle, g_now_work.vas);
    else                   snprintf(meta, sizeof(meta), "%.255s", g_now_work.circle);
    ui_draw_text(F_XS, meta, rx, 266, rw, ALIGN_LEFT, COL_GRAY);

    if (sn->error[0]) {
        ui_draw_text(F_XS, sn->error, rx, 296, rw, ALIGN_LEFT, COL_ERR);
    } else if (sn->buffering) {
        ui_draw_text(F_XS, "正在缓冲音频流...", rx, 296, rw, ALIGN_LEFT, accent);
    } else if (sn->ended) {
        ui_draw_text(F_XS, "播放结束", rx, 296, rw, ALIGN_LEFT, COL_GRAY);
    } else {
        /* Dynamic 2-line audio chain + playing file details (zero ellipsis truncation) */
        EngineAudioInfo ainfo;
        engine_get_audio_info(&ainfo);
        AudioLinkState ust_n;
        audio_ipc_get_state(&ust_n);
        if (ainfo.playing_valid) {
            char out_sr[24], chain_s[160], file_s[160];
            fmt_rate_khz(ainfo.sample_rate, out_sr, sizeof(out_sr));
            const char *route_s = (ainfo.out_route == ENGINE_ROUTE_USB)
                                  ? (ainfo.direct_hw ? "USB DAC hw" : "USB DAC")
                                  : (ainfo.out_route == ENGINE_ROUTE_BT)
                                    ? (ainfo.bt_codec[0] ? ainfo.bt_codec : "Bluetooth")
                                    : (ainfo.out_route == ENGINE_ROUTE_BUILTIN_DIRECT
                                       ? (ust_n.usb_hp_plugged ? TR("内置 3.5mm 直通", "3.5mm Direct") : TR("内置扬声器直通", "Speaker Direct"))
                                       : TR("系统混音", "System Dmix"));
            if (ainfo.os_is_native_dsd) {
                char cb[48];
                os_combo_badge(ainfo.os_out_mode, ainfo.os_filter, cb, sizeof(cb));
                snprintf(chain_s, sizeof(chain_s), "%s · Native %s · %s", route_s, cb, out_sr);
            } else if (ainfo.os_is_dop) {
                char cb[48];
                os_combo_badge(ainfo.os_out_mode, ainfo.os_filter, cb, sizeof(cb));
                snprintf(chain_s, sizeof(chain_s), "%s · DoP %s · %s", route_s, cb, out_sr);
            } else if (ainfo.os_out_mode != OS_OUT_OFF && ainfo.os_factor > 1) {
                snprintf(chain_s, sizeof(chain_s), "%s · %d-bit · %s (%dx %s)",
                         route_s, ainfo.hw_bit_depth, out_sr, ainfo.os_factor,
                         os_filter_meta(ainfo.os_filter)->short_badge);
            } else {
                snprintf(chain_s, sizeof(chain_s), "%s · %d-bit · %s · 1x 原生",
                         route_s, ainfo.hw_bit_depth, out_sr);
            }
            ui_draw_text(F_XS, chain_s, rx, 294, rw, ALIGN_LEFT,
                         (ainfo.os_is_dop || ainfo.os_is_native_dsd) ? COL_PURP
                         : (ainfo.out_route == ENGINE_ROUTE_USB ? COL_ACCENT : COL_BLUE));

            const char *cd = ainfo.src_codec[0] ? ainfo.src_codec : "STREAM";
            char s_sr[24] = "", s_bits[20] = "", s_br[28] = "", s_ch[16] = "";
            if (ainfo.src_sample_rate > 0) fmt_rate_khz(ainfo.src_sample_rate, s_sr, sizeof(s_sr));
            if (ainfo.src_bit_depth > 0) snprintf(s_bits, sizeof(s_bits), " · %d-bit", ainfo.src_bit_depth);
            if (ainfo.src_bitrate_kbps > 0) snprintf(s_br, sizeof(s_br), " · %d kbps", ainfo.src_bitrate_kbps);
            if (ainfo.src_channels > 0) snprintf(s_ch, sizeof(s_ch), " · %dch", ainfo.src_channels);
            if (g_lrc_offset_ms != 0) {
                snprintf(file_s, sizeof(file_s), "%s%s%s%s%s · 字幕 %+.1fs",
                         cd, s_bits, s_sr[0] ? " · " : "", s_sr, s_br, (double)g_lrc_offset_ms / 1000.0);
            } else if (s_sr[0]) {
                snprintf(file_s, sizeof(file_s), "源文件: %s%s · %s%s%s", cd, s_bits, s_sr, s_br, s_ch);
            } else {
                snprintf(file_s, sizeof(file_s), "源文件: %s (流式直连)%s", cd, s_br);
            }
            ui_draw_text(F_XS, file_s, rx, 322, rw, ALIGN_LEFT, COL_GRAY);
        } else if (g_lrc_offset_ms != 0) {
            char off_s[48];
            snprintf(off_s, sizeof(off_s), "字幕偏移 %+.1fs", (double)g_lrc_offset_ms / 1000.0);
            ui_draw_text(F_XS, off_s, rx, 302, rw, ALIGN_LEFT, COL_DIM);
        }
    }

    /* Lyric box: translucent glass panel over ambient background */
    ui_fill_round(36, 358, WIN_W - 72, 236, g_st.card_radius, (SDL_Color){ g_st.modal_bg.r, g_st.modal_bg.g, g_st.modal_bg.b, 200 });
    ui_round_outline(36, 358, WIN_W - 72, 236, g_st.card_radius, 1, (SDL_Color){ accent.r, accent.g, accent.b, 72 });
    draw_lyric_block(36, 358, WIN_W - 72, 236,
                     F_XS, F_L, 10, 128,
                     COL_DIM, COL_WHITE, COL_GRAY, COL_DIM, sn);

    /* Progress bar + V2 stereo VU bars + scrubber thumb & seek preview */
    double disp_el = g_seek_pending ? g_seek_target : sn->elapsed;
    char t_cur[24], t_dur[24];
    fmt_time(disp_el, t_cur, sizeof(t_cur));
    fmt_time(sn->dur, t_dur, sizeof(t_dur));

    ui_draw_text(F_S, t_cur, 36, 616, 160, ALIGN_LEFT, g_seek_pending ? accent : COL_WHITE);
    ui_draw_text(F_S, sn->paused ? "已暂停" : (sn->buffering ? "缓冲中" : "播放中"),
                 WIN_W / 2, 616, 140, ALIGN_CENTER, sn->paused ? COL_GRAY : accent);
    ui_draw_text(F_S, sn->dur > 0 ? t_dur : "--:--", WIN_W - 36, 616, 160, ALIGN_RIGHT, COL_WHITE);

    draw_vu_bars(WIN_W / 2, 631, vu_l, vu_r, accent, playing_now);

    int bar_x = 36, bar_y = 662, bar_w = WIN_W - 72, bar_h = 10;
    ui_fill_round(bar_x, bar_y, bar_w, bar_h, 5, g_st.card_border);
    double frac = (sn->dur > 0.0) ? (disp_el / sn->dur) : 0.0;
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    int fw = (int)(bar_w * frac);
    if (fw > 0) {
        if (fw < 10) fw = 10;
        ui_fill_round(bar_x, bar_y, fw, bar_h, 5, accent);
    }

    /* Scrubber thumb */
    int thumb_x = bar_x + fw;
    if (thumb_x < bar_x + 8) thumb_x = bar_x + 8;
    if (thumb_x > bar_x + bar_w - 8) thumb_x = bar_x + bar_w - 8;
    int tr = g_seek_pending ? 11 : 8;
    ui_fill_round(thumb_x - tr - 2, bar_y + bar_h / 2 - tr - 2, (tr + 2) * 2, (tr + 2) * 2, tr + 2,
                  (SDL_Color){ accent.r, accent.g, accent.b, 90 });
    ui_fill_round(thumb_x - tr, bar_y + bar_h / 2 - tr, tr * 2, tr * 2, tr, COL_WHITE);

    draw_now_overlays(sn, accent, bar_y, thumb_x);

    draw_footer("A 暂停  左右 ±10s  L1/R1 切轨  X 快捷设置  Y 循环模式  SELECT 暗屏  B 返回");
}

static void fmt_rate_khz(int rate, char *buf, size_t sz) {
    if (rate <= 0) {
        snprintf(buf, sz, "--");
    } else if ((rate % 1000) == 0) {
        snprintf(buf, sz, "%d kHz", rate / 1000);
    } else {
        snprintf(buf, sz, "%.1f kHz", (double)rate / 1000.0);
    }
}

static void draw_usb_audio(const PlatformStatus *st) {
    /* Top status bar (unified 64px height) */
    ui_fill(0, 0, WIN_W, 64, COL_BAR);
    ui_draw_text(F_S, TR("音频路由与 DAC 设置", "Audio Route & DAC Settings"), 24, 32 - ui_font_height(F_S) / 2, 420, ALIGN_LEFT, COL_WHITE);
    draw_status_right(st, NULL);

    AudioLinkState ust;
    audio_ipc_get_state(&ust);
    EngineAudioInfo ainfo;
    engine_get_audio_info(&ainfo);

    /* Top overview card (y = 74..192) */
    ui_fill_round(28, 74, WIN_W - 56, 118, 14, COL_CARD);
    ui_round_outline(28, 74, WIN_W - 56, 118, 14, 1,
                     (ust.usb_connected || ust.bt_connected) ? COL_ACCENT : COL_DIM);

    char line1[200], line2[200], line3[200];
    if (ainfo.playing_valid) {
        char sr_s[24];
        fmt_rate_khz(ainfo.src_sample_rate, sr_s, sizeof(sr_s));
        char bits_s[24] = "";
        if (ainfo.src_bit_depth > 0) snprintf(bits_s, sizeof(bits_s), " · %d-bit", ainfo.src_bit_depth);
        char ch_s[16] = "";
        if (ainfo.src_channels > 0) snprintf(ch_s, sizeof(ch_s), " · %dch", ainfo.src_channels);
        const char *codec = ainfo.src_codec[0] ? ainfo.src_codec : "AUDIO";
        if (ainfo.src_sample_rate > 0) {
            snprintf(line1, sizeof(line1), TR("当前播放文件: %s · %s%s%s", "Playing: %s · %s%s%s"),
                     codec, sr_s, bits_s, ch_s);
        } else {
            char out_sr[24];
            fmt_rate_khz(ainfo.sample_rate, out_sr, sizeof(out_sr));
            snprintf(line1, sizeof(line1), TR("当前播放文件: %s (流式直连) · 输出 %s", "Playing: %s (Stream) · Out %s"),
                     codec, out_sr);
        }
    } else {
        snprintf(line1, sizeof(line1), "%s", TR("当前播放文件: 未在播放", "Playing: Idle"));
    }

    char fmt_s[40];
    if (ainfo.out_route != ENGINE_ROUTE_DMIX && ainfo.hw_bit_depth > 0) {
        snprintf(fmt_s, sizeof(fmt_s), "%d-bit PCM%s", ainfo.hw_bit_depth, ainfo.direct_hw ? " (hw)" : "");
    } else {
        snprintf(fmt_s, sizeof(fmt_s), "%s",
                 ainfo.is_float ? "32-bit Float" : (ainfo.bit_depth == 32 ? "32-bit PCM" : "16-bit PCM"));
    }
    BiEqTarget eq_tgt = bi_common_eq_active_target();
    int eq_on_cur = 0;
    char eq_nm[64] = "";
    (void)bi_common_eq_get_summary(eq_tgt, &eq_on_cur, NULL, 0, eq_nm, sizeof(eq_nm), ui_lang_is_zh());
    const char *eq_s = eq_on_cur ? (eq_nm[0] ? eq_nm : TR("已开启", "ON")) : TR("直通旁路", "Bypassed");

    char out_sr_s[24];
    fmt_rate_khz(ainfo.sample_rate, out_sr_s, sizeof(out_sr_s));
    if (ainfo.out_route == ENGINE_ROUTE_USB) {
        if (ainfo.os_is_native_dsd) {
            char cb[48];
            os_combo_badge(ainfo.os_out_mode, ainfo.os_filter, cb, sizeof(cb));
            snprintf(line2, sizeof(line2), "USB DAC · Native %s · %s (hw) · EQ: %s", cb, out_sr_s, eq_s);
        } else if (ainfo.os_is_dop) {
            char cb[48];
            os_combo_badge(ainfo.os_out_mode, ainfo.os_filter, cb, sizeof(cb));
            snprintf(line2, sizeof(line2), "USB DAC · %s · %s DoP %s · EQ: %s", fmt_s, out_sr_s, cb, eq_s);
        } else if (ainfo.os_out_mode != OS_OUT_OFF && ainfo.os_factor > 1) {
            snprintf(line2, sizeof(line2), "USB DAC · %s · %s (%dx %s) · EQ: %s",
                     fmt_s, out_sr_s, ainfo.os_factor, os_filter_meta(ainfo.os_filter)->short_badge, eq_s);
        } else {
            snprintf(line2, sizeof(line2), "USB DAC · %s · %s · EQ: %s", fmt_s, out_sr_s, eq_s);
        }
    } else if (ainfo.out_route == ENGINE_ROUTE_BT) {
        snprintf(line2, sizeof(line2), "%s (%s) · %s · %d-bit · EQ: %s",
                 TR("蓝牙音频", "Bluetooth"), ainfo.bt_codec[0] ? ainfo.bt_codec : "BT",
                 out_sr_s, ainfo.hw_bit_depth > 0 ? ainfo.hw_bit_depth : 16, eq_s);
    } else if (ainfo.out_route == ENGINE_ROUTE_BUILTIN_DIRECT) {
        const char *bi_dev = ust.usb_hp_plugged ? TR("内置 3.5mm", "3.5mm") : TR("内置扬声器", "Speaker");
        snprintf(line2, sizeof(line2), "%s · %s · %s · EQ: %s", bi_dev, fmt_s, out_sr_s, eq_s);
    } else {
        snprintf(line2, sizeof(line2), "%s · %s · %s · EQ: %s",
                 TR("系统混音", "System Dmix"), fmt_s, out_sr_s, eq_s);
    }

    if (ust.usb_connected) {
        snprintf(line3, sizeof(line3), "USB DAC: %.44s (card %d) · %s",
                 ust.usb_card_name[0] ? ust.usb_card_name : "USB Audio",
                 ust.usb_card, audio_route_mode_label(&ust));
    } else if (ust.bt_connected) {
        snprintf(line3, sizeof(line3), "%s: %.36s (%s) · %s",
                 TR("蓝牙已连", "BT Connected"),
                 ust.bt_name[0] ? ust.bt_name : ust.bt_mac,
                 ust.bt_codec[0] ? ust.bt_codec : "BT",
                 audio_route_mode_label(&ust));
    } else {
        snprintf(line3, sizeof(line3), "%s · %s",
                 ust.usb_hp_plugged ? TR("内置 3.5mm 耳机就绪", "Built-in 3.5mm Ready")
                                    : TR("内置扬声器就绪", "Built-in Speaker Ready"),
                 audio_route_mode_label(&ust));
    }

    ui_draw_text(F_S,  line1, 48, 82,  WIN_W - 96, ALIGN_LEFT, ainfo.playing_valid ? COL_ACCENT : COL_GRAY);
    ui_draw_text(F_XS, line2, 48, 120, WIN_W - 96, ALIGN_LEFT, ainfo.out_route != ENGINE_ROUTE_DMIX ? COL_BLUE : COL_WHITE);
    ui_draw_text(F_XS, line3, 48, 154, WIN_W - 96, ALIGN_LEFT, COL_GRAY);

    const char *names[USB_OPT_COUNT] = {
        TR("音频输出路由模式", "Audio Output Route"),
        TR("高位深音频管线", "Hi-Res Audio Pipeline"),
        TR("采样率自适应策略", "Sample Rate Policy"),
        TR("热插拔自动响应 (USB/3.5mm)", "Hotplug Policy"),
        TR("暗夜模式自动切 EQ", "Night Dim Auto EQ"),
        ust.usb_connected ? TR("查看 USB DAC 硬件详情", "USB DAC Hardware Details")
                          : TR("查看内置声卡硬件详情", "Built-in Hardware Details"),
        TR("SoC 超采样与 DSD 调制", "SoC Oversampling & DSD"),
        TR("打开完整音频与 10 段 EQ (SettingsUI)", "Full Audio & 10-Band EQ (SettingsUI)")
    };
    char vals[USB_OPT_COUNT][96];
    snprintf(vals[0], sizeof(vals[0]), "%s  \xE2\x80\xBA", audio_route_mode_label(&ust));
    snprintf(vals[1], sizeof(vals[1]), "%s", g_usb_cfg.hi_res_32bit ? TR("32/24-bit 整数无损", "32/24-bit Lossless")
                                                                    : TR("标准 16-bit", "Standard 16-bit"));
    snprintf(vals[2], sizeof(vals[2]), "%s", g_usb_cfg.native_rate ? TR("原生自适应直通", "Native Adaptive")
                                                                   : TR("固定 48 kHz", "Fixed 48 kHz"));
    snprintf(vals[3], sizeof(vals[3]), "%s  \xE2\x80\xBA", hotplug_mode_label(g_usb_cfg.hotplug_mode));
    snprintf(vals[4], sizeof(vals[4]), "%s  \xE2\x80\xBA", dim_eq_label(g_usb_cfg.dim_eq_preset));
    if (ust.usb_connected) {
        snprintf(vals[5], sizeof(vals[5]), "%.26s  \xE2\x80\xBA", ust.usb_card_name[0] ? ust.usb_card_name : "USB DAC");
    } else {
        snprintf(vals[5], sizeof(vals[5]), "A133P audiocodec  \xE2\x80\xBA");
    }
    if (g_os_out_mode != OS_OUT_OFF) {
        char cb[48];
        os_combo_badge(g_os_out_mode, g_os_filter, cb, sizeof(cb));
        snprintf(vals[6], sizeof(vals[6]), "%s  \xE2\x80\xBA", cb);
    } else {
        snprintf(vals[6], sizeof(vals[6]), "%s  \xE2\x80\xBA", TR("直通关闭", "Bypass"));
    }
    snprintf(vals[7], sizeof(vals[7]), "%s", TR("按 A 跳转设置  \xE2\x80\xBA", "Press A to Open  \xE2\x80\xBA"));

    int accent_flags[USB_OPT_COUNT] = {
        ust.manual_override || ust.usb_connected || ust.bt_connected,
        g_usb_cfg.hi_res_32bit,
        g_usb_cfg.native_rate,
        g_usb_cfg.hotplug_mode != HOTPLUG_OFF,
        g_usb_cfg.dim_eq_preset != DIM_EQ_NONE,
        1,
        g_os_out_mode != OS_OUT_OFF,
        0
    };

    for (int i = 0; i < USB_OPT_COUNT; i++) {
        int ry = 204 + i * 60;
        int sel = (i == g_usb_sel);
        draw_card_frame(28, ry, WIN_W - 56, 52, 11, sel, sel ? COL_CARD_SEL : COL_CARD, COL_ACCENT);
        ui_draw_text(F_S, names[i], 52, ry + 12, 390, ALIGN_LEFT, sel ? COL_WHITE : COL_GRAY);
        SDL_Color vc = sel ? COL_WHITE : (accent_flags[i] ? COL_ACCENT : COL_DIM);
        ui_draw_text(F_S, vals[i], WIN_W - 52, ry + 12, 490, ALIGN_RIGHT, vc);
    }

    draw_footer(TR("上下 选择   左右 / A 切换或打开   B 返回", "Up/Down Select   Left/Right/A Switch   B Back"));
}

/* Match exact Native DSD multiples supported by a DSD altset (container bits * rate) */
static int altset_is_dsd(const AudioDacAltset *a, int *out_bpw) {
    if (!a) return 0;
    int is_dsd = (strstr(a->format, "DSD") != NULL || a->bit_depth == 1);
    if (!is_dsd) return 0;
    int bpw = 32;
    if (strstr(a->format, "16")) bpw = 16;
    else if (strstr(a->format, "U8")) bpw = 8;
    if (out_bpw) *out_bpw = bpw;
    return 1;
}

static int collect_altset_dsd_osrs(const AudioDacAltset *a, int *osrs, int max_n) {
    int bpw = 32;
    if (!altset_is_dsd(a, &bpw) || max_n <= 0) return 0;
    static const int std_osrs[] = { 64, 128, 256, 512, 1024 };
    int cnt = 0;
    for (size_t s = 0; s < sizeof(std_osrs) / sizeof(std_osrs[0]) && cnt < max_n; s++) {
        int need_rate = (44100 * std_osrs[s]) / bpw;
        int matched = 0;
        for (int i = 0; i < a->num_rates && !matched; i++) {
            if (a->rates[i] == need_rate) matched = 1;
        }
        if (matched) osrs[cnt++] = std_osrs[s];
    }
    return cnt;
}

static void fmt_dac_dsd_summary(const AudioDacDetail *d, char *out, size_t n) {
    int nat_osrs[8];
    int nat_n = 0;
    int dop_max = 0;
    for (int i = 0; i < d->num_altsets; i++) {
        const AudioDacAltset *a = &d->altsets[i];
        int bpw = 0;
        if (altset_is_dsd(a, &bpw)) {
            int tmp[8];
            int tn = collect_altset_dsd_osrs(a, tmp, 8);
            for (int k = 0; k < tn; k++) {
                int dup = 0;
                for (int j = 0; j < nat_n; j++) if (nat_osrs[j] == tmp[k]) dup = 1;
                if (!dup && nat_n < 8) nat_osrs[nat_n++] = tmp[k];
            }
        } else if (a->bit_depth >= 24) {
            for (int r = 0; r < a->num_rates; r++) {
                if (a->rates[r] >= 705600 && dop_max < 256) dop_max = 256;
                else if (a->rates[r] >= 352800 && dop_max < 128) dop_max = 128;
                else if (a->rates[r] >= 176400 && dop_max < 64) dop_max = 64;
            }
        }
    }
    for (int i = 0; i < nat_n; i++) {
        for (int j = i + 1; j < nat_n; j++) {
            if (nat_osrs[j] < nat_osrs[i]) { int t = nat_osrs[i]; nat_osrs[i] = nat_osrs[j]; nat_osrs[j] = t; }
        }
    }
    if (nat_n > 0) {
        char nbuf[96] = "";
        for (int i = 0; i < nat_n; i++) {
            char tk[16];
            snprintf(tk, sizeof(tk), "%sDSD%d", i > 0 ? "/" : "", nat_osrs[i]);
            strncat(nbuf, tk, sizeof(nbuf) - strlen(nbuf) - 1);
        }
        if (dop_max >= 64) snprintf(out, n, "Native %s · DoP max DSD%d", nbuf, dop_max);
        else snprintf(out, n, "Native %s", nbuf);
    } else if (dop_max >= 64) {
        snprintf(out, n, "DoP max DSD%d", dop_max);
    } else {
        snprintf(out, n, "%s", TR("不支持 DSD", "No DSD"));
    }
}

static void draw_usb_dac_detail(const PlatformStatus *st) {
    ui_fill(0, 0, WIN_W, 64, COL_BAR);
    ui_draw_text(F_S, TR("声卡硬件详情", "Audio Hardware Details"), 24, 32 - ui_font_height(F_S) / 2, 420, ALIGN_LEFT, COL_WHITE);
    draw_status_right(st, NULL);

    if (!g_dac_detail.valid) {
        ui_fill_round(28, 120, WIN_W - 56, 120, 14, COL_CARD);
        ui_draw_text(F_M, TR("未检测到声卡设备", "No audio hardware detected"), WIN_W / 2, 162, WIN_W - 96, ALIGN_CENTER, COL_GRAY);
        draw_footer(TR("B 返回", "B Back"));
        return;
    }

    /* Hardware summary card (y = 72..240) */
    ui_fill_round(28, 72, WIN_W - 56, 168, 14, COL_CARD);
    ui_round_outline(28, 72, WIN_W - 56, 168, 14, 1, COL_ACCENT);

    char h1[160], h1r[64], h2[180], h3[180];
    snprintf(h1, sizeof(h1), "%s: %s", TR("设备", "Device"),
             g_dac_detail.card_name[0] ? g_dac_detail.card_name : "Audio DAC");
    if (g_dac_detail.usbid[0]) {
        snprintf(h1r, sizeof(h1r), "card %d · USB %s", g_dac_detail.card_index, g_dac_detail.usbid);
    } else {
        snprintf(h1r, sizeof(h1r), "card %d", g_dac_detail.card_index);
    }
    snprintf(h2, sizeof(h2), "%s: %d%% %s · Raw USB DSD: %s",
             TR("系统音量", "System Vol"), g_dac_detail.sys_vol,
             g_dac_detail.muted ? "(Muted)" : "",
             g_dac_detail.raw_usbdsd_avail ? "USBDEVFS Ready" : "Standard ALSA");

    EngineAudioInfo ainfo;
    engine_get_audio_info(&ainfo);
    if (g_dac_detail.hw_active) {
        char hw_sr[24];
        fmt_rate_khz(g_dac_detail.active_rate, hw_sr, sizeof(hw_sr));
        snprintf(h3, sizeof(h3), "%s: %s · %s (%d-bit)",
                 TR("当前实时硬件链路 (hw_params)", "Active hw_params"),
                 g_dac_detail.active_fmt[0] ? g_dac_detail.active_fmt : "--",
                 hw_sr, g_dac_detail.active_bits);
    } else if (ainfo.using_usb && ainfo.os_is_native_dsd && ainfo.os_factor >= 64) {
        double mhz = (44.1 * (double)ainfo.os_factor) / 1000.0;
        snprintf(h3, sizeof(h3), "%s: Native DSD%d (1-bit · %.2f MHz)",
                 TR("当前实时硬件链路", "Active Link"), ainfo.os_factor, mhz);
    } else {
        snprintf(h3, sizeof(h3), "%s: %s", TR("当前实时硬件链路", "Active Link"), TR("空闲", "Idle"));
    }

    ui_draw_text(F_S,  h1,  48, 84,  660, ALIGN_LEFT, COL_WHITE);
    ui_draw_text(F_XS, h1r, WIN_W - 48, 88, 240, ALIGN_RIGHT, COL_ACCENT);
    ui_draw_text(F_XS, h2,  48, 122, WIN_W - 96, ALIGN_LEFT, COL_GRAY);
    ui_draw_text(F_XS, h3,  48, 152, WIN_W - 96, ALIGN_LEFT, (g_dac_detail.hw_active || ainfo.os_is_native_dsd) ? COL_BLUE : COL_DIM);

    AudioLinkState ust;
    audio_ipc_get_state(&ust);
    char all_sr[280], dsd_sum[96];
    fmt_dac_dsd_summary(&g_dac_detail, dsd_sum, sizeof(dsd_sum));
    if (ust.usb_connected && ust.usb_num_rates > 0) {
        char rlo[24], rhi[24];
        fmt_rate_khz(ust.usb_supported_rates[0], rlo, sizeof(rlo));
        fmt_rate_khz(ust.usb_supported_rates[ust.usb_num_rates - 1], rhi, sizeof(rhi));
        snprintf(all_sr, sizeof(all_sr), "PCM: %s ~ %s (%d) · DSD: %s",
                 rlo, rhi, ust.usb_num_rates, dsd_sum);
    } else {
        snprintf(all_sr, sizeof(all_sr), "DSD: %s", dsd_sum);
    }
    ui_draw_text(F_XS, all_sr, 48, 184, WIN_W - 96, ALIGN_LEFT, COL_ACCENT);

    char sec[96];
    snprintf(sec, sizeof(sec), TR("支持的播放格式与采样率 (共 %d 组 Altset)", "Supported Playback Altsets (%d)"),
             g_dac_detail.num_altsets);
    ui_draw_text(F_XS, sec, 32, 248, WIN_W - 64, ALIGN_LEFT, COL_GRAY);

    const int vis = 4;
    if (g_dac_detail.num_altsets == 0) {
        ui_fill_round(28, 278, WIN_W - 56, 80, 12, COL_CARD);
        ui_draw_text(F_S, TR("未能从 /proc/asound/cardN/stream0 解析到 Altset", "No stream0 Altset entries found"),
                     WIN_W / 2, 304, WIN_W - 96, ALIGN_CENTER, COL_DIM);
    } else {
        for (int r = 0; r < vis; r++) {
            int idx = g_dac_detail_scroll + r;
            if (idx >= g_dac_detail.num_altsets) break;
            const AudioDacAltset *a = &g_dac_detail.altsets[idx];
            int cy = 278 + r * 106;
            ui_fill_round(28, cy, WIN_W - 68, 98, 12, COL_CARD);
            ui_round_outline(28, cy, WIN_W - 68, 98, 12, 1, g_st.card_border);

            char title[160], br_range[96] = "", rates_line[256], br_detail[256];
            int ch = (a->channels > 0) ? a->channels : 2;
            int dsd_bpw = 0;
            if (altset_is_dsd(a, &dsd_bpw)) {
                int osrs[8];
                int nosr = collect_altset_dsd_osrs(a, osrs, 8);
                snprintf(title, sizeof(title), "Altset #%d · %s (DSD) · %dch", a->altset, a->format, ch);
                snprintf(br_range, sizeof(br_range), "1-bit DSD (%d-bit)", dsd_bpw);
                snprintf(rates_line, sizeof(rates_line), "Rates: ");
                for (int i = 0; i < a->num_rates; i++) {
                    char tk[24];
                    fmt_rate_khz(a->rates[i], tk, sizeof(tk));
                    if (i > 0) strncat(rates_line, ", ", sizeof(rates_line) - strlen(rates_line) - 1);
                    strncat(rates_line, tk, sizeof(rates_line) - strlen(rates_line) - 1);
                }
                if (nosr > 0) snprintf(br_detail, sizeof(br_detail), "Native DSD up to DSD%d", osrs[nosr - 1]);
                else snprintf(br_detail, sizeof(br_detail), "DSD Stream");
            } else {
                snprintf(title, sizeof(title), "Altset #%d · %s (%d-bit) · %dch",
                         a->altset, a->format[0] ? a->format : "PCM", a->bit_depth, ch);
                if (a->bit_depth > 0 && a->num_rates > 0) {
                    long hi_kbps = (long)a->rates[a->num_rates - 1] * a->bit_depth * ch / 1000;
                    snprintf(br_range, sizeof(br_range), "Up to %ld kbps", hi_kbps);
                }
                snprintf(rates_line, sizeof(rates_line), "Rates: ");
                for (int i = 0; i < a->num_rates; i++) {
                    char tk[24];
                    fmt_rate_khz(a->rates[i], tk, sizeof(tk));
                    if (i > 0) strncat(rates_line, ", ", sizeof(rates_line) - strlen(rates_line) - 1);
                    strncat(rates_line, tk, sizeof(rates_line) - strlen(rates_line) - 1);
                }
                snprintf(br_detail, sizeof(br_detail), "PCM %d-bit · %d ch", a->bit_depth, ch);
            }
            ui_draw_text(F_S,  title,      46, cy + 10, 600, ALIGN_LEFT, COL_WHITE);
            ui_draw_text(F_XS, br_range,   WIN_W - 52, cy + 14, 340, ALIGN_RIGHT, COL_ACCENT);
            ui_draw_text(F_XS, rates_line, 46, cy + 44, WIN_W - 104, ALIGN_LEFT, COL_BLUE);
            ui_draw_text(F_XS, br_detail,  46, cy + 70, WIN_W - 104, ALIGN_LEFT, COL_GRAY);
        }
        if (g_dac_detail.num_altsets > vis) {
            draw_scrollbar(WIN_W - 28, 278, 8, vis * 106 - 8,
                           g_dac_detail_scroll, vis, g_dac_detail.num_altsets, COL_ACCENT);
        }
    }

    draw_footer(TR("上下 滚动   A 刷新硬件状态   B 返回", "Up/Down Scroll   A Refresh   B Back"));
}

static void draw_eq_quick(const PlatformStatus *st) {
    ui_fill(0, 0, WIN_W, 64, COL_BAR);
    ui_draw_text(F_S, TR("统一均衡器 (Unified EQ)", "Unified Equalizer"), 24, 32 - ui_font_height(F_S) / 2, 460, ALIGN_LEFT, COL_WHITE);
    draw_status_right(st, NULL);

    int eq_en = 0;
    char pnm[64] = "";
    (void)bi_common_eq_get_summary(g_eq_tgt, &eq_en, NULL, 0, pnm, sizeof(pnm), ui_lang_is_zh());
    BiEqTarget active_tgt = bi_common_eq_active_target();

    ui_fill_round(28, 84, WIN_W - 56, 110, 14, COL_CARD);
    ui_round_outline(28, 84, WIN_W - 56, 110, 14, 1, eq_en ? COL_ACCENT : COL_DIM);
    char s1[160], s2[160];
    snprintf(s1, sizeof(s1), "%s: %s  (%s: %s)",
             TR("当前编辑目标", "Editing Target"), eq_target_label(g_eq_tgt),
             TR("当前音频路由", "Active Route"), eq_target_label(active_tgt));
    snprintf(s2, sizeof(s2), "%s: %s · %s",
             TR("状态", "Status"), eq_en ? TR("已启用", "Enabled") : TR("直通旁路", "Bypassed"),
             pnm[0] ? pnm : TR("平直原声", "Flat"));
    ui_draw_text(F_S, s1, 48, 102, WIN_W - 96, ALIGN_LEFT, COL_WHITE);
    ui_draw_text(F_XS, s2, 48, 144, WIN_W - 96, ALIGN_LEFT, eq_en ? COL_ACCENT : COL_GRAY);

    const char *names[4] = {
        TR("EQ 目标设备 (L1/R1 切换)", "EQ Target Device (L1/R1)"),
        TR("均衡器总开关", "EQ Master Switch"),
        TR("EQ 音效预设", "EQ Preset"),
        TR("打开 10 段参数均衡器 (SettingsUI)", "Open Full 10-Band EQ (SettingsUI)")
    };
    char vals[4][96];
    snprintf(vals[0], sizeof(vals[0]), "%s  \xE2\x80\xBA", eq_target_label(g_eq_tgt));
    snprintf(vals[1], sizeof(vals[1]), "%s", eq_en ? TR("开启 (ON)", "ON") : TR("旁路关闭 (Bypass)", "Bypass"));
    snprintf(vals[2], sizeof(vals[2]), "%s  \xE2\x80\xBA", pnm[0] ? pnm : TR("平直原声", "Flat"));
    snprintf(vals[3], sizeof(vals[3]), "%s", TR("按 A 进入完整编辑  \xE2\x80\xBA", "Press A to Edit  \xE2\x80\xBA"));

    int fh = ui_font_height(F_S);
    for (int i = 0; i < 4; i++) {
        int ry = 220 + i * 74;
        int sel = (i == g_eq_sel);
        draw_card_frame(28, ry, WIN_W - 56, 60, 12, sel, sel ? COL_CARD_SEL : COL_CARD, COL_ACCENT);
        ui_draw_text(F_S, names[i], 52, ry + (60 - fh) / 2, 430, ALIGN_LEFT, sel ? COL_WHITE : COL_GRAY);
        ui_draw_text(F_S, vals[i], WIN_W - 52, ry + (60 - fh) / 2, 430, ALIGN_RIGHT,
                     sel ? COL_WHITE : ((i == 1 && eq_en) ? COL_ACCENT : COL_BLUE));
    }
    draw_footer(TR("L1/R1 切目标   左右 快切预设   A 弹窗/确认   B 返回", "L1/R1 Target   Left/Right Step   A Open   B Back"));
}

static void draw_bt_quick(const PlatformStatus *st) {
    ui_fill(0, 0, WIN_W, 64, COL_BAR);
    ui_draw_text(F_S, TR("蓝牙音频快捷控制", "Bluetooth Audio Quick Control"), 24, 32 - ui_font_height(F_S) / 2, 460, ALIGN_LEFT, COL_WHITE);
    draw_status_right(st, NULL);

    AudioLinkState ust;
    audio_ipc_get_state(&ust);

    ui_fill_round(28, 84, WIN_W - 56, 118, 14, COL_CARD);
    ui_round_outline(28, 84, WIN_W - 56, 118, 14, 1, ust.bt_connected ? COL_PURP : COL_DIM);
    char s1[180], s2[180];
    if (ust.bt_connected) {
        char sr[24];
        fmt_rate_khz(ust.bt_sample_rate, sr, sizeof(sr));
        snprintf(s1, sizeof(s1), "%s: %.48s", TR("已连接设备", "Connected"),
                 ust.bt_name[0] ? ust.bt_name : ust.bt_mac);
        snprintf(s2, sizeof(s2), "%s: %s · %s · %d-bit · MAC: %s",
                 TR("当前编码", "Codec"), ust.bt_codec[0] ? ust.bt_codec : "BT",
                 sr, ust.bt_bit_depth, ust.bt_mac);
    } else if (ust.bt_daemon_alive) {
        snprintf(s1, sizeof(s1), "%s", TR("蓝牙服务已就绪 · 当前未连接设备", "BT Daemon Ready · Disconnected"));
        snprintf(s2, sizeof(s2), "%s: %d", TR("已配对设备数", "Paired Devices"), ust.bt_paired_count);
    } else {
        snprintf(s1, sizeof(s1), "%s", TR("蓝牙音频守护未启动", "BT Daemon Not Running"));
        snprintf(s2, sizeof(s2), "%s", TR("可进入下方 SettingsUI 启动并配对蓝牙耳机", "Open SettingsUI below to enable & pair"));
    }
    ui_draw_text(F_S, s1, 48, 102, WIN_W - 96, ALIGN_LEFT, ust.bt_connected ? COL_PURP : COL_WHITE);
    ui_draw_text(F_XS, s2, 48, 146, WIN_W - 96, ALIGN_LEFT, COL_GRAY);

    const char *names[4] = {
        TR("连接 / 断开当前设备", "Connect / Disconnect Device"),
        TR("切换已配对蓝牙设备", "Switch Paired Device"),
        TR("蓝牙编码与音质预设", "Bluetooth Codec Preset"),
        TR("打开完整蓝牙配对管理 (SettingsUI)", "Full Bluetooth Settings (SettingsUI)")
    };
    char vals[4][96];
    snprintf(vals[0], sizeof(vals[0]), "%s", ust.bt_connected ? TR("点击断开", "Disconnect") : TR("点击重连", "Reconnect"));
    snprintf(vals[1], sizeof(vals[1]), "%s (%d)  \xE2\x80\xBA", TR("选择设备", "Select"), ust.bt_paired_count);
    snprintf(vals[2], sizeof(vals[2]), "%s  \xE2\x80\xBA", ust.bt_codec[0] ? ust.bt_codec : "Auto");
    snprintf(vals[3], sizeof(vals[3]), "%s", TR("按 A 打开配对/扫描  \xE2\x80\xBA", "Press A to Manage  \xE2\x80\xBA"));

    int fh = ui_font_height(F_S);
    for (int i = 0; i < 4; i++) {
        int ry = 228 + i * 74;
        int sel = (i == g_bt_sel);
        draw_card_frame(28, ry, WIN_W - 56, 60, 12, sel, sel ? COL_CARD_SEL : COL_CARD, COL_PURP);
        ui_draw_text(F_S, names[i], 52, ry + (60 - fh) / 2, 440, ALIGN_LEFT, sel ? COL_WHITE : COL_GRAY);
        ui_draw_text(F_S, vals[i], WIN_W - 52, ry + (60 - fh) / 2, 420, ALIGN_RIGHT,
                     sel ? COL_WHITE : (ust.bt_connected && i == 0 ? COL_ACCENT : COL_BLUE));
    }
    draw_footer(TR("上下 选择   A 弹窗/执行   左右 切换设备/编码   B 返回", "Up/Down Select   A Execute   Left/Right Switch   B Back"));
}

static void draw_menu_overlay(void) {
    ui_fill(0, 0, WIN_W, WIN_H, (SDL_Color){ g_st.modal_scrim.r, g_st.modal_scrim.g, g_st.modal_scrim.b, 175 });
    int max_rows = (MENU_LEFT_ITEMS > MENU_RIGHT_ITEMS) ? MENU_LEFT_ITEMS : MENU_RIGHT_ITEMS;

    int mw = 920;
    int mh = 148 + max_rows * 54;
    int mx = (WIN_W - mw) / 2;
    int my = (WIN_H - mh) / 2;
    ui_fill_round(mx, my, mw, mh, g_st.panel_radius, g_st.modal_bg);
    ui_round_outline(mx, my, mw, mh, g_st.panel_radius, 2, g_st.focus_ring);
    ui_draw_text(F_M, TR("功能菜单", "Menu"), WIN_W / 2, my + 16, 300, ALIGN_CENTER, COL_WHITE);

    int col_w = 418;
    int lx = mx + 28;
    int rx = mx + mw - 28 - col_w;
    int hdr_y = my + 60;
    int list_y = my + 96;

    ui_draw_text(F_XS, TR("音声与播放", "Audio & Playback"), lx + col_w / 2, hdr_y, col_w, ALIGN_CENTER,
                 g_menu_col == 0 ? COL_ACCENT : COL_DIM);
    ui_draw_text(F_XS, TR("系统与扩展", "System & Output"), rx + col_w / 2, hdr_y, col_w, ALIGN_CENTER,
                 g_menu_col == 1 ? COL_BLUE : COL_DIM);
    ui_fill(mx + mw / 2, hdr_y + 2, 1, max_rows * 54 + 26, g_st.card_border);

    /* Left column items (7) */
    char sleep_s[32], sleep_item[64], sleep_act_item[64], dl_item[64];
    format_sleep_status(sleep_s, sizeof(sleep_s), bp_now_ms());
    snprintf(sleep_item, sizeof(sleep_item), "%s: %s  \xE2\x80\xBA", TR("睡眠定时", "Sleep"), sleep_s);
    snprintf(sleep_act_item, sizeof(sleep_act_item), "%s: %s  \xE2\x80\xBA", TR("到时操作", "Action"), sleep_action_label(g_sleep_action));
    if (g_dl_stats.has_active || g_dl_stats.queued_jobs > 0) {
        snprintf(dl_item, sizeof(dl_item), "%s (%d)", TR("下载管理", "Downloads"),
                 g_dl_stats.active_jobs + g_dl_stats.queued_jobs);
    } else if (g_local_count > 0) {
        snprintf(dl_item, sizeof(dl_item), "%s (%d)", TR("下载管理", "Downloads"), g_local_count);
    } else {
        snprintf(dl_item, sizeof(dl_item), "%s", TR("下载管理", "Downloads"));
    }

    EngineSnap sn_m;
    engine_snapshot(&sn_m);
    const char *l_items[MENU_LEFT_ITEMS] = {
        (sn_m.valid && !sn_m.ended) ? TR("后台播放返回桌面", "Play in Background") : TR("返回桌面", "Return to Desktop"),
        sleep_item,
        sleep_act_item,
        dl_item,
        TR("刷新当前页面", "Refresh View"),
        g_offline_mode ? TR("离线模式: 开 (仅本地)", "Offline Mode: ON") : TR("离线模式: 关", "Offline Mode: OFF"),
        TR("退出 Kikoeru", "Quit Kikoeru")
    };
    int l_accent[MENU_LEFT_ITEMS] = {
        (sn_m.valid && !sn_m.ended),
        g_sleep_mode != SLEEP_OFF,
        g_sleep_action == SLEEP_ACT_POWEROFF,
        (g_dl_stats.has_active || g_dl_stats.queued_jobs > 0),
        0,
        g_offline_mode,
        0
    };
    int l_danger[MENU_LEFT_ITEMS] = { 0, 0, 0, 0, 0, 0, 1 };

    int fh_s = ui_font_height(F_S);
    for (int i = 0; i < MENU_LEFT_ITEMS; i++) {
        int iy = list_y + i * 54;
        int sel = (g_menu_col == 0 && i == g_menu_sel);
        SDL_Color bg = sel ? (l_danger[i] ? COL_ERR_BG : COL_CARD_SEL) : COL_CARD;
        SDL_Color bd = l_danger[i] ? COL_ERR : COL_ACCENT;
        SDL_Color tc = l_danger[i] ? (sel ? COL_WHITE : COL_ERR) : (sel ? COL_WHITE : (l_accent[i] ? COL_ACCENT : COL_GRAY));
        draw_card_frame(lx, iy, col_w, 46, 10, sel, bg, bd);
        ui_draw_text(F_S, l_items[i], lx + col_w / 2, iy + (46 - fh_s) / 2, col_w - 28, ALIGN_CENTER, tc);
    }

    /* Right column items (7): EQ, Bluetooth, Audio Route, Power/HW, Theme, Language, View/Server */
    char eq_item[96], bt_item[96], route_item[96], hw_item[96], theme_item[96], lang_item[64];
    BiEqTarget eq_tgt = bi_common_eq_active_target();
    int eq_on = 0;
    char eq_nm[48] = "";
    (void)bi_common_eq_get_summary(eq_tgt, &eq_on, NULL, 0, eq_nm, sizeof(eq_nm), ui_lang_is_zh());
    snprintf(eq_item, sizeof(eq_item), "%s: %s  \xE2\x80\xBA", TR("均衡器", "EQ"),
             eq_on ? (eq_nm[0] ? eq_nm : TR("开启", "ON")) : TR("旁路", "Off"));

    AudioLinkState ust;
    audio_ipc_get_state(&ust);
    if (ust.bt_connected) {
        snprintf(bt_item, sizeof(bt_item), "%s: %.16s  \xE2\x80\xBA", TR("蓝牙", "BT"),
                 ust.bt_name[0] ? ust.bt_name : ust.bt_codec);
    } else {
        snprintf(bt_item, sizeof(bt_item), "%s: %s  \xE2\x80\xBA", TR("蓝牙音频", "Bluetooth"), TR("未连接", "Off"));
    }

    const char *rt_lbl = (ust.active_route == BI_ROUTE_USB) ? "USB DAC"
                       : (ust.active_route == BI_ROUTE_BT)  ? TR("蓝牙", "BT")
                                                            : TR("内置", "Built-in");
    snprintf(route_item, sizeof(route_item), "%s: %s  \xE2\x80\xBA", TR("音频路由", "Route"), rt_lbl);

    if (g_os_out_mode != OS_OUT_OFF) {
        char cb[48];
        os_combo_badge(g_os_out_mode, g_os_filter, cb, sizeof(cb));
        snprintf(hw_item, sizeof(hw_item), "%s: %s  \xE2\x80\xBA", TR("硬件/超采样", "HW/OS"), cb);
    } else {
        snprintf(hw_item, sizeof(hw_item), "%s  \xE2\x80\xBA", TR("硬件与电源设置", "Hardware & Power"));
    }
    if (ui_palette_get() > 0)
        snprintf(theme_item, sizeof(theme_item), "%s: %.16s · %.16s  \xE2\x80\xBA", TR("主题", "Theme"),
                 ui_skin_name(ui_skin()), ui_palette_name(ui_palette_get()));
    else
        snprintf(theme_item, sizeof(theme_item), "%s: %.16s  \xE2\x80\xBA", TR("主题", "Theme"), ui_skin_name(ui_skin()));
    snprintf(lang_item, sizeof(lang_item), "%s: %s  \xE2\x80\xBA", TR("语言", "Lang"), ui_lang_is_zh() ? "简体中文" : "English");

    const char *r_items[MENU_RIGHT_ITEMS] = {
        eq_item,
        bt_item,
        route_item,
        hw_item,
        theme_item,
        lang_item,
        g_scr == SCR_NOW ? TR("返回作品列表", "Back to Works") : TR("重新登录服务器", "Reconnect Server")
    };
    int r_accent[MENU_RIGHT_ITEMS] = {
        eq_on,
        ust.bt_connected,
        (ust.usb_connected || ust.bt_connected || ust.manual_override),
        (g_os_out_mode != OS_OUT_OFF),
        0,
        0,
        0
    };
    int r_danger[MENU_RIGHT_ITEMS] = { 0, 0, 0, 0, 0, 0, 0 };

    for (int i = 0; i < MENU_RIGHT_ITEMS; i++) {
        int iy = list_y + i * 54;
        int sel = (g_menu_col == 1 && i == g_menu_sel);
        SDL_Color bg = sel ? (r_danger[i] ? COL_ERR_BG : COL_CARD_SEL) : COL_CARD;
        SDL_Color bd = r_danger[i] ? COL_ERR : COL_BLUE;
        SDL_Color tc = r_danger[i] ? (sel ? COL_WHITE : COL_ERR) : (sel ? COL_WHITE : (r_accent[i] ? COL_ACCENT : COL_GRAY));
        draw_card_frame(rx, iy, col_w, 46, 10, sel, bg, bd);
        ui_draw_text(F_S, r_items[i], rx + col_w / 2, iy + (46 - fh_s) / 2, col_w - 28, ALIGN_CENTER, tc);
    }

    ui_draw_text(F_XS, TR("方向键 导航   A 打开/确认   L1/R1 快切   B 关闭", "D-Pad Navigate   A Open   L1/R1 Step   B Close"),
                 WIN_W / 2, my + mh - 36, mw - 48, ALIGN_CENTER, COL_DIM);
}

static void draw_qpick_overlay(const EngineSnap *sn) {
    if (!g_queue || g_queue_n <= 0) return;
    ui_fill(0, 0, WIN_W, WIN_H, (SDL_Color){ g_st.modal_scrim.r, g_st.modal_scrim.g, g_st.modal_scrim.b, 175 });
    int mw = 740, mh = 524;
    int mx = (WIN_W - mw) / 2, my = (WIN_H - mh) / 2;
    ui_fill_round(mx, my, mw, mh, g_st.panel_radius, g_st.modal_bg);
    ui_round_outline(mx, my, mw, mh, g_st.panel_radius, 2, g_st.focus_ring);

    char hdr[64];
    snprintf(hdr, sizeof(hdr), "当前播放队列  (%d / %d)", g_qpick_sel + 1, g_queue_n);
    ui_draw_text(F_M, hdr, WIN_W / 2, my + 20, mw - 48, ALIGN_CENTER, COL_WHITE);

    const int vis = 7;
    for (int r = 0; r < vis; r++) {
        int i = g_qpick_scroll + r;
        if (i >= g_queue_n) break;
        int iy = my + 78 + r * 58;
        int sel = (i == g_qpick_sel);
        int playing = (sn && sn->valid && sn->track_idx == i);
        draw_card_frame(mx + 24, iy, mw - 58, 48, 10, sel, sel ? COL_CARD_SEL : COL_CARD, COL_ACCENT);

        char dur[24];
        fmt_time(g_queue[i].duration, dur, sizeof(dur));
        ui_draw_text(F_XS, playing ? "♪" : "•", mx + 38, iy + 12, 24, ALIGN_LEFT, playing ? COL_ACCENT : COL_DIM);
        ui_draw_text(F_S, g_queue[i].title, mx + 64, iy + 10, mw - 210, ALIGN_LEFT,
                     playing ? COL_ACCENT : (sel ? COL_WHITE : COL_GRAY));
        ui_draw_text(F_XS, dur, mx + mw - 46, iy + 13, 96, ALIGN_RIGHT, COL_DIM);
    }
    draw_scrollbar(mx + mw - 22, my + 78, 8, vis * 58 - 10, g_qpick_scroll, vis, g_queue_n, COL_ACCENT);
    ui_draw_text(F_XS, "A 立即播放   B 返回", WIN_W / 2, my + mh - 34, mw - 48, ALIGN_CENTER, COL_DIM);
}

static void draw_modal_overlay(void) {
    ui_fill(0, 0, WIN_W, WIN_H, (SDL_Color){ g_st.modal_scrim.r, g_st.modal_scrim.g, g_st.modal_scrim.b, 175 });
    int mw = 640;
    int step = (g_modal_count >= 9) ? 50 : 56;
    int btn_h = (g_modal_count >= 9) ? 42 : 46;
    int mh = 148 + g_modal_count * step;
    if (mh > WIN_H - 44) mh = WIN_H - 44;
    int mx = (WIN_W - mw) / 2;
    int my = (WIN_H - mh) / 2;

    ui_fill_round(mx, my, mw, mh, g_st.panel_radius, g_st.modal_bg);
    ui_round_outline(mx, my, mw, mh, g_st.panel_radius, 2, g_st.focus_ring);
    ui_draw_text(F_M, g_modal_title, WIN_W / 2, my + 18, mw - 48, ALIGN_CENTER, COL_WHITE);
    ui_draw_text_wrap_align(F_XS, g_modal_sub, mx + 28, my + 60, mw - 56, 52, ALIGN_CENTER, COL_GRAY);

    int list_y = my + 120;
    int fh_s = ui_font_height(F_S);
    for (int i = 0; i < g_modal_count; i++) {
        int iy = list_y + i * step;
        int sel = (i == g_modal_sel);
        SDL_Color bg = sel ? (g_modal_danger[i] ? COL_ERR_BG : COL_CARD_SEL) : COL_CARD;
        SDL_Color bd = g_modal_danger[i] ? COL_ERR : COL_ACCENT;
        SDL_Color fg = g_modal_danger[i] ? (sel ? COL_WHITE : COL_ERR) : (sel ? COL_WHITE : COL_GRAY);
        draw_card_frame(mx + 28, iy, mw - 56, btn_h, 10, sel, bg, bd);
        ui_draw_text(F_S, g_modal_labels[i], WIN_W / 2, iy + (btn_h - fh_s) / 2, mw - 80, ALIGN_CENTER, fg);
    }
}

static void draw_toast_overlay(void) {
    if (!g_toast[0] || bp_now_ms() >= g_toast_until) return;
    int tw = ui_text_width(F_S, g_toast) + 56;
    if (tw < 240) tw = 240;
    if (tw > WIN_W - 80) tw = WIN_W - 80;
    int tx = (WIN_W - tw) / 2;
    ui_fill_round(tx, WIN_H - 110, tw, 46, g_st.card_radius, (SDL_Color){ g_st.modal_bg.r, g_st.modal_bg.g, g_st.modal_bg.b, 240 });
    ui_round_outline(tx, WIN_H - 110, tw, 46, g_st.card_radius, 1, COL_ACCENT);
    ui_draw_text(F_S, g_toast, WIN_W / 2, WIN_H - 99, tw - 24, ALIGN_CENTER, COL_WHITE);
}

static pthread_mutex_t       g_ctl_mu = PTHREAD_MUTEX_INITIALIZER;
static unsigned int          g_ctl_cmd_mask = 0;
static volatile sig_atomic_t g_sig_show = 0;
static volatile int          g_ctl_quit = 0;
static pthread_t             g_ctl_thr;
static int                   g_ctl_thr_ok = 0;

enum {
    CTL_BIT_TOGGLE = (1u << 0),
    CTL_BIT_PLAY   = (1u << 1),
    CTL_BIT_PAUSE  = (1u << 2),
    CTL_BIT_NEXT   = (1u << 3),
    CTL_BIT_PREV   = (1u << 4),
    CTL_BIT_SHOW   = (1u << 5),
    CTL_BIT_QUIT   = (1u << 6)
};

static void sig_usr1_handler(int sig) {
    (void)sig;
    g_sig_show = 1;
}

static int g_ctl_wake[2] = { -1, -1 };
static int g_bg_wake[2]  = { -1, -1 };

static void *ctl_thread_fn(void *arg) {
    (void)arg;
    int fd = open(KIKOERU_CTL_PATH, O_RDWR | O_CLOEXEC);
    if (fd < 0) return NULL;
    char buf[256];
    while (!g_ctl_quit) {
        struct pollfd p[2];
        nfds_t nfds = 1;
        p[0].fd = fd;
        p[0].events = POLLIN;
        p[0].revents = 0;
        if (g_ctl_wake[0] >= 0) {
            p[1].fd = g_ctl_wake[0];
            p[1].events = POLLIN;
            p[1].revents = 0;
            nfds = 2;
        }
        int pr = poll(p, nfds, 1000);
        if (pr <= 0) continue;
        if (nfds == 2 && (p[1].revents & (POLLIN | POLLHUP | POLLERR))) break;
        if (!(p[0].revents & POLLIN)) continue;
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        buf[n] = '\0';
        char *saveptr = NULL;
        for (char *l = strtok_r(buf, "\r\n", &saveptr); l; l = strtok_r(NULL, "\r\n", &saveptr)) {
            unsigned int bit = 0;
            if (strcmp(l, "toggle") == 0)      bit = CTL_BIT_TOGGLE;
            else if (strcmp(l, "play") == 0)   bit = CTL_BIT_PLAY;
            else if (strcmp(l, "pause") == 0)  bit = CTL_BIT_PAUSE;
            else if (strcmp(l, "next") == 0)   bit = CTL_BIT_NEXT;
            else if (strcmp(l, "prev") == 0)   bit = CTL_BIT_PREV;
            else if (strcmp(l, "show") == 0)   bit = CTL_BIT_SHOW;
            else if (strcmp(l, "quit") == 0)   bit = CTL_BIT_QUIT;
            if (bit && !g_ctl_quit) {
                pthread_mutex_lock(&g_ctl_mu);
                g_ctl_cmd_mask |= bit;
                pthread_mutex_unlock(&g_ctl_mu);
                if (g_bg_wake[1] >= 0) {
                    char wb = 1;
                    if (write(g_bg_wake[1], &wb, 1) < 0) {}
                }
            }
        }
    }
    close(fd);
    return NULL;
}

static void ctl_fifo_start(void) {
    FILE *pf = fopen(KIKOERU_PID_PATH, "w");
    if (pf) {
        fprintf(pf, "%d\n", (int)getpid());
        fclose(pf);
    }
    int ufd = open(KIKOERU_UI_PATH, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (ufd >= 0) close(ufd);

    struct stat st;
    if (stat(KIKOERU_CTL_PATH, &st) != 0 || !S_ISFIFO(st.st_mode)) {
        unlink(KIKOERU_CTL_PATH);
        mkfifo(KIKOERU_CTL_PATH, 0666);
    }
    if (g_ctl_wake[0] < 0 && pipe(g_ctl_wake) == 0) {
        fcntl(g_ctl_wake[0], F_SETFD, FD_CLOEXEC);
        fcntl(g_ctl_wake[1], F_SETFD, FD_CLOEXEC);
        int fl = fcntl(g_ctl_wake[0], F_GETFL, 0);
        if (fl >= 0) fcntl(g_ctl_wake[0], F_SETFL, fl | O_NONBLOCK);
    }
    if (g_bg_wake[0] < 0 && pipe(g_bg_wake) == 0) {
        fcntl(g_bg_wake[0], F_SETFD, FD_CLOEXEC);
        fcntl(g_bg_wake[1], F_SETFD, FD_CLOEXEC);
        int fl0 = fcntl(g_bg_wake[0], F_GETFL, 0);
        int fl1 = fcntl(g_bg_wake[1], F_GETFL, 0);
        if (fl0 >= 0) fcntl(g_bg_wake[0], F_SETFL, fl0 | O_NONBLOCK);
        if (fl1 >= 0) fcntl(g_bg_wake[1], F_SETFL, fl1 | O_NONBLOCK);
    }
    g_ctl_quit = 0;
    if (pthread_create(&g_ctl_thr, NULL, ctl_thread_fn, NULL) == 0) {
        g_ctl_thr_ok = 1;
    }
}

static void ctl_fifo_stop(void) {
    g_ctl_quit = 1;
    if (g_ctl_wake[1] >= 0) {
        char b = 1;
        if (write(g_ctl_wake[1], &b, 1) < 0) {}
    }
    if (g_ctl_thr_ok) {
        pthread_join(g_ctl_thr, NULL);
        g_ctl_thr_ok = 0;
    }
    if (g_ctl_wake[0] >= 0) { close(g_ctl_wake[0]); g_ctl_wake[0] = -1; }
    if (g_ctl_wake[1] >= 0) { close(g_ctl_wake[1]); g_ctl_wake[1] = -1; }
    if (g_bg_wake[0] >= 0)  { close(g_bg_wake[0]);  g_bg_wake[0]  = -1; }
    if (g_bg_wake[1] >= 0)  { close(g_bg_wake[1]);  g_bg_wake[1]  = -1; }
    unlink(KIKOERU_CTL_PATH);
    unlink(KIKOERU_PID_PATH);
    unlink(KIKOERU_UI_PATH);
    unlink(KIKOERU_STATE_PATH);
    unlink("/tmp/kikoeru_cover.rgba");
}

static void drain_ctl_commands(uint64_t now_ms) {
    pthread_mutex_lock(&g_ctl_mu);
    unsigned int mask = g_ctl_cmd_mask;
    g_ctl_cmd_mask = 0;
    pthread_mutex_unlock(&g_ctl_mu);

    if (g_sig_show) {
        g_sig_show = 0;
        mask |= CTL_BIT_SHOW;
    }
    if (!mask) return;

    if ((mask & CTL_BIT_SHOW) && g_bg) {
        leave_bg();
    }
    if (mask & CTL_BIT_TOGGLE) {
        EngineSnap sn_pre;
        engine_snapshot(&sn_pre);
        if (sn_pre.valid && sn_pre.paused) kikoeru_preempt_bg_streams();
        engine_toggle_pause();
        resume_capture_current(1);
    }
    if (mask & CTL_BIT_PLAY) {
        kikoeru_preempt_bg_streams();
        engine_set_pause(0);
    }
    if (mask & CTL_BIT_PAUSE) {
        engine_set_pause(1);
        resume_capture_current(1);
    }
    if (mask & CTL_BIT_NEXT) {
        kikoeru_preempt_bg_streams();
        engine_next();
    }
    if (mask & CTL_BIT_PREV) {
        kikoeru_preempt_bg_streams();
        engine_prev();
    }
    if (mask & CTL_BIT_QUIT) {
        g_want_quit = 1;
    }
    publish_player_state(now_ms, 1);
    g_ui_dirty = 1;
}

static void crash_handler(int sig) {
    char buf[32] = "FATAL: caught signal ";
    size_t pos = 21;
    int s = sig < 0 ? 0 : sig;
    if (s >= 10) buf[pos++] = (char)('0' + (s / 10) % 10);
    buf[pos++] = (char)('0' + (s % 10));
    buf[pos++] = '\n';
    ssize_t w = write(STDERR_FILENO, buf, pos);
    (void)w;
    unlink(KIKOERU_PID_PATH);
    unlink(KIKOERU_UI_PATH);
    unlink(KIKOERU_CTL_PATH);
    unlink(KIKOERU_STATE_PATH);
    unlink("/tmp/kikoeru_cover.rgba");
    {
        int lfd = open("/tmp/usbaudio_usbdsd.lock", O_RDONLY);
        if (lfd >= 0) {
            char lbuf[32];
            ssize_t ln = read(lfd, lbuf, sizeof(lbuf) - 1);
            close(lfd);
            if (ln > 0) {
                lbuf[ln] = '\0';
                pid_t lpid = 0;
                for (ssize_t i = 0; i < ln && lbuf[i] >= '0' && lbuf[i] <= '9'; i++) {
                    lpid = lpid * 10 + (lbuf[i] - '0');
                }
                if (lpid == getpid()) unlink("/tmp/usbaudio_usbdsd.lock");
            }
        }
    }
    _exit(128 + s);
}

static void sig_quit_handler(int sig) {
    (void)sig;
    g_want_quit = 1;
}

/* ---------------- SCR_HW Host Glue ---------------- */
static void hw_cb_open_audio_route(void) {
    open_usb_audio_screen();
}

static void hw_cb_open_settings_power(void) {
    launch_settings_ui("power");
}

static void hw_cb_exit_hw(void) {
    g_scr = (g_hw_prev_scr == SCR_HW || g_hw_prev_scr == SCR_USB_AUDIO ||
             g_hw_prev_scr == SCR_USB_DAC_DETAIL || g_hw_prev_scr == SCR_EQ_QUICK ||
             g_hw_prev_scr == SCR_BT_QUICK)
            ? SCR_WORKS : g_hw_prev_scr;
    g_ui_dirty = 1;
}

static int hw_cb_get_keep_awake(void) { return g_keep_awake_cfg; }
static void hw_cb_get_os_cfg(OsOutMode *om, OsFilter *fl, OsMult *m, int *hr) {
    if (om) *om = g_os_out_mode;
    if (fl) *fl = g_os_filter;
    if (m)  *m  = g_os_mult;
    if (hr) *hr = g_os_headroom;
}
static void hw_cb_set_os_cfg(OsOutMode om, OsFilter fl, OsMult m, int hr) {
    g_os_out_mode = om;
    g_os_filter = os_normalize_filter_for_out(fl, om);
    g_os_mult = m;
    g_os_headroom = (hr >= 0 && hr < OS_HR_COUNT) ? hr : OS_HR_TRUE_PEAK;
}
static OsDsdMode hw_cb_get_os_dsd_mode(void) { return g_os_dsd_mode; }
static void hw_cb_set_os_dsd_mode(OsDsdMode mode) {
    g_os_dsd_mode = (mode >= 0 && mode < OS_DSD_MODE_COUNT) ? mode : OS_DSD_MODE_NATIVE;
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

    signal(SIGPIPE, SIG_IGN);
    signal(SIGUSR1, sig_usr1_handler);
    {
        struct sigaction qsa;
        memset(&qsa, 0, sizeof(qsa));
        qsa.sa_handler = sig_quit_handler;
        sigemptyset(&qsa.sa_mask);
        sigaction(SIGTERM, &qsa, NULL);
        sigaction(SIGINT, &qsa, NULL);
    }
    signal(SIGSEGV, crash_handler);
    signal(SIGABRT, crash_handler);
    signal(SIGBUS, crash_handler);
    signal(SIGFPE, crash_handler);
    srand((unsigned int)(time(NULL) ^ ((unsigned int)getpid() << 8)));
    cover_disk_cache_prune(1);

    {
        char cacert[512] = "";
        if (bi_resolve_asset_path(BI_ASSET_CACERT, "/mnt/SDCARD/System/certs/cacert.pem",
                                  cacert, sizeof(cacert)) == 0 && cacert[0]) {
            setenv("SSL_CERT_FILE", cacert, 1);
        }
    }

    kikoeru_load_config("config.ini", &g_cfg);
    kikoeru_init(&g_api_cli, &g_cfg);
    kikoeru_init(&g_cover_cli, &g_cfg);
    dl_init(&g_cfg, g_cfg.download_dir);
    refresh_local_cache();
    g_last_dl_gen = dl_index_generation();

    if (ui_init() != 0) {
        fprintf(stderr, "ui_init failed\n");
        dl_shutdown();
        return 1;
    }
    platform_init();
    settings_load();
    platform_keep_awake(g_keep_awake_cfg);
    resume_load();

    if (engine_init() != 0) {
        fprintf(stderr, "engine_init failed\n");
        platform_shutdown();
        dl_shutdown();
        ui_shutdown();
        return 1;
    }

    audio_ipc_poll(1);
    AudioLinkState prev_ast;
    audio_ipc_get_state(&prev_ast);

    {
        HwHostCallbacks hw_cb = {
            .settings_save        = settings_save,
            .apply_usb_audio_route = apply_usb_audio_route,
            .show_toast           = show_toast,
            .open_audio_route_menu = hw_cb_open_audio_route,
            .open_usb_dac_detail  = open_usb_dac_detail,
            .open_settings_power  = hw_cb_open_settings_power,
            .exit_hw_screen       = hw_cb_exit_hw,
            .toggle_keep_awake    = toggle_keep_awake_opt,
            .get_keep_awake       = hw_cb_get_keep_awake,
            .set_dim_mode         = set_dim_mode_with_eq,
            .get_os_cfg           = hw_cb_get_os_cfg,
            .set_os_cfg           = hw_cb_set_os_cfg,
            .get_os_dsd_mode      = hw_cb_get_os_dsd_mode,
            .set_os_dsd_mode      = hw_cb_set_os_dsd_mode,
            .draw_status_right    = draw_status_right,
            .draw_footer          = draw_footer
        };
        scr_hw_init(&hw_cb);
    }
    /* Activate best route on startup unless another player holds audio in background */
    {
        BiPlayerState peer_ps;
        int peer_playing = (bi_player_get_active(&peer_ps) == 1 &&
                            peer_ps.player != BI_PLAYER_KIKOERU &&
                            peer_ps.status == BI_PLAY_PLAYING);
        if (!peer_playing || engine_has_open_device()) {
            apply_usb_audio_route(0);
        }
    }

    for (int i = 0; i < COVER_WORKERS; i++) {
        pthread_create(&g_cover_thr[i], NULL, cover_thread_fn, NULL);
    }
    pthread_create(&g_api_thr, NULL, api_thread_fn, NULL);
    ctl_fifo_start();

    if (!bp_wifi_is_connected()) {
        g_startup_first_fetch = 0;
        set_offline_mode(1, TR("未检测到 WiFi，已自动进入离线模式", "No WiFi detected, Offline Mode ON"));
    } else {
        api_post_login_works(TAB_LATEST, g_page);
    }

    PlatformStatus pst = {0};
    PlatformStatus prev_pst = { .bat_pct = -99, .charging = -1, .wifi_on = -1 };
    Uint32 next_dl_poll = 0;
    uint32_t last_cover_gen = 0;
    int prev_screen_off = 0;
    int prev_toast_vis = 0;
    int prev_snap_sec = -1;
    int prev_lrc_idx = -2;
    int prev_snap_state = -1;
    int prev_snap_tidx = -1;
    int prev_snap_wid = -1;
    int prev_snap_err = 0;

    while (!g_want_quit) {
        Uint32 frame_start = bp_now_ms();
        Uint32 now = frame_start;

        drain_ctl_commands((uint64_t)now);
        if (g_want_quit) break;

        /*
         * Must not depend on kikoeru_need_bg_audio_yield(): that only decides whether the sound card is
         * handed over. Skipping this branch under BrickToDAP fell through to the foreground path, which
         * re-opened js0 (acting on buttons meant for the desktop) and then spun without ever sleeping.
         */
        if (g_bg) {
            /* Background daemon mode: zero SDL/js0 usage; keep audio, hotplug, sleep timer & state IPC alive */
            static Uint32 s_last_bg_ipc_ms = 0;
            if (s_last_bg_ipc_ms == 0 || (now - s_last_bg_ipc_ms) >= 1000u) {
                s_last_bg_ipc_ms = now;
                audio_ipc_poll(0);
                AudioLinkState cur_ast;
                audio_ipc_get_state(&cur_ast);
                if (cur_ast.usb_connected != prev_ast.usb_connected ||
                    cur_ast.bt_connected != prev_ast.bt_connected ||
                    cur_ast.active_route != prev_ast.active_route ||
                    cur_ast.usb_card != prev_ast.usb_card ||
                    cur_ast.bt_sample_rate != prev_ast.bt_sample_rate ||
                    strcmp(cur_ast.bt_mac, prev_ast.bt_mac) != 0 ||
                    strcmp(cur_ast.bt_codec, prev_ast.bt_codec) != 0) {
                    int unplugged_pause = (prev_ast.usb_connected && !cur_ast.usb_connected &&
                                           g_usb_cfg.hotplug_mode == HOTPLUG_FULL);
                    int bt_dropped = (prev_ast.bt_connected && !cur_ast.bt_connected);
                    prev_ast = cur_ast;
                    if (bt_dropped) set_bluealsa_bg_yield(0);
                    if (cur_ast.active_route == BI_ROUTE_BT && cur_ast.bt_connected) set_bluealsa_bg_yield(1);
                    apply_usb_audio_route(unplugged_pause);
                    EngineAudioInfo post_ai;
                    engine_get_audio_info(&post_ai);
                    if (post_ai.out_route != ENGINE_ROUTE_BT) set_bluealsa_bg_yield(0);
                }
            }
            engine_tick(now);
            audio_reopen_watchdog(now);
            EngineSnap sn_bg;
            engine_snapshot(&sn_bg);
            sleep_timer_tick(&sn_bg, now);
            dl_get_stats(&g_dl_stats);
            if (sn_bg.ended && !g_dl_stats.has_active && g_dl_stats.queued_jobs == 0) {
                g_want_quit = 1;
                break;
            }
            if (sn_bg.valid && !sn_bg.paused && (now - g_last_resume_save_ms) >= 30000u) {
                g_last_resume_save_ms = now;
                resume_capture_current(1);
            }
            publish_player_state((uint64_t)now, 0);

            /* Paused for a minute: close the PCM so codec, amp and USB/BT link can power down.
             * Every resume path goes through kikoeru_preempt_bg_streams(), which re-opens it. */
            int bg_idle = (!sn_bg.valid || sn_bg.paused);
            if (!bg_idle || !engine_has_open_device()) {
                g_bg_idle_since_ms = 0;
            } else if (g_bg_idle_since_ms == 0) {
                g_bg_idle_since_ms = now ? now : 1u;
            } else if ((now - g_bg_idle_since_ms) >= BG_IDLE_RELEASE_MS) {
                engine_suspend_audio();
                g_bg_idle_since_ms = 0;
            }

            int bg_wait = bg_idle ? 2000 : 500; /* Commands interrupt the wait through g_bg_wake */
            if (g_bg_wake[0] >= 0) {
                struct pollfd bfd = { .fd = g_bg_wake[0], .events = POLLIN, .revents = 0 };
                if (poll(&bfd, 1, bg_wait) > 0 && (bfd.revents & POLLIN)) {
                    char drain_b[32];
                    while (read(g_bg_wake[0], drain_b, sizeof(drain_b)) > 0) {}
                }
            } else {
                bp_sleep_ms(500);
            }
            continue;
        }

        cover_drain_dead_textures();
        if (ui_theme_poll(now, 0)) {
            g_ui_dirty = 1;
        }

        Button btns[16];
        int rep_mask[4] = { 0, 0, 0, 0 };
        int nbtns = platform_poll_buttons(btns, 16, rep_mask);
        for (int bi = 0; bi < nbtns; bi++) {
            Button b = btns[bi];
            if (b == BT_QUIT) {
                g_want_quit = 1;
            } else if (b == BT_UP || b == BT_DOWN || b == BT_LEFT || b == BT_RIGHT) {
                handle_dir(b);
                g_ui_dirty = 1;
            } else {
                handle_press(b);
                g_ui_dirty = 1;
            }
        }
        if (g_bg || g_want_quit) continue;

        now = bp_now_ms();

        /* Handle exclusively-grabbed hardware Power button */
        PowerKeyEvent pkev = platform_poll_powerkey(now);
        if (pkev == PK_SHORT) {
            if (platform_is_screen_off()) {
                platform_screen_wake();
                g_ui_dirty = 1;
            } else {
                platform_screen_off(ui_renderer());
            }
        } else if (pkev == PK_LONG) {
            if (platform_is_screen_off()) platform_screen_wake();
            if (platform_is_dim_mode()) set_dim_mode_with_eq(0);
            g_menu_open = 0;
            g_qpick_open = 0;
            opt_popup_close();
            modal_begin(TR("电源选项", "Power Options"),
                        TR("长按电源键。选择深度休眠或保存进度并关机。",
                           "Long-press detected. Choose Deep Sleep or Power Off."),
                        NULL, -1, 0);
            modal_add(TR("取消", "Cancel"), ACT_NONE, 0);
            modal_add(TR("深度休眠", "Deep Sleep"), ACT_CONFIRM_DEEP_SLEEP, 0);
            modal_add(TR("保存进度并关机", "Save & Power Off"), ACT_CONFIRM_POWEROFF, 1);
            g_ui_dirty = 1;
        }

        /* Commit debounced seek */
        if (g_seek_pending && now >= g_seek_commit_ms) {
            double tgt = g_seek_target;
            g_seek_pending = 0;
            g_seek_delta_acc = 0.0;
            engine_seek_to(tgt);
            g_ui_dirty = 1;
        }

        /* Poll async API results (transfer under g_amu, process outside g_amu) */
        int do_works = 0, w_rc = 0, w_res_gen = 0, w_req_gen = 0;
        WorkPage w_page = {0};
        char w_err[256] = "";
        int do_tracks = 0, tr_rc = 0, tr_res_gen = 0, tr_req_gen = 0;
        TrackTree tr_tree = {0};
        char tr_err[256] = "";
        int do_lrc = 0, l_wid = 0, l_tidx = -1, l_res_gen = 0, l_req_gen = 0;
        LyricList l_list = {0};

        pthread_mutex_lock(&g_amu);
        if (g_works_ready) {
            g_works_ready = 0;
            do_works = 1;
            w_page = g_res_works;
            memset(&g_res_works, 0, sizeof(g_res_works));
            w_rc = g_works_rc;
            w_res_gen = g_works_res_gen;
            w_req_gen = g_works_req_gen;
            snprintf(w_err, sizeof(w_err), "%s", g_res_works_err);
        }
        if (g_tracks_ready) {
            g_tracks_ready = 0;
            do_tracks = 1;
            tr_tree = g_res_tracks;
            memset(&g_res_tracks, 0, sizeof(g_res_tracks));
            tr_rc = g_tracks_rc;
            tr_res_gen = g_tracks_res_gen;
            tr_req_gen = g_tracks_req_gen;
            snprintf(tr_err, sizeof(tr_err), "%s", g_res_tracks_err);
        }
        if (g_lrc_ready) {
            g_lrc_ready = 0;
            do_lrc = 1;
            l_list = g_res_lrc;
            memset(&g_res_lrc, 0, sizeof(g_res_lrc));
            l_wid = g_lrc_work_id;
            l_tidx = g_lrc_track_idx;
            l_res_gen = g_lrc_res_gen;
            l_req_gen = g_lrc_req_gen;
        }
        pthread_mutex_unlock(&g_amu);

        if (do_works) {
            if (w_res_gen != w_req_gen || g_tab == UI_TAB_LOCAL) {
                kikoeru_work_page_free(&w_page);
            } else {
                g_ui_dirty = 1;
                kikoeru_work_page_free(&g_works);
                g_works = w_page;
                if (g_works_nav_tail && g_works.count > 0) {
                    g_works_sel = g_works.count - 1;
                    g_works_scroll = g_works.count > 4 ? g_works.count - 4 : 0;
                } else {
                    g_works_sel = 0;
                    g_works_scroll = 0;
                }
                g_works_nav_tail = 0;
                if (w_rc != 0) {
                    g_net_fail_streak++;
                    snprintf(g_works_err, sizeof(g_works_err), "%s",
                             w_err[0] ? w_err : "请求作品列表失败");
                    if (!g_offline_mode && (g_net_fail_streak >= 3 || !bp_wifi_is_connected())) {
                        g_startup_first_fetch = 0;
                        set_offline_mode(1, !bp_wifi_is_connected()
                                         ? TR("无活动 WiFi，已自动转入离线模式", "No WiFi, Offline Mode ON")
                                         : TR("多次连接服务器失败，已转入离线模式", "Connection failed, Offline Mode ON"));
                    } else if (g_startup_first_fetch) {
                        g_startup_first_fetch = 0;
                        if (g_local_count > 0) {
                            g_tab = UI_TAB_LOCAL;
                            for (int i = 0; i < g_local_count && i < 6; i++) {
                                cover_enqueue(g_local_works[i].work.id, 0);
                            }
                            show_toast(TR("连接失败，已切换到本地已下载", "Offline: switched to Local"));
                        }
                    }
                } else {
                    g_logged_in = 1;
                    g_net_fail_streak = 0;
                    g_startup_first_fetch = 0;
                    g_works_err[0] = '\0';
                    for (int i = 0; i < g_works.count && i < 6; i++) {
                        cover_enqueue(g_works.items[i].id, 0);
                    }
                }
            }
        }
        if (do_tracks) {
            if (tr_res_gen != tr_req_gen || g_tracks_local_mode) {
                kikoeru_track_tree_free(&tr_tree);
            } else {
                g_ui_dirty = 1;
                if (tr_rc != 0 && g_browse_work.id > 0) {
                    TrackTree loc_tt = {0};
                    if (dl_load_local_tree(g_browse_work.id, &loc_tt) == 0 && loc_tt.count > 0) {
                        kikoeru_track_tree_free(&tr_tree);
                        kikoeru_track_tree_free(&g_tree);
                        g_tree = loc_tt;
                        annotate_tree_resume_marks(&g_tree);
                        g_tracks_local_mode = 1;
                        g_stack_depth = 0;
                        g_cur_parent = -1;
                        rebuild_track_display();
                        g_tracks_err[0] = '\0';
                        show_toast(TR("网络异常，已切换为本地缓存", "Network error, using local cache"));
                    } else {
                        kikoeru_track_tree_free(&loc_tt);
                        kikoeru_track_tree_free(&g_tree);
                        g_tree = tr_tree;
                        g_stack_depth = 0;
                        g_cur_parent = -1;
                        rebuild_track_display();
                        snprintf(g_tracks_err, sizeof(g_tracks_err), "%s",
                                 tr_err[0] ? tr_err : "加载目录失败");
                    }
                } else {
                    kikoeru_track_tree_free(&g_tree);
                    g_tree = tr_tree;
                    dl_annotate_tree_local_status(&g_tree);
                    annotate_tree_resume_marks(&g_tree);
                    g_stack_depth = 0;
                    g_cur_parent = -1;
                    rebuild_track_display();
                    g_tracks_err[0] = '\0';
                }
            }
        }
        if (do_lrc) {
            if (l_res_gen != l_req_gen) {
                kikoeru_lyric_list_free(&l_list);
            } else {
                g_ui_dirty = 1;
                kikoeru_lyric_list_free(&g_now_lrc);
                g_now_lrc = l_list;
                g_now_lrc_wid = l_wid;
                g_now_lrc_tidx = l_tidx;
            }
        }

        /* Cover decode completion check */
        uint32_t cur_cov_gen = g_cover_gen;
        if (cur_cov_gen != last_cover_gen) {
            last_cover_gen = cur_cov_gen;
            g_ui_dirty = 1;
        }

        /* Poll local download manager updates */
        uint32_t cur_dl_gen = dl_index_generation();
        if (cur_dl_gen != g_last_dl_gen) {
            g_last_dl_gen = cur_dl_gen;
            g_ui_dirty = 1;
            refresh_local_cache();
            if (!g_tracks_local_mode && g_tree.count > 0) {
                dl_annotate_tree_local_status(&g_tree);
            }
            cover_invalidate_failed();
            if (g_tab == UI_TAB_LOCAL) {
                for (int i = 0; i < g_local_count && i < 6; i++) {
                    cover_enqueue(g_local_works[i].work.id, 0);
                }
            }
        } else if (now >= next_dl_poll) {
            next_dl_poll = now + 250;
            if (g_dl_stats.has_active || g_scr == SCR_DL_QUEUE || g_tab == UI_TAB_LOCAL) {
                dl_get_stats(&g_dl_stats);
                if (g_scr == SCR_DL_QUEUE) {
                    g_dl_job_n = dl_get_jobs(g_dl_jobs, DL_QUEUE_MAX);
                }
                if (g_dl_stats.has_active || g_scr == SCR_DL_QUEUE) {
                    g_ui_dirty = 1;
                }
            }
        }

        engine_tick(now);
        audio_reopen_watchdog(now);

        /* Audio route / USB DAC / BT / 3.5mm hotplug arbitration */
        audio_ipc_poll(0);
        AudioLinkState cur_ast;
        audio_ipc_get_state(&cur_ast);
        if (cur_ast.usb_connected != prev_ast.usb_connected ||
            cur_ast.bt_connected != prev_ast.bt_connected ||
            cur_ast.active_route != prev_ast.active_route ||
            cur_ast.usb_card != prev_ast.usb_card ||
            cur_ast.bt_sample_rate != prev_ast.bt_sample_rate ||
            strcmp(cur_ast.bt_mac, prev_ast.bt_mac) != 0 ||
            strcmp(cur_ast.bt_codec, prev_ast.bt_codec) != 0 ||
            cur_ast.usb_hp_plugged != prev_ast.usb_hp_plugged) {
            if (cur_ast.usb_connected && !prev_ast.usb_connected) {
                set_bluealsa_bg_yield(0);
                if (g_usb_cfg.hotplug_mode >= HOTPLUG_CONNECT_ONLY) {
                    apply_usb_audio_route(0);
                    char msg[128];
                    snprintf(msg, sizeof(msg), TR("已切换至 USB DAC: %.48s", "Switched to USB DAC: %.48s"),
                             cur_ast.usb_card_name[0] ? cur_ast.usb_card_name : "USB Audio");
                    show_toast(msg);
                }
            } else if (!cur_ast.usb_connected && prev_ast.usb_connected) {
                int pause_on_unplug = (g_usb_cfg.hotplug_mode == HOTPLUG_FULL);
                if (pause_on_unplug) {
                    EngineSnap sn_hp;
                    engine_snapshot(&sn_hp);
                    if (sn_hp.valid && !sn_hp.paused) resume_capture_current(1);
                }
                if (cur_ast.active_route == BI_ROUTE_BT && cur_ast.bt_connected) set_bluealsa_bg_yield(1);
                else set_bluealsa_bg_yield(0);
                apply_usb_audio_route(pause_on_unplug);
                show_toast(pause_on_unplug ? TR("USB 音频已拔出，已自动暂停", "USB unplugged, paused")
                                           : TR("USB 音频已拔出，已切回当前路由", "USB unplugged, switched route"));
                if (g_scr == SCR_USB_DAC_DETAIL) {
                    (void)audio_ipc_query_dac_detail(0, &g_dac_detail);
                }
            } else if (cur_ast.bt_connected != prev_ast.bt_connected ||
                       cur_ast.active_route != prev_ast.active_route ||
                       cur_ast.bt_sample_rate != prev_ast.bt_sample_rate ||
                       strcmp(cur_ast.bt_mac, prev_ast.bt_mac) != 0 ||
                       strcmp(cur_ast.bt_codec, prev_ast.bt_codec) != 0) {
                int pause_on_bt_drop = (prev_ast.bt_connected && !cur_ast.bt_connected &&
                                        !cur_ast.usb_connected && g_usb_cfg.hotplug_mode == HOTPLUG_FULL);
                int entered_or_switched_bt =
                    (cur_ast.active_route == BI_ROUTE_BT && cur_ast.bt_connected) &&
                    (prev_ast.active_route != BI_ROUTE_BT || !prev_ast.bt_connected ||
                     strcmp(cur_ast.bt_mac, prev_ast.bt_mac) != 0 ||
                     strcmp(cur_ast.bt_codec, prev_ast.bt_codec) != 0);
                if (cur_ast.active_route == BI_ROUTE_BT && cur_ast.bt_connected) set_bluealsa_bg_yield(1);
                else set_bluealsa_bg_yield(0);
                apply_usb_audio_route(pause_on_bt_drop);
                EngineAudioInfo post_ai;
                engine_get_audio_info(&post_ai);
                if (post_ai.out_route != ENGINE_ROUTE_BT) set_bluealsa_bg_yield(0);
                if (entered_or_switched_bt) {
                    char msg[128];
                    snprintf(msg, sizeof(msg), TR("已切换蓝牙音频: %.36s (%s)", "Switched BT: %.36s (%s)"),
                             cur_ast.bt_name[0] ? cur_ast.bt_name : "Bluetooth",
                             cur_ast.bt_codec[0] ? cur_ast.bt_codec : "BT");
                    show_toast(msg);
                } else if (pause_on_bt_drop) {
                    show_toast(TR("蓝牙已断开，已自动暂停", "Bluetooth disconnected, paused"));
                }
            } else if (!cur_ast.usb_connected && !cur_ast.bt_connected &&
                       cur_ast.usb_hp_plugged != prev_ast.usb_hp_plugged) {
                if (cur_ast.usb_hp_plugged) {
                    show_toast(TR("已接入 3.5mm 耳机", "3.5mm headphones connected"));
                } else if (g_usb_cfg.hotplug_mode == HOTPLUG_FULL) {
                    EngineSnap sn_hp;
                    engine_snapshot(&sn_hp);
                    if (sn_hp.valid && !sn_hp.paused) {
                        resume_capture_current(1);
                        engine_set_pause(1);
                    }
                    show_toast(TR("3.5mm 耳机已拔出，已自动暂停", "3.5mm unplugged, paused"));
                } else {
                    show_toast(TR("3.5mm 耳机已拔出，切回扬声器", "3.5mm unplugged, speaker"));
                }
            }
            prev_ast = cur_ast;
            g_ui_dirty = 1;
        }

        EngineSnap sn;
        engine_snapshot(&sn);
        publish_player_state((uint64_t)now, 0);
        sleep_timer_tick(&sn, now);
        Uint32 save_iv = platform_is_screen_off() ? 300000u : 30000u;
        if (sn.valid && !sn.paused && (now - g_last_resume_save_ms) >= save_iv) {
            g_last_resume_save_ms = now;
            resume_capture_current(1);
        }
        if (sn.valid && (sn.work_id != g_last_snap_wid || sn.api_track_index != g_last_snap_tidx)) {
            g_last_snap_wid = sn.work_id;
            g_last_snap_tidx = sn.api_track_index;
            g_ui_dirty = 1;
            if (!(g_resume_prompt_active && now < g_resume_prompt_until)) {
                sync_history_current(&sn);
            }
            if (sn.work_id != g_now_lrc_wid || sn.api_track_index != g_now_lrc_tidx) {
                kikoeru_lyric_list_free(&g_now_lrc);
                LyricList local_ll = {0};
                if (dl_load_local_lrc(sn.work_id, sn.api_track_index, &local_ll) == 0) {
                    g_now_lrc = local_ll;
                    g_now_lrc_wid = sn.work_id;
                    g_now_lrc_tidx = sn.api_track_index;
                } else if (g_logged_in) {
                    api_post_lrc(sn.work_id, sn.api_track_index);
                } else {
                    g_now_lrc_wid = sn.work_id;
                    g_now_lrc_tidx = sn.api_track_index;
                }
            }
        }

        platform_get_status(&pst);
        if (pst.bat_pct != prev_pst.bat_pct || pst.charging != prev_pst.charging ||
            pst.wifi_on != prev_pst.wifi_on || strcmp(pst.clock_str, prev_pst.clock_str) != 0) {
            prev_pst = pst;
            g_ui_dirty = 1;
        }

        int toast_vis = (g_toast[0] && now < g_toast_until) ? 1 : 0;
        if (toast_vis != prev_toast_vis) {
            prev_toast_vis = toast_vis;
            g_ui_dirty = 1;
        }

        static int prev_rp_rem = -1;
        int rp_rem = -1;
        if (g_resume_prompt_active) {
            if (now >= g_resume_prompt_until) {
                g_resume_prompt_active = 0;
                g_ui_dirty = 1;
            } else {
                rp_rem = (int)((g_resume_prompt_until - now + 999u) / 1000u);
            }
        }
        if (rp_rem != prev_rp_rem) {
            prev_rp_rem = rp_rem;
            g_ui_dirty = 1;
        }

        int snap_state = (sn.valid ? 1 : 0) | (sn.paused ? 2 : 0) | (sn.buffering ? 4 : 0) | (sn.ended ? 8 : 0);
        int snap_sec = sn.valid ? (int)sn.elapsed : -1;
        int snap_err = (sn.error[0] != '\0');
        int cur_lrc_idx = (g_scr == SCR_NOW && sn.valid && g_now_lrc.count > 0)
                          ? find_lrc_index(&g_now_lrc, (int)((g_seek_pending ? g_seek_target : sn.elapsed) * 1000.0) + g_lrc_offset_ms) : -2;
        if (snap_state != prev_snap_state || snap_err != prev_snap_err ||
            sn.track_idx != prev_snap_tidx || sn.work_id != prev_snap_wid ||
            (sn.valid && snap_sec != prev_snap_sec) ||
            (g_scr == SCR_NOW && cur_lrc_idx != prev_lrc_idx)) {
            prev_snap_state = snap_state;
            prev_snap_err = snap_err;
            prev_snap_tidx = sn.track_idx;
            prev_snap_wid = sn.work_id;
            prev_snap_sec = snap_sec;
            prev_lrc_idx = cur_lrc_idx;
            g_ui_dirty = 1;
        }

        ui_get_style(&g_st);

        /* Smooth LED accent toward playing work cover */
        SDL_Color tgt_acc = COL_ACCENT;
        if (sn.valid && g_now_work.id > 0) {
            cover_peek_accent(g_now_work.id, &tgt_acc);
        } else if (g_scr == SCR_WORKS) {
            if (g_tab == UI_TAB_LOCAL && g_local_sel >= 0 && g_local_sel < g_local_count) {
                cover_peek_accent(g_local_works[g_local_sel].work.id, &tgt_acc);
            } else if (g_tab < UI_TAB_LOCAL && g_works_sel >= 0 && g_works_sel < g_works.count) {
                cover_peek_accent(g_works.items[g_works_sel].id, &tgt_acc);
            }
        }
        g_led_rgb[0] += ((float)tgt_acc.r - g_led_rgb[0]) * 0.12f;
        g_led_rgb[1] += ((float)tgt_acc.g - g_led_rgb[1]) * 0.12f;
        g_led_rgb[2] += ((float)tgt_acc.b - g_led_rgb[2]) * 0.12f;
        SDL_Color smooth_acc = {
            (uint8_t)(g_led_rgb[0] + 0.5f),
            (uint8_t)(g_led_rgb[1] + 0.5f),
            (uint8_t)(g_led_rgb[2] + 0.5f),
            255
        };

        int is_playing = (sn.valid && !sn.paused && !sn.buffering && !sn.ended);
        int screen_off = platform_is_screen_off();
        int low_power_dim = (screen_off || platform_is_dim_mode());
        int led_active_off = (platform_led_get_override() && pst.eco_mode != ECO_MODE_EXTREME);
        platform_sampler_set_view(g_scr == SCR_HW, screen_off);
        engine_set_vu_enabled(!screen_off || led_active_off);

        float vu_l = 0.0f, vu_r = 0.0f;
        engine_get_vu(&vu_l, &vu_r);
        platform_led_update_vu(smooth_acc.r, smooth_acc.g, smooth_acc.b,
                               vu_l, vu_r, is_playing, pst.bat_pct, pst.charging);

        if (screen_off) {
            prev_screen_off = 1;
            /* The power key interrupts platform_idle_wait(), so waking up stays instant */
            if (is_playing && led_active_off) bp_sleep_ms(45);
            else platform_idle_wait(500);
            continue;
        }
        if (prev_screen_off) {
            prev_screen_off = 0;
            g_ui_dirty = 1;
            if (sn.valid && !sn.paused) {
                g_last_resume_save_ms = now;
                resume_capture_current(1);
            }
        }

        static Uint32 last_anim_ms = 0;
        int kk_ms = 0;
        if (!g_menu_open && !g_modal_open && !g_qpick_open && !opt_popup_is_open()) {
            kk_ms = kk_frame_ms(g_scr, is_playing, low_power_dim);
            if (kk_ms > 0) {
                /* timed from the start of the last frame, see KK_FPS30 / KK_FPS20 */
                if ((now - g_kk_frame_ms) >= (Uint32)kk_ms) {
                    kk_perf_late((int)(now - g_kk_frame_ms) - kk_ms);
                    last_anim_ms = now;
                    g_ui_dirty = 1;
                }
            } else if (g_scr == SCR_NOW && is_playing) {
                Uint32 anim_step = low_power_dim ? 120u : 46u;
                if ((now - last_anim_ms) >= anim_step) {
                    last_anim_ms = now;
                    g_ui_dirty = 1;
                }
            } else if (!low_power_dim && g_scr == SCR_TRACKS && g_marquee_active && (now - last_anim_ms) >= 33u) {
                last_anim_ms = now;
                g_ui_dirty = 1;
            } else if (g_scr == SCR_WORKS && g_tab != UI_TAB_LOCAL && g_api_busy_works && (now - last_anim_ms) >= 350u) {
                last_anim_ms = now;
                g_ui_dirty = 1;
            }
        }

        { static int s_dim_seen; int d = platform_is_dim_mode();   /* brick_idle dims from outside */
          if (d != s_dim_seen) { s_dim_seen = d; g_ui_dirty = 1; } }

        if (g_ui_dirty) {
            g_ui_dirty = 0;
            g_marquee_active = 0;
            Uint32 perf_t0 = bp_now_ms();
            g_kk_frame_ms = perf_t0;
            SDL_Color bg = (g_scr == SCR_NOW && platform_is_dim_mode()) ? COL_BG_DIM : COL_BG;
            ui_clear(bg);

            if (g_scr == SCR_WORKS)               draw_works(&pst, &sn);
            else if (g_scr == SCR_TRACKS)         draw_tracks(&pst, &sn);
            else if (g_scr == SCR_DL_QUEUE)       draw_dl_queue(&pst);
            else if (g_scr == SCR_USB_AUDIO)      draw_usb_audio(&pst);
            else if (g_scr == SCR_USB_DAC_DETAIL) draw_usb_dac_detail(&pst);
            else if (g_scr == SCR_HW)             scr_hw_draw(&pst);
            else if (g_scr == SCR_EQ_QUICK)       draw_eq_quick(&pst);
            else if (g_scr == SCR_BT_QUICK)       draw_bt_quick(&pst);
            else                                  draw_now(&pst, &sn);

            if (g_menu_open) draw_menu_overlay();
            if (g_modal_open) draw_modal_overlay();
            if (g_qpick_open) draw_qpick_overlay(&sn);
            if (opt_popup_is_open()) opt_popup_draw();
            if (g_scr != SCR_NOW && platform_is_dim_mode()) {
                int alpha = platform_dim_overlay_alpha();
                if (alpha > 0) ui_fill(0, 0, WIN_W, WIN_H, (SDL_Color){ 0, 0, 0, (uint8_t)alpha });
            }
            draw_toast_overlay();

            Uint32 perf_t1 = bp_now_ms();
            ui_present();
            kk_perf_frame(g_scr, perf_t1 - perf_t0, bp_now_ms() - perf_t1);

            /* Frame cap; a button press ends the wait early so input is never queued behind it */
            Uint32 elapsed_ms = bp_now_ms() - frame_start;
            if (elapsed_ms < 14u) {
                platform_idle_wait((int)(16u - elapsed_ms));
            }
        } else {
            int wait_ms = 32;
            if (g_seek_pending) wait_ms = 16;
            else if (g_scr == SCR_TRACKS && g_marquee_active) wait_ms = 24;
            else if (is_playing) wait_ms = low_power_dim ? 65 : 30;
            else if (g_dl_stats.has_active) wait_ms = 60;
            else if (!platform_dir_is_held() && !g_api_busy_works) wait_ms = 100;
            if (kk_ms > 0) {
                /* sleep exactly until the next animation frame is due, so the period stays even */
                int due = kk_ms - (int)(bp_now_ms() - g_kk_frame_ms);
                if (due < 1) due = 1;
                if (due < wait_ms) wait_ms = due;
            }
            /* idle on the works page: rasterise upcoming titles now instead of on the next key press */
            if (g_scr == SCR_WORKS && !g_menu_open && !g_modal_open && !g_qpick_open && !opt_popup_is_open() &&
                !platform_dir_is_held() && kk_prewarm_works() && wait_ms > 4)
                wait_ms = 4;
            platform_idle_wait(wait_ms); /* Returns early on any button press */
        }
    }

    EngineAudioInfo exit_ai;
    engine_get_audio_info(&exit_ai);
    int exit_was_bt = (exit_ai.out_route == ENGINE_ROUTE_BT);
    resume_capture_current(1);
    engine_shutdown();
    if (exit_was_bt) usleep(80000);
    set_bluealsa_bg_yield(0);

    ctl_fifo_stop();
    set_dim_mode_with_eq(0);
    platform_shutdown();

    dl_shutdown();

    pthread_mutex_lock(&g_amu);
    g_api_quit = 1;
    pthread_cond_broadcast(&g_acv);
    pthread_mutex_unlock(&g_amu);
    pthread_join(g_api_thr, NULL);

    kk_tex_free();
    cover_shutdown();

    kikoeru_work_page_free(&g_works);
    kikoeru_work_page_free(&g_res_works);
    kikoeru_track_tree_free(&g_tree);
    kikoeru_track_tree_free(&g_res_tracks);
    kikoeru_lyric_list_free(&g_now_lrc);
    kikoeru_lyric_list_free(&g_res_lrc);
    free(g_queue);

    ui_final_shutdown();
    if (g_want_poweroff) {
        platform_system_poweroff();
    }
    return 0;
}
