#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "brick_ipc.h"

#include <assert.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static void cleanup_dir(const char *dir) {
    char cmd[320];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    int rc = system(cmd);
    (void)rc;
}

static void test_json_escape(void) {
    char out[128];
    bi_json_escape("Hi \"Brick\"\n\t\\A\x01", out, sizeof(out));
    assert(strcmp(out, "Hi \\\"Brick\\\"\\n\\t\\\\A\\u0001") == 0);
    printf("[PASS] test_json_escape\n");
}

static void test_atomic_and_cache(const char *rt) {
    char p[256];
    snprintf(p, sizeof(p), "%s/sub/test.txt", rt);
    assert(bi_write_file_atomic(p, "hello-1", 7) == 0);

    BiFileCache cache = {0};
    char buf[128];
    size_t len = 0;
    assert(bi_read_file_cached(p, &cache, buf, sizeof(buf), &len) == 0);
    assert(len == 7 && strcmp(buf, "hello-1") == 0);
    /* Immediate re-read hits mtime/size cache */
    assert(bi_read_file_cached(p, &cache, buf, sizeof(buf), &len) == 1);

    /* Change size so cache invalidates cleanly even within same second */
    assert(bi_write_file_atomic(p, "hello-222", 9) == 0);
    assert(bi_read_file_cached(p, &cache, buf, sizeof(buf), &len) == 0);
    assert(len == 9 && strcmp(buf, "hello-222") == 0);
    printf("[PASS] test_atomic_and_cache\n");
}

static void test_player_throttle_and_roundtrip(void) {
    BiStateThrottle thr = {0};
    BiPlayerState st;
    memset(&st, 0, sizeof(st));
    st.player = BI_PLAYER_SONATA;
    st.status = BI_PLAY_PLAYING;
    snprintf(st.title, sizeof(st.title), "Track \"A\"\nLine2");
    snprintf(st.artist, sizeof(st.artist), "Artist");
    snprintf(st.format, sizeof(st.format), "FLAC 96k/24b");
    snprintf(st.output, sizeof(st.output), "USB-UAC2");
    st.sample_rate = 96000;
    st.bit_depth = 24;
    st.position_ms = 12345;
    st.duration_ms = 240000;

    assert(bi_ms_to_sec(st.position_ms) == 12u);
    assert(bi_player_state_publish(&thr, &st, 1000, 0) == 0);

    /* Same status & title within 1000ms -> throttled (1) */
    st.position_ms = 12600;
    assert(bi_player_state_publish(&thr, &st, 1500, 0) == 1);

    /* Elapsed >= 1000ms -> published (0) */
    st.position_ms = 13500;
    assert(bi_player_state_publish(&thr, &st, 2000, 0) == 0);

    /* Status change within 100ms -> immediate flush (0) */
    st.status = BI_PLAY_PAUSED;
    assert(bi_player_state_publish(&thr, &st, 2050, 0) == 0);

    BiPlayerState rd;
    BiFileCache cache = {0};
    assert(bi_player_state_read(BI_PLAYER_SONATA, &rd, &cache) == 0);
    assert(rd.status == BI_PLAY_PAUSED);
    assert(strcmp(rd.title, "Track \"A\"\nLine2") == 0);
    assert(rd.position_ms == 13500);
    assert(rd.duration_ms == 240000);
    assert(rd.sample_rate == 96000 && rd.bit_depth == 24);

    /* Kikoeru PLAYING should win over Sonata PAUSED in bi_player_get_active */
    BiPlayerState kst = {0};
    kst.player = BI_PLAYER_KIKOERU;
    kst.status = BI_PLAY_PLAYING;
    snprintf(kst.title, sizeof(kst.title), "ASMR Track");
    kst.position_ms = 5000;
    kst.duration_ms = 60000;
    assert(bi_player_state_publish(NULL, &kst, 2100, 1) == 0);

    BiPlayerState act;
    assert(bi_player_get_active(&act) == 1);
    assert(act.player == BI_PLAYER_KIKOERU);
    assert(act.status == BI_PLAY_PLAYING);
    printf("[PASS] test_player_throttle_and_roundtrip\n");
}

