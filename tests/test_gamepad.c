/* Host-side unit tests for BrickGamepad core modules (zero BT/SDL hardware required). */
#define _GNU_SOURCE
#include "bt_hid.h"
#include "cfg.h"
#include "hid_desc.h"
#include "pad_input.h"
#include "pad_mapper.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define BIT(b) (1u << (unsigned)(b))

static void test_descriptor_and_sdp(void) {
    size_t dlen = 0;
    const uint8_t *desc = hid_report_descriptor(&dlen);
    assert(desc != NULL && dlen > 80 && dlen < 256);
    assert(hid_report_len(HID_RPT_ID_GAMEPAD)  == HID_RPT_LEN_GAMEPAD);
    assert(hid_report_len(HID_RPT_ID_KEYBOARD) == HID_RPT_LEN_KEYBOARD);
    assert(hid_report_len(HID_RPT_ID_CONSUMER) == HID_RPT_LEN_CONSUMER);
    assert(hid_report_len(99) == 0);

    char xml[4096];
    size_t xlen = hid_sdp_build_xml("Brick<Bad>&Pad", 0x1D6B, 0x0107, xml, sizeof(xml));
    assert(xlen > 500 && xlen < sizeof(xml));
    assert(strstr(xml, "<uuid value=\"0x1124\" />") != NULL);
    assert(strstr(xml, "<uint16 value=\"0x0011\" />") != NULL);
    assert(strstr(xml, "<uint16 value=\"0x0013\" />") != NULL);
    assert(strstr(xml, "Brick_Bad__Pad") != NULL);
    assert(strstr(xml, "<text encoding=\"hex\" value=\"05010905a1018501") != NULL);
    /* Too-small buffer must fail cleanly */
    assert(hid_sdp_build_xml("BrickGamepad", 0x1D6B, 0x0107, xml, 128) == 0);
}

static void test_gamepad_mapper(void) {
    PadCfg cfg;
    PadMapperState st;
    PadRawState raw = { 0 };
    PadHidPacket out[3];

    pad_cfg_default(&cfg);
    pad_mapper_init(&st);

    /* Multi-button concurrency in Xbox layout: physical B->South(bit0), X->North(bit3), L1(bit4), L2(bit6)+Rx=255, Up+Right->NE(1) */
    raw.btn_mask = BIT(BP_BTN_B) | BIT(BP_BTN_X) | BIT(BP_BTN_L1) | BIT(BP_BTN_L2) | BIT(BP_BTN_UP) | BIT(BP_BTN_RIGHT);
    int n = pad_mapper_encode(&st, &cfg, &raw, out);
    assert(n == 1);
    assert(out[0].len == HID_RPT_LEN_GAMEPAD);
    assert(out[0].data[0] == HID_RPT_ID_GAMEPAD);
    uint16_t btns = (uint16_t)(out[0].data[1] | ((uint16_t)out[0].data[2] << 8));
    assert(btns == ((1u << 0) | (1u << 3) | (1u << 4) | (1u << 6)));
    assert(out[0].data[3] == 1u);   /* NE */
    assert(out[0].data[4] == 0u && out[0].data[5] == 0u);
    assert(out[0].data[8] == 255u && out[0].data[9] == 0u);

    /* Identical state produces 0 packets (no spam) */
    assert(pad_mapper_encode(&st, &cfg, &raw, out) == 0);

    /* FN switch turns D-Pad into Left Stick (-127..+127) and centers Hat */
    raw.fn_on = 1;
    raw.btn_mask = BIT(BP_BTN_LEFT) | BIT(BP_BTN_DOWN);
    n = pad_mapper_encode(&st, &cfg, &raw, out);
    assert(n == 1);
    assert(out[0].data[3] == 8u);           /* Hat null */
    assert((int8_t)out[0].data[4] == -127); /* Left Stick X */
    assert((int8_t)out[0].data[5] == 127);  /* Left Stick Y */

    /* Nintendo layout maps physical A->bit0, B->bit1 */
    /* DirectInput order differs from the other two only on the face buttons */
    {
        static const BpButton face[4] = { BP_BTN_Y, BP_BTN_B, BP_BTN_A, BP_BTN_X };
        cfg.layout = PAD_LAYOUT_DINPUT;
        for (int i = 0; i < 4; i++) {
            PadMapperState m;
            PadHidPacket out[3];
            PadRawState r = { 1u << face[i], 0 };
            pad_mapper_init(&m);
            assert(pad_mapper_encode(&m, &cfg, &r, out) >= 1);
            assert(out[0].data[1] == (1u << i) && out[0].data[2] == 0);
        }
    }
    cfg.layout = PAD_LAYOUT_NINTENDO;
    raw.fn_on = 0;
    raw.btn_mask = BIT(BP_BTN_A) | BIT(BP_BTN_F1) | BIT(BP_BTN_F2);
    n = pad_mapper_encode(&st, &cfg, &raw, out);
    assert(n == 1);
    btns = (uint16_t)(out[0].data[1] | ((uint16_t)out[0].data[2] << 8));
    assert(btns == ((1u << 0) | (1u << 10) | (1u << 11)));

    /* Opposing directions cancel cleanly to neutral Hat */
    raw.btn_mask = BIT(BP_BTN_LEFT) | BIT(BP_BTN_RIGHT);
    n = pad_mapper_encode(&st, &cfg, &raw, out);
    assert(n == 1 && out[0].data[3] == 8u);
}

