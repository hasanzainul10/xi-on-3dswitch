/* SPDX-License-Identifier: MIT */
/*
 * A zone's 3D map (tools/mesh_nds.py): the triangles the map's camera
 * sees, drawn by the DS's 3D engine on layer 0 in place of the 2D map's
 * pictures. map.c uses it when the zone's folder has a mesh.bin.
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
 * Turns the camera by step views (one a quarter turn clockwise): the
 * next view's chunks are drawn from now on, in this zone and the next.
 * -1 when there is no other view.
 */
int map3d_turn(int step);

/*
 * The view's camera, for map_project(): its right, up and forward (4.12
 * fixed), pixel (0, 0)'s place and the pixels a yalm (8.8 fixed).
 */
void map3d_camera(int16_t axes[9], int32_t origin[2], int *px_scale);

/* A place to stand in the zone (1/256 yalm), from mesh.bin. */
void map3d_start(int32_t pos[3]);

/* The view drawn, from 0 for the first. */
int map3d_shown(void);

/* Lets go of the open zone's 3D map, and gives the 2D map its layers. */
void map3d_close(void);

/*
 * Begins a frame with the chunks in a view from map pixel (x, y), those
 * loaded. map3d_flush() sends it.
 */
void map3d_view(int x, int y);

/*
 * Where the player stands, as a map pixel, and their depth: the roofs
 * are left out while one nearer than them shows over that pixel, so the
 * player can be seen under bridges and domes, and not lose a walkway
 * they stand on.
 */
void map3d_player(int x, int y, int32_t depth);

/* Whether the view has a chunk at map pixel (x, y). */
bool map3d_drawn_at(int x, int y);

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

/* Loads one chunk the last view wanted. False when none was wanted. */
bool map3d_work(void);

#endif