static void test_audio_route_and_eq_shm(void) {
    BiAudioRouteState ar = {
        .effective = BI_ROUTE_BT,
        .auto_route = BI_ROUTE_USB,
        .manual_override = 1,
        .manual_route = BI_ROUTE_BT,
        .updated_ms = 9999
    };
    assert(bi_audio_route_write(&ar) == 0);
    BiAudioRouteState ar_rd;
    BiFileCache ar_cache = {0};
    assert(bi_audio_route_read(&ar_rd, &ar_cache) == 0);
    assert(ar_rd.effective == BI_ROUTE_BT);
    assert(ar_rd.auto_route == BI_ROUTE_USB);
    assert(ar_rd.manual_override == 1);
    assert(strcmp(bi_audio_route_name(ar_rd.effective), "bt") == 0);
    /* Second cached read on unchanged file returns 1 and preserves fields */
    assert(bi_audio_route_read(&ar_rd, &ar_cache) == 1);
    assert(ar_rd.manual_override == 1 && ar_rd.manual_route == BI_ROUTE_BT);

    BiEqShm eq1;
    memset(&eq1, 0, sizeof(eq1));
    eq1.enabled = 1;
    eq1.num_bands = 10;
    eq1.sw_vol_active = 1;
    eq1.sw_vol_gain = 0.42f;
    assert(bi_eq_shm_write(NULL, &eq1, 0) == 0);
    char shm_p[256];
    snprintf(shm_p, sizeof(shm_p), "%s/usbeq_params.bin", bi_get_runtime_dir());
    struct stat st1, st2;
    assert(stat(shm_p, &st1) == 0);

    BiEqShm eq2 = eq1;
    eq2.preamp_db = -3.5f;
    eq2.sw_vol_active = 0;
    eq2.sw_vol_gain = 1.0f;
    /* preserve_sw_vol=1 must keep 0.42f, bump version, and update IN PLACE (same inode) */
    assert(bi_eq_shm_write(NULL, &eq2, 1) == 0);
    assert(stat(shm_p, &st2) == 0);
    assert(st1.st_ino == st2.st_ino);

    BiEqShm rd;
    assert(bi_eq_shm_read(NULL, &rd) == 0);
    assert(rd.version >= 2u);
    assert(rd.sw_vol_active == 1);
    assert(rd.sw_vol_gain > 0.41f && rd.sw_vol_gain < 0.43f);
    assert(rd.preamp_db < -3.4f && rd.preamp_db > -3.6f);

    uint32_t r1 = bi_theme_bump_rev();
    uint32_t r2 = bi_theme_bump_rev();
    assert(r1 == 1u && r2 == 2u && bi_theme_read_rev() == 2u);

    assert(bi_osd_toast_send("demo", "Hello \"OSD\"", NULL, 1200) == 0);
    printf("[PASS] test_audio_route_and_eq_shm\n");
}

