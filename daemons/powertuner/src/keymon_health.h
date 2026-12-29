#ifndef KEYMON_HEALTH_H
#define KEYMON_HEALTH_H

/* The /proc side of looking after stock keymon when it is alive but no longer serves keys. */

/* keymon runs its volume and brightness helpers one at a time and waits for each, so one that
 * never ends stops all key handling. Returns such a child of keymon, or 0. Anything else keymon
 * starts (shortcuts, FN actions, ...) may rightly take long and is never returned. */
long keymon_helper_child(long keymon_pid);

/* Kills the helper and everything it started. */
void keymon_kill_helper(long pid);

/* Is deep_sleep.sh running? It stops keymon on purpose. */
int keymon_deep_sleep_running(void);

#endif
