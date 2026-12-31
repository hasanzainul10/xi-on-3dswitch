/* SPDX-License-Identifier: MIT */
/*
 * Our own steps against the zone's collision mesh, by the 3DS client's
 * rules (its zone_main.c blocked() and cliff()): a step needs a floor
 * within STEP_UP, must not meet the mesh at the knee or the chest, and
 * must not go up or down a cliff. A shut door stops us, and a lift's
 * floor is one (doors.h).
 */
#include <math.h>
#include <stdio.h>

#include "../../3ds/collide.h"
#include "data.h"
#include "doors.h"
#include "move.h"

/* FFXI's up is -y. */
#define UP (-1.0f)
#define MAX_STEP 2.0f
#define STEP_UP 0.6f
#define KNEE 0.8f
#define CHEST 1.2f
/* Walls stop us this far off. */
#define BODY 0.5f
/* Stairs rise no more than STAIR_SLOPE, looked at this far ahead. */
#define STAIR_AHEAD 0.5f
#define STAIR_SLOPE 1.2f
/*
 * A zone line can put us above the floor. We are let down to it from
 * this high, or no step would pass MAX_STEP.
 */
#define SETTLE_MAX 16.0f
/*
 * A home point can put us this far under the floor, as Mhaura's does by
 * 0.75. No step finds a floor more than STEP_UP over us.
 */
#define SUNK_MAX 1.5f

bool move_open(int zone)
{
	char path[64];

	snprintf(path, sizeof(path), "%s/zones/%d.col", data_dir(), zone);
	return col_file(path, UP);
}

bool move_open_room(int room)
{
	char path[64];

	snprintf(path, sizeof(path), "%s/zones/mh%d.col", data_dir(), room);
	return col_file(path, UP);
}

/* Ground h at x, z, heading dx, dz, that is the top or foot of a cliff. */
static bool cliff(const float pos[3], float x, float z, float dx, float dz,
		  float h)
{
	float w = h;
	int k;

	if (col_floor(x, pos[1], z, STEP_UP, 0, &w) && fabsf(w - h) < 0.05f)
		return false;
	for (k = 1; k <= 2; k++) {
		float d = k * STAIR_AHEAD, most = d * STAIR_SLOPE;

		if (!col_floor(x + dx * d, h, z + dz * d, most + 0.1f, 1, &w) ||
		    fabsf(w - h) > most)
			return true;
	}
	return false;
}

/* Whether the mesh is met between pos and x, h, z at a height. */
static bool meets(const float pos[3], float x, float h, float z, float dx,
		  float dz, float height)
{
	float a[3] = { pos[0], pos[1] + height * UP, pos[2] };
	float b[3] = { x + dx * BODY, h + height * UP, z + dz * BODY };

	return col_ray(a, b, 0) < 1.0f;
}

/*
 * Puts pos up on a floor just over it, when there is none underfoot. With
 * down, also lets it down to one further below.
 */
static void settle(float pos[3], bool down)
{
	float h, up;
	bool floor;

	if (doors_floor(pos[0], pos[1], pos[2], &h))
		return;
	floor = col_floor(pos[0], pos[1], pos[2], STEP_UP, 1, &h);
	if (floor && h - pos[1] <= MAX_STEP)
		return;
	if (col_floor(pos[0], pos[1], pos[2], SUNK_MAX, 0, &up) && up < pos[1])
		pos[1] = up;
	else if (down && floor && h - pos[1] <= SETTLE_MAX)
		pos[1] = h;
}

void move_unsink(float pos[3])
{
	if (col_ready())
		settle(pos, false);
}

static bool try_step(float pos[3], float dx, float dz)
{
	float n = sqrtf(dx * dx + dz * dz);
	float x = pos[0] + dx, z = pos[2] + dz, h;
	bool lift;

	if (n < 1e-6f)
		return false;
	if (!col_ready()) {
		pos[0] = x;
		pos[2] = z;
		return true;
	}
	settle(pos, true);
	dx /= n;
	dz /= n;
	lift = doors_floor(x, pos[1], z, &h);
	if (!lift &&
	    (!col_floor(x, pos[1], z, STEP_UP, 1, &h) ||
	     fabsf(h - pos[1]) > MAX_STEP || cliff(pos, x, z, dx, dz, h)))
		return false;
	if (doors_shut(pos, x, h, z) || meets(pos, x, h, z, dx, dz, KNEE) ||
	    meets(pos, x, h, z, dx, dz, CHEST))
		return false;
	pos[0] = x;
	pos[1] = h;
	pos[2] = z;
	return true;
}

bool move_step(float pos[3], float dx, float dz)
{
	return try_step(pos, dx, dz) || try_step(pos, dx, 0) ||
	       try_step(pos, 0, dz);
}
