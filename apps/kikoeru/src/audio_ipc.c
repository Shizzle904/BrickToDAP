#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "audio_ipc.h"
#include "os_usb_dsd.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

static AudioLinkState    g_state;
static BiFileCache       g_usb_cache;
static BiFileCache       g_bt_cache;
static BiFileCache       g_route_cache;
static BiUsbAudioState   g_raw_usb;
static BiBtState         g_raw_bt;
static BiAudioRouteState g_raw_route;
static int               g_raw_usb_ok = 0;
static int               g_raw_bt_ok = 0;
static int               g_raw_route_ok = 0;
static uint64_t          g_last_poll_ms = 0;
static uint64_t          g_last_eq_poll_ms = 0;
static int            g_probed_card = -1;
static int            g_cached_rates[AUDIO_IPC_MAX_RATES];
static int            g_cached_num_rates = 0;
static uint32_t       g_cached_fmt_mask = 0;
static int            g_cached_max_dsd_osr = 0;

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void trim_ws(char *s) {
    size_t l = strlen(s);
    while (l > 0 && (s[l - 1] == '\n' || s[l - 1] == '\r' || s[l - 1] == ' ' || s[l - 1] == '\t')) {
        s[--l] = '\0';
    }
}

static void add_unique_rate(int *rates, int *count, int max_rates, int r) {
    if (r < 8000 || r > 768000) return;
    for (int i = 0; i < *count; i++) {
        if (rates[i] == r) return;
    }
    if (*count < max_rates) rates[(*count)++] = r;
}

static int infer_bit_depth_from_fmt(const char *fmt) {
    if (!fmt) return 0;
    if (strstr(fmt, "32") || strstr(fmt, "FLOAT")) return 32;
    if (strstr(fmt, "24")) return 24;
    if (strstr(fmt, "16")) return 16;
    if (strstr(fmt, "8"))  return 8;
    return 0;
}

