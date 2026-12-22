#pragma once
/* Kikoeru's sound panel (MENU+START): a popup over the current screen where every option either
 * follows the system-wide sound settings or is pinned for this app (highlighted). */

typedef enum {
    SP_OUT_ROUTE, SP_OUT_HIRES, SP_OUT_NATIVE, SP_OUT_HOTPLUG, SP_OUT_DAC, SP_OUT_NIGHT_EQ, SP_OUT_COUNT
} SoundOutOpt;

typedef struct {
    void (*apply)(void);                      /* overrides changed: make them audible */
    void (*reload)(void);                     /* reopen the output with the current settings */
    void (*save)(void);
    void (*toast)(const char *msg);
    void (*open_eq_editor)(void);             /* the system-wide 10-band editor */
    /* Output options that are not part of the layered settings */
    void (*out_value)(SoundOutOpt o, char *buf, int sz);
    void (*out_step)(SoundOutOpt o, int dir);
    void (*out_activate)(SoundOutOpt o);
} SoundPanelHost;

void scr_sound_init(const SoundPanelHost *host);
void scr_sound_open(void);
void scr_sound_close(void);                   /* also saves pending edits */
int  scr_sound_is_open(void);
void scr_sound_key(int bt);                   /* directions and buttons, while no list popup is open */
int  scr_sound_popup_result(int tag, int picked);   /* 1 = the tag was ours */
void scr_sound_tick(unsigned int now_ms);     /* delayed save after edits */
void scr_sound_draw(void);
