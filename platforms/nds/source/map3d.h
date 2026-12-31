/* SPDX-License-Identifier: MIT */
/*
 * A zone's 3D map (tools/mesh_nds.py): its triangles in world tiles,
 * seen by a camera behind the player, with perspective, drawn by the
 * DS's 3D engine on layer 0 in place of the 2D map's pictures. map.c
 * uses it when the zone's folder has a mesh.bin.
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
 * The camera's right, up and forward (4.12 fixed), for walking and
 * facing (map_ground(), map_facing()); origin and px_scale as the 2D
 * map's, unused.
 */
void map3d_camera(int16_t axes[9], int32_t origin[2], int *px_scale);

/* A place to stand in the zone (1/256 yalm), from mesh.bin. */
void map3d_start(int32_t pos[3]);

/* Reads the zone's skies (tools/sky3ds.py's zones/<zone>.sky). */
void map3d_sky(int zone);

/* In place of map3d_sky(), for a room: black behind it, in any weather. */
void map3d_indoors(void);

/*
 * Copies a direct colour texture into the texture memory the map leaves
 * free, waiting for a VBlank: its address as TEXIMAGE_PARAM has it, or 0
 * when there is no room. The next map takes the room back.
 */
uint32_t map3d_texture(const void *texels, uint32_t bytes);

/* Copies another texture over one map3d_texture() placed, none the larger. */
void map3d_texture_over(uint32_t address, const void *texels, uint32_t bytes);

/*
 * The fog's and the sky's colours at Vana'diel's hour (0 to 24) in a
 * weather (its number, as the zone's 0x00A gives it): the zone's sky's,
 * or fine weather's. Call it now and then; the colours change slowly.
 */
void map3d_weather(float hour, int weather);

/*
 * How far the hour darkens the map, 0 (day) to 16: the fade to black for
 * the 3D layer's blend. map3d_weather() sets it; 0 indoors.
 */
int map3d_night(void);

/* The sky of the opening's void (area 541), in place of the weather's. */
void map3d_scene_sky(void);

/* Lets go of the open zone's 3D map, and gives the 2D map its layers. */
void map3d_close(void);

/*
 * Begins a frame with the tiles in the camera's view, those loaded.
 * map3d_flush() sends it.
 */
void map3d_view(void);

/*
 * Where the player stands (1/256 yalm): the camera looks at their chest.
 * True when the map is 3D.
 */
bool map3d_player(const int32_t pos[3]);

/*
 * The camera on the player's eyes (true), or behind them as it was. The
 * player is not drawn, and the camera's zoom keeps still.
 */
void map3d_first(bool on);

/* The near plane in 1/16 yalm (1 to 64), and whether depth is by W. */
int map3d_near(void);
void map3d_set_near(int n);
bool map3d_wbuf(void);
void map3d_set_wbuf(bool on);

/* Whether the camera has moved or turned since the last call. */
bool map3d_camera_moved(void);

/*
 * Tilts the camera down by degrees (within its limits) and brings it
 * closer by closer (1/16 yalm), in this zone and the next.
 */
void map3d_tilt(float degrees, int closer);

/*
 * A cutscene's camera: at eye, looking at look (yalms, y down), with the
 * game's focal length (in pixels of a screen 480 high). The player's
 * camera comes back with a call whose eye is NULL.
 */
void map3d_cut(const float eye[3], const float look[3], float focal);

/*
 * A place (1/256 yalm) on the screen, in pixels, and its depth: how far
 * it is in front of the camera (1/16 yalm). Off the screen when it is
 * behind the camera.
 */
void map3d_project(const int32_t pos[3], int *x, int *y, int *depth);

/*
 * Screen pixels for a picture's pixel (1/16 yalm) at depth (1/16 yalm),
 * 8.8 fixed: 0 behind the camera.
 */
int map3d_scale(int depth);

/* Whether the map has a tile at pos (1/256 yalm). */
bool map3d_has(const int32_t pos[3]);

/*
 * Whether the camera is pulled in so near the player that their picture
 * would fill the screen: then they are not drawn, as in the game.
 */
bool map3d_close_up(void);

/* The player's depth, as map3d_project() gives it. */
int32_t map3d_player_depth(void);

/*
 * The frames left out since the last call, as the geometry engine was
 * still behind with the one before.
 */
uint32_t map3d_behind(void);

/* True when the last view had no hole to fill. */
bool map3d_ready(void);

/* Sends the frame to the 3D engine: call it once a frame, last. */
void map3d_flush(void);

/*
 * A character's or an effect's picture standing in the 3D map, upright
 * and facing the camera, so what is in front of it hides it. (x, y) and
 * depth are its anchor's, as map3d_project() gives them; the picture's
 * top left is (dx, dy) pixels from it, and a pixel is 1/16 yalm.
 */
struct map3d_sprite {
	int x, y, dx, dy, w, h;
	int32_t depth;
	/* TEXIMAGE_PARAM and PLTT_BASE, mirrored, and alpha (31 opaque) */
	uint32_t texture, palette;
	bool flip;
	int alpha;
	/* the see-through copy: drawn in front of everything */
	bool ghost;
	/* its pixels are the screen's at any depth, as a name's letters */
	bool flat;
};

/* Draws s in the frame map3d_view() began, by its view. */
void map3d_sprite(const struct map3d_sprite *s);

/*
 * Draws a door's or a lift's list in the frame map3d_view() began: its
 * origin at pos (1/256 yalm), turned by angle about the upright there
 * (libnds's angle), no further from it than reach (1/16 yalm). cost is
 * taken from what the map may draw.
 */
void map3d_leaf(const uint32_t *list, int cost, const int32_t pos[3], int reach,
		int angle);

/* A list of a piece that stands in the map, and its cost. */
struct map3d_list {
	const uint32_t *list;
	int cost;
};

/*
 * Draws a piece of n lists, placed as map3d_leaf() does, in what the map
 * leaves of the frame: whole or not at all. Give the nearest first. The
 * lists must stay until map3d_flush().
 */
void map3d_piece(const struct map3d_list *lists, int n, const int32_t pos[3],
		 int reach, int angle);
/*
 * As map3d_piece(), but the map leaves room for it, so the map's
 * farthest goes first: for a piece too big to be lost, as a ship.
 * It is tipped by tilt about its own z before it is turned, and is drawn
 * however far it is: past the map's far side, shrunk to fit inside it.
 */
void map3d_piece_kept(const struct map3d_list *lists, int n,
		      const int32_t pos[3], int reach, int angle, int tilt);

/* The pieces the last frame had room for. */
int map3d_pieces_drawn(void);

/* Loads one list the last view wanted. False when none was wanted. */
bool map3d_work(void);

#endif