static int parse_stream0_caps(int card_index, AudioDacDetail *det) {
    if (card_index < 0) return -1;
    char path[96];
    snprintf(path, sizeof(path), "/proc/asound/card%d/stream0", card_index);
    FILE *fp = fopen(path, "r");
    if (!fp) return -1;

    char line[256];
    int in_playback = 0;
    AudioDacAltset *cur = NULL;
    int all_rates[AUDIO_IPC_MAX_RATES];
    int all_num_rates = 0;
    uint32_t fmt_mask = 0;
    int max_pcm_rate = 0;

    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "Playback:", 9) == 0) { in_playback = 1; cur = NULL; continue; }
        if (strncmp(line, "Capture:", 8) == 0)  { in_playback = 0; cur = NULL; continue; }
        if (!in_playback) continue;

        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        trim_ws(p);
        if (!*p) continue;

        if (strncmp(p, "Altset ", 7) == 0) {
            if (det && det->num_altsets < AUDIO_IPC_MAX_ALTSETS) {
                cur = &det->altsets[det->num_altsets++];
                memset(cur, 0, sizeof(*cur));
                cur->altset = atoi(p + 7);
            } else {
                cur = NULL;
            }
        } else if (strncmp(p, "Format:", 7) == 0) {
            char *v = p + 7;
            while (*v == ' ' || *v == '\t') v++;
            if (cur) {
                snprintf(cur->format, sizeof(cur->format), "%s", v);
                cur->bit_depth = infer_bit_depth_from_fmt(v);
            }
            if (strstr(v, "DSD_U32_BE"))      fmt_mask |= OS_DAC_FMT_DSD_U32_BE;
            else if (strstr(v, "DSD_U32_LE")) fmt_mask |= OS_DAC_FMT_DSD_U32_LE;
            else if (strstr(v, "DSD_U32"))    fmt_mask |= OS_DAC_FMT_DSD_U32_LE;
            else if (strstr(v, "DSD_U16_BE")) fmt_mask |= OS_DAC_FMT_DSD_U16_BE;
            else if (strstr(v, "DSD_U16_LE") || strstr(v, "DSD_U16")) fmt_mask |= OS_DAC_FMT_DSD_U16_LE;
            else if (strstr(v, "DSD_U8"))     fmt_mask |= OS_DAC_FMT_DSD_U8;
            else if (strstr(v, "S32") || strstr(v, "FLOAT")) fmt_mask |= OS_DAC_FMT_S32;
            else if (strstr(v, "S24"))        fmt_mask |= OS_DAC_FMT_S24;
            else if (strstr(v, "S16"))        fmt_mask |= OS_DAC_FMT_S16;
        } else if (strncmp(p, "Channels:", 9) == 0) {
            if (cur) cur->channels = atoi(p + 9);
        } else if (strncmp(p, "Rates:", 6) == 0) {
            char *q = p + 6;
            while (*q) {
                if (isdigit((unsigned char)*q)) {
                    int r = (int)strtol(q, &q, 10);
                    add_unique_rate(all_rates, &all_num_rates, AUDIO_IPC_MAX_RATES, r);
                    if (r > max_pcm_rate) max_pcm_rate = r;
                    if (cur) {
                        add_unique_rate(cur->rates, &cur->num_rates, AUDIO_IPC_MAX_RATES, r);
                        if (r > cur->max_rate) cur->max_rate = r;
                    }
                } else {
                    q++;
                }
            }
        }
    }
    fclose(fp);

    /* Probe raw UAC2 Native DSD via usbdevfs descriptor inspection */
    OsUsbDsdDesc udesc;
    int raw_dsd = os_usb_dsd_probe(card_index, &udesc);
    if (raw_dsd && udesc.valid) {
        fmt_mask |= ((udesc.subslot_size == 4) ? OS_DAC_FMT_DSD_U32_BE : OS_DAC_FMT_DSD_U16_BE) |
                    OS_DAC_FMT_DSD_USBRAW;
    }

    int max_osr = 0;
    if (fmt_mask & OS_DAC_FMT_NATIVE_DSD_MASK) {
        if (raw_dsd && max_pcm_rate >= 352800) max_osr = 256;
        else if (max_pcm_rate >= 176400)       max_osr = 128;
        else                                   max_osr = 64;
    } else if (fmt_mask & (OS_DAC_FMT_S32 | OS_DAC_FMT_S24)) {
        if (max_pcm_rate >= 352800)      max_osr = 128;
        else if (max_pcm_rate >= 176400) max_osr = 64;
    }

    if (det) {
        det->fmt_mask = fmt_mask;
        det->max_native_dsd_osr = max_osr;
        det->raw_usbdsd_avail = raw_dsd ? 1 : 0;
        det->raw_usbdsd_subslot = (raw_dsd && udesc.valid) ? udesc.subslot_size : 0;
    }

    if (card_index == g_probed_card || g_probed_card < 0) {
        g_probed_card = card_index;
        g_cached_num_rates = all_num_rates;
        for (int i = 0; i < all_num_rates; i++) g_cached_rates[i] = all_rates[i];
        g_cached_fmt_mask = fmt_mask;
        g_cached_max_dsd_osr = max_osr;
    }
    return 0;
}

static void read_hw_params(int card_index, int *out_rate, int *out_bits, char *out_fmt, size_t fmt_sz,
                           char *out_dsd_mode, size_t dsd_sz) {
    if (out_rate) *out_rate = 0;
    if (out_bits) *out_bits = 0;
    if (out_fmt && fmt_sz > 0) out_fmt[0] = '\0';
    if (out_dsd_mode && dsd_sz > 0) out_dsd_mode[0] = '\0';
    if (card_index < 0) return;

    char path[96];
    snprintf(path, sizeof(path), "/proc/asound/card%d/pcm0p/sub0/hw_params", card_index);
    FILE *fp = fopen(path, "r");
    if (!fp) return;
    char line[128];
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "closed", 6) == 0) break;
        if (strncmp(line, "format:", 7) == 0) {
            char *v = line + 7;
            while (*v == ' ' || *v == '\t') v++;
            trim_ws(v);
            if (out_fmt && fmt_sz > 0) snprintf(out_fmt, fmt_sz, "%s", v);
            if (out_bits) *out_bits = infer_bit_depth_from_fmt(v);
            if (out_dsd_mode && dsd_sz > 0) {
                if (strstr(v, "DSD")) snprintf(out_dsd_mode, dsd_sz, "Native");
            }
        } else if (strncmp(line, "rate:", 5) == 0) {
            int r = atoi(line + 5);
            if (out_rate && r > 0) *out_rate = r;
        }
    }
    fclose(fp);
}

static int infer_bt_bit_depth(const char *codec) {
    if (!codec || !codec[0]) return 16;
    if (strcasestr(codec, "LDAC") != NULL ||
        strcasestr(codec, "APTX_HD") != NULL ||
        strcasestr(codec, "APTX-HD") != NULL ||
        strcasestr(codec, "HD") != NULL) {
        return 24;
    }
    return 16;
}

