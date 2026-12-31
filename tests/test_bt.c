#define _POSIX_C_SOURCE 200809L

#include "bt_common.h"
#include "bt_reconn.h"
#include "bt_vol.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void test_settings_defaults_and_roundtrip(void) {
    const char *path = "/tmp/test_btaudio_settings.json";
    unlink(path);

    BtSettings s, s2;
    bt_settings_default(&s);
    assert(s.hook_enabled == 1);
    assert(s.codec_policy == POLICY_AUTO_HD);
    assert(s.ldac_quality == LDAC_QUAL_STANDARD);
    assert(s.ldac_rate == LDAC_RATE_96K);
    assert(s.ldac_abr == 1);
    assert(s.sbc_quality == SBC_QUAL_XQPLUS);
    assert(s.aac_afterburner == 1);
    assert(s.a2dp_volume == 1);
    assert(s.hfp_battery == 0);
    assert(s.silence_printk == 1);
    assert(s.cpu_floor_mhz == 600);

    s.hook_enabled = 0;
    s.codec_policy = POLICY_PREFER_APTX_HD;
    s.ldac_quality = LDAC_QUAL_HIGH;
    s.ldac_rate = LDAC_RATE_88K2;
    s.ldac_abr = 0;
    s.sbc_quality = SBC_QUAL_XQ;
    s.aac_afterburner = 0;
    s.a2dp_volume = 0;
    s.silence_printk = 0;
    s.cpu_floor_mhz = 1008;

    assert(bt_settings_save(path, &s) == 0);
    assert(bt_settings_load(path, &s2) == 0);
    assert(s2.hook_enabled == 0);
    assert(s2.codec_policy == POLICY_PREFER_APTX_HD);
    assert(s2.ldac_quality == LDAC_QUAL_HIGH);
    assert(s2.ldac_rate == LDAC_RATE_88K2);
    assert(s2.ldac_abr == 0);
    assert(s2.sbc_quality == SBC_QUAL_XQ);
    assert(s2.aac_afterburner == 0);
    assert(s2.a2dp_volume == 0);
    assert(s2.silence_printk == 0);
    assert(s2.cpu_floor_mhz == 1008);

    /* Out-of-range fields clamp to defaults cleanly */
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    fputs("{\"codec_policy\":99,\"ldac_quality\":-1,\"cpu_floor_mhz\":777}", fp);
    fclose(fp);
    assert(bt_settings_load(path, &s2) == 0);
    assert(s2.codec_policy == POLICY_AUTO_HD);
    assert(s2.ldac_quality == LDAC_QUAL_STANDARD);
    assert(s2.cpu_floor_mhz == 600);

    unlink(path);
    printf("[pass] test_settings_defaults_and_roundtrip\n");
}

static void read_env_str(char *buf, size_t cap) {
    FILE *fp = fopen(BTAUDIO_ARGS_ENV_PATH, "r");
    assert(fp != NULL);
    size_t n = fread(buf, 1, cap - 1, fp);
    fclose(fp);
    buf[n] = '\0';
}