static void test_bt_usb_json_booleans(const char *rt) {
    char btp[256], usbp[256];
    snprintf(btp, sizeof(btp), "%s/btaudio_state.json", rt);
    snprintf(usbp, sizeof(usbp), "%s/usbaudio_state.json", rt);

    const char *bt_json =
        "{\"daemon_running\":true,\"connected\":true,\"stream_running\":false,"
        "\"soft_volume\":true,\"dev_mac\":\"12:34:56:AB:CD:EF\",\"dev_name\":\"WF-1000XM4\","
        "\"active_codec\":\"LDAC\",\"sample_rate\":96000,\"vol_l\":80,"
        "\"paired_devices\":["
        "{\"mac\":\"12:34:56:AB:CD:EF\",\"name\":\"WF-1000XM4\",\"connected\":true},"
        "{\"mac\":\"11:22:33:44:55:66\",\"name\":\"HD600-BT\",\"connected\":false}"
        "]}\n";
    assert(bi_write_file_atomic(btp, bt_json, strlen(bt_json)) == 0);

    BiBtState bt;
    BiFileCache bt_cache = {0};
    assert(bi_bt_state_read(&bt, &bt_cache) == 0);
    assert(bt.daemon_running == 1);
    assert(bt.connected == 1);
    assert(bt.stream_running == 0);
    assert(bt.soft_volume == 1);
    assert(strcmp(bt.dev_name, "WF-1000XM4") == 0);
    assert(strcmp(bt.active_codec, "LDAC") == 0);
    assert(bt.paired_count == 2);
    assert(strcmp(bt.paired[0].mac, "12:34:56:AB:CD:EF") == 0);
    assert(bt.paired[0].connected == 1);
    assert(strcmp(bt.paired[1].name, "HD600-BT") == 0);
    assert(bt.paired[1].connected == 0);
    /* Second cached read on unchanged file returns 1 and preserves fields */
    assert(bi_bt_state_read(&bt, &bt_cache) == 1);
    assert(bt.connected == 1 && strcmp(bt.dev_name, "WF-1000XM4") == 0 && bt.paired_count == 2);

    const char *usb_json =
        "{\"daemon_running\":true,\"connected\":true,\"card_index\":1,\"sys_vol\":12,"
        "\"muted\":false,\"eq_enabled\":true,\"hp_plugged\":true,\"card_name\":\"KA15\"}\n";
    assert(bi_write_file_atomic(usbp, usb_json, strlen(usb_json)) == 0);

    BiUsbAudioState usb;
    assert(bi_usbaudio_state_read(&usb, NULL) == 0);
    assert(usb.daemon_running == 1 && usb.connected == 1 && usb.eq_enabled == 1 && usb.hp_plugged == 1);
    assert(usb.muted == 0 && usb.card_index == 1 && strcmp(usb.card_name, "KA15") == 0);
    printf("[PASS] test_bt_usb_json_booleans\n");
}

