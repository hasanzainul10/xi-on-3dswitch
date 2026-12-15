/* SPDX-License-Identifier: MIT */
/*
 * Inside our Mog House: the room's door, and the furniture placed from
 * the safes (tools/furniture_nds.py's furniture.bin). The room itself is
 * a map of its own, maps/mh<room> (tools/mogroom_nds.py).
 */
#ifndef XINDS_HOUSE_H
#define XINDS_HOUSE_H

#include <stdbool.h>

struct xi_zone;

/* The door's entity, ours to target: the server sends none. */
#define HOUSE_DOOR (XI_ENTITIES - 1)

/* Whether the data has room's map. */
bool house_has(int room);

/* Room's map is open: reads what its furniture and door need. */
void house_open(int room);

/* Frees it all: before another map opens. */
void house_close(void);

/*
 * Each frame, after map_player() and before map_flush(): keeps the door's
 * entity, reads a placed piece's model and draws those read, nearest
 * first. Nothing out of the Mog House.
 */
void house_draw(struct xi_zone *z);

#endif
