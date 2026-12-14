/* SPDX-License-Identifier: MIT */
/*
 * The Map tab: the game's map of the place we stand (3DS gmap.c,
 * tools/gamemap_nds.py's gmap/) on the whole bottom screen, as an 8-bit
 * bitmap in the sub screen's VRAM, with us, the target and the party
 * marked. The map's file is 256 square. The part round us shows at twice
 * its size, or 192 rows of it at its own.
 * Showing it takes the console's VRAM, so leaving it sets the console
 * up again.
 */
#ifndef XINDS_MAPVIEW_H
#define XINDS_MAPVIEW_H

#include <stdbool.h>

struct xi_zone;

bool mapview_shown(void);
/* the bottom screen given to the map, or back to the console */
void mapview_show(bool on);
/* between the two sizes */
void mapview_zoom(void);
/*
 * The map of zone, round place me (NULL for its middle), marked from z
 * (NULL for no marks)
 */
void mapview_draw(int zone, const float *me, const struct xi_zone *z);

#endif
