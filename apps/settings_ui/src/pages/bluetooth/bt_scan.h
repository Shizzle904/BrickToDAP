#ifndef BT_SCAN_H
#define BT_SCAN_H

#define BT_MAX_DEVICES 24

typedef struct {
    char mac[24];
    char name[64];
    int  paired;
    int  trusted;
    int  connected;
    int  is_audio;
    int  has_link_key;
} BtDevItem;

typedef struct {
    BtDevItem items[BT_MAX_DEVICES];
    int       count;
    int       scanning;
    int       busy;
    int       connecting;
    char      status_msg[96];
} BtScanState;

void bt_scan_init(void);
void bt_scan_shutdown(void);

void bt_scan_refresh_async(void);
void bt_scan_start_discovery(void);
void bt_scan_stop_discovery(void);
void bt_scan_connect_async(const char *mac, const char *name);
void bt_scan_disconnect_async(const char *mac, const char *name);
void bt_scan_remove_async(const char *mac, const char *name);

void bt_scan_get_state(BtScanState *out);

#endif /* BT_SCAN_H */