static void test_write_args_env_and_rates(void) {
    BtSettings s;
    char buf[512];

    bt_settings_default(&s);
    s.codec_policy = POLICY_PREFER_LDAC;
    s.ldac_quality = LDAC_QUAL_HIGH;
    s.ldac_abr = 0;
    assert(bt_write_args_env(&s) == 0);
    read_env_str(buf, sizeof(buf));
    assert(strstr(buf, "-c LDAC") != NULL);
    assert(strstr(buf, "--ldac-quality=high") != NULL);
    assert(strstr(buf, "--ldac-abr") == NULL);
    assert(strstr(buf, "--a2dp-volume") != NULL);

    s.codec_policy = POLICY_PREFER_APTX_HD;
    assert(bt_write_args_env(&s) == 0);
    read_env_str(buf, sizeof(buf));
    assert(strstr(buf, "-c -LDAC -c aptX-HD") != NULL);

    s.codec_policy = POLICY_FORCE_SBC_XQ;
    s.sbc_quality = SBC_QUAL_XQPLUS;
    s.a2dp_volume = 0;
    assert(bt_write_args_env(&s) == 0);
    read_env_str(buf, sizeof(buf));
    assert(strstr(buf, "-c -LDAC -c -aptX-HD -c -aptX -c -AAC -c SBC") != NULL);
    assert(strstr(buf, "--sbc-quality=xq+") != NULL);
    assert(strstr(buf, "--a2dp-volume") == NULL);
    assert(strstr(buf, "hfp-ag") == NULL);

    s.hfp_battery = 1;
    assert(bt_write_args_env(&s) == 0);
    read_env_str(buf, sizeof(buf));
    assert(strstr(buf, "-p hfp-ag --xapl-resp-name=BrickToDAP") != NULL);

    unlink(BTAUDIO_ARGS_ENV_PATH);

    assert(bt_ldac_rate_hz(LDAC_RATE_96K) == 96000);
    assert(bt_ldac_rate_hz(LDAC_RATE_88K2) == 88200);
    assert(bt_ldac_rate_hz(LDAC_RATE_48K) == 48000);
    assert(bt_ldac_rate_hz(LDAC_RATE_44K1) == 44100);
    assert(bt_ldac_rate_hz(LDAC_RATE_AUTO) == 0);
    assert(strcmp(bt_ldac_rate_hex(LDAC_RATE_96K), "2d010000aa000401") == 0);
    assert(bt_ldac_rate_hex(LDAC_RATE_AUTO) == NULL);

    printf("[pass] test_write_args_env_and_rates\n");
}

static void test_snapshot_roundtrip(void) {
    const char *path = "/tmp/test_btaudio_snapshot.json";
    unlink(path);

    BtSnapshot st, out;
    memset(&st, 0, sizeof(st));
    st.daemon_running = 1;
    st.daemon_pid = 4321;
    st.daemon_rss_kb = 1850;
    st.hook_active = 1;
    st.bluealsa_running = 1;
    st.bt_rfkill = 1;
    st.hci0_up = 1;
    st.connected = 1;
    st.stream_running = 1;
    st.preview_playing = 1;
    snprintf(st.dev_mac, sizeof(st.dev_mac), "AA:BB:CC:DD:EE:FF");
    snprintf(st.dev_name, sizeof(st.dev_name), "Sony WH-1000XM5");
    snprintf(st.active_codec, sizeof(st.active_codec), "LDAC");
    snprintf(st.avail_codecs[0], sizeof(st.avail_codecs[0]), "LDAC");
    snprintf(st.avail_codecs[1], sizeof(st.avail_codecs[1]), "AAC");
    snprintf(st.avail_codecs[2], sizeof(st.avail_codecs[2]), "SBC");
    st.avail_codec_count = 3;
    snprintf(st.format, sizeof(st.format), "S32_LE");
    st.sample_rate = 96000;
    st.channels = 2;
    st.vol_l = 95;
    st.vol_r = 95;
    st.bat_pct = 85;

    assert(bt_snapshot_write_json(path, &st) == 0);
    assert(bt_snapshot_read_json(path, &out) == 0);
    assert(out.bat_pct == 85);

    {
        FILE *fp = fopen(path, "wb");
        assert(fp != NULL);
        fputs("{\"connected\":true}", fp);
        fclose(fp);
        assert(bt_snapshot_read_json(path, &out) == 0);
        assert(out.bat_pct == -1);
    }
    assert(bt_snapshot_write_json(path, &st) == 0);
    assert(bt_snapshot_read_json(path, &out) == 0);
    assert(out.daemon_running == 1);
    assert(out.daemon_pid == 4321);
    assert(out.connected == 1);
    assert(out.stream_running == 1);
    assert(out.preview_playing == 1);
    assert(strcmp(out.dev_mac, "AA:BB:CC:DD:EE:FF") == 0);
    assert(strcmp(out.dev_name, "Sony WH-1000XM5") == 0);
    assert(strcmp(out.active_codec, "LDAC") == 0);
    assert(out.avail_codec_count == 3);
    assert(strcmp(out.avail_codecs[1], "AAC") == 0);
    assert(out.sample_rate == 96000);
    assert(out.vol_l == 95);

    unlink(path);
    printf("[pass] test_snapshot_roundtrip\n");
}

