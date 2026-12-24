#ifndef HID_DESC_H
#define HID_DESC_H

#include <stddef.h>
#include <stdint.h>

/*
 * Composite Bluetooth Classic HID Report Descriptor:
 *   Report ID 1: Standard Gamepad (10 bytes total: 1 ID + 2 buttons + 1 hat/pad + 4 axes + 2 triggers)
 *   Report ID 2: Standard 6KRO Keyboard (9 bytes total: 1 ID + 1 modifiers + 1 reserved + 6 keys)
 *   Report ID 3: Consumer Control Media Remote (3 bytes total: 1 ID + 2 bytes 16-bit usage)
 */

#define HID_RPT_ID_GAMEPAD   1u
#define HID_RPT_ID_KEYBOARD  2u
#define HID_RPT_ID_CONSUMER  3u

#define HID_RPT_LEN_GAMEPAD  10u
#define HID_RPT_LEN_KEYBOARD 9u
#define HID_RPT_LEN_CONSUMER 3u
#define HID_RPT_MAX_LEN      12u

#define HID_DEFAULT_VID      0x1D6Bu
#define HID_DEFAULT_PID      0x0107u

const uint8_t *hid_report_descriptor(size_t *out_len);
size_t         hid_report_len(uint8_t report_id);

/* Builds Bluetooth HID 1.1 SDP XML service record embedding the composite HID descriptor.
 * Returns length written (excluding NUL), or 0 if buffer is too small. */
size_t hid_sdp_build_xml(const char *service_name, uint16_t vid, uint16_t pid,
                         char *out, size_t cap);

#endif