static void test_common_eq_bt_route_and_settings_ui(const char *rt) {
    char cfg_dir[256], usb_dir[320], spath[384], ppath[384];
    snprintf(cfg_dir, sizeof(cfg_dir), "%s/cfg", rt);
    snprintf(usb_dir, sizeof(usb_dir), "%s/daemons/usbaudio", cfg_dir);
    snprintf(spath, sizeof(spath), "%s/settings.json", usb_dir);
    snprintf(ppath, sizeof(ppath), "%s/eq_presets.json", usb_dir);
    setenv("BRICK_CONFIG_DIR", cfg_dir, 1);

    /* Seed settings.json with custom vol_curve=2, eq_install_on_boot=false, and custom bt_eq */
    const char *seed_settings =
        "{\n"
        "  \"vol_curve\": 2,\n"
        "  \"eq_enabled\": true,\n"
        "  \"eq_install_on_boot\": false,\n"
        "  \"active_preset_id\": \"flat\",\n"
        "  \"eq_mode\": 0,\n"
        "  \"auto_preamp\": true,\n"
        "  \"preamp_db\": 0.0,\n"
        "  \"bands\": [],\n"
        "  \"builtin_eq\": {\n"
        "    \"eq_enabled\": false,\n"
        "    \"active_preset_id\": \"flat\",\n"
        "    \"eq_mode\": 0,\n"
        "    \"auto_preamp\": true,\n"
        "    \"preamp_db\": 0.0,\n"
        "    \"bands\": []\n"
        "  },\n"
        "  \"bt_eq\": {\n"
        "    \"eq_enabled\": true,\n"
        "    \"active_preset_id\": \"retro\",\n"
        "    \"eq_mode\": 1,\n"
        "    \"auto_preamp\": false,\n"
        "    \"preamp_db\": -2.5,\n"
        "    \"bands\": []\n"
        "  }\n"
        "}\n";
    assert(bi_write_file_atomic(spath, seed_settings, strlen(seed_settings)) == 0);

    const char *seed_presets =
        "{\n"
        "  \"custom_presets\": [\n"
        "    {\n"
        "      \"id\": \"custom1\",\n"
        "      \"name\": \"My IEM\",\n"
        "      \"eq_mode\": 1,\n"
        "      \"auto_preamp\": false,\n"
        "      \"preamp_db\": -1.5,\n"
        "      \"bands\": [\n"
        "        {\"type\":1,\"enabled\":true,\"freq\":45,\"gain\":3.5,\"q\":0.9}\n"
        "      ]\n"
        "    }\n"
        "  ]\n"
        "}\n";
    assert(bi_write_file_atomic(ppath, seed_presets, strlen(seed_presets)) == 0);

    /* Ensure usbaudio_state.json indicates daemon NOT running for offline fallback test */
    char usbp[256];
    snprintf(usbp, sizeof(usbp), "%s/usbaudio_state.json", rt);
    const char *offline_usb = "{\"daemon_running\":false,\"connected\":false}\n";
    assert(bi_write_file_atomic(usbp, offline_usb, strlen(offline_usb)) == 0);

    /* 1. List presets (7 built-in + 4 custom) */
    BiEqPresetSummary plist[BI_EQ_MAX_PRESETS];
    int pcnt = bi_common_eq_list_presets(plist, BI_EQ_MAX_PRESETS, 1);
    assert(pcnt == BI_EQ_MAX_PRESETS);
    assert(strcmp(plist[0].id, "flat") == 0 && plist[0].is_custom == 0);
    assert(strcmp(plist[1].id, "harman") == 0 && plist[1].is_custom == 0);
    assert(strcmp(plist[7].id, "custom1") == 0 && plist[7].is_custom == 1);
    assert(strcmp(plist[7].name_zh, "My IEM") == 0);
    assert(strcmp(plist[8].id, "custom2") == 0 && plist[8].is_custom == 1);

    /* 2. Active target mapping via audio_route */
    assert(bi_common_route_set(1, BI_ROUTE_BUILTIN) == 0);
    assert(bi_common_eq_active_target() == BI_EQ_TGT_BUILTIN);
    assert(bi_common_route_set(1, BI_ROUTE_USB) == 0);
    assert(bi_common_eq_active_target() == BI_EQ_TGT_USB);
    assert(bi_common_route_set(1, BI_ROUTE_BT) == 0);
    assert(bi_common_eq_active_target() == BI_EQ_TGT_BT);
    assert(bi_common_route_set(0, BI_ROUTE_BUILTIN) == 0);

    /* 3. Offline set_preset on Built-in + SHM + preserve vol_curve & bt_eq */
    assert(bi_common_eq_set_preset(BI_EQ_TGT_BUILTIN, "harman") == 0);

    int en = 0;
    char pid[32], pnm[64];
    assert(bi_common_eq_get_summary(BI_EQ_TGT_BUILTIN, &en, pid, sizeof(pid), pnm, sizeof(pnm), 0) == 0);
    assert(en == 1);
    assert(strcmp(pid, "harman") == 0);
    assert(strcmp(pnm, "Harman IEM") == 0);

    char bi_shm_p[256];
    snprintf(bi_shm_p, sizeof(bi_shm_p), "%s/usbeq_builtin_params.bin", rt);
    BiEqShm bi_shm;
    assert(bi_eq_shm_read(bi_shm_p, &bi_shm) == 0);
    assert(bi_shm.enabled == 1);
    assert(bi_shm.bands[0].gain_db > 4.4f && bi_shm.bands[0].gain_db < 4.6f);
    assert(bi_shm.bands[1].gain_db > 5.4f && bi_shm.bands[1].gain_db < 5.6f);

    /* Verify settings.json preserved vol_curve=2, eq_install_on_boot=false, bt_eq.preamp_db=-2.5 */
    FILE *sfp = fopen(spath, "rb");
    assert(sfp != NULL);
    char sbuf[8192];
    size_t snr = fread(sbuf, 1, sizeof(sbuf) - 1, sfp);
    fclose(sfp);
    sbuf[snr] = '\0';
    assert(strstr(sbuf, "\"vol_curve\":\t2") != NULL || strstr(sbuf, "\"vol_curve\": 2") != NULL);
    assert(strstr(sbuf, "\"eq_install_on_boot\":\tfalse") != NULL || strstr(sbuf, "\"eq_install_on_boot\": false") != NULL);
    assert(strstr(sbuf, "\"preamp_db\":\t-2.5") != NULL || strstr(sbuf, "\"preamp_db\": -2.5") != NULL);
    assert(strstr(sbuf, "\"retro\"") != NULL);

    /* 4. Offline set_enabled(0) + custom1 preset + USB sw_vol preservation */
    assert(bi_common_eq_set_enabled(BI_EQ_TGT_BUILTIN, 0) == 0);
    assert(bi_common_eq_get_summary(BI_EQ_TGT_BUILTIN, &en, pid, sizeof(pid), pnm, sizeof(pnm), 1) == 0);
    assert(en == 0);

    assert(bi_common_eq_set_preset(BI_EQ_TGT_USB, "custom1") == 0);
    BiEqShm usb_shm;
    assert(bi_eq_shm_read(NULL, &usb_shm) == 0);
    assert(usb_shm.enabled == 1 && usb_shm.eq_mode == 1 && usb_shm.auto_preamp == 0);
    assert(usb_shm.sw_vol_active == 1);
    assert(usb_shm.sw_vol_gain > 0.41f && usb_shm.sw_vol_gain < 0.43f);
    assert(usb_shm.preamp_db < -1.4f && usb_shm.preamp_db > -1.6f);
    assert(usb_shm.bands[0].type == 1 && usb_shm.bands[0].gain_db > 3.4f);

    assert(bi_common_eq_set_preset(BI_EQ_TGT_USB, "off") == 0);
    assert(bi_eq_shm_read(NULL, &usb_shm) == 0);
    assert(usb_shm.enabled == 0);

    /* Unknown preset fails cleanly */
    assert(bi_common_eq_set_preset(BI_EQ_TGT_USB, "nonexistent_preset") != 0);

    /* 5. Live daemon FIFO IPC test for usbaudio_cmd */
    char cmd_fifo[256];
    snprintf(cmd_fifo, sizeof(cmd_fifo), "%s/usbaudio_cmd", rt);
    unlink(cmd_fifo);
    assert(mkfifo(cmd_fifo, 0666) == 0);
    int rfd = open(cmd_fifo, O_RDONLY | O_NONBLOCK);
    assert(rfd >= 0);
    const char *online_usb = "{\"daemon_running\":true,\"connected\":true}\n";
    assert(bi_write_file_atomic(usbp, online_usb, strlen(online_usb)) == 0);

    assert(bi_common_eq_set_enabled(BI_EQ_TGT_BT, 1) == 0);
    assert(bi_common_eq_set_preset(BI_EQ_TGT_BT, "vocal") == 0);
    /* The daemon has not run yet: the panel must already name what is playing */
    assert(bi_common_eq_get_summary(BI_EQ_TGT_BT, &en, pid, sizeof(pid), pnm, sizeof(pnm), 0) == 0);
    assert(strcmp(pid, "vocal") == 0 && strcmp(pnm, "Vocal / ASMR") == 0);
    char fifo_buf[256];
    ssize_t fnr = read(rfd, fifo_buf, sizeof(fifo_buf) - 1);
    assert(fnr > 0);
    fifo_buf[fnr] = '\0';
    assert(strstr(fifo_buf, "eq_set bt 1") != NULL);
    assert(strstr(fifo_buf, "reload") != NULL);
    assert(strstr(fifo_buf, "eq_preset") == NULL);   /* it would replay an older choice over a newer one */
    close(rfd);
    unlink(cmd_fifo);

    char bt_shm_p[256];
    snprintf(bt_shm_p, sizeof(bt_shm_p), "%s/usbeq_bt_params.bin", rt);
    BiEqShm bt_shm;
    assert(bi_eq_shm_read(bt_shm_p, &bt_shm) == 0);
    assert(bt_shm.enabled == 1);
    assert(bt_shm.bands[6].gain_db > 5.4f && bt_shm.bands[6].gain_db < 5.6f);

    /* 6. Bluetooth common helpers */
    BiBtCodecPreset codecs[BI_BT_CODEC_PRESET_COUNT];
    assert(bi_common_bt_codec_presets(codecs, BI_BT_CODEC_PRESET_COUNT) == BI_BT_CODEC_PRESET_COUNT);
    assert(strcmp(codecs[0].token, "auto") == 0);
    assert(strcmp(codecs[1].token, "ldac_hq") == 0);
    assert(strcmp(codecs[2].token, "ldac_abr") == 0);
    assert(strcmp(codecs[3].token, "aptxhd") == 0);
    assert(strcmp(codecs[4].token, "aac") == 0);
    assert(strcmp(codecs[5].token, "sbcxq") == 0);

    char bt_cmd[256], cmd_rd[128];
    snprintf(bt_cmd, sizeof(bt_cmd), "%s/btaudio_cmd", rt);
    assert(bi_write_file_atomic(bt_cmd, "", 0) == 0);
    assert(bi_common_bt_set_codec(2) == 0);
    BiFileCache ccache = {0};
    assert(bi_read_file_cached(bt_cmd, &ccache, cmd_rd, sizeof(cmd_rd), NULL) == 0);
    assert(strcmp(cmd_rd, "codec_preset ldac_abr\n") == 0);

    assert(bi_common_bt_switch_mac("invalid-mac") != 0);
    assert(bi_common_bt_switch_mac("AA:BB:CC:DD:EE:FF") == 0);
    assert(bi_read_file_cached(bt_cmd, &ccache, cmd_rd, sizeof(cmd_rd), NULL) == 0);
    assert(strcmp(cmd_rd, "switch AA:BB:CC:DD:EE:FF\n") == 0);

    /* btaudio_state.json had connected=true from earlier test -> toggle sends disconnect */
    assert(bi_common_bt_toggle_connect() == 0);
    assert(bi_read_file_cached(bt_cmd, &ccache, cmd_rd, sizeof(cmd_rd), NULL) == 0);
    assert(strcmp(cmd_rd, "disconnect\n") == 0);

    /* 7. SettingsUI availability check via BRICK_APPS_DIR */
    char apps_dir[256], sui_sh[320], sui_bin[320], resolved_sh[BI_MAX_PATH];
    snprintf(apps_dir, sizeof(apps_dir), "%s/apps", rt);
    snprintf(sui_sh, sizeof(sui_sh), "%s/SettingsUI/launch.sh", apps_dir);
    snprintf(sui_bin, sizeof(sui_bin), "%s/SettingsUI/settings_ui", apps_dir);
    setenv("BRICK_APPS_DIR", apps_dir, 1);
    assert(bi_settings_ui_available() == 0);
    assert(bi_write_file_atomic(sui_sh, "#!/bin/sh\n", 10) == 0);
    assert(bi_write_file_atomic(sui_bin, "ELF", 3) == 0);
    assert(bi_settings_ui_available() == 1);
    assert(bi_settings_ui_launch_path(resolved_sh, sizeof(resolved_sh)) == 0);
    assert(strcmp(resolved_sh, sui_sh) == 0);

    unsetenv("BRICK_APPS_DIR");
    unsetenv("BRICK_CONFIG_DIR");
    printf("[PASS] test_common_eq_bt_route_and_settings_ui\n");
}