static void test_mac_and_dbus_helpers(void) {
    assert(bt_is_valid_mac("12:34:56:ab:cd:ef") == 1);
    assert(bt_is_valid_mac("AA:BB:CC:DD:EE:FF") == 1);
    assert(bt_is_valid_mac("88-C9-E8-7C-13-28") == 0);
    assert(bt_is_valid_mac("12:34:56:AB:CD") == 0);
    assert(bt_is_valid_mac("ZZ:C9:E8:7C:13:28") == 0);
    assert(bt_is_valid_mac(NULL) == 0);

    char norm[24];
    bt_normalize_mac("12:34:56:ab:cd:ef", norm, sizeof(norm));
    assert(strcmp(norm, "12:34:56:AB:CD:EF") == 0);

    char dpath[64];
    assert(bt_mac_to_dbus_path("12:34:56:ab:cd:ef", dpath, sizeof(dpath)) == 0);
    assert(strcmp(dpath, "/org/bluez/hci0/dev_12_34_56_AB_CD_EF") == 0);
    assert(bt_mac_to_dbus_path("invalid", dpath, sizeof(dpath)) == -1);

    const char *mpath = "/tmp/test_btaudio_last_mac";
    unlink(mpath);
    assert(bt_last_mac_load(mpath, norm, sizeof(norm)) == -1);
    assert(bt_last_mac_save_if_changed(mpath, "12:34:56:ab:cd:ef") == 0);
    assert(bt_last_mac_load(mpath, norm, sizeof(norm)) == 0);
    assert(strcmp(norm, "12:34:56:AB:CD:EF") == 0);

    /* Verify saving the same MAC again is a no-op (inode unchanged, no redundant write) */
    struct stat sb1, sb2;
    assert(stat(mpath, &sb1) == 0);
    assert(bt_last_mac_save_if_changed(mpath, "12:34:56:AB:CD:EF") == 0);
    assert(stat(mpath, &sb2) == 0);
    assert(sb1.st_ino == sb2.st_ino);

    /* Clear only when matching */
    bt_last_mac_clear_if_matching(mpath, "11:22:33:44:55:66");
    assert(bt_last_mac_load(mpath, norm, sizeof(norm)) == 0);
    bt_last_mac_clear_if_matching(mpath, "12:34:56:ab:cd:ef");
    assert(bt_last_mac_load(mpath, norm, sizeof(norm)) == -1);

    int retry = 0, already = 0, fb = 0;
    const char *msg = bt_classify_dbus_error("Error org.bluez.Error.AlreadyConnected", &retry, &already, &fb);
    assert(already == 1 && retry == 0 && fb == 0 && strcmp(msg, "已连接") == 0);

    msg = bt_classify_dbus_error("Error org.bluez.Error.Failed: Host is down", &retry, &already, &fb);
    assert(already == 0 && retry == 1 && fb == 0 && strstr(msg, "未开机") != NULL);

    msg = bt_classify_dbus_error("Error org.bluez.Error.Failed: br-connection-page-timeout", &retry, &already, &fb);
    assert(already == 0 && retry == 1 && fb == 0);

    msg = bt_classify_dbus_error("Error org.bluez.Error.InProgress: Operation already in progress", &retry, &already, &fb);
    assert(already == 0 && retry == 1 && fb == 0);

    msg = bt_classify_dbus_error("Error org.bluez.Error.DoesNotExist: Service Not Found", &retry, &already, &fb);
    assert(already == 0 && retry == 0 && fb == 1);

    msg = bt_classify_dbus_error("Error org.bluez.Error.AuthenticationFailed", &retry, &already, &fb);
    assert(already == 0 && retry == 0 && fb == 0);

    msg = bt_classify_dbus_error("Error org.bluez.Error.Failed: Unknown error", &retry, &already, &fb);
    assert(already == 0 && retry == 1 && fb == 1);

    printf("[pass] test_mac_and_dbus_helpers\n");
}

