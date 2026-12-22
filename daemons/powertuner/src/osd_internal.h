/* Shared between brick_osd.c (pop-ups, main loop) and osd_splash_ctl.c (app-launch transition). */
#ifndef BRICK_OSD_INTERNAL_H
#define BRICK_OSD_INTERNAL_H

#include "disp_layer.h"

#include <SDL_ttf.h>
#include <stdint.h>

#define OSD_DIR    "/tmp/trimui_osd"

#define SCREEN_W 1024
#define SCREEN_H 768

/* fb0 map: SDL uses the first 6 MB, trimui_osdd 6..22 MB, powertuner 32..40 MB, the pop-ups two
 * 1 MB slots from 40 MB, the launch transition one full screen from 42 MB. */
#define OV_BASE_OFF   0x2800000u
#define OV_SLOT_BYTES 0x100000u                   /* >= PANEL_MAX_W * PANEL_H * 4 */
#define SP_BASE_OFF   0x2A00000u

/* brick_osd.c */
extern uint64_t g_fb_phys;                        /* start of fb0 */
extern uint32_t g_fb_len;
int       ov_init(void);
int       layer_get(SunxiDispLayerCfg *cfg, uint32_t chan, uint32_t layer);
int       layer_set(SunxiDispLayerCfg *cfg);
int       layer_show(uint32_t chan, uint32_t layer, uint32_t zorder, uint64_t phys,
                     int w, int h, int x, int y, int alpha);
void      freeze_stock_osd(void);
TTF_Font *osd_open_font(const char *want, int px); /* falls back to the system fonts */
uint64_t  now_ms(void);

/* osd_splash_ctl.c */
#define SP_NAME "brick_splash"
void splash_init(void);                           /* clears what a killed instance left behind */
void splash_take(void);                           /* a request file arrived */
int  splash_tick(void);                           /* ms until the next step, -1 = idle */
void splash_end(void);
void splash_crash(void);                          /* from the signal handler: uncover the screen */

#endif
