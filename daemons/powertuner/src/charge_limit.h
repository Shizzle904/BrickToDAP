#ifndef CHARGE_LIMIT_H
#define CHARGE_LIMIT_H

/* Desktop-mode charge limit: the decision only, no hardware access. */

typedef struct {
    int stop_pct;       /* stop charging at this level; 0 = limit off */
    int resume_pct;     /* charge again at or below this; 0 = stop_pct - 5 */
    int floor_pct;      /* below this, always charge */
    int dac_stop_pct;   /* stop level while DAC mode is open; 0 = no automatic limit */
} ChargeCfg;

void charge_cfg_default(ChargeCfg *c);
/* One "key=value" line of charge.conf; unknown keys are ignored. */
void charge_cfg_parse_line(ChargeCfg *c, const char *line);
/* The stop level that applies right now, 0 = none. */
int  charge_effective_stop(const ChargeCfg *c, int dac_active);
/* 1 = charging should be held off. `holding` is the previous answer (the hysteresis memory). */
int  charge_limit_step(const ChargeCfg *c, int holding, int capacity, int usb_online, int dac_active);

#endif
