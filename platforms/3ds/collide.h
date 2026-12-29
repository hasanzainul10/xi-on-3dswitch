/*
 * The zone's collision mesh (tools/collision3ds.py's <zone>.col): what
 * the game walks on and runs into, apart from what it draws. Its cells
 * are read from the card as they are needed (collide.c).
 *
 * Heights go along up (1 or -1: FFXI's up is -y), as the viewer's g_up.
 */
#pragma once

/* The zone's mesh: 1 when it is there. */
int col_zone(int zone, float up);
/* A mesh by its file's path (a Mog House room's): 1 when it is there. */
int col_file(const char *path, float up);
int col_ready(void);

/*
 * The highest surface over x, z no more than step above y. 1 with its
 * height in *h, 0 when there is none. Slopes too steep to stand on
 * count only when steep is 1: the edges of stairs are such slopes, and
 * so are cliffs.
 */
int col_floor(float x, float y, float z, float step, int steep, float *h);

/*
 * How far from a to b a line gets before it meets the mesh, from 0 to
 * 1. For the camera (camera 1), the walls the game lets it see through
 * are not met.
 */
float col_ray(const float a[3], const float b[3], int camera);

/*
 * Which of the zone's maps the floor under x, y, z is on, as the game
 * picks the map it shows: -1 when there is no floor there.
 */
int col_map(float x, float y, float z);

/*
 * The kind of the highest surface no higher than x, y, z (collision3ds.py:
 * 8 shallow water, 9 water): -1 where there is none, -2 when the zone's
 * collision is from before it kept them.
 */
#define COL_SHALLOW 8
#define COL_WATER 9
int col_surface(float x, float y, float z);

/* How many cells were read from the card since the last call. */
int col_reads(void);
