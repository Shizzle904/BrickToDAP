#include "hid_desc.h"

#include <stdio.h>
#include <string.h>

/*
 * USB HID 1.11 composite report descriptor (byte-aligned per report):
 *
 * Report ID 1 (Gamepad, 9 payload bytes):
 *   Byte 0..1 : Buttons 1..16 (16 bits)
 *   Byte 2    : Hat Switch (4 bits, 0..7 = N..NW, 8 = null) + 4 bits const padding
 *   Byte 3..6 : X, Y, Z, Rz (-127..+127, 4 x 8 bits)
 *   Byte 7..8 : Rx (L2), Ry (R2) (0..255, 2 x 8 bits)
 *
 * Report ID 2 (Keyboard, 8 payload bytes):
 *   Byte 0    : Modifiers (0xE0..0xE7, 8 bits)
 *   Byte 1    : Reserved (8 bits const)
 *   Byte 2..7 : 6-key rollover array (0x00..0x73, 6 x 8 bits)
 *
 * Report ID 3 (Consumer Control, 2 payload bytes):
 *   Byte 0..1 : 16-bit Consumer Usage (0x0000..0x029C)
 */
static const uint8_t k_hid_desc[] = {
    /* ---- Report ID 1: Gamepad ---- */
    0x05, 0x01,             /* Usage Page (Generic Desktop) */
    0x09, 0x05,             /* Usage (Game Pad) */
    0xA1, 0x01,             /* Collection (Application) */
    0x85, HID_RPT_ID_GAMEPAD, /* Report ID (1) */

    /* 16 digital buttons -> 2 bytes */
    0x05, 0x09,             /*   Usage Page (Button) */
    0x19, 0x01,             /*   Usage Minimum (Button 1) */
    0x29, 0x10,             /*   Usage Maximum (Button 16) */
    0x15, 0x00,             /*   Logical Minimum (0) */
    0x25, 0x01,             /*   Logical Maximum (1) */
    0x75, 0x01,             /*   Report Size (1) */
    0x95, 0x10,             /*   Report Count (16) */
    0x81, 0x02,             /*   Input (Data, Var, Abs) */

    /* 8-way Hat Switch (4 bits) + 4-bit padding -> 1 byte */
    0x05, 0x01,             /*   Usage Page (Generic Desktop) */
    0x09, 0x39,             /*   Usage (Hat switch) */
    0x15, 0x00,             /*   Logical Minimum (0) */
    0x25, 0x07,             /*   Logical Maximum (7) */
    0x35, 0x00,             /*   Physical Minimum (0) */
    0x46, 0x3B, 0x01,       /*   Physical Maximum (315) */
    0x65, 0x14,             /*   Unit (Eng Rot: Angular Pos) */
    0x75, 0x04,             /*   Report Size (4) */
    0x95, 0x01,             /*   Report Count (1) */
    0x81, 0x42,             /*   Input (Data, Var, Abs, Null) */
    0x35, 0x00,             /*   Physical Minimum (0) -- reset global physical extents */
    0x45, 0x00,             /*   Physical Maximum (0) */
    0x65, 0x00,             /*   Unit (None) */
    0x75, 0x04,             /*   Report Size (4) */
    0x95, 0x01,             /*   Report Count (1) */
    0x81, 0x03,             /*   Input (Const, Var, Abs) */

    /* 4 signed 8-bit axes: X, Y, Z, Rz (-127..127) -> 4 bytes */
    0x05, 0x01,             /*   Usage Page (Generic Desktop) */
    0x09, 0x30,             /*   Usage (X) */
    0x09, 0x31,             /*   Usage (Y) */
    0x09, 0x32,             /*   Usage (Z) */
    0x09, 0x35,             /*   Usage (Rz) */
    0x15, 0x81,             /*   Logical Minimum (-127) */
    0x25, 0x7F,             /*   Logical Maximum (127) */
    0x75, 0x08,             /*   Report Size (8) */
    0x95, 0x04,             /*   Report Count (4) */
    0x81, 0x02,             /*   Input (Data, Var, Abs) */

    /* 2 unsigned 8-bit triggers: Rx (L2), Ry (R2) (0..255) -> 2 bytes */
    0x09, 0x33,             /*   Usage (Rx) */
    0x09, 0x34,             /*   Usage (Ry) */
    0x15, 0x00,             /*   Logical Minimum (0) */
    0x26, 0xFF, 0x00,       /*   Logical Maximum (255) */
    0x75, 0x08,             /*   Report Size (8) */
    0x95, 0x02,             /*   Report Count (2) */
    0x81, 0x02,             /*   Input (Data, Var, Abs) */
    0xC0,                   /* End Collection */

    /* ---- Report ID 2: Keyboard (6KRO) ---- */
    0x05, 0x01,             /* Usage Page (Generic Desktop) */
    0x09, 0x06,             /* Usage (Keyboard) */
    0xA1, 0x01,             /* Collection (Application) */
    0x85, HID_RPT_ID_KEYBOARD, /* Report ID (2) */
    0x05, 0x07,             /*   Usage Page (Keyboard/Keypad) */
    0x19, 0xE0,             /*   Usage Minimum (Left Control) */
    0x29, 0xE7,             /*   Usage Maximum (Right GUI) */
    0x15, 0x00,             /*   Logical Minimum (0) */
    0x25, 0x01,             /*   Logical Maximum (1) */
    0x75, 0x01,             /*   Report Size (1) */
    0x95, 0x08,             /*   Report Count (8) */
    0x81, 0x02,             /*   Input (Data, Var, Abs) */
    0x75, 0x08,             /*   Report Size (8) */
    0x95, 0x01,             /*   Report Count (1) */
    0x81, 0x03,             /*   Input (Const, Var, Abs) */
    0x19, 0x00,             /*   Usage Minimum (0) */
    0x29, 0x73,             /*   Usage Maximum (F24) */
    0x15, 0x00,             /*   Logical Minimum (0) */
    0x26, 0x73, 0x00,       /*   Logical Maximum (115) */
    0x75, 0x08,             /*   Report Size (8) */
    0x95, 0x06,             /*   Report Count (6) */
    0x81, 0x00,             /*   Input (Data, Array, Abs) */
    0xC0,                   /* End Collection */

    /* ---- Report ID 3: Consumer Control ---- */
    0x05, 0x0C,             /* Usage Page (Consumer) */
    0x09, 0x01,             /* Usage (Consumer Control) */
    0xA1, 0x01,             /* Collection (Application) */
    0x85, HID_RPT_ID_CONSUMER, /* Report ID (3) */
    0x19, 0x00,             /*   Usage Minimum (0) */
    0x2A, 0x9C, 0x02,       /*   Usage Maximum (0x029C) */
    0x15, 0x00,             /*   Logical Minimum (0) */
    0x26, 0x9C, 0x02,       /*   Logical Maximum (0x029C) */
    0x75, 0x10,             /*   Report Size (16) */
    0x95, 0x01,             /*   Report Count (1) */
    0x81, 0x00,             /*   Input (Data, Array, Abs) */
    0xC0,                   /* End Collection */
};

