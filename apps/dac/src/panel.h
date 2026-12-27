#pragma once
/* Sound panel (MENU+START). Every item follows the system-wide sound settings until it is changed
 * here; a changed item applies to DAC mode only. Settings live in dac.cfg next to the program. */
#include "bi_sound.h"
#include "brick_platform.h"

typedef struct { int mode, rate, bits, keys, f1, f2; } DacCfg;    /* DacMode, RemoteLayout, RemoteFnKey; rate 0, bits 0 = the computer picks */

void panel_init(DacCfg *cfg);            /* loads dac.cfg and hands the sound settings to the engine */
void panel_save(const DacCfg *cfg);
void panel_shutdown(void);
void panel_poll(void);                   /* about once a second: follow edits made elsewhere */
void panel_open(void);
int  panel_is_open(void);
void panel_input(const BpInputEvent *ev);
void panel_draw(void);

const BiSoundCfg *panel_sound(void);     /* what is playing */
void panel_eq_text(char *out, int size); /* "" when the EQ is off */
const char *panel_tube_name(int preset);

/* "Use a high sample rate?" for the rate of the input or the output, or before letting the computer pick;
 * one question for menu and panel. */
enum { HIGH_IN, HIGH_OUT, HIGH_AUTO };
void high_ask(int what, void (*answer)(int yes));
int  high_asking(void);
void high_input(const BpInputEvent *ev);
void high_draw(uint32_t now_ms);

void panel_next_route(void);             /* USB DAC <-> built-in */
