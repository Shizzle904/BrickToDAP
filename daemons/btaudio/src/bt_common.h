#ifndef BT_COMMON_H
#define BT_COMMON_H

#include <stddef.h>

#define BTAUDIO_STATE_PATH     "/tmp/btaudio_state.json"
#define BTAUDIO_RELOAD_PATH    "/tmp/btaudio_reload"
#define BTAUDIO_CMD_PATH       "/tmp/btaudio_cmd"
#define BTAUDIO_ARGS_ENV_PATH  "/tmp/btaudio_args.env"
#define BTAUDIO_DAEMON_LOG     "/tmp/btaudio_daemon.log"
#define BTAUDIO_BLUEALSA_LOG   "/tmp/btaudio_bluealsa.log"
#define BTAUDIO_RT_CLI         "/tmp/btaudio_rt/bluealsa-cli"
#define BTAUDIO_BOOT_SCRIPT    "/mnt/SDCARD/System/starts/btaudio_boot.sh"
#define BTAUDIO_A2DP_SINK_UUID "0000110b-0000-1000-8000-00805f9b34fb"
#define BTAUDIO_DEFAULT_LAST_MAC_PATH "/mnt/SDCARD/System/bricktodap/daemons/btaudio/last_mac"

typedef enum {
    POLICY_AUTO_HD = 0,
    POLICY_PREFER_LDAC,
    POLICY_PREFER_APTX_HD,
    POLICY_PREFER_APTX,
    POLICY_PREFER_AAC,
    POLICY_FORCE_SBC_XQ,
    POLICY_COUNT
} BtCodecPolicy;

typedef enum {
    LDAC_QUAL_STANDARD = 0, /* 660 kbps (recommended for 1.5M UART) */
    LDAC_QUAL_HIGH,         /* 990 kbps (near 1.5M UART ceiling) */
    LDAC_QUAL_MOBILE,       /* 330 kbps (max stability) */
    LDAC_QUAL_COUNT
} BtLdacQuality;

typedef enum {
    LDAC_RATE_96K = 0,      /* 96 kHz / 24-bit (recommended for SonataBrick oversampling) */
    LDAC_RATE_88K2,         /* 88.2 kHz / 24-bit (exact 2x of 44.1 kHz) */
    LDAC_RATE_48K,          /* 48 kHz / 24-bit */
    LDAC_RATE_44K1,         /* 44.1 kHz / 24-bit */
    LDAC_RATE_AUTO,         /* Follow default A2DP negotiation */
    LDAC_RATE_COUNT
} BtLdacRate;

typedef enum {
    SBC_QUAL_XQPLUS = 0,    /* 551 kbps */
    SBC_QUAL_XQ,            /* 452 kbps */
    SBC_QUAL_HIGH,          /* 328 kbps */
    SBC_QUAL_COUNT
} BtSbcQuality;

typedef struct {
    int hook_enabled;       /* Default 1 */
    int codec_policy;       /* BtCodecPolicy */
    int ldac_quality;       /* BtLdacQuality */
    int ldac_rate;          /* BtLdacRate */
    int ldac_abr;           /* Default 1 */
    int sbc_quality;        /* BtSbcQuality */
    int aac_afterburner;    /* Default 1 */
    int a2dp_volume;        /* Default 1 */
    int hfp_battery;        /* Default 0 (opt-in experimental HFP headset battery) */
    int silence_printk;     /* Default 1 */
    int cpu_floor_mhz;      /* 0, 600, 816, 1008 */
} BtSettings;

#define BT_MAX_AVAIL_CODECS 8
#define BT_MAX_PAIRED 8

typedef struct {
    char mac[24];
    char name[64];
    int  connected;
} BtPairedDev;

typedef struct {
    int  daemon_running;
    int  daemon_pid;
    int  daemon_rss_kb;
    int  hook_active;
    int  bluealsa_running;
    int  bluealsa_pid;
    char bluealsa_version[48];
    char bluealsa_codecs[128];

    int  bt_rfkill;
    int  hci0_up;
    char bt_chip[48];
    char bt_lmp[32];
    char acl_mtu[32];
    int  uart_baud;
    int  uart_clk_mhz;

    int  connected;
    int  stream_running;
    int  preview_playing;
    char dev_mac[24];
    char dev_name[96];
    char pcm_path[160];
    char active_codec[32];
    char avail_codecs[BT_MAX_AVAIL_CODECS][24];
    int  avail_codec_count;
    char format[24];
    int  sample_rate;
    int  channels;
    int  delay_tenth_ms;
    int  vol_l;
    int  vol_r;
    int  soft_volume;
    int  bat_pct;           /* -1 = unavailable, 0..100 = headset battery percentage */

    int  wifi_up;
    int  cpu_mhz;
    int  printk_silenced;
    char last_action[96];
    BtPairedDev paired[BT_MAX_PAIRED];
    int  paired_count;
} BtSnapshot;

void bt_settings_default(BtSettings *s);
int  bt_settings_load(const char *path, BtSettings *s);
int  bt_settings_save(const char *path, const BtSettings *s);
int  bt_write_args_env(const BtSettings *s);

const char *bt_policy_label(int policy);
const char *bt_policy_short(int policy);
const char *bt_ldac_qual_arg(int q);
const char *bt_ldac_qual_label(int q);
int         bt_ldac_rate_hz(int r);
const char *bt_ldac_rate_hex(int r);
const char *bt_ldac_rate_label(int r);
const char *bt_ldac_rate_short(int r);
const char *bt_sbc_qual_arg(int q);
const char *bt_sbc_qual_label(int q);

int  bt_snapshot_write_json(const char *path, const BtSnapshot *st);
int  bt_snapshot_read_json(const char *path, BtSnapshot *st);

/* Shared OS/string utilities (consolidated across UI, ctrl, scan, daemon) */
void bt_trim_ws(char *s);
int  bt_write_file_atomic(const char *path, const char *data, size_t len);
int  bt_hook_is_active(void);
int  bt_find_pid_by_comm(const char *target);

/* Shared BT MAC, persistent last_mac, and D-Bus error helpers */
int  bt_is_valid_mac(const char *s);
void bt_normalize_mac(const char *src, char *dst, size_t cap);
int  bt_mac_to_dbus_path(const char *mac, char *out, size_t cap);
int  bt_last_mac_load(const char *path, char *out_mac, size_t cap);
int  bt_last_mac_save_if_changed(const char *path, const char *mac);
void bt_last_mac_clear_if_matching(const char *path, const char *mac);
const char *bt_classify_dbus_error(const char *err_text, int *out_retryable,
                                    int *out_already_conn, int *out_fallback_generic);

#endif
