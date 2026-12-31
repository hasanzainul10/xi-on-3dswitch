/* SPDX-License-Identifier: MIT */
#include <nds.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../3ds/net/xinet.h"
#include "../../3ds/page.h"
#include "../../3ds/ship.h"
#include "data.h"
#include "entities.h"
#include "map3d.h"
#include "ships.h"

/* ships.bin's header and ship entry (tools/ships_nds.py) */
#define HEAD 8
#define ENTRY 24
#define MOST_SHIPS 64
/* the hulls held, and the ship entities followed */
#define HELD 2
#define RUNS 4
/*
 * a hull's lists: the near hull's textured ones and one plain, then the
 * thinner hull's, drawn when the ship is more than NEAR yalms off
 */
#define LISTS 16
#define NEAR 8.0f
/* the textures a hull may place */
#define TEXTURES 8
/* a texture's most bytes: 32 by 32 direct colour */
#define TEXELS 2048
/*
 * A ship seen this many seconds or more into its trip runs its schedule
 * from the trip's start; one seen sooner starts when it is seen, as in
 * the PC client (tools/ships3ds.py).
 */
#define CATCH_UP 10.0
/* how far past its reach, in yalms, a ship is read and drawn */
#define READ_FAR 100.0f

struct hull {
	uint16_t number;
	/* not read: it stays, with no lists, and is not tried again */
	bool bad;
	uint8_t nlist, near;
	uint16_t reach;
	uint8_t *route_data;
	uint32_t *data;
	struct ship_route route;
	struct map3d_list list[LISTS];
};

/* when the route of a ship entity started */
struct run {
	bool used;
	uint16_t index;
	uint8_t status;
	uint32_t trip;
	double from;
};

static uint8_t *index_data;
static int nships;
static bool tried;
static struct hull hulls[HELD];
static int nhulls;
static struct run runs[RUNS];
/* the textures placed: the next map's open gives their memory back */
static int ntextures;
static int told;

