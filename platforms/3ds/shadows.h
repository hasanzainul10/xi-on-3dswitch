/*
 * The characters' shadows on the ground (shadows.c): body-shaped for the
 * few that matter, a soft round one for the others. shadows_step() picks
 * them once a frame, and each eye's picture draws what it picked.
 */
#pragma once

#include <3ds.h>
#include <citro3d.h>

enum { SHADOWS_OFF, SHADOWS_ROUND, SHADOWS_MIXED, SHADOWS_MODES };

/* An id with these bits off is its owner's: a mount's rider, a rod's user */
#define SHADOW_OWNER 0x1FFFFFFFu
#define SHADOW_MOUNT 0x80000000u

struct shadow_view {
	float eye[3];
	float light[3]; /* points toward the light */
	float up; /* 1 or -1, as collide.h's */
	u32 me, target; /* ids that get a body-shaped shadow, 0 for none */
	int others; /* how many of the nearest get one too */
	int mode;
};

/* After gear_pose(), before anything of the frame is drawn */
void shadows_step(const struct shadow_view *v);

/* the round shadows, as one batch of the zone's 16-byte vertices */
struct shadow_quads {
	const u8 *geo; /* the vertices, with the indices at ioff */
	u32 ioff, count;
	float org[3], scale; /* a vertex times scale, plus org */
	C3D_Tex *tex;
};

/* 1 with the round shadows picked, 0 when there are none */
int shadows_quads(struct shadow_quads *q);

/*
 * Draws the body-shaped ones. The caller has set the depth test for
 * things laid on the ground, and sets its own program and blending again
 * after, when this is 1.
 */
int shadows_bodies(const C3D_Mtx *proj, const C3D_Mtx *view, u32 *draws,
		   u32 *tris);

/* The ground found under the characters forgotten, at a zone change */
void shadows_clear(void);
