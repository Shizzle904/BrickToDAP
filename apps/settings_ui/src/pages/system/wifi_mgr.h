#ifndef BT_WIFI_MGR_H
#define BT_WIFI_MGR_H

#define BT_MAX_WIFI_APS 24

typedef struct {
    int  enabled;
    int  connected;
    char ssid[64];
    char ip[32];
    char state[32];
} BtWifiStatus;

typedef struct {
    char ssid[64];
    int  rssi;
    int  secured;
} BtWifiAp;

void wifi_get_status(BtWifiStatus *out);
int  wifi_set_enabled(int enabled);
int  wifi_scan(BtWifiAp *out, int max_n);
int  wifi_connect(const char *ssid, const char *psk);

#endif /* BT_WIFI_MGR_H */
