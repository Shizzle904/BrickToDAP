#ifndef AUDIO_CTRL_H
#define AUDIO_CTRL_H

#include "eq_common.h"

#define USBAUDIO_MAX_RATES   16
#define USBAUDIO_MAX_ALTSETS 8

typedef struct {
    int    daemon_running;
    int    daemon_pid;
    int    rss_kb;
    int    boot_autostart;

    int    connected;
    int    card_index;
    char   card_name[128];
    char   mixer_name[64];
    long   hw_min;
    long   hw_max;
    long   hw_cur;
    double db_min;
    double db_max;
    double db_cur;
    int    sys_vol;
    int    muted;
    int    vol_curve;
    int    sw_vol_fallback;
    int    eq_plugin_installed;
    int    asound_hooked;
    int    supported_rates[USBAUDIO_MAX_RATES];
    int    num_supported_rates;
    int    hid_connected;
    char   hid_dev[32];
    char   hid_name[128];
    char   hid_last_key[48];
    int    builtin_card_index;
    int    hp_plugged;
    int    usb_eq_enabled;
    int    builtin_eq_enabled;
    int    builtin_dmix_eq_hooked;
    int    bt_eq_enabled;
    int    bt_eq_hooked;
} AudioSnapshot;

typedef struct {
    int  altset_id;
    char format[32];
    int  bit_depth;
    int  channels;
    int  rates[USBAUDIO_MAX_RATES];
    int  num_rates;
    int  continuous;
    int  rate_min;
    int  rate_max;
} UsbDacAltset;

typedef struct {
    int          valid;
    int          card_index;
    char         card_name[128];
    char         usbid[32];
    char         mixer_name[64];
    double       db_min;
    double       db_max;
    double       db_cur;
    int          sw_vol_fallback;
    int          hw_active;
    char         hw_format[32];
    int          hw_rate;
    int          hw_channels;
    UsbDacAltset altsets[USBAUDIO_MAX_ALTSETS];
    int          num_altsets;
} UsbDacDetail;

void audio_ctrl_init(const char *appdir);
void audio_ctrl_poll(AudioSnapshot *snap);
int  audio_ctrl_reload_settings_if_changed(void);
int  audio_ctrl_select_target_from_active_route(void);
int  audio_ctrl_get_dac_detail(const AudioSnapshot *snap, UsbDacDetail *out);

int  audio_ctrl_daemon_start(void);
int  audio_ctrl_daemon_stop(void);
int  audio_ctrl_install_eq(void);
int  audio_ctrl_uninstall_eq(void);
int  audio_ctrl_set_boot_autostart(int enable);

UsbAudioSettings *audio_ctrl_settings(void);
int               audio_ctrl_get_eq_target(void);
void              audio_ctrl_set_eq_target(int target);
const char       *audio_ctrl_eq_target_label(int target);
void              audio_ctrl_get_target_profile(int target, EqProfile *out);
void              audio_ctrl_set_target_profile(int target, const EqProfile *src);
EqPreset         *audio_ctrl_presets(int *out_count);
const char       *audio_ctrl_active_preset_name(void);
const char       *audio_ctrl_preset_name_for_target(int target);

void audio_ctrl_push_eq_live(void);
int  audio_ctrl_save_settings(void);
int  audio_ctrl_apply_preset(int idx);
int  audio_ctrl_save_custom_preset(int custom_slot_idx);
int  audio_ctrl_reset_custom_preset(int custom_slot_idx);

int  audio_ctrl_read_log_lines(char lines[][160], int max_lines);
void audio_ctrl_clear_log(void);

#endif /* AUDIO_CTRL_H */
