#define _POSIX_C_SOURCE 200809L

#include "brick_audio.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void test_flat_response(void) {
    UsbAudioSettings s;
    eq_settings_default(&s);
    UsbEqShm shm;
    eq_settings_to_shm(&s, &shm);

    for (int f = 30; f <= 16000; f *= 2) {
        double db = eq_eval_response_db(&shm, (double)f, 48000.0);
        assert(fabs(db) < 1e-6);
    }
    assert(fabsf(eq_compute_effective_preamp_db(&shm)) < 1e-6f);
    printf("[pass] test_flat_response\n");
}

static void test_peaking_and_shelves(void) {
    UsbAudioSettings s;
    eq_settings_default(&s);
    s.auto_preamp = 0;
    s.preamp_db = 0.0f;
    s.bands[5].freq_hz = 1000.0f;
    s.bands[5].gain_db = 6.0f;
    s.bands[5].q = 2.0f;
    s.bands[5].type = EQ_TYPE_PK;

    UsbEqShm shm;
    eq_settings_to_shm(&s, &shm);

    double at_1k = eq_eval_response_db(&shm, 1000.0, 48000.0);
    double at_20 = eq_eval_response_db(&shm, 20.0, 48000.0);
    assert(fabs(at_1k - 6.0) < 0.05);
    assert(fabs(at_20) < 0.1);

    eq_settings_default(&s);
    s.auto_preamp = 0;
    s.bands[0].type = EQ_TYPE_LS;
    s.bands[0].freq_hz = 100.0f;
    s.bands[0].gain_db = 6.0f;
    s.bands[0].q = 0.707f;
    eq_settings_to_shm(&s, &shm);
    assert(eq_eval_response_db(&shm, 20.0, 48000.0) > 5.5);
    assert(fabs(eq_eval_response_db(&shm, 10000.0, 48000.0)) < 0.1);

    eq_settings_default(&s);
    s.auto_preamp = 0;
    s.bands[9].type = EQ_TYPE_HS;
    s.bands[9].freq_hz = 8000.0f;
    s.bands[9].gain_db = -6.0f;
    s.bands[9].q = 0.707f;
    eq_settings_to_shm(&s, &shm);
    assert(eq_eval_response_db(&shm, 18000.0, 48000.0) < -5.0);
    assert(fabs(eq_eval_response_db(&shm, 100.0, 48000.0)) < 0.1);

    printf("[pass] test_peaking_and_shelves\n");
}

static void test_auto_preamp_prevents_clipping(void) {
    EqPreset presets[USBEQ_MAX_PRESETS];
    int count = 0;
    eq_init_builtin_presets(presets, &count);
    assert(count == USBEQ_MAX_PRESETS);

    UsbAudioSettings s;
    eq_settings_default(&s);
    eq_apply_preset_to_settings(&presets[2], &s);
    UsbEqShm shm;
    eq_settings_to_shm(&s, &shm);

    float pa = eq_compute_effective_preamp_db(&shm);
    assert(pa < -5.0f && pa >= -15.0f);
    for (int i = 0; i < 60; i++) {
        double f = 20.0 * pow(1000.0, (double)i / 59.0);
        double db = eq_eval_response_db(&shm, f, 48000.0);
        assert(db <= 0.15);
    }
    printf("[pass] test_auto_preamp_prevents_clipping (preamp=%.2f dB)\n", pa);
}

