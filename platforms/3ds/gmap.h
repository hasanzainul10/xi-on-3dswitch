/* SPDX-License-Identifier: MIT */
/*
 * The game's own maps: the client's table of them (tools/maps3ds.py's
 * and tools/gamemap_nds.py's maps.bin), the one the floor under us is
 * on, as the collision mesh numbers it, and where a place is on a map's
 * 512 texel square, as the game works it out. The 3DS and DS clients
 * share these; each draws the map its own way.
 */
#pragma once

#include <stddef.h>

#include <3ds.h>

struct game_map {
	u16 zone, item;
	u8 number, scale;
	s16 ox, oy;
};
extern struct game_map *g_gmaps;
extern u32 g_ngmaps;

/* the table read from path, once */
void gmap_load(const char *path);
/* map number of a zone, or NULL */
const struct game_map *gmap_find(int zone, int number);
/*
 * The map we are on in zone, at place me: the one the collision mesh
 * names, the last named while it names none, else the zone's first
 */
const struct game_map *gmap_ours(int zone, const float me[3]);
/* where place p is on map m's 512 texel square */
void gmap_texel(const struct game_map *m, const float p[3], float *x,
		float *y);
/* the game's grid square at p, "(F-8)": squares of 32 texels from 16 */
void gmap_square(const struct game_map *m, const float p[3], char *out,
		 size_t size);
