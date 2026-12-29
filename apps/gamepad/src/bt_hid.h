#ifndef BT_HID_H
#define BT_HID_H

#include "pad_mapper.h"

#include <stddef.h>
#include <stdint.h>

#define BT_HID_MAX_HOSTS 8

/* Bluetooth HIDP transaction types (upper 4 bits of first byte) */
#define HIDP_TRANS_HANDSHAKE     0x00u
#define HIDP_TRANS_HID_CONTROL   0x10u
#define HIDP_TRANS_GET_REPORT    0x40u
#define HIDP_TRANS_SET_REPORT    0x50u
#define HIDP_TRANS_GET_PROTOCOL  0x60u
#define HIDP_TRANS_SET_PROTOCOL  0x70u
#define HIDP_TRANS_GET_IDLE      0x80u
#define HIDP_TRANS_SET_IDLE      0x90u
#define HIDP_TRANS_DATA          0xA0u

#define HIDP_HSHK_SUCCESSFUL     0x00u
#define HIDP_HSHK_ERR_INVALID_ID 0x02u
#define HIDP_HSHK_ERR_UNSUPP     0x03u
#define HIDP_HSHK_ERR_INVALID_P  0x04u

#define HIDP_CTRL_VIRTUAL_UNPLUG 0x05u
#define HIDP_DATA_RTYPE_INPUT    0x01u

typedef enum {
    BT_HID_STOPPED = 0,
    BT_HID_STARTING,
    BT_HID_READY,         /* Listening, waiting for host connection */
    BT_HID_PAIRING,       /* Discoverable pairing window open */
    BT_HID_CONNECTING,    /* Active outgoing reconnect to a paired host */
    BT_HID_CONNECTED,     /* Control + Interrupt L2CAP channels active */
    BT_HID_FAILED
} BtHidState;

typedef struct {
    char mac[18];         /* "AA:BB:CC:DD:EE:FF" */
    char name[64];
} BtPairedHost;

typedef struct {
    BtHidState   state;
    int          error_code;
    char         host_mac[18];
    char         host_name[64];
    int          discoverable;
    int          discoverable_left_s;
    uint32_t     tx_reports;
    uint32_t     tx_dropped;
    BtPairedHost paired[BT_HID_MAX_HOSTS];
    int          paired_count;
} BtHidStatus;

/* Pure protocol helpers (host-testable without Bluetooth hardware or D-Bus). */
size_t bt_hidp_wrap_input(const PadHidPacket *pkt, uint8_t *out, size_t out_cap);

/* Handles a frame received on L2CAP Control Channel (PSM 0x0011).
 * Sets *out_len (0 if no reply required) and *out_unplug=1 on VIRTUAL_CABLE_UNPLUG.
 * Returns 0 on success. */
int bt_hidp_handle_ctrl(const uint8_t *in, size_t in_len,
                        const PadHidPacket last_reports[3],
                        uint8_t *out, size_t out_cap, size_t *out_len,
                        int *out_unplug);

/* Validates "XX:XX:XX:XX:XX:XX" MAC format (returns 1 if valid). */
/* Seconds before automatic reconnect number `attempt` (0-based), -1 = give up. */
int bt_hid_retry_delay_s(int attempt);
/* Whether a link that failed with this errno (0 = closed) should be re-established. */
int bt_hid_drop_is_retryable(int err);
int bt_mac_is_valid(const char *mac);

/* Parses `bluetoothctl paired-devices` / `bluetoothctl devices` stdout into host entries. */
int bt_parse_paired_devices(const char *text, BtPairedHost *out, int max_n);

/* Lifecycle & asynchronous HID server control */
int  bt_hid_start(const char *bt_name);
void bt_hid_stop(void);
void bt_hid_set_notify_fd(int fd);
void bt_hid_status(BtHidStatus *out);
void bt_hid_send_report(const PadHidPacket *pkt);
void bt_hid_set_discoverable(int on, int window_sec);
void bt_hid_connect(const char *mac);
void bt_hid_disconnect(void);
void bt_hid_forget(const char *mac);
void bt_hid_refresh_paired(void);

#endif
