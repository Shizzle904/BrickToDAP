#ifndef BRICK_BOOTBOOST_CTL_H
#define BRICK_BOOTBOOST_CTL_H

#include <stddef.h>

#define BB_ITEM_COUNT 7

typedef struct {
    const char *key;
    int         recommended;
    const char *title_zh;
    const char *title_en;
    const char *desc_zh;
    const char *desc_en;
    const char *gain_zh;
    const char *gain_en;
} BbItemMeta;

typedef struct {
    int active[BB_ITEM_COUNT];
    int recommended_active;
    int total_active;
    int backup_ok;
} BbStatus;

const BbItemMeta *bb_item_meta(int idx);
int bb_read_status(BbStatus *out);
int bb_set_item(const char *key, int enable);
int bb_apply_recommended(void);
int bb_restore_all(void);

#endif