static void test_inode_seqlock_and_tailscale_bool(const char *rt) {
    /* 1. BiFileCache inode change detection for same-size atomic replacement in same second */
    char p[256];
    snprintf(p, sizeof(p), "%s/same_len.txt", rt);
    assert(bi_write_file_atomic(p, "alpha", 5) == 0);
    BiFileCache cache = {0};
    char buf[32];
    size_t len = 0;
    assert(bi_read_file_cached(p, &cache, buf, sizeof(buf), &len) == 0);
    assert(len == 5 && strcmp(buf, "alpha") == 0);
    assert(bi_write_file_atomic(p, "bravo", 5) == 0);
    assert(bi_read_file_cached(p, &cache, buf, sizeof(buf), &len) == 0);
    assert(len == 5 && strcmp(buf, "bravo") == 0);

    /* 2. bi_eq_shm_write odd/even seqlock version invariant */
    BiEqShm eq;
    memset(&eq, 0, sizeof(eq));
    eq.enabled = 1;
    eq.num_bands = 10;
    assert(bi_eq_shm_write(NULL, &eq, 0) == 0);
    BiEqShm rd1;
    assert(bi_eq_shm_read(NULL, &rd1) == 0);
    assert((rd1.version & 1u) == 0u);
    assert(bi_eq_shm_write(NULL, &eq, 1) == 0);
    BiEqShm rd2;
    assert(bi_eq_shm_read(NULL, &rd2) == 0);
    assert((rd2.version & 1u) == 0u && rd2.version > rd1.version);

    /* 3. bi_tailscale_state_read cJSON_IsBool parsing */
    char tsp[256];
    snprintf(tsp, sizeof(tsp), "%s/tailscale_state.json", rt);
    const char *ts_off = "{\"daemon_running\":false,\"backend_state\":\"Stopped\",\"self_ip\":\"\",\"total_peers\":3,\"online_peers\":0}\n";
    assert(bi_write_file_atomic(tsp, ts_off, strlen(ts_off)) == 0);
    BiTailscaleState ts;
    BiFileCache tsc = {0};
    assert(bi_tailscale_state_read(&ts, &tsc) == 0);
    assert(ts.daemon_running == 0 && strcmp(ts.backend_state, "Stopped") == 0);

    const char *ts_on = "{\"daemon_running\":true,\"backend_state\":\"Running\",\"self_ip\":\"100.64.0.1\",\"total_peers\":3,\"online_peers\":2}\n";
    assert(bi_write_file_atomic(tsp, ts_on, strlen(ts_on)) == 0);
    assert(bi_tailscale_state_read(&ts, &tsc) == 0);
    assert(ts.daemon_running == 1 && strcmp(ts.backend_state, "Running") == 0 && ts.online_peers == 2);
    printf("[PASS] test_inode_seqlock_and_tailscale_bool\n");
}

