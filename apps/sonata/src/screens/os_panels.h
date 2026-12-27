#ifndef SONATA_OS_PANELS_H
#define SONATA_OS_PANELS_H

#include "../app_state.h"

/* SoC oversampling controls shared by the sound panel: the categorised engine / pre-filter
 * pickers, the CPU tier warning, and the apply-and-save helpers. */

/* 1 if the combo needs a higher CPU or screen-off tier than the current one. */
int  os_check_tier_deficit(OsOutMode out_mode, OsFilter filter, CpuMode *out_cpu, EcoMode *out_eco,
                           int *need_cpu_out, int *need_eco_out);

void os_ui_open_engine_picker(void);
void os_ui_open_filter_picker(void);
void os_ui_set_engine(OsOutMode mode);   /* warns first when the CPU tier is too low */
void os_ui_step_engine(int dir);
void os_ui_step_filter(int dir);
void os_ui_recheck_tier(void);           /* re-open the warning for the combo in use */
void os_ui_set_mult(OsMult m);
void os_ui_set_avoid_352k(int on);
void os_ui_set_headroom(OsHeadroomMode m);
void os_ui_set_dsd_mode(OsDsdMode m);

/* Live chain line and an optional caveat for the route in use; *warn = caveat is a warning. */
void os_ui_describe(char *live, size_t live_n, char *note, size_t note_n, int *warn);

int  os_ui_modal_open(void);
void os_ui_modal_press(int bt);
void os_ui_modal_draw(const SonataStyle *st);
void os_ui_reset(void);                  /* close the modals without applying */

#endif
