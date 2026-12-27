#define _GNU_SOURCE
#include "sound.h"
#include "engine.h"
#include "os_engine.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define EQ_FILE   "/tmp/usbeq_app_kikoeru.bin"
#define EQ_ENV    "BRICK_EQ_OVERRIDE"
#define EQ_PLUGIN "/usr/lib/alsa-lib/libasound_module_pcm_usbeq.so"

static SndOvr       g_ovr;
static BiSoundCfg   g_sys, g_eff;
static long long    g_stamp;
static unsigned int g_next_poll;

static int     g_eq_ok;
static int     g_eq_dsd;
static char    g_eq_night[32];
static int     g_eq_live;          /* EQ_FILE exists */
static BiEqShm g_eq_last;

static void eq_apply(void);

void sound_init(void) {
    snd_ovr_init(&g_ovr);
    bi_sound_load(&g_sys);
    g_stamp = bi_sound_stamp();
    g_eff = g_sys;
    unlink(EQ_FILE);
    setenv(EQ_ENV, EQ_FILE, 1);
    sound_eq_recheck();
}

void sound_shutdown(void) { unlink(EQ_FILE); }

SndOvr *sound_ovr(void) { return &g_ovr; }
const BiSoundCfg *sound_system(void) { return &g_sys; }
const BiSoundCfg *sound_effective(void) { return &g_eff; }

int sound_refresh(void) {
    BiSoundCfg e;
    snd_ovr_effective(&g_ovr, &g_sys, &e);
    e.os_filter = (int)os_normalize_filter_for_out((OsFilter)e.os_filter, (OsOutMode)e.os_out);
    int os_changed = e.os_out != g_eff.os_out || e.os_filter != g_eff.os_filter || e.os_mult != g_eff.os_mult ||
                     e.os_avoid_352k != g_eff.os_avoid_352k ||
                     e.os_dsd != g_eff.os_dsd || e.os_headroom != g_eff.os_headroom;
    g_eff = e;

    EngineEffects fx;
    memset(&fx, 0, sizeof(fx));
    fx.tube_on = e.tube_on;
    fx.tube_preset = e.tube_preset;
    fx.tube_match = e.tube_match;
    for (int i = 0; i < BI_SOUND_TUBE_PARAMS; i++) fx.tube_v[i] = e.tube_v[i];
    fx.xf_on = e.xf_on;
    fx.xf_fcut = e.xf_fcut;
    fx.xf_feed = e.xf_feed;
    fx.style = e.style;
    fx.style_level = e.style_level;
    fx.style_opt1 = e.style_opt1;
    fx.style_opt2 = e.style_opt2;
    fx.ir_mix = e.ir_mix;
    if (bi_sound_ir_path(&e, fx.ir_path, sizeof(fx.ir_path)) != 0) fx.ir_path[0] = 0;
    engine_set_effects(&fx);
    eq_apply();
    return os_changed;
}

int sound_poll(unsigned int now_ms) {
    if ((int)(now_ms - g_next_poll) < 0) return 0;
    g_next_poll = now_ms + 1000;
    long long st = bi_sound_stamp();
    if (st != g_stamp) {
        g_stamp = st;
        bi_sound_load(&g_sys);
        return sound_refresh();
    }
    eq_apply();      /* the system EQ or the output device may have changed */
    return 0;
}

/* ---------------- EQ ---------------- */

/* An older plugin ignores the variable; look for its name in the installed file. */
void sound_eq_recheck(void) {
    g_eq_ok = 0;
    int fd = open(EQ_PLUGIN, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    struct stat st;
    if (fstat(fd, &st) == 0 && st.st_size > 0) {
        void *p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (p != MAP_FAILED) {
            g_eq_ok = memmem(p, (size_t)st.st_size, EQ_ENV, strlen(EQ_ENV)) != NULL;
            munmap(p, (size_t)st.st_size);
        }
    }
    close(fd);
}

int sound_eq_supported(void) { return g_eq_ok; }
int sound_eq_dsd(void) { return g_eq_dsd; }

void sound_eq_context(int dsd_output, const char *night_preset) {
    g_eq_dsd = dsd_output;
    snprintf(g_eq_night, sizeof(g_eq_night), "%s", night_preset ? night_preset : "");
    eq_apply();
}

static void eq_apply(void) {
    int force = -1;
    const char *preset = "";
    if (g_eq_dsd) {
        force = 0;
    } else if (g_eq_night[0]) {
        force = 1;
        preset = g_eq_night;
    } else {
        if (snd_ovr_has(&g_ovr, SND_EQ_ON)) force = g_ovr.eq_on;
        if (snd_ovr_has(&g_ovr, SND_EQ_PRESET)) preset = g_ovr.eq_preset;
    }
    BiEqShm s;
    if (!g_eq_ok || (force < 0 && !preset[0]) ||
        bi_common_eq_compose(bi_common_eq_active_target(), force, preset, &s) != 0) {
        if (g_eq_live) unlink(EQ_FILE);
        g_eq_live = 0;
        return;
    }
    s.version = 0;
    if (g_eq_live && memcmp(&s, &g_eq_last, sizeof(s)) == 0) return;
    if (bi_eq_shm_write(EQ_FILE, &s, 0) == 0) {
        g_eq_last = s;
        g_eq_live = 1;
    }
}

int sound_eq_state(int *on, char *id, size_t id_sz, int *sys_on, char *sys_id, size_t sys_id_sz) {
    char sid[48] = "";
    int son = 0;
    int rc = bi_common_eq_get_summary(bi_common_eq_active_target(), &son, sid, sizeof(sid), NULL, 0, 1);
    if (sys_on) *sys_on = son;
    if (sys_id) snprintf(sys_id, sys_id_sz, "%s", sid);
    if (on) *on = g_eq_ok && snd_ovr_has(&g_ovr, SND_EQ_ON) ? g_ovr.eq_on : son;
    if (id) snprintf(id, id_sz, "%s", g_eq_ok && snd_ovr_has(&g_ovr, SND_EQ_PRESET) ? g_ovr.eq_preset : sid);
    return rc;
}