static void test_player_preempt_no_peers(void) {
    assert(bi_player_preempt_others(BI_PLAYER_SONATA) == 0);
    assert(bi_player_preempt_others(BI_PLAYER_KIKOERU) == 0);
    assert(bi_player_preempt_others(BI_PLAYER_NONE) == 0);
    printf("[PASS] test_player_preempt_no_peers\n");
}

static void test_powertuner_state(const char *rt) {
    char pidp[256], statep[256], line[32];
    snprintf(pidp, sizeof(pidp), "%s/powertuner_daemon.pid", rt);
    snprintf(statep, sizeof(statep), "%s/powertuner_state.json", rt);
    const char *json = "{\"preset\":4,\"uv_tier\":2,\"freq_step\":9,\"cores\":4,\"uv_steps\":4,\"eco_mode\":2,\"thermal_mode\":1}\n";
    assert(bi_write_file_atomic(statep, json, strlen(json)) == 0);

    /* No daemon: a leftover state file must be ignored and the caller's values kept */
    int tune = -7, eco = -7;
    unlink(pidp);
    assert(bi_powertuner_state_read(&tune, &eco) != 0);
    assert(tune == -7 && eco == -7);

    /* Stand-in daemon: any live process whose argv[0] says powertuner */
    pid_t child = fork();
    assert(child >= 0);
    if (child == 0) {
        execl("/bin/sleep", "powertuner_daemon", "10", (char *)NULL);
        _exit(127);
    }
    int n = snprintf(line, sizeof(line), "%d\n", (int)child);
    assert(bi_write_file_atomic(pidp, line, (size_t)n) == 0);
    int rc = -1;
    for (int i = 0; i < 100 && rc != 0; i++) {
        usleep(10000); /* wait for exec to replace argv */
        rc = bi_powertuner_state_read(&tune, &eco);
    }
    assert(rc == 0 && tune == 4 && eco == 2);

    kill(child, SIGKILL);
    waitpid(child, NULL, 0);
    assert(bi_powertuner_state_read(&tune, &eco) != 0);
    printf("[PASS] test_powertuner_state\n");
}

