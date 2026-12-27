#include "snd_ovr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define F(m) offsetof(BiSoundCfg, m)

/* Items made of a single int; tube tone, style settings, IR file and the EQ are handled by hand. */
static const struct { const char *key; size_t off; int lo, hi; } k_item[SND_ITEM_COUNT] = {
    [SND_TUBE_ON]     = { "tube",        F(tube_on),     0,   1 },
    [SND_TUBE_TONE]   = { "tube_tone",   F(tube_preset), 0,   BI_SOUND_TUBE_CUSTOM },
    [SND_TUBE_MATCH]  = { "tube_match",  F(tube_match),  0,   1 },
    [SND_XF_ON]       = { "xfeed",       F(xf_on),       0,   1 },
    [SND_XF_FCUT]     = { "xfeed_fcut",  F(xf_fcut),     300, 2000 },
    [SND_XF_FEED]     = { "xfeed_feed",  F(xf_feed),     10,  150 },
    [SND_OS_OUT]      = { "os_out",      F(os_out),      0,   6 },
    [SND_OS_FILTER]   = { "os_filter",   F(os_filter),   0,   11 },
    [SND_OS_MULT]       = { "os_mult",       F(os_mult),       0,   2 },
    [SND_OS_AVOID_352K] = { "os_avoid_352k", F(os_avoid_352k), 0,   1 },
    [SND_OS_DSD]      = { "os_dsd",      F(os_dsd),      0,   1 },
    [SND_OS_HEADROOM] = { "os_headroom", F(os_headroom), 0,   2 },
    [SND_BT_LOUD]     = { "bt_loud",     F(bt_loud),     0,   3 },
    [SND_STYLE]       = { "style",       F(style),       0,   3 },
    [SND_STYLE_SET]   = { "style_set",   F(style_level), 0,   2 },
    [SND_IR_ON]       = { "ir",          F(ir_on),       0,   1 },
    [SND_IR_MIX]      = { "ir_mix",      F(ir_mix),      0,   100 },
    [SND_IR_FILE]     = { "ir_file",     0,              0,   0 },
    [SND_EQ_ON]       = { "eq_on",       0,              0,   1 },
    [SND_EQ_PRESET]   = { "eq_preset",   0,              0,   0 },
};

