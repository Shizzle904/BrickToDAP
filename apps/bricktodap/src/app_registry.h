#ifndef BT_APP_REGISTRY_H
#define BT_APP_REGISTRY_H

#include "brick_ipc.h"

typedef enum {
    BT_CAT_MEDIA = 0,
    BT_CAT_TOOL,
    BT_CAT_HIDDEN
} BtAppCat;

typedef struct {
    char     id[64];
    char     label[96];
    char     desc[192];
    char     dir[300];
    char     launch_path[600];
    BtAppCat cat;
    int      order;
    int      splash;             /* config.json "brick_splash": reports its first frame */
} BtAppEntry;

int app_registry_scan(BtAppEntry *out, int max_n);
int app_registry_find_by_id(const BtAppEntry *list, int count, const char *id);
/* Runs the app and returns when it hands the screen back. from: where its card is, NULL = none */
int app_launch_handoff(const BtAppEntry *app, const char *arg1, const BiSplashFrom *from, const char *glyph);

#endif /* BT_APP_REGISTRY_H */
