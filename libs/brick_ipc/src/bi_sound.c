#define _POSIX_C_SOURCE 200809L
#include "bi_sound.h"
#include "brick_ipc.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define SONATA_CFG "/mnt/SDCARD/Apps/SonataBrick/settings.cfg"

typedef struct { const char *key; size_t off; int lo, hi, def; } SoundKey;
#define F(m) offsetof(BiSoundCfg, m)

/* Same key names as Sonata's settings.cfg, so one reader handles both files. */
static const SoundKey k_keys[] = {
    { "tube",        F(tube_on),     0,    1,    0 },
    { "tube_preset", F(tube_preset), 0,    4,    2 },
    { "tube_match",  F(tube_match),  0,    1,    1 },
    { "xfeed",       F(xf_on),       0,    1,    0 },
    { "xfeed_fcut",  F(xf_fcut),     300,  2000, 700 },
    { "xfeed_feed",  F(xf_feed),     10,   150,  45 },
    { "os_out_mode", F(os_out),      0,    6,    0 },
    { "os_filter",   F(os_filter),   0,    11,   5 },
    { "os_mult",       F(os_mult),       0,    2,    1 },
    { "os_avoid_352k", F(os_avoid_352k), 0,    1,    0 },
    { "os_dsd_mode", F(os_dsd),      0,    1,    0 },
    { "os_headroom", F(os_headroom), 0,    2,    2 },
    { "bt_gain",     F(bt_loud),     0,    3,    0 },
    { "style",       F(style),       0,    3,    0 },
    { "style_level", F(style_level), 0,    2,    1 },
    { "style_opt1",  F(style_opt1),  0,    2,    0 },
    { "style_opt2",  F(style_opt2),  0,    2,    0 },
    { "ir",          F(ir_on),       0,    1,    0 },
    { "ir_mix",      F(ir_mix),      0,    100,  100 },
};
#define KEY_COUNT ((int)(sizeof(k_keys) / sizeof(k_keys[0])))

static const int k_tube_lo[BI_SOUND_TUBE_PARAMS]  = { 0,   0,   -120, 0,   -120 };
static const int k_tube_hi[BI_SOUND_TUBE_PARAMS]  = { 200, 200, 0,    100, 120 };
static const int k_tube_def[BI_SOUND_TUBE_PARAMS] = { 40,  20,  -40,  5,   -10 };

static int *field(BiSoundCfg *c, size_t off) { return (int *)(void *)((char *)c + off); }

void bi_sound_defaults(BiSoundCfg *c) {
    memset(c, 0, sizeof(*c));
    for (int i = 0; i < KEY_COUNT; i++) *field(c, k_keys[i].off) = k_keys[i].def;
    memcpy(c->tube_v, k_tube_def, sizeof(c->tube_v));
}

static int cfg_path(char *out, size_t sz) {
    char dir[512];
    if (bi_resolve_asset_path(BI_ASSET_CONFIG_DIR, NULL, dir, sizeof(dir)) != 0) return -1;
    int n = snprintf(out, sz, "%s/sound.cfg", dir);
    return n > 0 && (size_t)n < sz ? 0 : -1;
}

static int clamp_i(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

int bi_sound_load_file(const char *path, BiSoundCfg *c) {
    bi_sound_defaults(c);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq++ = 0;
        if (strcmp(line, "tube_custom") == 0) {
            for (int i = 0; i < BI_SOUND_TUBE_PARAMS; i++) {
                char *end;
                long v = strtol(eq, &end, 10);
                if (end == eq) break;
                c->tube_v[i] = clamp_i((int)v, k_tube_lo[i], k_tube_hi[i]);
                if (*end != ',') break;
                eq = end + 1;
            }
            continue;
        }
        if (strcmp(line, "ir_file") == 0) {
            eq[strcspn(eq, "\r\n")] = 0;
            /* a bare file name: nothing that could leave the ir folder */
            if (strlen(eq) < sizeof(c->ir_file) && !strchr(eq, '/') && !strchr(eq, '\\') && eq[0] != '.')
                memcpy(c->ir_file, eq, strlen(eq) + 1);
            continue;
        }
        for (int i = 0; i < KEY_COUNT; i++) {
            if (strcmp(line, k_keys[i].key) != 0) continue;
            *field(c, k_keys[i].off) = clamp_i(atoi(eq), k_keys[i].lo, k_keys[i].hi);
            break;
        }
    }
    fclose(f);
    return 0;
}

int bi_sound_load(BiSoundCfg *c) {
    char path[600];
    if (cfg_path(path, sizeof(path)) == 0 && bi_sound_load_file(path, c) == 0) return 0;
    return bi_sound_load_file(SONATA_CFG, c);
}

int bi_sound_save(const BiSoundCfg *in) {
    char path[600], buf[960];
    BiSoundCfg c = *in, cur;
    if (cfg_path(path, sizeof(path)) != 0) return -1;
    c.ir_file[sizeof(c.ir_file) - 1] = 0;
    /* bytes after the name must not count as a change */
    memset(c.ir_file + strlen(c.ir_file), 0, sizeof(c.ir_file) - strlen(c.ir_file));
    if (bi_sound_load_file(path, &cur) == 0 && memcmp(&cur, &c, sizeof(c)) == 0) return 0;
    int n = 0;
    for (int i = 0; i < KEY_COUNT; i++)
        n += snprintf(buf + n, sizeof(buf) - (size_t)n, "%s=%d\n", k_keys[i].key, *field(&c, k_keys[i].off));
    n += snprintf(buf + n, sizeof(buf) - (size_t)n, "tube_custom=%d,%d,%d,%d,%d\n",
                  c.tube_v[0], c.tube_v[1], c.tube_v[2], c.tube_v[3], c.tube_v[4]);
    n += snprintf(buf + n, sizeof(buf) - (size_t)n, "ir_file=%s\n", c.ir_file);
    return bi_write_file_atomic(path, buf, (size_t)n);
}

int bi_sound_ir_path(const BiSoundCfg *c, char *out, size_t sz) {
    char dir[512];
    if (!c->ir_on || !c->ir_file[0] || bi_resolve_asset_path(BI_ASSET_CONFIG_DIR, NULL, dir, sizeof(dir)) != 0) return -1;
    int n = snprintf(out, sz, "%s/ir/%s", dir, c->ir_file);
    return n > 0 && (size_t)n < sz ? 0 : -1;
}

long long bi_sound_stamp(void) {
    char path[600];
    struct stat st;
    if (cfg_path(path, sizeof(path)) != 0 || stat(path, &st) != 0) {
        if (stat(SONATA_CFG, &st) != 0) return 0;
    }
    /* The atomic replace makes a new file, so size and inode catch two saves in one FAT tick. */
    return (long long)st.st_mtime * 1000003LL + (long long)st.st_ino * 131LL + (long long)st.st_size;
}