static void test_json_roundtrip(void) {
    const char *spath = "/tmp/test_usbaudio_settings.json";
    const char *ppath = "/tmp/test_usbaudio_presets.json";
    unlink(spath);
    unlink(ppath);

    UsbAudioSettings s, s2;
    eq_settings_default(&s);
    s.vol_curve = VOL_CURVE_FULL_DB;
    s.eq_mode = EQ_MODE_PEQ;
    s.bands[3].type = EQ_TYPE_LS;
    s.bands[3].freq_hz = 180.0f;
    s.bands[3].gain_db = -3.5f;
    s.bands[3].q = 2.2f;
    s.builtin_eq.eq_enabled = 1;
    s.builtin_eq.eq_mode = EQ_MODE_GEQ;
    snprintf(s.builtin_eq.active_preset_id, sizeof(s.builtin_eq.active_preset_id), "vocal");
    s.builtin_eq.bands[5].gain_db = 4.5f;
    s.bt_eq.eq_enabled = 1;
    s.bt_eq.eq_mode = EQ_MODE_PEQ;
    snprintf(s.bt_eq.active_preset_id, sizeof(s.bt_eq.active_preset_id), "bass");
    s.bt_eq.bands[1].gain_db = 5.5f;
    assert(eq_save_settings_json(spath, &s) == 0);
    assert(eq_load_settings_json(spath, &s2) == 0);
    assert(s2.vol_curve == VOL_CURVE_FULL_DB);
    assert(s2.eq_mode == EQ_MODE_PEQ);
    assert(s2.bands[3].type == EQ_TYPE_LS);
    assert(fabsf(s2.bands[3].freq_hz - 180.0f) < 0.01f);
    assert(fabsf(s2.bands[3].gain_db + 3.5f) < 0.01f);
    assert(fabsf(s2.bands[3].q - 2.2f) < 0.01f);
    assert(s2.builtin_eq.eq_enabled == 1);
    assert(strcmp(s2.builtin_eq.active_preset_id, "vocal") == 0);
    assert(fabsf(s2.builtin_eq.bands[5].gain_db - 4.5f) < 0.01f);
    assert(fabsf(s2.builtin_eq.bands[3].gain_db) < 0.01f);
    assert(s2.bt_eq.eq_enabled == 1);
    assert(s2.bt_eq.eq_mode == EQ_MODE_PEQ);
    assert(strcmp(s2.bt_eq.active_preset_id, "bass") == 0);
    assert(fabsf(s2.bt_eq.bands[1].gain_db - 5.5f) < 0.01f);

    EqProfile btp;
    eq_settings_get_profile(&s2, EQ_TARGET_BLUETOOTH, &btp);
    assert(btp.eq_enabled == 1 && strcmp(btp.active_preset_id, "bass") == 0);
    btp.bands[2].gain_db = 3.0f;
    eq_settings_set_profile(&s2, EQ_TARGET_BLUETOOTH, &btp);
    assert(fabsf(s2.bt_eq.bands[2].gain_db - 3.0f) < 0.01f);
    UsbEqShm bt_shm;
    eq_profile_to_shm(&btp, &bt_shm);
    assert(eq_shm_write_path("/tmp/test_usbeq_bt_params.bin", &bt_shm, 0) == 0);
    unlink("/tmp/test_usbeq_bt_params.bin");

    EqPreset presets[USBEQ_MAX_PRESETS], loaded[USBEQ_MAX_PRESETS];
    int count = 0;
    eq_init_builtin_presets(presets, &count);
    presets[USBEQ_BUILTIN_PRESETS].bands[0].gain_db = 7.5f;
    assert(eq_save_presets_json(ppath, presets, count) == 0);
    int n2 = eq_load_presets_json(ppath, loaded, USBEQ_MAX_PRESETS);
    assert(n2 == USBEQ_MAX_PRESETS);
    assert(fabsf(loaded[USBEQ_BUILTIN_PRESETS].bands[0].gain_db - 7.5f) < 0.01f);

    unlink(spath);
    unlink(ppath);
    printf("[pass] test_json_roundtrip\n");
}

static void test_auto_preamp_sample_rates(void) {
    UsbAudioSettings s;
    eq_settings_default(&s);
    s.auto_preamp = 1;
    s.bands[9].type = EQ_TYPE_HS;
    s.bands[9].freq_hz = 12000.0f;
    s.bands[9].gain_db = 8.0f;
    s.bands[9].q = 0.707f;

    UsbEqShm shm;
    eq_settings_to_shm(&s, &shm);

    static const double srs[] = { 44100.0, 48000.0, 96000.0 };
    for (size_t k = 0; k < 3; k++) {
        double sr = srs[k];
        float pa = eq_compute_effective_preamp_db_sr(&shm, sr);
        assert(pa < -5.0f && pa >= -15.0f);
        for (int i = 0; i < 60; i++) {
            double f = 20.0 * pow(1000.0, (double)i / 59.0);
            if (f > 0.48 * sr) break;
            double db = eq_eval_response_db(&shm, f, sr);
            assert(db <= 0.15);
        }
    }
    printf("[pass] test_auto_preamp_sample_rates\n");
}