#define MAC_A "AA:BB:CC:DD:EE:01"
#define MAC_B "AA:BB:CC:DD:EE:02"

/* Connect, hold the remembered level against the headset, then let its buttons through. */
static void test_volume_connect_and_buttons(void) {
    BtVolSync s;
    int lv = -1;
    bt_vol_init(&s);

    assert(bt_vol_enter(&s, MAC_A, 15, 1000) == BT_VOL_DEFAULT);
    assert(s.store.on_bt == 1 && s.store.other_level == 15);
    assert(bt_vol_system(&s, BT_VOL_DEFAULT) == 1);
    bt_vol_wrote(&s, bt_vol_avrcp_map[BT_VOL_DEFAULT], 1000);
    assert(bt_vol_enter(&s, MAC_A, 5, 1100) == -1);
    assert(bt_vol_system(&s, 5) == 0);

    /* Late headset report while still protected: our level goes back out. */
    assert(bt_vol_report(&s, 110, 2000, &lv) == BT_VOL_NONE);      /* echo window */
    assert(bt_vol_report(&s, 110, 3000, &lv) == BT_VOL_REASSERT);
    assert(bt_vol_report(&s, 64, 3000, &lv) == BT_VOL_REASSERT);

    /* One key press moves exactly one step from the level on screen. */
    assert(bt_vol_system(&s, 6) == 1);
    bt_vol_wrote(&s, bt_vol_avrcp_map[6], 3000);
    assert(bt_vol_level_of(&s.store, MAC_A) == 6);

    /* After the protection: headset buttons are followed, quantization noise is not. */
    assert(bt_vol_report(&s, 40, 20000, &lv) == BT_VOL_NONE);
    assert(bt_vol_report(&s, 56, 20000, &lv) == BT_VOL_ADOPT && lv == 8);
    assert(bt_vol_system(&s, 8) == 0);                             /* not written back */
    assert(bt_vol_report(&s, 0, 20200, &lv) == BT_VOL_ADOPT && lv == 0);
    assert(bt_vol_report(&s, 57, 20400, &lv) == BT_VOL_REASSERT);  /* leap upwards: refused */
    assert(bt_vol_level_of(&s.store, MAC_A) == 0);

    /* A new transport protects the level again. */
    bt_vol_rearm(&s, 30000);
    assert(bt_vol_system(&s, 0) == 1);
    printf("[pass] test_volume_connect_and_buttons\n");
}

