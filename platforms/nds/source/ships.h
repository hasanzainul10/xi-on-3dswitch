/* SPDX-License-Identifier: MIT */
/*
 * The airships and ferries at the docks (tools/ships_nds.py's ships.bin).
 * A ship entity's number picks its hull and routes, and its status the
 * route, which the 3DS client's ship.c follows.
 */
#ifndef XINDS_SHIPS_H
#define XINDS_SHIPS_H

struct xi_zone;

/* Frees the hulls read: before another map opens. */
void ships_close(void);

/*
 * Each frame, after map_player() and before map_flush(): reads the hull
 * of a ship in view, one a frame, and draws each ship where its route
 * has it.
 */
void ships_draw(struct xi_zone *z);

#endif
