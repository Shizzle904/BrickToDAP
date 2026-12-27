#pragma once
/* The handheld's buttons as a keyboard / media remote for the computer (/dev/brick_keys). */
#include "brick_platform.h"

typedef enum { REMOTE_MEDIA, REMOTE_KEYBOARD, REMOTE_LAYOUTS } RemoteLayout;

typedef enum {
    REMOTE_FN_GLOBAL = 0,   /* Follow system-wide quick key action (default) */
    REMOTE_FN_SPACE,        /* Space */
    REMOTE_FN_ESC,          /* Esc */
    REMOTE_FN_ENTER,        /* Enter */
    REMOTE_FN_TAB,          /* Tab */
    REMOTE_FN_F5,           /* Refresh (F5) */
    REMOTE_FN_F11,          /* Full screen (F11) */
    REMOTE_FN_PLAY,         /* Play / pause */
    REMOTE_FN_MUTE,         /* Mute */
    REMOTE_FN_PREV,         /* Previous track */
    REMOTE_FN_NEXT,         /* Next track */
    REMOTE_FN_F,            /* Web full screen (F) */
    REMOTE_FN_COUNT
} RemoteFnKey;

typedef struct { const char *btn, *zh, *en; } RemoteHelp;

void        remote_set_fn(RemoteFnKey f1, RemoteFnKey f2);
const char *remote_fn_name(RemoteFnKey k, int zh);
const char *remote_fn_short(RemoteFnKey k, int zh);

/* Sends what the button stands for; returns 1 if it stands for something. Direction keys stay
 * pressed until their release event, the others are taps: the input layer reports no release for them. */
int  remote_input(RemoteLayout l, const BpInputEvent *ev);
void remote_release(void);               /* lets go of a held key: call when the keys stop going to the computer */
void remote_tick(void);                  /* retries a release the computer had no time for */
const RemoteHelp *remote_help(RemoteLayout l, int *count);
