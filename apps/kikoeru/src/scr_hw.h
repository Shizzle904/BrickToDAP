#ifndef SCR_HW_H
#define SCR_HW_H

#include "platform_brick.h"
#include "audio_ipc.h"
#include "brick_audio.h"
#include "os_engine.h"

typedef struct {
    void (*settings_save)(void);
    void (*apply_usb_audio_route)(int force_pause);
    void (*show_toast)(const char *msg);
    void (*open_settings_power)(void);
    void (*exit_hw_screen)(void);
    void (*toggle_keep_awake)(void);
    int  (*get_keep_awake)(void);
    void (*set_dim_mode)(int on);
    void (*get_os_cfg)(OsOutMode *out_mode, OsFilter *filter, OsMult *mult, int *headroom);
    void (*set_os_cfg)(OsOutMode out_mode, OsFilter filter, OsMult mult, int headroom);
    void (*draw_status_right)(const PlatformStatus *st, const char *extra);
    void (*draw_footer)(const char *hint);
} HwHostCallbacks;

void scr_hw_init(const HwHostCallbacks *cb);
void scr_hw_open(void);
int  scr_hw_has_modal(void);
void scr_hw_draw(const PlatformStatus *st);
void scr_hw_handle_dir(int bt);
void scr_hw_handle_press(int bt);
int  scr_hw_handle_popup_result(int tag, int picked);

/* Oversampling choices for the sound panel. The pickers are modal: while scr_hw_has_modal(),
 * send keys to scr_hw_handle_dir()/press() and draw with scr_hw_draw_modal(). */
void scr_hw_os_pick(int prefilter);
void scr_hw_os_step(int prefilter, int d);
int  scr_hw_os_underpowered(OsOutMode out, OsFilter flt);
void scr_hw_draw_modal(void);

#endif /* SCR_HW_H */
