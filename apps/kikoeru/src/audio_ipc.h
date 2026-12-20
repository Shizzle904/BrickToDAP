#ifndef AUDIO_IPC_H
#define AUDIO_IPC_H

#include "brick_ipc.h"
#include "brick_audio.h"
#include "os_engine.h"
#include <stdint.h>

#define AUDIO_IPC_MAX_RATES   16
#define AUDIO_IPC_MAX_ALTSETS 8

typedef struct {
    int          altset;
    char         format[48];
    int          channels;
    int          rates[AUDIO_IPC_MAX_RATES];
    int          num_rates;
    int          max_rate;
    int          bit_depth;
} AudioDacAltset;

typedef struct {
    int            valid;
    int            card_index;
    char           card_name[96];
    char           usbid[32];
    char           mixer_name[64];
    int            sys_vol;
    int            muted;
    double         db_min;
    double         db_max;
    double         db_cur;
    int            active_rate;
    int            active_bits;
    char           active_fmt[32];
    int            hw_active;
    int            raw_usbdsd_avail;
    int            raw_usbdsd_subslot;
    uint32_t       fmt_mask;
    int            max_native_dsd_osr;
    AudioDacAltset altsets[AUDIO_IPC_MAX_ALTSETS];
    int            num_altsets;
} AudioDacDetail;

typedef struct {
    /* USB DAC state (/tmp/usbaudio_state.json + procfs) */
    int          usb_daemon_alive;
    int          usb_connected;
    int          usbdsd_locked;
    int          usb_card;
    char         usb_card_name[128];
    int          usb_sys_vol;
    int          usb_muted;
    int          usb_hp_plugged;
    int          usb_supported_rates[AUDIO_IPC_MAX_RATES];
    int          usb_num_rates;
    uint32_t     usb_dac_fmt_mask;
    int          usb_max_native_dsd_osr;
    int          usb_hw_rate;
    int          usb_hw_bits;
    char         usb_hw_dsd_mode[16];

    /* Bluetooth Audio state (/tmp/btaudio_state.json) */
    int          bt_daemon_alive;
    int          bt_connected;
    int          bt_stream_running;
    char         bt_mac[24];
    char         bt_name[96];
    char         bt_codec[32];
    int          bt_sample_rate;
    int          bt_bit_depth;
    int          bt_vol_pct;
    BiBtPairedDev bt_paired[BI_BT_MAX_PAIRED];
    int          bt_paired_count;

    /* Active Route Arbitration (/tmp/audio_route) */
    BiAudioRoute active_route;
    int          manual_override;
    BiAudioRoute manual_route;

    /* EQ summary */
    int          usb_eq_enabled;
    int          builtin_eq_enabled;
    int          bt_eq_enabled;
} AudioLinkState;

int  audio_ipc_poll(int force);
void audio_ipc_get_state(AudioLinkState *out);
int  audio_ipc_query_dac_detail(int card_index, AudioDacDetail *out);

int  audio_ipc_set_route_mode(int manual_override, BiAudioRoute route);
int  audio_ipc_bt_toggle_connect(void);
int  audio_ipc_bt_switch_mac(const char *mac);
int  audio_ipc_bt_set_codec(int idx);

#endif
