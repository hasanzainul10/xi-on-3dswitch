/*
 * The airships and ferries (ship.c): where a ship is on its route, as
 * the PC client works it out. tools/ships3ds.py writes ships.pak, and
 * says how the client picks a ship's model and route.
 */
#pragma once

#include <3ds.h>

#define SHIP_SCHEDULES 8
#define SHIP_PATHS 16
/* a ship entity's status for schedule seq0 */
#define SHIP_FIRST_STATUS 18
#define SHIP_TICKS_PER_SECOND 60

struct ship_move {
	u32 start, ticks;
	u8 path, flags, easing, pad;
	float angle;
};

struct ship_route {
	u32 npaths;
	struct {
		u32 n;
		const float *p; /* x, y, z each */
	} path[SHIP_PATHS];
	struct {
		u32 nmoves, ticks;
		const struct ship_move *move;
	} seq[SHIP_SCHEDULES];
};

/*
 * Reads a ship's routes from its part of ships.pak, which must outlive
 * them: how many bytes they take (the model follows), or 0.
 */
u32 ship_read(struct ship_route *r, const u8 *b, u32 size);

/*
 * Where schedule seq is tick ticks after it starts: the ship's place and
 * its heading and tilt (radians). 0 when it has no schedule seq. When no
 * move of the schedule turns the ship, *turned is 0 and the heading is
 * left as it was.
 */
int ship_pose(const struct ship_route *r, int seq, float tick, float pos[3],
	      float *heading, float *tilt, int *turned);
