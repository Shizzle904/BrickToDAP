#ifndef BU_DIM_H
#define BU_DIM_H

/*
 * Shared low-power dim screen (theme silhouettes) for BrickToDAP apps.
 *
 * The page is static by design: no animation, glow, cover art or VU meters, and the progress
 * bar only advances every BU_DIM_PROGRESS_STEP seconds. Apps redraw it only when
 * bu_dim_signature() changes.
 *
 * Drawing goes through two callbacks, so it works with any app's renderer and font cache.
 */

#include "brick_ui.h"

#define BU_DIM_PROGRESS_STEP 10
#define BU_DIM_HINT_MS       3000u

/* Text sizes requested from the app: about 22 / 26 / 32 px */
enum { BU_DIM_TEXT_S = 0, BU_DIM_TEXT_M, BU_DIM_TEXT_L };

typedef struct {
    void *ctx;
    /* Filled rectangle; radius >= w/2 makes a circle */
    void (*fill)(void *ctx, int x, int y, int w, int h, int radius, BuColor col);
    /* One line clipped to maxw (lines > 1: wrapped); x is the left edge, centre or right edge per align */
    void (*text)(void *ctx, int size, const char *utf8, int x, int y, int maxw, int lines,
                 BuTextAlign align, BuColor col);
} BuDimCanvas;

typedef struct {
    int         layout;     /* BuHomeLayout of the active skin */
    int         video;      /* video app: film reel / VHS instead of record / cassette */
    BuColor     accent;
    int         hour, minute;
    int         bat_pct;    /* < 0 hides it */
    int         charging;
    const char *status;     /* extra status next to the battery, e.g. sleep timer (nullable) */
    const char *title;      /* nullable */
    const char *artist;     /* nullable */
    const char *line;       /* current lyric / subtitle line (nullable) */
    const char *next_line;  /* nullable */
    double      elapsed, duration;
    int         paused;
    const char *hint;       /* key hint; NULL when it should not show */
} BuDimModel;

void     bu_dim_draw(const BuDimCanvas *cv, const BuDimModel *m);
/* bu_dim_draw() through brick_ui's renderer; also suppresses the dim veil for this frame */
void     bu_dim_draw_gfx(const BuDimModel *m);
/* Hash of everything visible: unchanged means the last frame is still correct */
uint32_t bu_dim_signature(const BuDimModel *m);

#endif /* BU_DIM_H */