static void test_media_and_keyboard_mapper(void) {
    PadCfg cfg;
    PadMapperState st;
    PadRawState raw = { 0 };
    PadHidPacket out[3];

    pad_cfg_default(&cfg);
    pad_mapper_init(&st);

    /* Media mode: simultaneous keyboard arrow + consumer volume up emits both Report 2 and Report 3 */
    cfg.mode = PAD_MODE_MEDIA;
    raw.btn_mask = BIT(BP_BTN_RIGHT) | BIT(BP_BTN_UP);
    int n = pad_mapper_encode(&st, &cfg, &raw, out);
    assert(n == 2);
    assert(out[0].data[0] == HID_RPT_ID_KEYBOARD && out[0].data[3] == 0x4Fu);
    assert(out[1].data[0] == HID_RPT_ID_CONSUMER && out[1].data[1] == 0xE9u && out[1].data[2] == 0x00u);

    /* Browser back (usage 0x0224 > 255) */
    raw.btn_mask = BIT(BP_BTN_SELECT);
    n = pad_mapper_encode(&st, &cfg, &raw, out);
    assert(n == 2); /* Keyboard released + Consumer updated */
    assert(out[0].data[0] == HID_RPT_ID_KEYBOARD && out[0].data[3] == 0x00u);
    assert(out[1].data[0] == HID_RPT_ID_CONSUMER && out[1].data[1] == 0x24u && out[1].data[2] == 0x02u);

    /* Keyboard mode: 6KRO + modifiers (F1=Ctrl, F2=Alt, SELECT=Tab, A=Enter) */
    cfg.mode = PAD_MODE_KEYBOARD;
    raw.btn_mask = BIT(BP_BTN_F1) | BIT(BP_BTN_F2) | BIT(BP_BTN_SELECT) | BIT(BP_BTN_A);
    n = pad_mapper_encode(&st, &cfg, &raw, out);
    assert(n == 2); /* Keyboard new + Consumer released to 0 */
    assert(out[0].data[0] == HID_RPT_ID_KEYBOARD);
    assert(out[0].data[1] == (0x01u | 0x04u));
    assert(out[0].data[3] == 0x28u && out[0].data[4] == 0x2Bu);
    assert(out[1].data[0] == HID_RPT_ID_CONSUMER && out[1].data[1] == 0u && out[1].data[2] == 0u);

    /* Release all emits all 3 neutral packets */
    n = pad_mapper_release_all(&st, out);
    assert(n == 3);
    assert(out[0].data[0] == 1 && out[0].data[3] == 8);
    assert(out[1].data[0] == 2 && out[1].data[1] == 0 && out[1].data[3] == 0);
    assert(out[2].data[0] == 3 && out[2].data[1] == 0 && out[2].data[2] == 0);
}

