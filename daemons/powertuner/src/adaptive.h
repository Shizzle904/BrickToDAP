#ifndef PT_ADAPTIVE_H
#define PT_ADAPTIVE_H

#include <stdint.h>

/*
 * Adaptive clock, decision half: no hardware access, so it runs in host tests.
 *
 * Apps declare what they need; the daemon takes the highest. Declarations expire, so an app that
 * crashed, was stopped or stopped calling falls out and the clock goes back up to the user's preset.
 */

#define AD_SLOTS        6
#define AD_TTL_MS       12000   /* apps repeat every 5 s */
#define AD_DOWN_MS      5000    /* raise at once, lower only after the need stayed lower this long */
#define AD_XRUN_GAP_MS  3000    /* at most one step up per this long */
#define AD_CHANGE_KHZ   1608000 /* a declaration that changed: playback is (re)starting */
#define AD_CHANGE_MS    2000

typedef struct {
    int      pid;               /* 0 = free */
    int      fg;                /* owns the screen */
    int      khz, cores;
    int      bump;              /* OPP steps added after underruns; kept while the need is unchanged */
    uint32_t seen_ms, bumped_ms;
} AdDecl;

typedef struct {
    AdDecl   decl[AD_SLOTS];
    int      boost_khz;
    uint32_t boost_start_ms, boost_len_ms;
    int      khz, cores;        /* what was last chosen; 0 = inactive */
    int      lower_pending;
    uint32_t lower_since_ms;
    int      xruns;             /* total reported since the daemon started */
} AdState;

/* khz <= 0 releases the slot */
void ad_declare(AdState *s, int pid, int fg, int khz, int cores, uint32_t now_ms);
/*
 * For a receiver that drops input when the clock or core count moves under it: a changed need takes
 * effect at once, down as well as up, with no boost, and a running boost is ended.
 */
void ad_declare_steady(AdState *s, int pid, int fg, int khz, int cores, uint32_t now_ms);
void ad_boost(AdState *s, int khz, int len_ms, uint32_t now_ms);
/* count = new underruns this process saw */
void ad_xrun(AdState *s, int pid, int count, uint32_t now_ms);
int  ad_has_pid(const AdState *s, int pid);
/*
 * Returns 1 and fills khz/cores when the adaptive clock should own the CPU. Returns 0 when it must
 * keep its hands off: nothing declared, or the screen is lit and no declaring app owns it.
 * dark = panel off or dimmed; min_khz/min_cores = other floors (Bluetooth stream), 0 = none.
 */
int  ad_step(AdState *s, int dark, int min_khz, int min_cores, uint32_t now_ms, int *khz, int *cores);
/* Highest underrun bump among live declarations */
int  ad_bump(const AdState *s);
int  ad_next_opp(int khz);

#endif