static int get(const BiSoundCfg *c, size_t off) { int v; memcpy(&v, (const char *)c + off, sizeof(v)); return v; }
static void put(BiSoundCfg *c, size_t off, int v) { memcpy((char *)c + off, &v, sizeof(v)); }
static int clamp_i(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void snd_ovr_init(SndOvr *o) {
    memset(o, 0, sizeof(*o));
    bi_sound_defaults(&o->v);
}

int snd_ovr_has(const SndOvr *o, SndItem it) { return (int)((o->mask >> it) & 1u); }

int snd_ovr_any(const SndOvr *o, SndItem first, SndItem last) {
    for (int i = first; i <= (int)last; i++)
        if (snd_ovr_has(o, (SndItem)i)) return 1;
    return 0;
}

void snd_ovr_clear(SndOvr *o, SndItem it) { o->mask &= ~(1u << it); }

static void copy_item(BiSoundCfg *dst, SndItem it, const BiSoundCfg *src) {
    if (it == SND_IR_FILE) {
        memcpy(dst->ir_file, src->ir_file, sizeof(dst->ir_file));
        return;
    }
    if (it == SND_STYLE_SET) {
        dst->style_opt1 = src->style_opt1;
        dst->style_opt2 = src->style_opt2;
    }
    put(dst, k_item[it].off, get(src, k_item[it].off));
    if (it == SND_TUBE_TONE) memcpy(dst->tube_v, src->tube_v, sizeof(dst->tube_v));
}

void snd_ovr_pin(SndOvr *o, SndItem it, const BiSoundCfg *src) {
    if (it >= SND_EQ_ON) return;
    copy_item(&o->v, it, src);
    o->mask |= 1u << it;
}

void snd_ovr_pin_eq_on(SndOvr *o, int on) {
    o->eq_on = on ? 1 : 0;
    o->mask |= 1u << SND_EQ_ON;
}

void snd_ovr_pin_eq_preset(SndOvr *o, const char *id) {
    if (!id || !id[0]) return;
    snprintf(o->eq_preset, sizeof(o->eq_preset), "%s", id);
    o->mask |= 1u << SND_EQ_PRESET;
}

void snd_ovr_effective(const SndOvr *o, const BiSoundCfg *system, BiSoundCfg *out) {
    BiSoundCfg r = *system;
    for (int i = 0; i < SND_EQ_ON; i++)
        if (snd_ovr_has(o, (SndItem)i)) copy_item(&r, (SndItem)i, &o->v);
    /* One flavour at a time: an item pinned here wins over the system value it clashes with. */
    if (r.tube_on && r.style) {
        if (snd_ovr_has(o, SND_STYLE) && !snd_ovr_has(o, SND_TUBE_ON)) r.tube_on = 0;
        else r.style = 0;
    }
    *out = r;
}

int snd_ovr_parse_line(SndOvr *o, const char *line) {
    if (strncmp(line, "ovr_", 4) != 0) return 0;
    line += 4;
    const char *eq = strchr(line, '=');
    if (!eq) return 1;
    size_t kl = (size_t)(eq - line);
    eq++;
    int it = 0;
    while (it < SND_ITEM_COUNT && !(strlen(k_item[it].key) == kl && strncmp(k_item[it].key, line, kl) == 0)) it++;
    if (it == SND_ITEM_COUNT) return 1;                  /* from a newer version: ignore */

    if (it == SND_EQ_PRESET) {
        char id[32] = "";
        if (sscanf(eq, "%31[A-Za-z0-9_-]", id) == 1) snd_ovr_pin_eq_preset(o, id);
        return 1;
    }
    if (it == SND_IR_FILE) {
        BiSoundCfg f = o->v;
        size_t n = strcspn(eq, "\r\n");
        if (n && n < sizeof(f.ir_file) && !memchr(eq, '/', n)) {
            memset(f.ir_file, 0, sizeof(f.ir_file));
            memcpy(f.ir_file, eq, n);
            snd_ovr_pin(o, SND_IR_FILE, &f);
        }
        return 1;
    }
    char *end;
    int v = clamp_i((int)strtol(eq, &end, 10), k_item[it].lo, k_item[it].hi);
    if (end == eq) return 1;
    if (it == SND_EQ_ON) { snd_ovr_pin_eq_on(o, v); return 1; }

    BiSoundCfg c = o->v;
    put(&c, k_item[it].off, v);
    if (it == SND_TUBE_TONE) {
        static const int lo[BI_SOUND_TUBE_PARAMS] = { 0, 0, -120, 0, -120 };
        static const int hi[BI_SOUND_TUBE_PARAMS] = { 200, 200, 0, 100, 120 };
        for (int i = 0; i < BI_SOUND_TUBE_PARAMS && *end == ','; i++) {
            const char *p = end + 1;
            int t = (int)strtol(p, &end, 10);
            if (end == p) break;
            c.tube_v[i] = clamp_i(t, lo[i], hi[i]);
        }
    }
    if (it == SND_STYLE_SET) {
        int *opt1 = &c.style_opt1, *opt2 = &c.style_opt2;
        for (int i = 0; i < 2 && *end == ','; i++) {
            const char *p = end + 1;
            int t = (int)strtol(p, &end, 10);
            if (end == p) break;
            *(i ? opt2 : opt1) = clamp_i(t, 0, 2);
        }
    }
    snd_ovr_pin(o, (SndItem)it, &c);
    return 1;
}

int snd_ovr_format(const SndOvr *o, char *buf, size_t sz) {
    size_t n = 0;
    if (sz) buf[0] = 0;
    for (int i = 0; i < SND_ITEM_COUNT; i++) {
        if (!snd_ovr_has(o, (SndItem)i)) continue;
        int w;
        if (i == SND_EQ_PRESET)
            w = snprintf(buf + n, sz - n, "ovr_%s=%s\n", k_item[i].key, o->eq_preset);
        else if (i == SND_EQ_ON)
            w = snprintf(buf + n, sz - n, "ovr_%s=%d\n", k_item[i].key, o->eq_on);
        else if (i == SND_TUBE_TONE)
            w = snprintf(buf + n, sz - n, "ovr_%s=%d,%d,%d,%d,%d,%d\n", k_item[i].key, o->v.tube_preset,
                         o->v.tube_v[0], o->v.tube_v[1], o->v.tube_v[2], o->v.tube_v[3], o->v.tube_v[4]);
        else if (i == SND_STYLE_SET)
            w = snprintf(buf + n, sz - n, "ovr_%s=%d,%d,%d\n", k_item[i].key, o->v.style_level,
                         o->v.style_opt1, o->v.style_opt2);
        else if (i == SND_IR_FILE)
            w = snprintf(buf + n, sz - n, "ovr_%s=%s\n", k_item[i].key, o->v.ir_file);
        else
            w = snprintf(buf + n, sz - n, "ovr_%s=%d\n", k_item[i].key, get(&o->v, k_item[i].off));
        if (w < 0 || (size_t)w >= sz - n) { buf[n] = 0; return -1; }
        n += (size_t)w;
    }
    return (int)n;
}

void snd_ovr_app_defaults(SndOvr *o) {
    BiSoundCfg c;
    if (snd_ovr_has(o, SND_XF_ON)) return;
    bi_sound_defaults(&c);
    c.xf_on = 0;
    snd_ovr_pin(o, SND_XF_ON, &c);
}
