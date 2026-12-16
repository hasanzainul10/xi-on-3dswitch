/* SPDX-License-Identifier: MIT */
/* See follow.h. */
#include <math.h>

#include "../../3ds/net/xinet.h"
#include "follow.h"
#include "move.h"

#define FOLLOW_NEAR 2.5f

static int index = -1;
static uint32_t id;

void follow_start(const struct xi_zone *z, int to)
{
	if (to < 0 || to >= XI_ENTITIES || to == z->self_index)
		return;
	index = to;
	id = z->entity[to].id;
}

void follow_stop(void)
{
	index = -1;
}

bool follow_on(void)
{
	return index >= 0;
}

float follow_step(const struct xi_zone *z, float pos[3], float *yaw, int speed,
		  float dt)
{
	const struct xi_entity *e;
	float dx, dz, d, x = pos[0], w = pos[2], step = speed * 0.1f * dt;

	if (index < 0)
		return 0;
	e = &z->entity[index];
	if (!e->seen || e->id != id) {
		index = -1;
		return 0;
	}
	dx = e->pos[0] - x;
	dz = e->pos[2] - w;
	d = hypotf(dx, dz);
	if (d < FOLLOW_NEAR)
		return 0;
	move_step(pos, dx / d * step, dz / d * step);
	*yaw = atan2f(-dz, dx);
	return hypotf(pos[0] - x, pos[2] - w);
}
