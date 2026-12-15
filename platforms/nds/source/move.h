/* SPDX-License-Identifier: MIT */
#ifndef XINDS_MOVE_H
#define XINDS_MOVE_H

#include <stdbool.h>

/*
 * Opens a zone's collision mesh, zones/<zone>.col from
 * tools/collision3ds.py. False when there is none, and then every step
 * is taken.
 */
bool move_open(int zone);
/* The same for a Mog House room's (tools/mogroom_nds.py). */
bool move_open_room(int room);

/*
 * Takes a step of dx, dz yalms from pos, a place in the game's
 * coordinates (y down), onto the ground there. A step into a wall or
 * off a cliff is tried along x and z alone, so we slide along walls.
 * False when no step was taken.
 */
bool move_step(float pos[3], float dx, float dz);

#endif
