/* SPDX-License-Identifier: MIT */
/*
 * The open zone's door leaves and lifts (doors.bin, tools/doors_nds.py),
 * by the 3DS client's rules (its zone_main.c): a door's leaves turn as
 * the server opens and shuts it, a shut door stops us, and a lift goes
 * by its trip and carries us.
 */
#ifndef XINDS_DOORS_H
#define XINDS_DOORS_H

#include <stdbool.h>

struct xi_zone;

/*
 * Reads dir's doors.bin, in place of the zone's open. A zone without one,
 * or without a 3D map, has no leaves.
 */
void doors_open(const char *dir);

/*
 * Moves the leaves near pos (the game's coordinates, y down) by dt
 * seconds, as the zone's entities say, or without a zone (NULL, offline)
 * as they rest. pos goes with a lift it rides.
 */
void doors_tick(const struct xi_zone *z, float dt, float pos[3]);

/* Draws the leaves near us in the frame map3d_view() began. */
void doors_draw(void);

/* The floor of a lift at x, z within a step of y, in *h. */
bool doors_floor(float x, float y, float z, float *h);

/* Whether a shut door lies between the point from and x, y, z. */
bool doors_shut(const float from[3], float x, float y, float z);

#endif
