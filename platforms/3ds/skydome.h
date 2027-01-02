/*
 * The zone's own sky (tools/skydome3ds.py's <zone>.dome): its stars,
 * clouds, sun and moon, as the game's generators place and colour them.
 * It works out what to draw and where (skydome.c); zone_main.c draws it,
 * where the zone left the screen bare (zone_sky).
 */
#ifndef SKYDOME_H
#define SKYDOME_H

#include <3ds.h>
#include <citro3d.h>

enum { DOME_ADD, DOME_BLEND, DOME_DARKEN };

/* a mesh piece: where its data is, and as a pack's batch has the rest */
struct dome_piece {
	C3D_Tex *tex; /* NULL for none */
	u32 verts, indices, voff, ioff;
	float org[3], scale, uvs[2], uvo[2];
};

/* what the sky is drawn for */
struct dome_view {
	const C3D_Mtx *view;
	const char *weather; /* four letters, as "fine" */
	float up; /* the world's y that is up: 1 or -1 */
	float eye[3], far; /* all of it is drawn inside far */
	float hour; /* 0 to 24 */
	double day; /* Vana'diel's, from its epoch, with fractions */
	double seconds; /* a clock for what drifts */
	float dt; /* since the last frame, 0 for the second eye */
	int one_cloud; /* leave out cloud layers with a nearer one */
};

/* one of the sky's things, drawn with a matrix of its own */
struct dome_draw {
	C3D_Mtx mv;
	const struct dome_piece *piece;
	u32 npieces;
	float shift[2]; /* its texture moved by this */
	u8 rgba[4]; /* 0x80 whole */
	u8 blend;
};

#define DOME_DRAWS 48

/*
 * Reads a file, leaving reserve bytes of linear memory free: 1 when the
 * zone has a sky. bury takes the last zone's textures and meshes, which
 * the GPU may still be drawing.
 */
int dome_load(const char *path, u32 reserve,
	      void (*bury)(C3D_Tex *tex, u8 *geo));

/* 1 with a sky to draw, and its meshes' memory. */
int dome_have(void);
const u8 *dome_geometry(void);

/* What to draw now, the farthest first. */
u32 dome_draws(const struct dome_view *v, struct dome_draw out[DOME_DRAWS]);

#endif