const uint8_t *hid_report_descriptor(size_t *out_len) {
    if (out_len) *out_len = sizeof(k_hid_desc);
    return k_hid_desc;
}

size_t hid_report_len(uint8_t report_id) {
    switch (report_id) {
    case HID_RPT_ID_GAMEPAD:  return HID_RPT_LEN_GAMEPAD;
    case HID_RPT_ID_KEYBOARD: return HID_RPT_LEN_KEYBOARD;
    case HID_RPT_ID_CONSUMER: return HID_RPT_LEN_CONSUMER;
    default:                  return 0;
    }
}

static void xml_sanitize(const char *in, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!in || !in[0]) in = "BrickGamepad";
    size_t j = 0;
    for (size_t i = 0; in[i] && j + 1 < cap; i++) {
        unsigned char c = (unsigned char)in[i];
        if (c < 0x20 || c == '<' || c == '>' || c == '&' || c == '"' || c == '\'') {
            out[j++] = '_';
        } else {
            out[j++] = (char)c;
        }
    }
    out[j] = '\0';
}

size_t hid_sdp_build_xml(const char *service_name, uint16_t vid, uint16_t pid,
                         char *out, size_t cap) {
    if (!out || cap < 512) return 0;
    char safe_name[64];
    xml_sanitize(service_name, safe_name, sizeof(safe_name));

    char hex_desc[sizeof(k_hid_desc) * 2 + 1];
    static const char k_hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(k_hid_desc); i++) {
        hex_desc[i * 2]     = k_hex[(k_hid_desc[i] >> 4) & 0x0F];
        hex_desc[i * 2 + 1] = k_hex[k_hid_desc[i] & 0x0F];
    }
    hex_desc[sizeof(k_hid_desc) * 2] = '\0';

    int n = snprintf(out, cap,
        "<?xml version=\"1.0\" encoding=\"UTF-8\" ?>\n"
        "<record>\n"
        "  <attribute id=\"0x0001\">\n"
        "    <sequence>\n"
        "      <uuid value=\"0x1124\" />\n"
        "    </sequence>\n"
        "  </attribute>\n"
        "  <attribute id=\"0x0004\">\n"
        "    <sequence>\n"
        "      <sequence>\n"
        "        <uuid value=\"0x0100\" />\n"
        "        <uint16 value=\"0x0011\" />\n"
        "      </sequence>\n"
        "      <sequence>\n"
        "        <uuid value=\"0x0011\" />\n"
        "      </sequence>\n"
        "    </sequence>\n"
        "  </attribute>\n"
        "  <attribute id=\"0x0005\">\n"
        "    <sequence>\n"
        "      <uuid value=\"0x1002\" />\n"
        "    </sequence>\n"
        "  </attribute>\n"
        "  <attribute id=\"0x0006\">\n"
        "    <sequence>\n"
        "      <uint16 value=\"0x656e\" />\n"
        "      <uint16 value=\"0x006a\" />\n"
        "      <uint16 value=\"0x0100\" />\n"
        "    </sequence>\n"
        "  </attribute>\n"
        "  <attribute id=\"0x0009\">\n"
        "    <sequence>\n"
        "      <sequence>\n"
        "        <uuid value=\"0x1124\" />\n"
        "        <uint16 value=\"0x0100\" />\n"
        "      </sequence>\n"
        "    </sequence>\n"
        "  </attribute>\n"
        "  <attribute id=\"0x000d\">\n"
        "    <sequence>\n"
        "      <sequence>\n"
        "        <sequence>\n"
        "          <uuid value=\"0x0100\" />\n"
        "          <uint16 value=\"0x0013\" />\n"
        "        </sequence>\n"
        "        <sequence>\n"
        "          <uuid value=\"0x0011\" />\n"
        "        </sequence>\n"
        "      </sequence>\n"
        "    </sequence>\n"
        "  </attribute>\n"
        "  <attribute id=\"0x0100\">\n"
        "    <text value=\"%s\" />\n"
        "  </attribute>\n"
        "  <attribute id=\"0x0101\">\n"
        "    <text value=\"TrimUI Brick Bluetooth Gamepad and Remote\" />\n"
        "  </attribute>\n"
        "  <attribute id=\"0x0102\">\n"
        "    <text value=\"BrickToDAP\" />\n"
        "  </attribute>\n"
        "  <attribute id=\"0x0200\">\n"
        "    <uint16 value=\"0x0100\" />\n"
        "  </attribute>\n"
        "  <attribute id=\"0x0201\">\n"
        "    <uint16 value=\"0x0111\" />\n"
        "  </attribute>\n"
        "  <attribute id=\"0x0202\">\n"
        "    <uint8 value=\"0x08\" />\n"
        "  </attribute>\n"
        "  <attribute id=\"0x0203\">\n"
        "    <uint8 value=\"0x21\" />\n"
        "  </attribute>\n"
        "  <attribute id=\"0x0204\">\n"
        "    <boolean value=\"true\" />\n"
        "  </attribute>\n"
        "  <attribute id=\"0x0205\">\n"
        "    <boolean value=\"true\" />\n"
        "  </attribute>\n"
        "  <attribute id=\"0x0206\">\n"
        "    <sequence>\n"
        "      <sequence>\n"
        "        <uint8 value=\"0x22\" />\n"
        "        <text encoding=\"hex\" value=\"%s\" />\n"
        "      </sequence>\n"
        "    </sequence>\n"
        "  </attribute>\n"
        "  <attribute id=\"0x0207\">\n"
        "    <sequence>\n"
        "      <sequence>\n"
        "        <uint16 value=\"0x0409\" />\n"
        "        <uint16 value=\"0x0100\" />\n"
        "      </sequence>\n"
        "    </sequence>\n"
        "  </attribute>\n"
        "  <attribute id=\"0x0209\">\n"
        "    <boolean value=\"true\" />\n"
        "  </attribute>\n"
        "  <attribute id=\"0x020a\">\n"
        "    <boolean value=\"true\" />\n"
        "  </attribute>\n"
        "  <attribute id=\"0x020c\">\n"
        "    <uint16 value=\"0x0c80\" />\n"
        "  </attribute>\n"
        "  <attribute id=\"0x020d\">\n"
        "    <boolean value=\"true\" />\n"
        "  </attribute>\n"
        "  <attribute id=\"0x020e\">\n"
        "    <boolean value=\"false\" />\n"
        "  </attribute>\n"
        "  <attribute id=\"0x020f\">\n"
        "    <uint16 value=\"0x%04x\" />\n"
        "  </attribute>\n"
        "  <attribute id=\"0x0210\">\n"
        "    <uint16 value=\"0x%04x\" />\n"
        "  </attribute>\n"
        "</record>\n",
        safe_name, hex_desc, (unsigned)vid, (unsigned)pid);

    if (n < 0 || (size_t)n >= cap) {
        out[0] = '\0';
        return 0;
    }
    return (size_t)n;
}
