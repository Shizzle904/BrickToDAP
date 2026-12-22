#include "charge_limit.h"

#include <stdio.h>

#define STOP_MIN  50
#define STOP_MAX  99
#define HYST_PCT  5
#define FLOOR_MIN 10
#define FLOOR_MAX 45

static int clamp_stop(int v) {
    if (v <= 0 || v >= 100) return 0;
    if (v < STOP_MIN) return STOP_MIN;
    return v > STOP_MAX ? STOP_MAX : v;
}

void charge_cfg_default(ChargeCfg *c) {
    c->stop_pct = 0;
    c->resume_pct = 0;
    c->floor_pct = 20;
    c->dac_stop_pct = 0;
}

void charge_cfg_parse_line(ChargeCfg *c, const char *line) {
    int v = 0;
    if (sscanf(line, "stop=%d", &v) == 1) c->stop_pct = clamp_stop(v);
    else if (sscanf(line, "resume=%d", &v) == 1) c->resume_pct = (v > 0 && v < 100) ? v : 0;
    else if (sscanf(line, "floor=%d", &v) == 1) c->floor_pct = v < FLOOR_MIN ? FLOOR_MIN : v > FLOOR_MAX ? FLOOR_MAX : v;
    else if (sscanf(line, "dac_stop=%d", &v) == 1) c->dac_stop_pct = clamp_stop(v);
}

int charge_effective_stop(const ChargeCfg *c, int dac_active) {
    int stop = c->stop_pct;
    if (dac_active && c->dac_stop_pct > 0 && (stop == 0 || c->dac_stop_pct < stop)) stop = c->dac_stop_pct;
    return stop;
}

int charge_limit_step(const ChargeCfg *c, int holding, int capacity, int usb_online, int dac_active) {
    int stop = charge_effective_stop(c, dac_active);
    /* Every doubtful case ends in "charge": a flat battery is worse than a full one. */
    if (stop <= 0 || !usb_online || capacity <= 0 || capacity > 100 || capacity < c->floor_pct) return 0;
    int resume = c->resume_pct > 0 ? c->resume_pct : stop - HYST_PCT;
    if (resume >= stop) resume = stop - 1;
    if (capacity >= stop) return 1;
    if (capacity <= resume) return 0;
    return holding ? 1 : 0;
}
