#pragma once
/* The handheld's buttons as a keyboard / media remote for the computer (/dev/brick_keys). */
#include "brick_platform.h"

typedef enum { REMOTE_MEDIA, REMOTE_KEYBOARD, REMOTE_LAYOUTS } RemoteLayout;

typedef struct { const char *btn, *zh, *en; } RemoteHelp;

/* Sends what the button stands for; returns 1 if it stands for something. Direction keys stay
 * pressed until their release event, the others are taps: the input layer reports no release for them. */
int  remote_input(RemoteLayout l, const BpInputEvent *ev);
void remote_release(void);               /* lets go of a held key: call when the keys stop going to the computer */
void remote_tick(void);                  /* retries a release the computer had no time for */
const RemoteHelp *remote_help(RemoteLayout l, int *count);
