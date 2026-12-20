#ifndef BRICK_AUDIO_H
#define BRICK_AUDIO_H

/*
 * libbrick_audio — Unified DSP, Oversampling, Native DSD, 10-Band EQ & 4KB Probe
 *
 * Pure C/C++ library — zero UI/SDL coupling; zero changes to DSP math or usbdevfs timing.
 */

#include "os_engine.h"
#include "os_alsa_dsd.h"
#include "os_usb_dsd.h"
#include "eq_common.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BA_CODEC_UNKNOWN = 0,
    BA_CODEC_FLAC,
    BA_CODEC_WAV,
    BA_CODEC_DSF,
    BA_CODEC_DFF,
    BA_CODEC_MP3,
    BA_CODEC_OGG,
    BA_CODEC_M4A
} BaAudioCodec;

typedef struct {
    BaAudioCodec codec;
    char         codec_name[16];
    int          sample_rate;
    int          channels;
    int          bits_per_sample;
    int          is_dsd;
    uint64_t     total_samples;
    uint32_t     duration_ms;
} BaAudioProbeInfo;

/* Lightweight pure-C 4KB audio header prober (no FFmpeg startup cost) */
int ba_probe_file_header(const char *path, BaAudioProbeInfo *out);
int ba_probe_buffer_header(const uint8_t *buf, size_t len, BaAudioProbeInfo *out);

#ifdef __cplusplus
}
#endif

#endif /* BRICK_AUDIO_H */
