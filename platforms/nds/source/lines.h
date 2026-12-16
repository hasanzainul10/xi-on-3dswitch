/* SPDX-License-Identifier: MIT */
#ifndef XINDS_LINES_H
#define XINDS_LINES_H

#include "../../3ds/net/xinet.h"

/*
 * Takes a zone's lines from zones/lines.bin of tools/lines3ds.py, in
 * the data folder (data.h), and its sub-maps from submaps.bin. A zone
 * without any has none.
 */
void lines_open(int zone);

/*
 * Asks the server to take us through the zone line we stand in, once
 * as we step into it, as the 3DS client does. A ship takes aboard only
 * those who said they stand in its sub-map, so a change of ours is said
 * too.
 */
void lines_check(struct xi_zone *z);

/* Put somewhere: a line we stand in is not taken until left. */
void lines_arrived(void);

#endif
