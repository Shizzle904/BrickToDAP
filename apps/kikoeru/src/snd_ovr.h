#pragma once
/*
 * Kikoeru's own sound settings, layered over the system-wide ones (bi_sound.h, written by
 * Sonata's sound panel). Every item either follows the system value or is pinned to its own.
 * Pinning is explicit: an item set to the same value as the system stays pinned, so a later
 * change elsewhere does not move it. Pure logic, no I/O.
 */
#include "bi_sound.h"
#include <stddef.h>

typedef enum {
    SND_TUBE_ON, SND_TUBE_TONE /* preset + parameters */, SND_TUBE_MATCH,
    SND_XF_ON, SND_XF_FCUT, SND_XF_FEED,
    SND_OS_OUT, SND_OS_FILTER, SND_OS_MULT, SND_OS_AVOID_352K, SND_OS_DSD, SND_OS_HEADROOM,
    SND_BT_LOUD,
    SND_STYLE /* tape / vinyl / sampler */, SND_STYLE_SET /* level + two options */,
    SND_IR_ON, SND_IR_MIX, SND_IR_FILE,
    SND_EQ_ON, SND_EQ_PRESET,
    SND_ITEM_COUNT
} SndItem;

typedef struct {
    unsigned   mask;            /* bit per SndItem: 1 = pinned */
    BiSoundCfg v;               /* only pinned fields mean anything */
    int        eq_on;
    char       eq_preset[32];   /* brick_ipc preset id */
} SndOvr;

void snd_ovr_init(SndOvr *o);
int  snd_ovr_has(const SndOvr *o, SndItem it);
int  snd_ovr_any(const SndOvr *o, SndItem first, SndItem last);
void snd_ovr_clear(SndOvr *o, SndItem it);

/* First start only: crossfeed is pinned off, as most works here are binaural recordings already. */
void snd_ovr_app_defaults(SndOvr *o);

/* Pins one item to the value it has in *src (not for the EQ items). */
void snd_ovr_pin(SndOvr *o, SndItem it, const BiSoundCfg *src);
void snd_ovr_pin_eq_on(SndOvr *o, int on);
void snd_ovr_pin_eq_preset(SndOvr *o, const char *id);

/* What Kikoeru plays with. */
void snd_ovr_effective(const SndOvr *o, const BiSoundCfg *system, BiSoundCfg *out);

/* kikoeru.cfg: one "ovr_<item>=..." line per pinned item. parse_line returns 1 if it took the line. */
int  snd_ovr_parse_line(SndOvr *o, const char *line);
int  snd_ovr_format(const SndOvr *o, char *buf, size_t sz);
