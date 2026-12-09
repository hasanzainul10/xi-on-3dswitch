/* SPDX-License-Identifier: MIT */
/*
 * Our own steps against the zone's collision mesh, by the 3DS client's
 * rules (its zone_main.c blocked() and cliff()): a step needs a floor
 * within STEP_UP, must not meet the mesh at the knee or the chest, and
 * must not go up or down a cliff. Doors are not handled yet.
 */
#include <math.h>

#include "../../3ds/collide.h"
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
 * Indoors is where walls stand within WALLS_REACH yalms in WALLS_AROUND
 * of the eight ways round: a room's doorways leave a way or two open.
 */
#define WALLS_REACH 12.0f
#define WALLS_AROUND 6

bool move_open(int zone)
{
	return col_zone(zone, UP);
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

static bool try_step(float pos[3], float dx, float dz)
{
	float n = sqrtf(dx * dx + dz * dz);
	float x = pos[0] + dx, z = pos[2] + dz, h;

	if (n < 1e-6f)
		return false;
	if (!col_ready()) {
		pos[0] = x;
		pos[2] = z;
		return true;
	}
	dx /= n;
	dz /= n;
	if (!col_floor(x, pos[1], z, STEP_UP, 1, &h) ||
	    fabsf(h - pos[1]) > MAX_STEP || cliff(pos, x, z, dx, dz, h) ||
	    meets(pos, x, h, z, dx, dz, KNEE) ||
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

bool move_enclosed(const float pos[3])
{
	const float half = 0.70710678f;
	static const float dirs[8][2] = {
		{ 1, 0 }, { 0, 1 },  { -1, 0 },	 { 0, -1 },
		{ 1, 1 }, { -1, 1 }, { -1, -1 }, { 1, -1 },
	};
	float a[3] = { pos[0], pos[1] + CHEST * UP, pos[2] };
	int hits = 0, i;

	if (!col_ready())
		return false;
	for (i = 0; i < 8; i++) {
		float k = i < 4 ? 1.0f : half;
		float b[3] = { a[0] + dirs[i][0] * k * WALLS_REACH, a[1],
			       a[2] + dirs[i][1] * k * WALLS_REACH };

		hits += col_ray(a, b, 0) < 1.0f;
	}
	return hits >= WALLS_AROUND;
}
