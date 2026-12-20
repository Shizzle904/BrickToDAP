#define _POSIX_C_SOURCE 200809L

#include "bt_common.h"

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

int main(void) {
    test_settings_defaults_and_roundtrip();
    test_write_args_env_and_rates();
    test_snapshot_roundtrip();
    test_mac_and_dbus_helpers();
    printf("ALL test_bt TESTS PASSED\n");
    return 0;
}
