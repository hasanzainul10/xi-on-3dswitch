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

/* The view drawn, from 0 for the first. */
int map3d_shown(void);

/* Lets go of the open zone's 3D map, and gives the 2D map its layers. */
void map3d_close(void);

/*
 * Draws the chunks in a view from map pixel (x, y), those loaded, and
 * sends the frame to the 3D engine.
 */
void map3d_view(int x, int y);

/* Loads one chunk the last view wanted. False when none was wanted. */
bool map3d_work(void);

#endif
