#include "adaptive.h"

#include <string.h>

static const int k_opp[] = { 408000, 600000, 816000, 1008000, 1200000, 1416000, 1608000, 1800000, 2000000 };
#define OPP_N ((int)(sizeof(k_opp) / sizeof(k_opp[0])))

int ad_next_opp(int khz) {
    for (int i = 0; i < OPP_N; i++) if (k_opp[i] > khz) return k_opp[i];
    return k_opp[OPP_N - 1];
}

static AdDecl *find(AdState *s, int pid) {
    for (int i = 0; i < AD_SLOTS; i++) if (s->decl[i].pid == pid) return &s->decl[i];
    return 0;
}

int ad_has_pid(const AdState *s, int pid) {
    if (pid <= 0) return 0;
    for (int i = 0; i < AD_SLOTS; i++) if (s->decl[i].pid == pid) return 1;
    return 0;
}

void ad_boost(AdState *s, int khz, int len_ms, uint32_t now_ms) {
    if (khz <= 0 || len_ms <= 0) return;
    if (len_ms > 10000) len_ms = 10000;
    uint32_t used = now_ms - s->boost_start_ms;
    if (used < s->boost_len_ms) {   /* a running boost is only ever raised or extended */
        if (khz < s->boost_khz) khz = s->boost_khz;
        uint32_t left = s->boost_len_ms - used;
        if (left > (uint32_t)len_ms) len_ms = (int)left;
    }
    s->boost_khz = khz;
    s->boost_start_ms = now_ms;
    s->boost_len_ms = (uint32_t)len_ms;
}

static void declare(AdState *s, int pid, int fg, int khz, int cores, int steady, uint32_t now_ms) {
    if (pid <= 1) return;
    AdDecl *d = find(s, pid);
    if (khz <= 0) {
        if (d) memset(d, 0, sizeof(*d));
        return;
    }
    if (!d) d = find(s, 0);
    if (!d) return;
    if (cores < 1 || cores > 4) cores = 4;
    int changed = d->pid == 0 || d->khz != khz;
    if (changed) {
        d->bump = 0;
        d->bumped_ms = now_ms - AD_XRUN_GAP_MS;
        if (steady) {
            d->bumped_ms = now_ms;    /* underruns while the stream starts do not move the clock again */
            s->boost_len_ms = 0;
            s->khz = s->cores = 0;    /* ad_step() then takes the new need without the lowering delay */
            s->lower_pending = 0;
        } else if (khz > 600000) {
            ad_boost(s, AD_CHANGE_KHZ, AD_CHANGE_MS, now_ms);
        }
    }
    d->pid = pid;
    d->fg = fg != 0;
    d->khz = khz;
    d->cores = cores;
    d->seen_ms = now_ms;
}

void ad_declare(AdState *s, int pid, int fg, int khz, int cores, uint32_t now_ms) {
    declare(s, pid, fg, khz, cores, 0, now_ms);
}

void ad_declare_steady(AdState *s, int pid, int fg, int khz, int cores, uint32_t now_ms) {
    declare(s, pid, fg, khz, cores, 1, now_ms);
}

static int bumped(const AdDecl *d) {
    int khz = d->khz;
    for (int i = 0; i < d->bump; i++) khz = ad_next_opp(khz);
    return khz;
}

void ad_xrun(AdState *s, int pid, int count, uint32_t now_ms) {
    if (count <= 0) return;
    s->xruns += count;
    AdDecl *d = pid > 1 ? find(s, pid) : 0;
    if (!d || now_ms - d->bumped_ms < AD_XRUN_GAP_MS || bumped(d) >= k_opp[OPP_N - 1]) return;
    /* An underrun during a boost says nothing about the declared clock */
    if (now_ms - s->boost_start_ms < s->boost_len_ms) return;
    d->bump++;
    d->bumped_ms = now_ms;
}

int ad_bump(const AdState *s) {
    int b = 0;
    for (int i = 0; i < AD_SLOTS; i++) if (s->decl[i].pid && s->decl[i].bump > b) b = s->decl[i].bump;
    return b;
}

int ad_step(AdState *s, int dark, int min_khz, int min_cores, uint32_t now_ms, int *khz, int *cores) {
    int any = 0, fg = 0, want = 0, wc = 0;
    for (int i = 0; i < AD_SLOTS; i++) {
        AdDecl *d = &s->decl[i];
        if (!d->pid) continue;
        if (now_ms - d->seen_ms > AD_TTL_MS) { memset(d, 0, sizeof(*d)); continue; }
        any = 1;
        fg |= d->fg;
        if (bumped(d) > want) want = bumped(d);
        if (d->cores > wc) wc = d->cores;
    }
    if (!any || (!dark && !fg)) {
        s->khz = s->cores = 0;
        s->lower_pending = 0;
        return 0;
    }
    int floor_khz = dark ? 408000 : 600000;   /* the UI needs 600 MHz while it is visible */
    if (want < floor_khz) want = floor_khz;
    if (wc < 2) wc = 2;
    if (min_khz > want) want = min_khz;
    if (min_cores > wc) wc = min_cores;
    if (now_ms - s->boost_start_ms < s->boost_len_ms && s->boost_khz > want) {
        want = s->boost_khz;
        if (wc < 3) wc = 3;
    }

    /* Clock and cores each go up at once */
    if (want > s->khz) s->khz = want;
    if (wc > s->cores) s->cores = wc;
    if (want < s->khz || wc < s->cores) {
        if (!s->lower_pending) { s->lower_pending = 1; s->lower_since_ms = now_ms; }
        if (now_ms - s->lower_since_ms >= AD_DOWN_MS) {
            s->khz = want;
            s->cores = wc;
            s->lower_pending = 0;
        }
    } else {
        s->lower_pending = 0;
    }
    *khz = s->khz;
    *cores = s->cores;
    return 1;
}
