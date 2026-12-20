#define _POSIX_C_SOURCE 200809L

#include "brick_audio.h"

#include <stdio.h>
#include <string.h>

static uint32_t read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint32_t read_le32(const uint8_t *p) {
    return ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[1] << 8) | (uint32_t)p[0];
}

static uint64_t read_le64(const uint8_t *p) {
    return (uint64_t)read_le32(p) | ((uint64_t)read_le32(p + 4) << 32);
}

static uint64_t read_be64(const uint8_t *p) {
    return ((uint64_t)read_be32(p) << 32) | (uint64_t)read_be32(p + 4);
}

static size_t skip_id3v2(const uint8_t *buf, size_t len) {
    if (len >= 10 && memcmp(buf, "ID3", 3) == 0) {
        size_t sz = (((size_t)(buf[6] & 0x7Fu) << 21) |
                     ((size_t)(buf[7] & 0x7Fu) << 14) |
                     ((size_t)(buf[8] & 0x7Fu) << 7) |
                     ((size_t)(buf[9] & 0x7Fu)));
        size_t tot = 10u + sz;
        if (tot < len) return tot;
    }
    return 0;
}

int ba_probe_buffer_header(const uint8_t *buf, size_t len, BaAudioProbeInfo *out) {
    if (!buf || len < 16 || !out) return -1;
    memset(out, 0, sizeof(*out));
    snprintf(out->codec_name, sizeof(out->codec_name), "UNKNOWN");

    size_t off = skip_id3v2(buf, len);
    const uint8_t *p = buf + off;
    size_t rem = len - off;

    /* FLAC: "fLaC" + STREAMINFO metadata block (type 0, length 34) */
    if (rem >= 42 && memcmp(p, "fLaC", 4) == 0) {
        out->codec = BA_CODEC_FLAC;
        snprintf(out->codec_name, sizeof(out->codec_name), "FLAC");
        if ((p[4] & 0x7Fu) == 0u) {
            const uint8_t *si = p + 8;
            uint32_t sr = ((uint32_t)si[10] << 12) | ((uint32_t)si[11] << 4) |
                          ((uint32_t)(si[12] >> 4) & 0x0Fu);
            int ch = ((si[12] >> 1) & 0x07) + 1;
            int bps = (((si[12] & 0x01) << 4) | ((si[13] >> 4) & 0x0F)) + 1;
            uint64_t ts = ((uint64_t)(si[13] & 0x0F) << 32) | (uint64_t)read_be32(si + 14);
            out->sample_rate = (int)sr;
            out->channels = ch;
            out->bits_per_sample = bps;
            out->total_samples = ts;
            if (sr > 0) out->duration_ms = (uint32_t)((ts * 1000ULL) / sr);
        }
        return 0;
    }

    /* WAV: "RIFF"...."WAVE" */
    if (rem >= 44 && memcmp(p, "RIFF", 4) == 0 && memcmp(p + 8, "WAVE", 4) == 0) {
        out->codec = BA_CODEC_WAV;
        snprintf(out->codec_name, sizeof(out->codec_name), "WAV");
        size_t pos = 12;
        uint32_t data_bytes = 0;
        while (pos + 8 <= rem) {
            uint32_t csz = read_le32(p + pos + 4);
            if (memcmp(p + pos, "fmt ", 4) == 0 && pos + 24 <= rem && csz >= 16) {
                out->channels = (int)((uint16_t)p[pos + 10] | ((uint16_t)p[pos + 11] << 8));
                out->sample_rate = (int)read_le32(p + pos + 12);
                out->bits_per_sample = (int)((uint16_t)p[pos + 22] | ((uint16_t)p[pos + 23] << 8));
            } else if (memcmp(p + pos, "data", 4) == 0) {
                data_bytes = csz;
                break;
            }
            size_t step = 8u + (size_t)csz + (csz & 1u);
            if (step < 8u || pos + step > rem) break;
            pos += step;
        }
        if (data_bytes > 0 && out->sample_rate > 0 && out->channels > 0 && out->bits_per_sample > 0) {
            uint64_t frame_bytes = (uint64_t)out->channels * (uint64_t)(out->bits_per_sample / 8);
            if (frame_bytes > 0) {
                out->total_samples = (uint64_t)data_bytes / frame_bytes;
                out->duration_ms = (uint32_t)((out->total_samples * 1000ULL) / (uint64_t)out->sample_rate);
            }
        }
        return 0;
    }

    /* DSF: "DSD " chunk + "fmt " chunk */
    if (rem >= 80 && memcmp(p, "DSD ", 4) == 0 && memcmp(p + 28, "fmt ", 4) == 0) {
        out->codec = BA_CODEC_DSF;
        snprintf(out->codec_name, sizeof(out->codec_name), "DSF");
        out->is_dsd = 1;
        out->channels = (int)read_le32(p + 52);
        out->sample_rate = (int)read_le32(p + 56);
        out->bits_per_sample = 1;
        out->total_samples = read_le64(p + 64);
        if (out->sample_rate > 0) {
            out->duration_ms = (uint32_t)((out->total_samples * 1000ULL) / (uint64_t)out->sample_rate);
        }
        return 0;
    }

    /* DSDIFF / DFF: "FRM8".... "DSD " */
    if (rem >= 64 && memcmp(p, "FRM8", 4) == 0 && memcmp(p + 12, "DSD ", 4) == 0) {
        out->codec = BA_CODEC_DFF;
        snprintf(out->codec_name, sizeof(out->codec_name), "DFF");
        out->is_dsd = 1;
        out->bits_per_sample = 1;
        size_t pos = 16;
        while (pos + 12 <= rem) {
            uint64_t csz = read_be64(p + pos + 4);
            if (memcmp(p + pos, "PROP", 4) == 0 && pos + 16 <= rem) {
                size_t sub = pos + 16;
                size_t sub_end = (csz <= (uint64_t)(rem - pos - 12)) ? (pos + 12 + (size_t)csz) : rem;
                while (sub + 12 <= sub_end) {
                    uint64_t ssz = read_be64(p + sub + 4);
                    if (memcmp(p + sub, "FS  ", 4) == 0 && sub + 16 <= sub_end) {
                        out->sample_rate = (int)read_be32(p + sub + 12);
                    } else if (memcmp(p + sub, "CHNL", 4) == 0 && sub + 14 <= sub_end) {
                        out->channels = ((int)p[sub + 12] << 8) | (int)p[sub + 13];
                    }
                    if (ssz == 0 || ssz > (uint64_t)(sub_end - sub - 12)) break;
                    sub += 12 + (size_t)ssz;
                }
                break;
            }
            if (csz == 0 || csz > (uint64_t)(rem - pos - 12)) break;
            pos += 12 + (size_t)csz;
        }
        return 0;
    }

    /* OGG / M4A / MP3 basic identification */
    if (rem >= 36 && memcmp(p, "OggS", 4) == 0) {
        out->codec = BA_CODEC_OGG;
        snprintf(out->codec_name, sizeof(out->codec_name), "OGG");
        if (memcmp(p + 28, "\x01vorbis", 7) == 0 && rem >= 44) {
            out->channels = p[39];
            out->sample_rate = (int)read_le32(p + 40);
        }
        return 0;
    }
    if (len >= 12 && memcmp(buf + 4, "ftyp", 4) == 0) {
        out->codec = BA_CODEC_M4A;
        snprintf(out->codec_name, sizeof(out->codec_name), "M4A");
        return 0;
    }
    if (rem >= 4 && p[0] == 0xFF && (p[1] & 0xE0u) == 0xE0u) {
        static const int SR_MPEG1[4] = { 44100, 48000, 32000, 0 };
        out->codec = BA_CODEC_MP3;
        snprintf(out->codec_name, sizeof(out->codec_name), "MP3");
        int sr_idx = (p[2] >> 2) & 0x03;
        int mode = (p[3] >> 6) & 0x03;
        out->sample_rate = SR_MPEG1[sr_idx];
        out->channels = (mode == 3) ? 1 : 2;
        out->bits_per_sample = 16;
        return 0;
    }

    return -1;
}

int ba_probe_file_header(const char *path, BaAudioProbeInfo *out) {
    if (!path || !out) return -1;
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    uint8_t buf[4096];
    size_t nr = fread(buf, 1, sizeof(buf), f);
    if (nr >= 10 && memcmp(buf, "ID3", 3) == 0) {
        size_t id3_sz = (((size_t)(buf[6] & 0x7Fu) << 21) |
                         ((size_t)(buf[7] & 0x7Fu) << 14) |
                         ((size_t)(buf[8] & 0x7Fu) << 7) |
                         ((size_t)(buf[9] & 0x7Fu)));
        size_t skip = 10u + id3_sz;
        if (skip >= nr && skip <= 32u * 1024u * 1024u) {
            if (fseek(f, (long)skip, SEEK_SET) == 0) {
                nr = fread(buf, 1, sizeof(buf), f);
            }
        }
    }
    fclose(f);
    return ba_probe_buffer_header(buf, nr, out);
}
