#ifndef BU_INTERNAL_H
#define BU_INTERNAL_H

#include "brick_ui.h"

const char *bu_kbd_row_str(int page, int row);

#ifndef BRICK_UI_NO_SDL
#include <SDL_ttf.h>

void bu_theme_invalidate_asset_textures(void);
void bu_font_internal_shutdown(void);
void bu_gfx_draw_dim_overlay_once(void);
#endif

#endif /* BU_INTERNAL_H */
