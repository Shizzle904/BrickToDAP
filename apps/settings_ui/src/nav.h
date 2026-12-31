#ifndef SETTINGS_UI_NAV_H
#define SETTINGS_UI_NAV_H

/* Where everything in Settings lives: 5 top tabs, each a list of views. A view is one screen of a
 * page module, and every screen appears exactly once (tests/test_settings_nav.c). */

typedef enum {
    SU_PAGE_SYSTEM = 0,
    SU_PAGE_TAILSCALE,
    SU_PAGE_EQUALIZER,
    SU_PAGE_BLUETOOTH,
    SU_PAGE_POWER,
    SU_PAGE_MAINT,
    SU_PAGE_COUNT
} SuPageId;

/* View ids passed to SuPage.set_view */
enum { SYS_VIEW_DISPLAY = 0, SYS_VIEW_KEYS, SYS_VIEW_SLEEP, SYS_VIEW_WIFI };
enum { TS_VIEW_CTRL = 0, TS_VIEW_PEERS, TS_VIEW_LOGS };
enum { EQ_VIEW_CURVE = 0, EQ_VIEW_TUNE, EQ_VIEW_PRESETS, EQ_VIEW_SERVICE };
enum { BT_VIEW_STATUS = 0, BT_VIEW_DEVS, BT_VIEW_CODEC, BT_VIEW_DIAG, BT_VIEW_SERVICE };
enum { PW_VIEW_TELEM = 0, PW_VIEW_CPU, PW_VIEW_BATTERY };
enum { MT_VIEW_BOOT = 0, MT_VIEW_STORE };

typedef struct {
    SuPageId    page;
    int         view;
    const char *zh;
    const char *en;
} SuView;

#define SU_TAB_COUNT 5
#define SU_TAB_MAX_VIEWS 6

typedef struct {
    const char *zh;
    const char *en;
    int         n;
    SuView      views[SU_TAB_MAX_VIEWS];
} SuTab;

const SuTab *su_nav_tab(int tab);

/* --page=<name> from the launcher and the players. Unknown names open the first view. */
void su_nav_find(const char *name, int *tab, int *view);

#endif
