#ifndef BTSINK_H
#define BTSINK_H

#include "btparse.h"

/* Bluetooth receiver: switches the radio's role and watches the phone. */

typedef struct {
    int     rate;               /* 0 = the phone has no audio link */
    int     reconnecting;       /* 1 while daemon.sh is actively auto-reconnecting */
    char    mac[18];
    char    codec[24];
    char    reconn_peer[64];    /* alias or MAC being reconnected */
    BtTrack track;
} BtSinkInfo;

typedef enum { BTSINK_PLAY_PAUSE, BTSINK_NEXT, BTSINK_PREV, BTSINK_RECONNECT } BtSinkCmd;

typedef struct {
    int buffer_ms;              /* audio kept queued; radio packets arrive in bursts */
    int idle_min;               /* no phone for this long: let the handheld sleep */
    int auto_reconnect;         /* 1 = reconnect the last paired phone on start (default) */
} BtSinkCfg;

void btsink_config(BtSinkCfg *c);       /* btsink.conf, with defaults */
void btsink_set_auto_reconnect(int on); /* persist auto_reconnect in btsink.conf */
int  btsink_has_last_device(void);      /* 1 if a valid last sink peer MAC is saved */
int  btsink_start(void);                /* receiver role; blocks for seconds; 0 = ok */
void btsink_stop(void);                 /* back to sending to headphones */
void btsink_info(BtSinkInfo *out);
void btsink_command(BtSinkCmd cmd);

#endif
