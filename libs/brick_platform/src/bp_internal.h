#ifndef BP_INTERNAL_H
#define BP_INTERNAL_H

#include "brick_platform.h"

int  bp_sysfs_read(const char *path, char *out, size_t n);
int  bp_sysfs_read_raw(const char *path, char *out, size_t n);
int  bp_sysfs_read_int(const char *path, int *out);
int  bp_sysfs_write(const char *path, const char *val);
void bp_sleep_ms(long ms);

void bp_input_internal_init(void);
void bp_input_internal_shutdown(void);
void bp_input_aux_close_or_drain(int fg_entering);

void bp_disp_internal_init(void);
void bp_disp_internal_shutdown(void);
void bp_disp_internal_fg_enter(void);
void bp_disp_internal_fg_leave(void);

void bp_pmic_internal_init(void);
void bp_pmic_internal_shutdown(void);
int  bp_pmic_set_chgled_override(int active, BpChgLedMode temp_mode);

void bp_led_internal_init(void);
void bp_led_internal_shutdown(void);

/* bp_system_deep_sleep() holds PENDING (its pid) for the whole transition; a power press seen by
 * another process meanwhile creates CANCEL, which deep_sleep.sh checks before suspending. */
#define BP_SLEEP_PENDING_FILE "/tmp/brick_sleep_pending"
#define BP_SLEEP_CANCEL_FILE  "/tmp/brick_sleep_cancel"

#endif /* BP_INTERNAL_H */
