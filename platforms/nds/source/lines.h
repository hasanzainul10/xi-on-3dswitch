/* SPDX-License-Identifier: MIT */
#ifndef XINDS_LINES_H
#define XINDS_LINES_H

#include "../../3ds/net/xinet.h"

/*
 * Takes a zone's lines from zones/lines.bin of tools/lines3ds.py, in
 * the data folder (data.h). A zone without any has none.
 */
void lines_open(int zone);

/*
 * Asks the server to take us through the zone line we stand in, once
 * as we step into it, as the 3DS client does.
 */
void lines_check(struct xi_zone *z);

/* Put somewhere: a line we stand in is not taken until left. */
void lines_arrived(void);

#endif
