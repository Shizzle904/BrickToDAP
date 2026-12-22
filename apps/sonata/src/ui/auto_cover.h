#ifndef SONATA_AUTO_COVER_H
#define SONATA_AUTO_COVER_H

#include <stdint.h>

/* Generated stand-in covers for albums without artwork.
 *
 * The picture depends only on the album title: the same title always gives the same cover.
 * A trailing volume number is ignored when choosing the style and the colours, so "Name Vol.1"
 * and "Name Vol.2" look like a set but have different patterns.
 *
 * Pure C, no SDL and no shared state: safe to call from any thread. */

/* Covers are cached on disk under this number: raise it whenever a change alters the pictures. */
#define AUTO_COVER_VERSION 1

enum {
    AUTO_COVER_COLLAGE,     /* square grid of quarter circles, discs, stripes */
    AUTO_COVER_OVERLAP,     /* large free shapes, overlaps change colour */
    AUTO_COVER_BLOCKS,      /* uneven grid with repeated motifs */
    AUTO_COVER_DIAMOND,     /* grid turned by 45 degrees */
    AUTO_COVER_FLOW,        /* interlaced arcs */
    AUTO_COVER_TILT,        /* slanted bars, a disc and thin lines */
    AUTO_COVER_STYLES
};

/* Style the title maps to (0 .. AUTO_COVER_STYLES-1). */
int auto_cover_style(const char *title);

/* size x size opaque RGBA, malloc'd; NULL when out of memory or size is out of range. */
uint8_t *auto_cover_render(const char *title, int size);

#endif
