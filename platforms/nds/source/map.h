/* SPDX-License-Identifier: MIT */
#ifndef XINDS_MAP_H
#define XINDS_MAP_H

#include <stdbool.h>
#include <stdint.h>

/* A depth where nothing is drawn: past everything. */
#define MAP_FAR INT32_MAX

/*
 * Loads a zone's map.bin from tools/mappack_nds.py in place of the map
 * open, on two background layers: BG2 for the map, BG3 for its roofs.
 * 0 on success. On failure the layers stay empty.
 */
int map_open(const char *dir);

/*
 * Shows the map with its pixel (x, y) at the screen's top left, zoom
 * (256 for 1) screen pixels to a map pixel. The chunks that come into
 * view are left for map_work() to load. True if a chunk came into view,
 * or finished loading, since the last call: what masks sprites changed.
 */
bool map_view(int x, int y, int zoom);

/*
 * Loads the chunks map_view() found wanting, a slice at a time, while
 * the frame has time left: call it once a frame, after the drawing.
 */
void map_work(void);

/*
 * The chunk loads begun and given up unfinished since the last call,
 * and the 3D frames left out as the geometry engine was behind.
 */
void map_loads(int *begun, int *dropped, int *behind);

/* True when no chunk in view is still to load. */
bool map_ready(void);

/*
 * Writes the scale and scroll map_view() set to the display. Call it in
 * the vertical blank, so a frame is not drawn half one way.
 */
void map_vblank(void);

/*
 * Turns a 3D map's camera to degrees clockwise from north. False when
 * the map does not turn.
 */
bool map_set_yaw(float degrees);

/* map3d_camera_moved() on a 3D map; a 2D map's camera never turns. */
bool map_camera_moved(void);

/* Tilts a 3D map's camera and brings it closer (map3d_tilt()). */
void map_tilt(float degrees, int closer);

/* A 3D map seen from the player's eyes, or behind them (map3d_first). */
void map_first(bool on);

/* A 3D map's camera turn, degrees clockwise from north. */
float map_yaw(void);

/*
 * The camera's right and ahead along the ground, as (x, z) of length 1:
 * the D-pad walks along them.
 */
void map_ground(float right[2], float ahead[2]);

/* Whether the zone's map is 3D (map3d.h). */
bool map_is_3d(void);

/* Where the player stands (1/256 yalm): a 3D map's camera follows. */
void map_player(const int32_t pos[3]);

/* Sends a 3D map's frame, with the characters npc_draw() stood in it. */
void map_flush(void);

/* A 3D map's place to stand (1/256 yalm). False for a 2D map. */
bool map_start(int32_t pos[3]);

/* Whether the map draws anything at a place (1/256 yalm). */
bool map_drawn_at(const int32_t pos[3]);

/*
 * The facing, as tools/sprite_nds.py's DIRECTIONS (0 s, 1 se ... 7 sw),
 * nearest a yaw (radians, the game's: 0 east) on this map's screen.
 */
int map_facing(float yaw);

/*
 * Screen pixels for a picture's pixel at depth (map_project()'s), 8.8
 * fixed: 256 on the 2D map, smaller the further on the 3D one.
 */
int map_sprite_scale(int depth);

/*
 * A place (1/256 yalm) as a map pixel and a depth (1/16 yalm): on a 3D
 * map, a screen pixel and how far in front of the camera it is.
 */
void map_project(const int32_t pos[3], int *x, int *y, int *depth);

/*
 * The depth (1/16 yalm) of what is drawn at a map pixel, roofs that are
 * shown included. MAP_FAR where nothing is, or the chunk is not loaded.
 */
int32_t map_depth(int x, int y);

/*
 * The room (tools/rooms_nds.py) a place (1/256 yalm) is in: 1 + its
 * number, or 0 for none.
 */
int map_room_at(const int32_t pos[3]);

/*
 * Shows a room (as map_room_at() gives it, 0 for none) in place of the
 * roofs. True if it changed.
 */
bool map_show_room(int room);

#endif