static void test_input_fsm(void) {
    PadInputFsm fsm;
    BpInputEvent evs[8];
    int dirty = 0, fn_ch = 0, ui_n = 0;

    pad_fsm_init(&fsm);
    pad_fsm_set_passthrough(&fsm, 1, 1000);

    /* Short tap MENU (< 800ms) must NOT open menu, and must emit synthetic Home pulse on release */
    assert(pad_fsm_step(&fsm, BIT(BP_BTN_MENU), 0, 0, 1000, &dirty, &fn_ch, evs, 8, &ui_n) == PAD_ACT_NONE);
    assert((fsm.effective.btn_mask & BIT(BP_BTN_MENU)) == 0);
    assert(pad_fsm_step(&fsm, 0, 0, 0, 1200, &dirty, &fn_ch, evs, 8, &ui_n) == PAD_ACT_NONE);
    assert(dirty == 1 && (fsm.effective.btn_mask & BIT(BP_BTN_MENU)) != 0);
    /* Pulse expires after 60ms */
    assert(pad_fsm_step(&fsm, 0, 0, 0, 1270, &dirty, &fn_ch, evs, 8, &ui_n) == PAD_ACT_NONE);
    assert(dirty == 1 && (fsm.effective.btn_mask & BIT(BP_BTN_MENU)) == 0);

    /* Holding MENU for >= 800ms triggers PAD_ACT_OPEN_MENU and zeroes effective mask */
    assert(pad_fsm_step(&fsm, BIT(BP_BTN_MENU) | BIT(BP_BTN_A), 0, 0, 2000, &dirty, &fn_ch, evs, 8, &ui_n) == PAD_ACT_NONE);
    assert(pad_fsm_step(&fsm, BIT(BP_BTN_MENU) | BIT(BP_BTN_A), 0, 0, 2800, &dirty, &fn_ch, evs, 8, &ui_n) == PAD_ACT_OPEN_MENU);
    assert(fsm.effective.btn_mask == 0);

    /* MENU + START chord triggers menu immediately */
    pad_fsm_step(&fsm, 0, 0, 0, 2900, &dirty, &fn_ch, evs, 8, &ui_n);
    assert(pad_fsm_step(&fsm, BIT(BP_BTN_MENU) | BIT(BP_BTN_START), 0, 0, 3000, &dirty, &fn_ch, evs, 8, &ui_n) == PAD_ACT_OPEN_MENU);

    /* FN Hold lock forces neutral output */
    pad_fsm_step(&fsm, 0, 0, 1, 3100, &dirty, &fn_ch, evs, 8, &ui_n);
    assert(pad_fsm_step(&fsm, BIT(BP_BTN_A), 1, 1, 3200, &dirty, &fn_ch, evs, 8, &ui_n) == PAD_ACT_NONE);
    assert(fn_ch == 1 && fsm.effective.btn_mask == 0);

    /* Keys held while the local UI closes stay hidden from the host until released */
    pad_fsm_init(&fsm);
    pad_fsm_step(&fsm, BIT(BP_BTN_B), 0, 0, 100, &dirty, &fn_ch, evs, 8, &ui_n);
    pad_fsm_set_passthrough(&fsm, 1, 110);
    pad_fsm_step(&fsm, BIT(BP_BTN_B) | BIT(BP_BTN_A), 0, 0, 120, &dirty, &fn_ch, evs, 8, &ui_n);
    assert(fsm.effective.btn_mask == BIT(BP_BTN_A));
    pad_fsm_step(&fsm, 0, 0, 0, 130, &dirty, &fn_ch, evs, 8, &ui_n);
    pad_fsm_step(&fsm, BIT(BP_BTN_B), 0, 0, 140, &dirty, &fn_ch, evs, 8, &ui_n);
    assert(dirty == 1 && fsm.effective.btn_mask == BIT(BP_BTN_B));
}