/* Each output keeps its own level; a short drop restores nothing. */
static void test_volume_memory_and_outputs(void) {
    const char *path = "/tmp/test_btaudio_volumes.json";
    BtVolSync s, t;
    unlink(path);
    bt_vol_init(&s);

    bt_vol_enter(&s, MAC_A, 15, 1000);
    assert(bt_vol_system(&s, 9) == 1);
    assert(bt_vol_leave(&s, 0, 2000) == -1);
    assert(bt_vol_enter(&s, MAC_A, 9, 2500) == -1);                /* came straight back */
    assert(bt_vol_enter(&s, MAC_B, 9, 3000) == BT_VOL_DEFAULT);    /* second headset */
    assert(s.store.other_level == 15);
    assert(bt_vol_leave(&s, 0, 4000) == -1);
    assert(bt_vol_leave(&s, 0, 4000 + BT_VOL_LEAVE_MS) == 15);
    assert(bt_vol_leave(&s, 0, 9000) == -1);
    assert(bt_vol_enter(&s, MAC_A, 12, 10000) == 9);
    assert(bt_vol_leave(&s, 1, 10100) == 12);                      /* USB DAC took over */
    bt_vol_enter(&s, MAC_A, 3, 10200);                             /* headset 9, speaker 3 */
    assert(bt_vol_leave(&s, 0, 10300) == 3);                       /* quieter: at once */

    /* Restart while the shared volume holds a headset level: still restore the right one. */
    bt_vol_enter(&s, MAC_B, 11, 11000);
    assert(bt_vol_save(path, &s.store) == 0);
    bt_vol_init(&t);
    assert(bt_vol_load(path, &t.store) == 0);
    assert(t.store.on_bt == 1 && t.store.other_level == 11 && t.store.count == 2);
    assert(bt_vol_enter(&t, MAC_A, 5, 100) == 9);
    assert(t.store.other_level == 11);

    for (int i = 0; i < BT_VOL_DEVS + 4; i++) {
        char mac[18];
        snprintf(mac, sizeof(mac), "11:22:33:44:55:%02X", i);
        bt_vol_enter(&t, mac, 5, 200);
    }
    assert(t.store.count == BT_VOL_DEVS);
    assert(bt_vol_level_of(&t.store, MAC_A) == -1);
    for (int v = 0; v <= 20; v++) assert(bt_vol_nearest_level(bt_vol_avrcp_map[v]) == v);
    unlink(path);
    printf("[pass] test_volume_memory_and_outputs\n");
}

static void test_reconn_backoff(void) {
    BtReconnState rs;
    memset(&rs, 0, sizeof(rs));
    char mac[24], lbl[64];

    bt_reconn_arm(&rs, "AA:BB:CC:DD:EE:FF", "XM4", 100u);
    assert(rs.active == 1);
    assert(!bt_reconn_poll_due(&rs, 104u, mac, sizeof(mac), lbl, sizeof(lbl)));
    assert(bt_reconn_poll_due(&rs, 105u, mac, sizeof(mac), lbl, sizeof(lbl)));
    assert(strcmp(mac, "AA:BB:CC:DD:EE:FF") == 0 && strcmp(lbl, "XM4") == 0);
    assert(rs.attempts_done == 1 && rs.active == 1);

    assert(!bt_reconn_poll_due(&rs, 119u, mac, sizeof(mac), lbl, sizeof(lbl)));
    assert(bt_reconn_poll_due(&rs, 120u, mac, sizeof(mac), lbl, sizeof(lbl)));
    assert(rs.attempts_done == 2);

    assert(!bt_reconn_poll_due(&rs, 149u, mac, sizeof(mac), lbl, sizeof(lbl)));
    assert(bt_reconn_poll_due(&rs, 150u, mac, sizeof(mac), lbl, sizeof(lbl)));
    assert(rs.attempts_done == 3);

    assert(!bt_reconn_poll_due(&rs, 209u, mac, sizeof(mac), lbl, sizeof(lbl)));
    assert(bt_reconn_poll_due(&rs, 210u, mac, sizeof(mac), lbl, sizeof(lbl)));
    assert(rs.attempts_done == 4 && rs.active == 0);
    assert(!bt_reconn_poll_due(&rs, 500u, mac, sizeof(mac), lbl, sizeof(lbl)));

    bt_reconn_arm(&rs, "AA:BB:CC:DD:EE:FF", "XM4", 10u);
    bt_reconn_cancel(&rs);
    assert(!rs.active && !bt_reconn_poll_due(&rs, 999u, mac, sizeof(mac), lbl, sizeof(lbl)));
    printf("[pass] test_reconn_backoff\n");
}

int main(void) {
    test_volume_connect_and_buttons();
    test_volume_memory_and_outputs();
    test_settings_defaults_and_roundtrip();
    test_write_args_env_and_rates();
    test_snapshot_roundtrip();
    test_mac_and_dbus_helpers();
    test_reconn_backoff();
    printf("ALL test_bt TESTS PASSED\n");
    return 0;
}
