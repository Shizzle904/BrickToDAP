#ifndef BT_RECONN_H
#define BT_RECONN_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Exponential-ish backoff for unexpected A2DP disconnects (#23):
 * 5 s -> 15 s -> 30 s -> 60 s (max 4 attempts), cancelled immediately on
 * manual disconnect, fast-switch, radio off, or reconnect success. */
#define BT_RECONN_MAX_ATTEMPTS 4

typedef struct {
    int      active;
    int      attempts_done;
    uint32_t next_at_s;
    char     mac[24];
    char     label[64];
} BtReconnState;

static inline uint32_t bt_reconn_delay_s(int attempt_idx) {
    static const uint32_t k_delays[BT_RECONN_MAX_ATTEMPTS] = { 5u, 15u, 30u, 60u };
    if (attempt_idx < 0) return k_delays[0];
    if (attempt_idx >= BT_RECONN_MAX_ATTEMPTS) return 0u;
    return k_delays[attempt_idx];
}

static inline void bt_reconn_cancel(BtReconnState *st) {
    if (!st) return;
    st->active = 0;
    st->attempts_done = 0;
    st->next_at_s = 0;
    st->mac[0] = '\0';
    st->label[0] = '\0';
}

static inline void bt_reconn_arm(BtReconnState *st, const char *mac,
                                 const char *label, uint32_t now_s) {
    if (!st || !mac || !mac[0]) return;
    st->active = 1;
    st->attempts_done = 0;
    st->next_at_s = now_s + bt_reconn_delay_s(0);
    snprintf(st->mac, sizeof(st->mac), "%.17s", mac);
    snprintf(st->label, sizeof(st->label), "%.63s", (label && label[0]) ? label : mac);
}

/* Returns 1 when an attempt is due now (and advances/finishes the schedule), 0 otherwise. */
static inline int bt_reconn_poll_due(BtReconnState *st, uint32_t now_s,
                                     char *out_mac, size_t mac_sz,
                                     char *out_label, size_t lbl_sz) {
    if (!st || !st->active || !st->mac[0]) return 0;
    if ((int32_t)(now_s - st->next_at_s) < 0) return 0;
    if (out_mac && mac_sz > 0) snprintf(out_mac, mac_sz, "%s", st->mac);
    if (out_label && lbl_sz > 0) snprintf(out_label, lbl_sz, "%s", st->label);
    st->attempts_done++;
    if (st->attempts_done >= BT_RECONN_MAX_ATTEMPTS) {
        st->active = 0;
    } else {
        st->next_at_s = now_s + bt_reconn_delay_s(st->attempts_done);
    }
    return 1;
}

#endif /* BT_RECONN_H */