static void test_hidp_and_parsers(void) {
    PadHidPacket snap[3];
    PadMapperState mst;
    pad_mapper_init(&mst);
    pad_mapper_release_all(&mst, snap);
    snap[0].data[1] = 0x05u; /* Buttons 0 and 2 pressed */

    uint8_t out[64];
    size_t out_len = 0;
    int unplug = 0;

    /* GET_REPORT input ID 1 */
    uint8_t get_r1[] = { HIDP_TRANS_GET_REPORT | HIDP_DATA_RTYPE_INPUT, HID_RPT_ID_GAMEPAD };
    assert(bt_hidp_handle_ctrl(get_r1, sizeof(get_r1), snap, out, sizeof(out), &out_len, &unplug) == 0);
    assert(unplug == 0 && out_len == HID_RPT_LEN_GAMEPAD + 1u);
    assert(out[0] == 0xA1u && out[1] == 0x01u && out[2] == 0x05u);

    /* Invalid report ID -> ERR_INVALID_ID */
    uint8_t get_bad[] = { HIDP_TRANS_GET_REPORT | HIDP_DATA_RTYPE_INPUT, 9u };
    assert(bt_hidp_handle_ctrl(get_bad, sizeof(get_bad), snap, out, sizeof(out), &out_len, &unplug) == 0);
    assert(out_len == 1u && out[0] == (HIDP_TRANS_HANDSHAKE | HIDP_HSHK_ERR_INVALID_ID));

    /* GET_PROTOCOL -> Report Protocol (0x01) */
    uint8_t get_proto[] = { HIDP_TRANS_GET_PROTOCOL };
    assert(bt_hidp_handle_ctrl(get_proto, 1, snap, out, sizeof(out), &out_len, &unplug) == 0);
    assert(out_len == 2u && out[0] == 0xA0u && out[1] == 0x01u);

    /* SET_PROTOCOL -> HANDSHAKE_SUCCESSFUL */
    uint8_t set_proto[] = { HIDP_TRANS_SET_PROTOCOL | 0x01u };
    assert(bt_hidp_handle_ctrl(set_proto, 1, snap, out, sizeof(out), &out_len, &unplug) == 0);
    assert(out_len == 1u && out[0] == 0x00u);

    /* VIRTUAL_CABLE_UNPLUG sets unplug=1 */
    uint8_t vcu[] = { HIDP_TRANS_HID_CONTROL | HIDP_CTRL_VIRTUAL_UNPLUG };
    assert(bt_hidp_handle_ctrl(vcu, 1, snap, out, sizeof(out), &out_len, &unplug) == 0);
    assert(unplug == 1 && out_len == 0);

    /* Paired device parser & MAC validation */
    assert(bt_mac_is_valid("AA:BB:CC:DD:EE:FF") == 1);
    assert(bt_mac_is_valid("AA:BB:CC:DD:EE:GG") == 0);
    assert(bt_mac_is_valid("AA:BB;rm -rf /") == 0);

    const char *sample =
        "Device aa:bb:cc:dd:ee:ff My Gaming PC\n"
        "Device 11:22:33:44:55:66 Pixel 9 Pro\n"
        "Device aa:bb:cc:dd:ee:ff Duplicate Should Skip\n"
        "Device INVALID_MAC Bad Entry\n";
    BtPairedHost hosts[4];
    int hn = bt_parse_paired_devices(sample, hosts, 4);
    assert(hn == 2);
    assert(strcmp(hosts[0].mac, "AA:BB:CC:DD:EE:FF") == 0 && strcmp(hosts[0].name, "My Gaming PC") == 0);
    assert(strcmp(hosts[1].mac, "11:22:33:44:55:66") == 0 && strcmp(hosts[1].name, "Pixel 9 Pro") == 0);
}

static void test_cfg_roundtrip(void) {
    const char *path = "/tmp/test_brick_gamepad.conf";
    unlink(path);

    PadCfg a, b;
    pad_cfg_default(&a);
    a.mode      = PAD_MODE_KEYBOARD;
    a.layout    = PAD_LAYOUT_NINTENDO;
    a.dpad_mode = PAD_DPAD_LSTICK;
    a.fn_mode   = PAD_FN_SCREEN_OFF;
    a.idle_min  = 25;
    snprintf(a.bt_name, sizeof(a.bt_name), "%s", "MyBrick;bad");
    snprintf(a.last_mac, sizeof(a.last_mac), "%s", "12:34:56:78:9A:BC");

    assert(pad_cfg_save(path, &a) == 0);
    assert(pad_cfg_load(path, &b) == 0);
    assert(b.mode == PAD_MODE_KEYBOARD);
    assert(b.layout == PAD_LAYOUT_NINTENDO);
    assert(b.dpad_mode == PAD_DPAD_LSTICK);
    assert(b.fn_mode == PAD_FN_SCREEN_OFF);
    assert(b.idle_min == 25);
    assert(strcmp(b.bt_name, "MyBrickbad") == 0);
    assert(strcmp(b.last_mac, "12:34:56:78:9A:BC") == 0);
    unlink(path);
}

static void test_reconnect_policy(void) {
    assert(bt_hid_retry_delay_s(0) == 2 && bt_hid_retry_delay_s(5) == 30);
    assert(bt_hid_retry_delay_s(-1) < 0 && bt_hid_retry_delay_s(24) < 0);
    int total = 0;
    for (int i = 0; bt_hid_retry_delay_s(i) >= 0; i++) total += bt_hid_retry_delay_s(i);
    assert(total >= 480 && total <= 720);
    assert(bt_hid_drop_is_retryable(ETIMEDOUT) && bt_hid_drop_is_retryable(0));
    assert(!bt_hid_drop_is_retryable(ECONNRESET));   /* the host hung up */
}

int main(void) {
    test_reconnect_policy();
    test_descriptor_and_sdp();
    test_gamepad_mapper();
    test_media_and_keyboard_mapper();
    test_input_fsm();
    test_hidp_and_parsers();
    test_cfg_roundtrip();
    puts("test_gamepad: OK");
    return 0;
}
