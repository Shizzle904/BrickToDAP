#ifndef PAD_BT_RSSI_H
#define PAD_BT_RSSI_H

#include <stddef.h>
#include <stdint.h>

/* HCI Read_RSSI for the link to mac ("AA:BB:CC:DD:EE:FF"). 0 and *db set on success.
 * On a classic link the value is in dB relative to the controller's preferred range, not dBm. */
int bt_rssi_read(const char *mac, int *db);

/* Parses a Command Complete event for that command on that handle (host-testable). */
int bt_rssi_parse(const uint8_t *ev, size_t len, uint16_t handle, int *db);

#endif
