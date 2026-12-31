/* SPDX-License-Identifier: MIT */
/*
 * The zone's door leaves and lifts. The ARM9 has no float unit, so only
 * the leaves near us are looked at, and the entities round them a few
 * times a second.
 */
#include <math.h>
#include <nds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../3ds/net/xinet.h"
#include "../../3ds/page.h"
#include "doors.h"
#include "entities.h"
#include "map.h"
#include "map3d.h"
#include "pak.h"

#define HEAD 8
#define ENTRY 32
/* the leaves looked at: the nearest within NEAR yalms, at most NEAR_MOST */
#define NEAR 40
#define NEAR_MOST 48
/* how often the leaves' entities are looked for, in seconds */
#define SCAN_EVERY 0.25f

/* a door's status, as the server has it */
#define DOOR_OPENED 8
#define DOOR_CLOSED 9
/* a leaf turns DOOR_OPEN radians in DOOR_SECONDS */
#define DOOR_OPEN 1.5707963f
#define DOOR_SECONDS 0.6f
/* a door's entity is within this of its leaves' hinges, in yalms */
#define LEAF_REACH 2.0f
#define LEAF_HEIGHT 3.0f
/* a shut door fills this much of its doorway */
#define DOOR_WIDTH 1.2f
/*
 * A lift ("@up" or "@dn") goes between the floor it rests at, its
 * hinge's height, and its other floor, turn away, as its entity's trip
 * says: over trip_secs from trip_from, LIFT_UP takes an "@up" lift up
 * and an "@dn" lift down, LIFT_DOWN the other way. It carries what
 * stands within LIFT_HALF of it.
 */
#define LIFT_UP 10
#define LIFT_DOWN 11
#define LIFT_HALF 2.8f
/* the most a lift's floor is from our feet and still carries us */
#define LIFT_STEP 2.0f

struct leaf {
	char tag[4];
	/* 1/256 yalm */
	int32_t at[3];
	float hinge[3];
	/* a door's 1 or -1, or a lift's trip in yalms */
	float turn;
	uint16_t reach, cost;
	const uint32_t *list;
	/* a door's angle, or how far a lift is from where it rests */
	float moved;
	/* its entity's index, or -1 */
	int16_t entity;
};

static uint8_t *data;
static struct leaf *leaves;
static int nleaves;
static uint16_t nearby[NEAR_MOST];
static int nnear;
/* the zone of the last tick, NULL offline */
static const struct xi_zone *zone;
static float until_scan;

static int32_t s32_at(const uint8_t *p)
{
	return (int32_t)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24);
}

static void close_doors(void)
{
	free(leaves);
	free(data);
	leaves = NULL;
	data = NULL;
	nleaves = nnear = 0;
	until_scan = 0;
}

void doors_open(const char *dir)
{
	char path[96];
	size_t len;
	int i, k, n;

	close_doors();
	if (!map_is_3d())
		return;
	snprintf(path, sizeof(path), "%s/doors.bin", dir);
	data = card_read(path, &len);
	if (!data || len < HEAD || memcmp(data, "XNDR\1\0", 6))
		goto none;
	n = data[6] | data[7] << 8;
	if (!n || len < HEAD + (size_t)n * ENTRY)
		goto none;
	leaves = calloc((size_t)n, sizeof(*leaves));
	if (!leaves)
		goto none;
	for (i = 0; i < n; i++) {
		const uint8_t *p = data + HEAD + i * ENTRY;
		struct leaf *d = &leaves[nleaves];
		uint32_t at = (uint32_t)s32_at(p + 24);
		uint32_t bytes = (uint32_t)s32_at(p + 28);

		if (at % 4 || at > len || bytes > len - at)
			continue;
		memcpy(d->tag, p, 4);
		for (k = 0; k < 3; k++) {
			d->at[k] = s32_at(p + 4 + 4 * k);
			d->hinge[k] = d->at[k] / 256.0f;
		}
		d->turn = d->tag[0] == '@' ? s32_at(p + 16) / 256.0f :
					     (float)s32_at(p + 16);
		d->reach = (uint16_t)(p[20] | p[21] << 8);
		d->cost = (uint16_t)(p[22] | p[23] << 8);
		d->list = (const uint32_t *)(data + at);
		d->entity = -1;
		nleaves++;
	}
	DC_FlushRange(data, len);
	log_line("%s: %d leaves\n", path, nleaves);
	return;
none:
	close_doors();
}

/* Puts the nearest leaves to pos in nearby. */
static void pick_near(const float pos[3])
{
	static uint32_t away[NEAR_MOST];
	int32_t x = (int32_t)(pos[0] * 256), z = (int32_t)(pos[2] * 256);
	int i, k;

	nnear = 0;
	for (i = 0; i < nleaves; i++) {
		int32_t dx = abs(leaves[i].at[0] - x);
		int32_t dz = abs(leaves[i].at[2] - z);
		uint32_t d = (uint32_t)(dx + dz);

		if (dx > NEAR * 256 || dz > NEAR * 256)
			continue;
		if (nnear == NEAR_MOST && d >= away[NEAR_MOST - 1])
			continue;
		if (nnear < NEAR_MOST)
			nnear++;
		for (k = nnear - 1; k > 0 && away[k - 1] > d; k--) {
			away[k] = away[k - 1];
			nearby[k] = nearby[k - 1];
		}
		away[k] = d;
		nearby[k] = (uint16_t)i;
	}
}

