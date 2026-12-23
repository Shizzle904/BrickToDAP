#ifndef PAD_CFG_H
#define PAD_CFG_H

#include "pad_mapper.h"

/* Loads gamepad.conf (from explicit path, or $BRICK_CONFIG_DIR/gamepad.conf).
 * Always initializes cfg with defaults first. Returns 0 if file existed. */
int pad_cfg_load(const char *path, PadCfg *cfg);

/* Atomically writes gamepad.conf (.tmp + rename). Returns 0 on success. */
int pad_cfg_save(const char *path, const PadCfg *cfg);

#endif
