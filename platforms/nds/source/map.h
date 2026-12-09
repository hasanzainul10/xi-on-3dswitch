/* SPDX-License-Identifier: MIT */
#ifndef XINDS_MAP_H
#define XINDS_MAP_H

#include <stdbool.h>
#include <stdint.h>

/* A depth where nothing is drawn: past everything. */
#define MAP_FAR INT32_MAX

/*
 * Loads a zone's map.bin from tools/mappack_nds.py and sets up the two
 * background layers: BG2 for the map, BG3 for its roofs. 0 on success.
 */
int map_open(const char *dir);

/*
 * Shows the map with its pixel (x, y) at the screen's top left, zoom
 * (256 for 1) screen pixels to a map pixel, loading the chunks that
 * come into view. True if any chunk was loaded.
 */
bool map_view(int x, int y, int zoom);

/*
 * Writes what map_view() and map_hide_roof() set to the display. Call it
 * in the vertical blank, so a frame is not drawn half one way.
 */
void map_vblank(void);

/* The size of the see-through roof's box, in map pixels. False if none. */
bool map_roof_size(int *w, int *h);

/*
 * The facing, as tools/sprite_nds.py's DIRECTIONS (0 s, 1 se ... 7 sw),
 * nearest a yaw (radians, the game's: 0 east) on this map's screen.
 */
int map_facing(float yaw);

/* A place (1/256 yalm) as a map pixel and a depth (1/16 yalm). */
void map_project(const int32_t pos[3], int *x, int *y, int *depth);

/*
 * The depth (1/16 yalm) of what is drawn at a map pixel, roofs that are
 * shown included. MAP_FAR where nothing is, or the chunk is not loaded.
 */
int32_t map_depth(int x, int y);

/* The map's roof number at a pixel, or 0. */
int map_roof_at(int x, int y);

/*
 * Makes one roof (0 for none) see-through and the rest solid. Sprites
 * are drawn over it. True if it changed.
 */
bool map_hide_roof(int roof);

#endif
