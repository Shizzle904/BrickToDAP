#pragma once
/*
 * Kikoeru's sound state: the system-wide settings (read only), this app's overrides on top, and
 * the EQ block that the usbeq ALSA plugin applies to this process alone. Nothing here ever
 * changes what other apps play with.
 */
#include "bi_sound.h"
#include "brick_ipc.h"
#include "snd_ovr.h"

/* Before engine_init(): the EQ plugin reads its override path when a PCM is opened. */
void sound_init(void);
void sound_shutdown(void);                 /* only unlink(): safe in a signal handler */

SndOvr           *sound_ovr(void);         /* edit, then call sound_refresh() */
const BiSoundCfg *sound_system(void);
const BiSoundCfg *sound_effective(void);   /* os_filter is already valid for os_out */

/* Recomputes the effective settings and hands tube / crossfeed to the engine.
 * Returns 1 when the oversampling setup changed, so the caller must re-apply the route. */
int  sound_refresh(void);

/* Call often; about once a second it follows edits made to the system settings.
 * Same return value as sound_refresh(). */
int  sound_poll(unsigned int now_ms);

/* EQ. Priority: DSD output (must be off) > night-mode preset > overrides > system. */
int  sound_eq_supported(void);             /* the installed EQ plugin knows per-app blocks */
void sound_eq_recheck(void);
void sound_eq_context(int dsd_output, const char *night_preset);   /* night_preset NULL = none */
int sound_eq_dsd(void);                  /* 1 = DSD output, the EQ is held off */
int  sound_eq_state(int *on, char *id, size_t id_sz, int *sys_on, char *sys_id, size_t sys_id_sz);
