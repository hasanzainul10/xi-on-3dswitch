/* SPDX-License-Identifier: MIT */
/*
 * A zone's 3D map (tools/mesh_nds.py): the triangles the map's camera
 * sees, drawn by the DS's 3D engine on layer 0 in place of the 2D map's
 * pictures. map.c uses it when the zone's folder has a mesh.bin.
 */
#ifndef XINDS_MAP3D_H
#define XINDS_MAP3D_H

#include <stdbool.h>

/*
 * Opens dir's mesh.bin and puts its textures in texture memory. -1
 * when there is none, and the 2D map is used.
 */
int map3d_open(const char *dir);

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
