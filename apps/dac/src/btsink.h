#ifndef BTSINK_H
#define BTSINK_H

#include "btparse.h"

/* Bluetooth receiver: switches the radio's role and watches the phone. */

typedef struct {
    int     rate;               /* 0 = the phone has no audio link */
    char    mac[18];
    char    codec[24];
    BtTrack track;
} BtSinkInfo;

typedef enum { BTSINK_PLAY_PAUSE, BTSINK_NEXT, BTSINK_PREV } BtSinkCmd;

typedef struct {
    int buffer_ms;              /* audio kept queued; radio packets arrive in bursts */
    int idle_min;               /* no phone for this long: let the handheld sleep */
} BtSinkCfg;

void btsink_config(BtSinkCfg *c);       /* btsink.conf, with defaults */
int  btsink_start(void);                /* receiver role; blocks for seconds; 0 = ok */
void btsink_stop(void);                 /* back to sending to headphones */
void btsink_info(BtSinkInfo *out);
void btsink_command(BtSinkCmd cmd);

#endif