static uint32_t u32_at(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static FILE *open_bin(void)
{
	char path[64];

	snprintf(path, sizeof(path), "%s/ships.bin", data_dir());
	return fopen(path, "rb");
}

static void read_index(void)
{
	uint8_t top[HEAD];
	FILE *f;

	tried = true;
	f = open_bin();
	if (!f || fread(top, 1, HEAD, f) != HEAD || memcmp(top, "XNSH", 4) ||
	    u32_at(top + 4) > MOST_SHIPS) {
		log_line("ships.bin: not read\n");
		if (f)
			fclose(f);
		return;
	}
	nships = (int)u32_at(top + 4);
	index_data = malloc((size_t)nships * ENTRY);
	if (!index_data ||
	    fread(index_data, ENTRY, (size_t)nships, f) != (size_t)nships) {
		free(index_data);
		index_data = NULL;
		nships = 0;
	}
	fclose(f);
}

void ships_close(void)
{
	int i;

	for (i = 0; i < nhulls; i++) {
		free(hulls[i].route_data);
		free(hulls[i].data);
	}
	memset(hulls, 0, sizeof(hulls));
	memset(runs, 0, sizeof(runs));
	nhulls = 0;
	ntextures = 0;
	told = 0;
}

/* A place in texture memory for a texture, or 0 for none left. */
static uint32_t texture_of(const void *texels, uint32_t bytes)
{
	uint32_t at;

	if (ntextures == HELD * TEXTURES)
		return 0;
	at = map3d_texture(texels, bytes);
	if (at)
		ntextures++;
	return at;
}

/*
 * Reads a hull's model, as house.c reads a piece of furniture: its
 * textures into texture memory, and its lists, each textured one given
 * its texture's address. A texture with no room is left off.
 */
static bool read_model(FILE *f, struct hull *h, uint32_t at, uint32_t size)
{
	static uint16_t texels[TEXELS / 2] __attribute__((aligned(32)));
	uint32_t n[2], param[LISTS], pos = 8, left, i;
	uint8_t *p, *end;

	if (fseek(f, (long)at, SEEK_SET) || fread(n, 4, 2, f) != 2 ||
	    n[0] > TEXTURES || n[1] <= h->near || n[1] > LISTS)
		return false;
	for (i = 0; i < n[0]; i++) {
		uint32_t t[2], address;

		if (fread(t, 4, 2, f) != 2 || t[1] > TEXELS || t[1] & 3 ||
		    fread(texels, 1, t[1], f) != t[1])
			return false;
		address = texture_of(texels, t[1]);
		param[i] = address ? t[0] | address : 0;
		pos += 8 + t[1];
	}
	if (size < pos)
		return false;
	left = size - pos;
	h->data = malloc(left);
	if (!h->data || fread(h->data, 1, left, f) != left)
		return false;
	p = (uint8_t *)h->data;
	end = p + left;
	for (i = 0; i < n[1]; i++) {
		uint32_t tex, bytes;

		if (p + 12 > end)
			return false;
		tex = u32_at(p);
		bytes = u32_at(p + 8);
		h->list[i].cost = (int)u32_at(p + 4);
		h->list[i].list = (uint32_t *)(p + 12);
		/* the fourth word is the list's TEXIMAGE_PARAM */
		if (tex < n[0] && bytes >= 16 && p + 28 <= end)
			((uint32_t *)(p + 12))[3] = param[tex];
		p += 12 + bytes;
		if (p > end)
			return false;
	}
	DC_FlushRange(h->data, left);
	h->nlist = (uint8_t)n[1];
	return true;
}

static bool read_hull(struct hull *h)
{
	const uint8_t *e = index_data + h->number * ENTRY;
	uint32_t route_at = u32_at(e), route_size = u32_at(e + 4);
	uint32_t model_at = u32_at(e + 8), model_size = u32_at(e + 12);
	FILE *f;
	bool ok;

	if (!route_size || !model_size)
		return false;
	h->reach = (uint16_t)u32_at(e + 16);
	if (!u32_at(e + 20) || u32_at(e + 20) >= LISTS)
		return false;
	h->near = (uint8_t)u32_at(e + 20);
	h->route_data = malloc(route_size);
	f = open_bin();
	ok = h->route_data && f && !fseek(f, (long)route_at, SEEK_SET) &&
	     fread(h->route_data, 1, route_size, f) == route_size &&
	     ship_read(&h->route, h->route_data, route_size) &&
	     read_model(f, h, model_at, model_size);
	if (f)
		fclose(f);
	return ok;
}

/* The ship's hull, NULL while it is not read or when it cannot be. */
static struct hull *hull_of(uint16_t number, bool may_read)
{
	struct hull *h;
	int i;

	for (i = 0; i < nhulls; i++)
		if (hulls[i].number == number)
			return hulls[i].bad ? NULL : &hulls[i];
	if (!may_read || nhulls == HELD || number >= nships)
		return NULL;
	h = &hulls[nhulls++];
	memset(h, 0, sizeof(*h));
	h->number = number;
	if (!read_hull(h)) {
		log_line("ships: ship %u not read\n", number);
		free(h->route_data);
		free(h->data);
		h->route_data = NULL;
		h->data = NULL;
		h->bad = true;
		return NULL;
	}
	log_line("ships: ship %u read, %d lists, %d textures held\n", number,
		 h->nlist, ntextures);
	return h;
}

/* Radians as the DS's angles. */
static int turn_of(float radians)
{
	return (int)(radians * DEGREES_IN_CIRCLE / (2.0f * (float)M_PI));
}

/* How many ticks into its route entity i is. */
static float tick_of(int i, const struct xi_entity *e, double now)
{
	struct run *r = &runs[0];
	int k;

	for (k = 0; k < RUNS; k++) {
		if (runs[k].used && runs[k].index == i) {
			r = &runs[k];
			break;
		}
		if (!runs[k].used && r->used)
			r = &runs[k];
	}
	if (!r->used || r->index != i || r->status != e->status ||
	    r->trip != e->trip_from) {
		r->used = true;
		r->index = (uint16_t)i;
		r->status = e->status;
		r->trip = e->trip_from;
		r->from = e->trip_from && now - e->trip_from >= CATCH_UP ?
				  (double)e->trip_from :
				  now;
	}
	return (float)((now - r->from) * SHIP_TICKS_PER_SECOND);
}

void ships_draw(struct xi_zone *z)
{
	bool may_read = true;
	const uint16_t *list;
	double now;
	int i, l, n, drawn = 0;

	if (!z || !z->logged_in || z->in_mog_house)
		return;
	now = z->vana_seconds + (double)(xi_ms() - z->vana_ms) / 1000.0;
	n = entities_listed(&list);
	for (l = 0; l < n; l++) {
		const struct xi_entity *e = &z->entity[list[l]];
		int seq = e->status - SHIP_FIRST_STATUS, turned, k;
		int first, count;
		float pos[3], heading = e->yaw, tilt, dx, dz, far, off;
		int32_t at[3];
		struct hull *h;

		i = list[l];
		if (!e->seen || !e->ship || seq < 0 || seq >= SHIP_SCHEDULES)
			continue;
		if (!tried)
			read_index();
		if (!index_data)
			return;
		/* one read a frame, as each is read from the card */
		k = nhulls;
		h = hull_of((uint16_t)(e->ship - 1), may_read);
		if (nhulls != k)
			may_read = false;
		if (!h)
			continue;
		if (!ship_pose(&h->route, seq, tick_of(i, e, now), pos,
			       &heading, &tilt, &turned))
			continue;
		dx = pos[0] - z->pos[0];
		dz = pos[2] - z->pos[2];
		far = READ_FAR + h->reach / 16.0f;
		if (dx * dx + dz * dz > far * far)
			continue;
		for (k = 0; k < 3; k++)
			at[k] = (int32_t)(pos[k] * 256);
		off = sqrtf(dx * dx + dz * dz) - h->reach / 16.0f;
		first = off > NEAR ? h->near : 0;
		count = off > NEAR ? h->nlist - h->near : h->near;
		map3d_piece_kept(h->list + first, count, at, h->reach,
				 turn_of(heading), turn_of(tilt));
		drawn++;
	}
	if (drawn != told) {
		told = drawn;
		log_line("ships: %d in view\n", drawn);
	}
}
