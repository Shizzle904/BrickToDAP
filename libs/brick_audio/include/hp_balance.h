#ifndef BRICK_HP_BALANCE_H
#define BRICK_HP_BALANCE_H

/*
 * System-wide headphone attenuation and left/right balance.
 * Settings saves <config dir>/hpbalance.cfg, the usbaudio service publishes it with the jack state
 * to HP_BAL_FILE, and the usbeq ALSA plugin, which every output goes through, applies it.
 * Header-only and free of ALSA so that all three and the host test share it.
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define HP_BAL_CFG   "hpbalance.cfg"
#ifndef HP_BAL_FILE
#define HP_BAL_FILE  "/tmp/hp_balance"
#endif
#define HP_BAL_MAX   10     /* dB, either way */
/* Settings creates this to have the service publish again; not the EQ reload, which also
 * rewrites the hardware volume and is audible on a USB DAC. */
#define HP_BAL_RELOAD_NAME "hp_balance.reload"
#define HP_BAL_RELOAD      "/tmp/" HP_BAL_RELOAD_NAME
#define HP_RAMP_S    0.015  /* time constant of a change */

typedef struct {
    int atten;      /* 0, 6 or 12 dB */
    int balance;    /* < 0 turns the right channel down, > 0 the left, in dB */
} HpBal;

typedef enum { HP_S16, HP_S24_3, HP_S24, HP_S32, HP_FLOAT } HpFmt;

static inline HpBal hp_clamp(HpBal b) {
    b.atten = b.atten >= 12 ? 12 : b.atten >= 6 ? 6 : 0;
    if (b.balance > HP_BAL_MAX) b.balance = HP_BAL_MAX;
    if (b.balance < -HP_BAL_MAX) b.balance = -HP_BAL_MAX;
    return b;
}

static inline void hp_cfg_load(const char *path, HpBal *b) {
    b->atten = b->balance = 0;
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[64];
    while (fgets(line, sizeof(line), f)) {
        sscanf(line, "atten=%d", &b->atten);
        sscanf(line, "balance=%d", &b->balance);
    }
    fclose(f);
    *b = hp_clamp(*b);
}

/* The published line: attenuation, balance, headphones plugged. */
static inline int hp_publish_format(char *out, size_t sz, HpBal b, int plugged) {
    return snprintf(out, sz, "%d %d %d\n", b.atten, b.balance, plugged ? 1 : 0);
}

/* Linear gains for one output. The built-in card also drives the speaker, so it is only
 * touched with headphones in; a USB DAC and Bluetooth always are. */
static inline void hp_gains(HpBal b, int builtin, int plugged, double g[2]) {
    b = hp_clamp(b);
    g[0] = g[1] = 1.0;
    if (builtin && !plugged) return;
    int l = b.atten + (b.balance > 0 ? b.balance : 0);
    int r = b.atten + (b.balance < 0 ? -b.balance : 0);
    if (l) g[0] = pow(10.0, -l / 20.0);
    if (r) g[1] = pow(10.0, -r / 20.0);
}

static inline void hp_read(const char *path, int builtin, double g[2]) {
    HpBal b = { 0, 0 };
    int plugged = 0;
    FILE *f = fopen(path, "r");
    if (f) {
        if (fscanf(f, "%d %d %d", &b.atten, &b.balance, &plugged) != 3) b.atten = b.balance = 0;
        fclose(f);
    }
    hp_gains(b, builtin, plugged, g);
}

/* DSD over PCM: the top byte of each sample alternates 0x05 / 0xFA. Any gain would destroy it. */
static inline int hp_is_dop(const uint8_t *p, size_t step, HpFmt fmt, size_t frames) {
    int top = fmt == HP_S32 ? 3 : (fmt == HP_S24 || fmt == HP_S24_3) ? 2 : -1;
    if (top < 0 || frames < 8) return 0;
    uint8_t first = p[top];
    if (first != 0x05 && first != 0xFA) return 0;
    for (size_t i = 1; i < 8; i++)
        if (p[i * step + top] != ((i & 1) ? (uint8_t)(first ^ 0xFF) : first)) return 0;
    return 1;
}

/* Per-sample share of the remaining distance, so a change takes as long at any rate. */
static inline double hp_ramp(unsigned rate) { return 1.0 / ((rate ? rate : 48000) * HP_RAMP_S); }

/* Scales one channel in place, gliding from *cur to target. msb: S24 kept in the top bytes. */
static inline void hp_scale(uint8_t *p, size_t step, HpFmt fmt, int msb, size_t frames,
                            double *cur, double target, double ramp, uint32_t *rng) {
    double g = *cur;
    for (size_t i = 0; i < frames; i++, p += step) {
        if (g != target) {
            g += (target - g) * ramp;
            if (fabs(target - g) < 1e-4) g = target;
        }
        if (fmt == HP_S16) {
            int16_t v;
            memcpy(&v, p, 2);
            uint32_t x = *rng;
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            *rng = x;
            double dither = ((double)(x & 0xFFFF) - (double)(x >> 16)) / 65536.0;
            long o = lrint(v * g + (g < 1.0 ? dither : 0.0));
            v = (int16_t)(o > 32767 ? 32767 : o < -32768 ? -32768 : o);
            memcpy(p, &v, 2);
        } else if (fmt == HP_S24_3) {
            int32_t v = (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) >> 8;
            v = (int32_t)lrint(v * g);
            p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16);
        } else if (fmt == HP_FLOAT) {
            float v;
            memcpy(&v, p, 4);
            v = (float)(v * g);
            memcpy(p, &v, 4);
        } else {
            int32_t v;
            memcpy(&v, p, 4);
            if (fmt == HP_S24 && !msb) {
                v = (int32_t)((uint32_t)v << 8) >> 8;
                v = (int32_t)lrint(v * g) & 0x00ffffff;
            } else {
                v = (int32_t)llrint(v * g);
                if (fmt == HP_S24) v = (int32_t)((uint32_t)v & 0xffffff00u);
            }
            memcpy(p, &v, 4);
        }
    }
    *cur = g;
}

#endif