int audio_ipc_poll(int force) {
    uint64_t now = mono_ms();
    if (!force && g_last_poll_ms != 0 && (now - g_last_poll_ms) < 250ULL) {
        return 0;
    }
    g_last_poll_ms = now;

    if (force) {
        memset(&g_usb_cache, 0, sizeof(g_usb_cache));
        memset(&g_bt_cache, 0, sizeof(g_bt_cache));
        memset(&g_route_cache, 0, sizeof(g_route_cache));
    }

    int usb_rc = bi_usbaudio_state_read(&g_raw_usb, &g_usb_cache);
    if (usb_rc == 0) {
        g_raw_usb_ok = 1;
    } else if (usb_rc < 0) {
        memset(&g_raw_usb, 0, sizeof(g_raw_usb));
        g_raw_usb.card_index = -1;
        g_raw_usb_ok = 0;
    }

    int bt_rc = bi_bt_state_read(&g_raw_bt, &g_bt_cache);
    if (bt_rc == 0) {
        g_raw_bt_ok = 1;
    } else if (bt_rc < 0) {
        memset(&g_raw_bt, 0, sizeof(g_raw_bt));
        g_raw_bt_ok = 0;
    }

    int rt_rc = bi_audio_route_read(&g_raw_route, &g_route_cache);
    if (rt_rc == 0) {
        g_raw_route_ok = 1;
    } else if (rt_rc < 0) {
        memset(&g_raw_route, 0, sizeof(g_raw_route));
        g_raw_route_ok = 0;
    }

    int usb_ok = g_raw_usb_ok;
    int bt_ok  = g_raw_bt_ok;
    int rt_ok  = g_raw_route_ok;

    g_state.usb_daemon_alive = usb_ok ? g_raw_usb.daemon_running : 0;
    g_state.usb_connected    = (usb_ok && g_raw_usb.daemon_running && g_raw_usb.connected) ? 1 : 0;
    g_state.usbdsd_locked    = usb_ok ? g_raw_usb.usbdsd_locked : 0;
    g_state.usb_card         = usb_ok ? g_raw_usb.card_index : -1;
    snprintf(g_state.usb_card_name, sizeof(g_state.usb_card_name), "%s",
             usb_ok ? g_raw_usb.card_name : "");
    g_state.usb_sys_vol      = usb_ok ? g_raw_usb.sys_vol : 100;
    g_state.usb_muted        = usb_ok ? g_raw_usb.muted : 0;
    g_state.usb_hp_plugged   = usb_ok ? g_raw_usb.hp_plugged : 0;

    if (g_state.usb_connected && g_state.usb_card >= 0) {
        if (g_probed_card != g_state.usb_card || force) {
            g_probed_card = -1;
            parse_stream0_caps(g_state.usb_card, NULL);
        }
        g_state.usb_num_rates = g_cached_num_rates;
        for (int i = 0; i < g_cached_num_rates && i < AUDIO_IPC_MAX_RATES; i++) {
            g_state.usb_supported_rates[i] = g_cached_rates[i];
        }
        g_state.usb_dac_fmt_mask       = g_cached_fmt_mask;
        g_state.usb_max_native_dsd_osr = g_cached_max_dsd_osr;
        read_hw_params(g_state.usb_card, &g_state.usb_hw_rate, &g_state.usb_hw_bits,
                       NULL, 0, g_state.usb_hw_dsd_mode, sizeof(g_state.usb_hw_dsd_mode));
    } else {
        g_probed_card = -1;
        g_cached_num_rates = 0;
        g_cached_fmt_mask = 0;
        g_cached_max_dsd_osr = 0;
        g_state.usb_num_rates = 0;
        g_state.usb_dac_fmt_mask = 0;
        g_state.usb_max_native_dsd_osr = 0;
        g_state.usb_hw_rate = 0;
        g_state.usb_hw_bits = 0;
        g_state.usb_hw_dsd_mode[0] = '\0';
    }

    g_state.bt_daemon_alive   = bt_ok ? g_raw_bt.daemon_running : 0;
    g_state.bt_connected      = (bt_ok && g_raw_bt.daemon_running && g_raw_bt.connected) ? 1 : 0;
    g_state.bt_stream_running = bt_ok ? g_raw_bt.stream_running : 0;
    snprintf(g_state.bt_mac, sizeof(g_state.bt_mac), "%s", bt_ok ? g_raw_bt.dev_mac : "");
    snprintf(g_state.bt_name, sizeof(g_state.bt_name), "%s", bt_ok ? g_raw_bt.dev_name : "");
    snprintf(g_state.bt_codec, sizeof(g_state.bt_codec), "%s", bt_ok ? g_raw_bt.active_codec : "");
    g_state.bt_sample_rate    = (bt_ok && g_raw_bt.sample_rate > 0) ? g_raw_bt.sample_rate : 48000;
    g_state.bt_bit_depth      = infer_bt_bit_depth(g_state.bt_codec);
    g_state.bt_vol_pct        = bt_ok ? g_raw_bt.vol_pct : 100;
    g_state.bt_paired_count   = bt_ok ? g_raw_bt.paired_count : 0;
    if (g_state.bt_paired_count > BI_BT_MAX_PAIRED) g_state.bt_paired_count = BI_BT_MAX_PAIRED;
    for (int i = 0; i < g_state.bt_paired_count; i++) {
        g_state.bt_paired[i] = g_raw_bt.paired[i];
    }

    if (rt_ok) {
        g_state.active_route    = g_raw_route.effective;
        g_state.manual_override = g_raw_route.manual_override;
        g_state.manual_route    = g_raw_route.manual_route;
    } else {
        g_state.manual_override = 0;
        g_state.manual_route    = BI_ROUTE_BUILTIN;
        if (g_state.usb_connected)     g_state.active_route = BI_ROUTE_USB;
        else if (g_state.bt_connected) g_state.active_route = BI_ROUTE_BT;
        else                           g_state.active_route = BI_ROUTE_BUILTIN;
    }

    /* Update EQ enabled flags throttled to 1 Hz (or forced) */
    if (force || g_last_eq_poll_ms == 0 || (now - g_last_eq_poll_ms) >= 1000ULL) {
        g_last_eq_poll_ms = now;
        int eq_en = 0;
        if (bi_common_eq_get_summary(BI_EQ_TGT_USB, &eq_en, NULL, 0, NULL, 0, 1) == 0) {
            g_state.usb_eq_enabled = eq_en;
        } else {
            g_state.usb_eq_enabled = usb_ok ? g_raw_usb.eq_enabled : 0;
        }
        if (bi_common_eq_get_summary(BI_EQ_TGT_BUILTIN, &eq_en, NULL, 0, NULL, 0, 1) == 0) {
            g_state.builtin_eq_enabled = eq_en;
        }
        if (bi_common_eq_get_summary(BI_EQ_TGT_BT, &eq_en, NULL, 0, NULL, 0, 1) == 0) {
            g_state.bt_eq_enabled = eq_en;
        }
    }

    return 0;
}

