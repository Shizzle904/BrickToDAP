#ifndef BU_TEXT_SUBST_H
#define BU_TEXT_SUBST_H

#include <stddef.h>

/* The bundled fonts have no emoji, and SDL_ttf 2.0.14 cannot draw anything above U+FFFF. Titles from the
 * net are full of both, so they are swapped for the closest glyph the fonts do have before drawing. */

/* The code point to draw instead of cp: cp itself, a stand-in, or 0 to draw nothing. */
int bu_cp_subst(int cp);

/* Returns s itself when nothing needs replacing, else the (possibly cut) result written to out. */
const char *bu_text_subst(const char *s, char *out, size_t cap);

#endif
