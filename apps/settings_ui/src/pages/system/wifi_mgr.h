#ifndef BT_WIFI_MGR_H
#define BT_WIFI_MGR_H

#include <stdint.h>

#define BT_MAX_WIFI_APS 24

typedef enum {
    BT_WIFI_SEC_OPEN = 0,
    BT_WIFI_SEC_WPA2,
    BT_WIFI_SEC_WPA2_WPA3,   /* Transition mode: PSK + SAE, connectable via WPA2-PSK */
    BT_WIFI_SEC_WPA3_ONLY,   /* Pure SAE / Wi-Fi 7: unsupported on XR829 / wpa_supplicant 2.6 */
    BT_WIFI_SEC_EAP,         /* Enterprise 802.1X: unsupported in simple PSK flow */
    BT_WIFI_SEC_WEP
} BtWifiSec;

typedef enum {
    BT_WIFI_IDLE = 0,
    BT_WIFI_ENABLING,
    BT_WIFI_DISABLING,
    BT_WIFI_SCANNING,
    BT_WIFI_CONNECTING,
    BT_WIFI_AUTHENTICATING,
    BT_WIFI_OBTAINING_IP,
    BT_WIFI_CONNECTED,
    BT_WIFI_FAILED
} BtWifiPhase;

typedef enum {
    BT_WIFI_ERR_NONE = 0,
    BT_WIFI_ERR_UNSUPPORTED_WPA3,
    BT_WIFI_ERR_UNSUPPORTED_EAP,
    BT_WIFI_ERR_PMF_REQUIRED,
    BT_WIFI_ERR_WRONG_PASSWORD,
    BT_WIFI_ERR_ASSOC_REJECTED,
    BT_WIFI_ERR_NOT_FOUND,
    BT_WIFI_ERR_DHCP_TIMEOUT,
    BT_WIFI_ERR_TIMEOUT,
    BT_WIFI_ERR_CANCELLED,
    BT_WIFI_ERR_DAEMON
} BtWifiErr;

typedef enum {
    BT_WIFI_EV_NONE = 0,
    BT_WIFI_EV_ENABLED,
    BT_WIFI_EV_DISABLED,
    BT_WIFI_EV_CONNECTED,
    BT_WIFI_EV_DISCONNECTED,
    BT_WIFI_EV_FAILED,
    BT_WIFI_EV_SCAN_DONE,
    BT_WIFI_EV_FORGOT
} BtWifiEventKind;

typedef struct {
    int  enabled;
    int  connected;
    int  rssi;
    int  freq;
    char ssid[64];
    char ip[32];
    char state[32];
} BtWifiStatus;

typedef struct {
    char      ssid[64];
    int       rssi;
    int       freq;
    int       secured;
    BtWifiSec sec;
    int       pmf_required;
    int       saved;
    int       saved_id;
    int       connected;
} BtWifiAp;

typedef struct {
    BtWifiStatus    status;
    BtWifiPhase     phase;
    BtWifiErr       last_err;
    char            target_ssid[64];
    int             scanning;
    BtWifiAp        aps[BT_MAX_WIFI_APS];
    int             ap_count;
    uint32_t        state_seq;
    uint32_t        event_seq;
    BtWifiEventKind event_kind;
    BtWifiErr       event_err;
    char            event_ssid[64];
    char            event_ip[32];
} BtWifiSnapshot;

/* Lifecycle & non-blocking snapshot */
void wifi_mgr_init(void);
void wifi_mgr_shutdown(void);
void wifi_mgr_get_snapshot(BtWifiSnapshot *out);

/* Async commands (never block the UI thread) */
void wifi_mgr_refresh_async(void);
void wifi_mgr_set_enabled_async(int enabled);
void wifi_mgr_scan_async(void);
void wifi_mgr_connect_async(const char *ssid, const char *psk, int saved_id,
                            BtWifiSec sec, int pmf_required);
void wifi_mgr_forget_async(int saved_id, const char *ssid);
void wifi_mgr_cancel_async(void);

/* Pure helpers exported for host unit tests */
void wifi_parse_ap_flags(const char *flags, BtWifiSec *out_sec,
                         int *out_pmf_req, int *out_secured);
int  wifi_parse_rsn_ie(const char *ie_hex, BtWifiSec *out_sec,
                       int *out_pmf_req, int *out_secured);

/* Legacy non-blocking status read (reads snapshot) */
void wifi_get_status(BtWifiStatus *out);

#endif /* BT_WIFI_MGR_H */