void audio_ipc_get_state(AudioLinkState *out) {
    if (!out) return;
    audio_ipc_poll(0);
    *out = g_state;
}

int audio_ipc_query_dac_detail(int card_index, AudioDacDetail *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    out->card_index = -1;
    if (card_index < 0) return -1;

    audio_ipc_poll(0);
    out->valid = 1;
    out->card_index = card_index;
    snprintf(out->card_name, sizeof(out->card_name), "%.95s",
             g_state.usb_card_name[0] ? g_state.usb_card_name : "USB Audio DAC");
    out->sys_vol = g_state.usb_sys_vol;
    out->muted   = g_state.usb_muted;

    char path[96];
    snprintf(path, sizeof(path), "/proc/asound/card%d/usbid", card_index);
    FILE *fp = fopen(path, "r");
    if (fp) {
        if (fgets(out->usbid, (int)sizeof(out->usbid), fp)) trim_ws(out->usbid);
        fclose(fp);
    }

    (void)parse_stream0_caps(card_index, out);
    read_hw_params(card_index, &out->active_rate, &out->active_bits,
                   out->active_fmt, sizeof(out->active_fmt), NULL, 0);
    out->hw_active = (out->active_rate > 0) ? 1 : 0;
    return 0;
}

int audio_ipc_set_route_mode(int manual_override, BiAudioRoute route) {
    int rc = bi_common_route_set(manual_override, route);
    audio_ipc_poll(1);
    return rc;
}

int audio_ipc_bt_toggle_connect(void) {
    int rc = bi_common_bt_toggle_connect();
    audio_ipc_poll(1);
    return rc;
}

int audio_ipc_bt_switch_mac(const char *mac) {
    int rc = bi_common_bt_switch_mac(mac);
    audio_ipc_poll(1);
    return rc;
}

int audio_ipc_bt_set_codec(int idx) {
    int rc = bi_common_bt_set_codec(idx);
    audio_ipc_poll(1);
    return rc;
}
