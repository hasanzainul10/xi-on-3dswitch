/* SPDX-License-Identifier: MIT */
/*
 * A zone's 3D map (tools/mesh_nds.py): its triangles in world tiles,
 * turned by the DS's 3D engine to the camera's angle and drawn on layer
 * 0 in place of the 2D map's pictures. map.c uses it when the zone's
 * folder has a mesh.bin.
 */
#ifndef XINDS_MAP3D_H
#define XINDS_MAP3D_H

#include <stdbool.h>
#include <stdint.h>

/*
 * Opens dir's mesh.bin and puts its textures in texture memory. -1
 * when there is none, and the 2D map is used.
 */
int map3d_open(const char *dir);

/*
 * Turns the camera to degrees clockwise from north, in this zone and the
 * next.
 */
void map3d_set_yaw(float degrees);

/* The camera's turn, 0 to 360 degrees. */
float map3d_yaw(void);

/*
 * The camera, for map_project(): its right, up and forward (4.12 fixed),
 * pixel (0, 0)'s place and the pixels a yalm (8.8 fixed).
 */
void map3d_camera(int16_t axes[9], int32_t origin[2], int *px_scale);

/* A place to stand in the zone (1/256 yalm), from mesh.bin. */
void map3d_start(int32_t pos[3]);

/* Lets go of the open zone's 3D map, and gives the 2D map its layers. */
void map3d_close(void);

/*
 * Begins a frame with the tiles in a view from map pixel (x, y), those
 * loaded. map3d_flush() sends it.
 */
void map3d_view(int x, int y, int zoom);

/*
 * Where the player stands (1/256 yalm). Under a roof, in a room or a
 * dungeon, the camera comes down and in under it, and what is nearer
 * than it is left out. True while the camera's pitch changes: then
 * map3d_camera()'s axes have changed.
 */
bool map3d_player(const int32_t pos[3]);

/*
 * How far up to move the view (map pixels, at zoom 256 for 1) so the
 * player stands low on the screen, with the ground in front of the
 * camera under them: 0 in the open.
 */
int map3d_lift(int zoom);

/*
 * How much nearer the camera each row of a character's picture is
 * (1/256 of a depth unit): those standing up over the feet, and those
 * lying on the floor under them, at the camera's pitch now.
 */
int map3d_rise(void);
int map3d_fall(void);

/* Whether the map has a tile at pos (1/256 yalm). */
bool map3d_has(const int32_t pos[3]);

/*
 * Whether the player is under something, a roof or a room's ceiling, or
 * in a dungeon: the camera then comes in under it.
 */
bool map3d_covered(void);

/* The player's depth, as map3d_player() last had it. */
int32_t map3d_player_depth(void);

/*
 * The frames left out since the last call, as the geometry engine was
 * still behind with the one before.
 */
uint32_t map3d_behind(void);

/* Sends the frame to the 3D engine: call it once a frame, last. */
void map3d_flush(void);

/*
 * A character's picture standing in the 3D map, so what is in front of
 * it hides it. Its rows above the feet stand up, nearer to the camera by
 * rise each (1/256 of a depth unit), and those below lie on the floor,
 * nearer by fall each. Depths are as map_project()'s.
 */
struct map3d_sprite {
	int left, top, w, h, feet;
	int32_t depth;
	int rise, fall;
	/* TEXIMAGE_PARAM and PLTT_BASE, mirrored, and alpha (31 opaque) */
	uint32_t texture, palette;
	bool flip;
	int alpha;
	/* drawn in front of everything, as near as the camera sees */
	bool front;
};

/* Draws s in the frame map3d_view() began, by its view. */
void map3d_sprite(const struct map3d_sprite *s);

/* Loads one list the last view wanted. False when none was wanted. */
bool map3d_work(void);

#endif
