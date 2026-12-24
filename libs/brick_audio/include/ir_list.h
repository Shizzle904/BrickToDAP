/* The .wav files the sound panels offer for the convolver. */
#ifndef BRICK_IR_LIST_H
#define BRICK_IR_LIST_H

#include "ir_fx.h"

/* Fills names (file names only, sorted, at most max) from <dir>; returns how many. */
int irlist_scan(const char *dir, char (*names)[IRFX_NAME_MAX], int max);
int irlist_find(char (*names)[IRFX_NAME_MAX], int count, const char *name);   /* -1 = not there */

#endif /* BRICK_IR_LIST_H */
