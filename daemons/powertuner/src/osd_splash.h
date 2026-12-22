/* App-launch transition: a card grows from where it sits on the desktop until it covers the
 * screen, waits there, and shrinks back when the desktop returns.
 *
 * This part only turns a progress value into pixels and has no device dependency, so the host
 * test can run it. It draws straight into the scanned-out buffer: each step writes only the ring
 * the card gained (or gave up) plus the icon, about one screen of pixels for a whole animation. */
#ifndef BRICK_OSD_SPLASH_H
#define BRICK_OSD_SPLASH_H

#include <stddef.h>
#include <stdint.h>

#define SPL_W 1024
#define SPL_H 768
#define SPL_ICON 128                      /* icon size once the card covers the screen */
#define SPL_ICON_X ((SPL_W - SPL_ICON) / 2)
#define SPL_ICON_Y 262
#define SPL_TITLE_CY 446
#define SPL_DOTS_Y 520

/* ---------------- Requests (written by libbrick_ipc's bi_splash_*) ---------------- */

typedef enum { SPL_REQ_OPEN = 0, SPL_REQ_COVER, SPL_REQ_READY, SPL_REQ_CLOSE } SplVerb;

typedef struct {
    SplVerb verb;
    int  x, y, w, h, radius;              /* the card on the desktop; w = 0: none */
    int  icon_x, icon_y, icon_size;       /* its icon; size = 0: none */
    int  hold_ms;                         /* give up waiting for the app after this long */
    char glyph[8];
    char title[96];
} SplRequest;

int spl_parse(const char *buf, size_t len, SplRequest *out);

/* ---------------- Drawing ---------------- */

typedef struct {
    int w, h;
    const uint8_t *a;                     /* coverage, w * h bytes */
} SplMask;

typedef struct {
    uint32_t *px;                         /* SPL_W * SPL_H, ARGB8888 */
    uint32_t card, accent, ink, text;     /* 0xFFRRGGBB */
    float    icon_radius;                 /* at SPL_ICON size */
    SplMask  glyph, title;
    SplRequest from;

    int      il[SPL_H], ir[SPL_H];        /* solid span per row, il == ir: empty */
    int      bx, by, bs;                  /* icon box drawn last; bs = 0: none */
    int      title_a;                     /* title opacity drawn last */
} Splash;

void spl_begin(Splash *s, const SplRequest *from);   /* the buffer keeps what is already in it */
void spl_grow(Splash *s, float p);                   /* 0 = the card, 1 = whole screen */
void spl_full(Splash *s);                            /* whole screen in one go */
void spl_shrink(Splash *s, float p);                 /* 0 = whole screen, 1 = the card */
void spl_dots(Splash *s, int lit);                   /* waiting dots; lit = 0..2, -1 erases them */

#endif
