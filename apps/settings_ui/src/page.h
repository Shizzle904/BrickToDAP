#ifndef SETTINGS_UI_PAGE_H
#define SETTINGS_UI_PAGE_H

#include "brick_platform.h"
#include "brick_ui.h"
#include "nav.h"
#include <stdint.h>

/* Shared content viewport below Topbar (64px) + 5-tab switcher (48px) and above Bottombar (48px).
 * main.c draws the view switcher in the first 38px; pages draw from SU_CONTENT_Y + 46 down. */
#define SU_CONTENT_X  28
#define SU_CONTENT_Y  124
#define SU_CONTENT_W  (BU_SCREEN_W - 56)
#define SU_CONTENT_H  (BU_SCREEN_H - 124 - 58)

/* out_want_quit codes: 0 = continue, 1 = exit to launcher, 2 = reboot, 3 = poweroff */
typedef struct {
    SuPageId    id;
    const char *(*title)(void);
    int         (*init)(void);
    void        (*shutdown)(void);
    void        (*on_enter)(void);
    void        (*on_leave)(void);
    int         (*handle_input)(const BpInputEvent *ev, int *out_want_quit);
    int         (*update)(uint32_t now_ms); /* Returns 1 if redraw needed */
    void        (*render)(uint32_t now_ms);
    int         (*get_hints)(BuHintItem *out, int max_n);
    int         (*is_modal_active)(void); /* Optional: blocks L1/R1 and SELECT while open */
    void        (*set_view)(int view);    /* Which of the page's screens to show (nav.h) */
} SuPage;

const SuPage *su_page_maint(void);

const SuPage *su_page_system(void);
const SuPage *su_page_tailscale(void);
const SuPage *su_page_equalizer(void);
const SuPage *su_page_bluetooth(void);
const SuPage *su_page_power(void);

#endif