static void test_audio_header_probe(void) {
    /* Synthetic 96k/24b stereo FLAC STREAMINFO (1s = 96000 samples) */
    uint8_t flac[42];
    memset(flac, 0, sizeof(flac));
    memcpy(flac, "fLaC", 4);
    flac[4] = 0x80; flac[7] = 34;
    /* sr=96000 (0x17700), ch=2 -> (1<<1)=2, bps=24 -> 23 (0x17) */
    flac[18] = 0x17; flac[19] = 0x70; flac[20] = 0x03; flac[21] = 0x70;
    flac[23] = 0x01; flac[24] = 0x77; flac[25] = 0x00;

    BaAudioProbeInfo info;
    assert(ba_probe_buffer_header(flac, sizeof(flac), &info) == 0);
    assert(info.codec == BA_CODEC_FLAC);
    assert(info.sample_rate == 96000);
    assert(info.channels == 2);
    assert(info.bits_per_sample == 24);
    assert(info.duration_ms == 1000u);

    /* Synthetic 44.1k/16b stereo WAV */
    uint8_t wav[44];
    memset(wav, 0, sizeof(wav));
    memcpy(wav, "RIFF", 4);
    memcpy(wav + 8, "WAVEfmt ", 8);
    wav[16] = 16; wav[20] = 1; wav[22] = 2;
    wav[24] = 0x44; wav[25] = 0xAC; /* 44100 LE */
    wav[34] = 16;
    memcpy(wav + 36, "data", 4);
    wav[41] = 0x20; wav[42] = 0x02; /* 176400 bytes = 1s */
    /* fix exact 176400 = 0x0002B110 */
    wav[40] = 0x10; wav[41] = 0xB1; wav[42] = 0x02; wav[43] = 0x00;
    assert(ba_probe_buffer_header(wav, sizeof(wav), &info) == 0);
    assert(info.codec == BA_CODEC_WAV);
    assert(info.sample_rate == 44100 && info.channels == 2 && info.bits_per_sample == 16);
    assert(info.duration_ms == 1000u);

    printf("[pass] test_audio_header_probe\n");
}

static void test_preamp_cache_invalidation_and_seqlock_edge(void) {
    UsbAudioSettings s;
    eq_settings_default(&s);
    UsbEqShm shm;
    eq_settings_to_shm(&s, &shm);
    shm.version = 0;

    float pa1 = eq_compute_effective_preamp_db_sr(&shm, 48000.0);
    assert(fabsf(pa1) < 1e-6f);

    /* Mutate gain in-place while leaving shm.version == 0; FNV hash cache must recompute */
    shm.bands[2].enabled = 1;
    shm.bands[2].type = EQ_TYPE_PK;
    shm.bands[2].freq_hz = 1000.0f;
    shm.bands[2].q = 1.4f;
    shm.bands[2].gain_db = 9.0f;
    float pa2 = eq_compute_effective_preamp_db_sr(&shm, 48000.0);
    assert(pa2 < pa1 - 3.0f);

    /* Odd/even seqlock invariant on eq_shm_write_path */
    const char *shmp = "/tmp/test_usbeq_seqlock.bin";
    unlink(shmp);
    assert(eq_shm_write_path(shmp, &shm, 0) == 0);
    assert(eq_shm_write_path(shmp, &shm, 1) == 0);
    FILE *fp = fopen(shmp, "rb");
    assert(fp != NULL);
    UsbEqShm rd;
    assert(fread(&rd, sizeof(rd), 1, fp) == 1);
    fclose(fp);
    unlink(shmp);
    assert((rd.version & 1u) == 0u && rd.version >= 4u);

    /* Non-finite band values must not yield NaN preamp */
    shm.bands[3].gain_db = NAN;
    shm.bands[3].freq_hz = INFINITY;
    shm.bands[3].q = NAN;
    float pa3 = eq_compute_effective_preamp_db_sr(&shm, 48000.0);
    assert(isfinite(pa3));
    printf("[pass] test_preamp_cache_invalidation_and_seqlock_edge\n");
}

int main(void) {
    test_flat_response();
    test_peaking_and_shelves();
    test_auto_preamp_prevents_clipping();
    test_auto_preamp_sample_rates();
    test_json_roundtrip();
    test_audio_header_probe();
    test_preamp_cache_invalidation_and_seqlock_edge();
    printf("ALL test_eq TESTS PASSED\n");
    return 0;
}