static void test_monotonic_tiebreak_and_lock_timeout(const char *rt) {
    /* 1. Verify bi_now_ms_monotonic() advances cleanly and tie-break picks newer player */
    uint64_t t1 = bi_now_ms_monotonic();
    usleep(5000);
    uint64_t t2 = bi_now_ms_monotonic();
    assert(t2 >= t1);

    BiPlayerState kst = {0}, sst = {0}, act = {0};
    kst.player = BI_PLAYER_KIKOERU;
    kst.status = BI_PLAY_PAUSED;
    snprintf(kst.title, sizeof(kst.title), "Kikoeru Older");
    assert(bi_player_state_publish(NULL, &kst, t1, 1) == 0);

    sst.player = BI_PLAYER_SONATA;
    sst.status = BI_PLAY_PAUSED;
    snprintf(sst.title, sizeof(sst.title), "Sonata Newer");
    assert(bi_player_state_publish(NULL, &sst, t2 + 10ULL, 1) == 0);

    assert(bi_player_get_active(&act) == 1);
    assert(act.player == BI_PLAYER_SONATA);

    /* 2. Verify bi_audio_route_lock() times out cleanly instead of blocking forever */
    char lp[256];
    snprintf(lp, sizeof(lp), "%s/audio_route.lock", rt);
    int held_fd = open(lp, O_CREAT | O_RDWR | O_CLOEXEC, 0644);
    assert(held_fd >= 0);
    assert(flock(held_fd, LOCK_EX) == 0);

    setenv("BI_AUDIO_ROUTE_LOCK_TIMEOUT_MS", "50", 1);
    uint64_t lstart = bi_now_ms_monotonic();
    int lrc = bi_audio_route_lock();
    uint64_t lelapsed = bi_now_ms_monotonic() - lstart;
    unsetenv("BI_AUDIO_ROUTE_LOCK_TIMEOUT_MS");
    assert(lrc < 0);
    assert(lelapsed >= 40ULL && lelapsed < 1000ULL);

    flock(held_fd, LOCK_UN);
    close(held_fd);

    int ok_fd = bi_audio_route_lock();
    assert(ok_fd >= 0);
    bi_audio_route_unlock(ok_fd);
    printf("[PASS] test_monotonic_tiebreak_and_lock_timeout\n");
}

int main(void) {
    char rt[128];
    snprintf(rt, sizeof(rt), "/tmp/bricktodap_test_ipc_%ld", (long)getpid());
    cleanup_dir(rt);
    bi_set_runtime_dir(rt);

    test_json_escape();
    test_atomic_and_cache(rt);
    test_player_throttle_and_roundtrip();
    test_audio_route_and_eq_shm();
    test_bt_usb_json_booleans(rt);
    test_common_eq_bt_route_and_settings_ui(rt);
    test_inode_seqlock_and_tailscale_bool(rt);
    test_player_preempt_no_peers();
    test_powertuner_state(rt);
    test_monotonic_tiebreak_and_lock_timeout(rt);

    cleanup_dir(rt);
    printf("ALL test_ipc TESTS PASSED\n");
    return 0;
}