/* Whether e is the entity that moves leaf d. */
static bool moves(const struct leaf *d, const struct xi_entity *e)
{
	float dx = e->pos[0] - d->hinge[0], dz = e->pos[2] - d->hinge[2];

	if (d->tag[0] == '@')
		return (e->status == LIFT_UP || e->status == LIFT_DOWN) &&
		       e->trip_secs &&
		       dx * dx + dz * dz <= LIFT_HALF * LIFT_HALF;
	return fabsf(e->pos[1] - d->hinge[1]) <= LEAF_HEIGHT &&
	       dx * dx + dz * dz < LEAF_REACH * LEAF_REACH;
}

/* Finds each near leaf's entity. */
static void scan(const struct xi_zone *z)
{
	const uint16_t *list;
	int i, k, n;

	for (k = 0; k < nnear; k++)
		leaves[nearby[k]].entity = -1;
	n = entities_listed(&list);
	for (i = 0; i < n; i++) {
		const struct xi_entity *e = &z->entity[list[i]];

		if (!e->seen || e->kind != XI_OTHER)
			continue;
		for (k = 0; k < nnear; k++) {
			struct leaf *d = &leaves[nearby[k]];

			if (d->entity < 0 && moves(d, e))
				d->entity = (int16_t)list[i];
		}
	}
}

/* How far a lift is from where it rests, as its trip has it. */
static float lift_offset(const struct leaf *d, const struct xi_entity *e)
{
	float top = fminf(0.0f, d->turn), bottom = fmaxf(0.0f, d->turn);
	double now =
		zone->vana_seconds + (double)(xi_ms() - zone->vana_ms) / 1000.0;
	float p = (float)((now - e->trip_from) / e->trip_secs);
	/* up is -y */
	float to = (e->status == LIFT_UP) == (d->tag[1] == 'u') ? top : bottom;
	float from = to == top ? bottom : top;

	p = fminf(1.0f, fmaxf(0.0f, p));
	return from + (to - from) * p;
}

static bool in_lift(const struct leaf *d, float x, float z)
{
	return fabsf(x - d->hinge[0]) < LIFT_HALF &&
	       fabsf(z - d->hinge[2]) < LIFT_HALF;
}

void doors_tick(const struct xi_zone *z, float dt, float pos[3])
{
	float step = dt * DOOR_OPEN / DOOR_SECONDS;
	int k;

	zone = z;
	if (!nleaves)
		return;
	until_scan -= dt;
	if (until_scan <= 0) {
		until_scan = SCAN_EVERY;
		pick_near(pos);
		if (z)
			scan(z);
	}
	for (k = 0; k < nnear; k++) {
		struct leaf *d = &leaves[nearby[k]];
		const struct xi_entity *e =
			z && d->entity >= 0 && z->entity[d->entity].seen ?
				&z->entity[d->entity] :
				NULL;
		float was = d->moved, floor = d->hinge[1] + was;

		if (d->tag[0] != '@') {
			bool open = e && e->status == DOOR_OPENED;

			d->moved = open ? fminf(DOOR_OPEN, was + step) :
					  fmaxf(0.0f, was - step);
			continue;
		}
		if (!e || !e->trip_secs ||
		    (e->status != LIFT_UP && e->status != LIFT_DOWN))
			continue;
		d->moved = lift_offset(d, e);
		if (d->moved != was && in_lift(d, pos[0], pos[2]) &&
		    fabsf(pos[1] - floor) <= LIFT_STEP)
			pos[1] += d->moved - was;
	}
}

void doors_draw(void)
{
	int k;

	for (k = 0; k < nnear; k++) {
		const struct leaf *d = &leaves[nearby[k]];
		int32_t at[3] = { d->at[0], d->at[1], d->at[2] };
		int angle = 0;

		if (d->tag[0] == '@')
			at[1] += (int32_t)(d->moved * 256);
		else
			angle = (int)(d->turn * d->moved *
				      (DEGREES_IN_CIRCLE / 6.2831853f));
		map3d_leaf(d->list, d->cost, at, d->reach, angle);
	}
}

bool doors_floor(float x, float y, float z, float *h)
{
	int k;

	for (k = 0; k < nnear; k++) {
		const struct leaf *d = &leaves[nearby[k]];
		float f = d->hinge[1] + d->moved;

		if (d->tag[0] == '@' && in_lift(d, x, z) &&
		    fabsf(y - f) <= LIFT_STEP) {
			*h = f;
			return true;
		}
	}
	return false;
}

bool doors_shut(const float from[3], float x, float y, float z)
{
	const uint16_t *list;
	int i, n;

	if (!zone)
		return false;
	n = entities_listed(&list);
	for (i = 0; i < n; i++) {
		const struct xi_entity *e = &zone->entity[list[i]];
		float dx, dz, d;

		if (!e->seen || e->kind != XI_OTHER ||
		    e->status != DOOR_CLOSED || fabsf(e->pos[1] - y) >= 3.0f)
			continue;
		dx = x - e->pos[0];
		dz = z - e->pos[2];
		d = dx * dx + dz * dz;
		if (d >= DOOR_WIDTH * DOOR_WIDTH)
			continue;
		/* a step out of the doorway is always taken */
		dx = from[0] - e->pos[0];
		dz = from[2] - e->pos[2];
		if (d < dx * dx + dz * dz)
			return true;
	}
	return false;
}
