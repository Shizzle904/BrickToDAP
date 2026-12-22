#include "charge_limit.h"

#include <assert.h>
#include <stdio.h>

int main(void) {
    ChargeCfg c;
    charge_cfg_default(&c);
    /* Off by default: never holds, whatever the level or the DAC */
    assert(charge_limit_step(&c, 0, 100, 1, 1) == 0);
    assert(charge_limit_step(&c, 1, 100, 1, 0) == 0);

    charge_cfg_parse_line(&c, "stop=80\n");
    assert(charge_limit_step(&c, 0, 79, 1, 0) == 0);
    assert(charge_limit_step(&c, 0, 80, 1, 0) == 1);
    /* Inside the window the previous answer is kept */
    assert(charge_limit_step(&c, 1, 76, 1, 0) == 1);
    assert(charge_limit_step(&c, 0, 76, 1, 0) == 0);
    assert(charge_limit_step(&c, 1, 75, 1, 0) == 0);
    /* Unplugged, unreadable or low: charging stays enabled */
    assert(charge_limit_step(&c, 1, 90, 0, 0) == 0);
    assert(charge_limit_step(&c, 1, 0, 1, 0) == 0);
    assert(charge_limit_step(&c, 1, -1, 1, 0) == 0);
    assert(charge_limit_step(&c, 1, 19, 1, 0) == 0);

    /* DAC mode may only tighten the limit */
    charge_cfg_parse_line(&c, "dac_stop=60");
    assert(charge_effective_stop(&c, 0) == 80);
    assert(charge_effective_stop(&c, 1) == 60);
    charge_cfg_parse_line(&c, "dac_stop=90");
    assert(charge_effective_stop(&c, 1) == 80);
    charge_cfg_parse_line(&c, "stop=0");
    assert(charge_effective_stop(&c, 0) == 0 && charge_effective_stop(&c, 1) == 90);

    /* Bad values from a hand-edited file are clamped */
    charge_cfg_parse_line(&c, "stop=5");
    assert(c.stop_pct == 50);
    charge_cfg_parse_line(&c, "stop=100");
    assert(c.stop_pct == 0);
    charge_cfg_parse_line(&c, "floor=0");
    assert(c.floor_pct == 10);
    charge_cfg_parse_line(&c, "stop=60");
    charge_cfg_parse_line(&c, "resume=70");
    assert(charge_limit_step(&c, 1, 59, 1, 0) == 0);

    printf("[PASS] test_charge_limit\n");
    return 0;
}
