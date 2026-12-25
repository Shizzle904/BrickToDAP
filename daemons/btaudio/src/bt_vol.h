#ifndef BT_VOL_H
#define BT_VOL_H

#include <stdint.h>

/* Per-headset volume memory and two-way sync between the system volume (libshmvar, 0..20) and
 * the headset's AVRCP absolute volume (0..127). Pure logic: the daemon does all the I/O. */

#define BT_VOL_DEFAULT      5      /* a headset seen for the first time */
#define BT_VOL_DEVS         16
#define BT_VOL_HOLD_MS      8000u  /* after connecting, the remembered level wins over the headset */
#define BT_VOL_ECHO_MS      1500u  /* reports this soon after our own write may be stale echoes */
#define BT_VOL_TOLERANCE    5      /* headsets quantize 0..127; a step is about 7 */
#define BT_VOL_MAX_JUMP     3      /* a bigger upward change than this is not a button press */
#define BT_VOL_LEAVE_MS     2000u  /* a disconnect shorter than this is a codec switch or hiccup */

extern const int bt_vol_avrcp_map[21];

typedef struct {
    char mac[18];
    int  level;
} BtVolDev;

typedef struct {
    int      on_bt;        /* the system volume currently holds a headset's level */
    int      other_level;  /* system volume outside Bluetooth, -1 = unknown */
    int      count;
    BtVolDev dev[BT_VOL_DEVS];  /* most recently used first */
} BtVolStore;

typedef struct {
    BtVolStore store;
    int        dirty;        /* store differs from disk */
    int        active;       /* a headset is the output */
    char       mac[18];
    int        sys;          /* last system level seen or set */
    int        written;      /* last value sent to the headset, -1 = none */
    uint64_t   hold_until_ms;
    uint64_t   echo_until_ms;
    uint64_t   gone_since_ms;
} BtVolSync;

typedef enum {
    BT_VOL_NONE = 0,
    BT_VOL_REASSERT,   /* send the system level to the headset again */
    BT_VOL_ADOPT       /* the headset's buttons changed it: show the new level as system volume */
} BtVolAction;

void bt_vol_init(BtVolSync *s);
int  bt_vol_load(const char *path, BtVolStore *store);
int  bt_vol_save(const char *path, const BtVolStore *store);

int  bt_vol_level_of(const BtVolStore *store, const char *mac);  /* -1 = never seen */
int  bt_vol_nearest_level(int avrcp);

/* A headset is (still) the output. Returns the level to apply when it just became the output,
 * else -1. cur_sys is the system volume right now. */
int  bt_vol_enter(BtVolSync *s, const char *mac, int cur_sys, uint64_t now_ms);
/* The transport was recreated (codec switch): protect the remembered level again. */
void bt_vol_rearm(BtVolSync *s, uint64_t now_ms);
/* The system volume as read now. Returns 1 when it has to be sent to the headset. */
int  bt_vol_system(BtVolSync *s, int sys);
void bt_vol_wrote(BtVolSync *s, int avrcp, uint64_t now_ms);
/* The volume BlueALSA holds for the headset. *level is set for BT_VOL_ADOPT. */
BtVolAction bt_vol_report(BtVolSync *s, int avrcp, uint64_t now_ms, int *level);
/* No headset is the output. Returns the level to restore, or -1 when there is nothing to do.
 * immediate = the user or a USB DAC took over; otherwise wait out a short disconnect, unless
 * the level to restore is quieter than the headset's. */
int  bt_vol_leave(BtVolSync *s, int immediate, uint64_t now_ms);

#endif
