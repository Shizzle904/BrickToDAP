#ifndef SONATA_SKIN_H
#define SONATA_SKIN_H

#include "app_state.h"
#include "brick_ui.h"

/* Resolved theme for Sonata: the desktop theme, or a private copy when Sonata overrides the
 * layout skin and/or the colour palette (settings.cfg "skin=" / "palette=", "" = follow). */
const BuTheme *sonata_theme(void);

#endif /* SONATA_SKIN_H */
