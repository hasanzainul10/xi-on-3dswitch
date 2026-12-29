/*
 * The characters' shadows. The ground under each one is a plane, worked
 * out from the collision mesh and kept until it moves. A round shadow is
 * a soft dark square on that plane. A body-shaped one is the character
 * drawn again, pressed flat onto the plane away from the light, so it
 * does not bend up a wall.
 */
#include "collide.h"
#include "gear.h"
#include "shadows.h"

#include <math.h>
#include <string.h>

#define MOST 64 /* characters with a shadow: more than gear.c draws */
#define BODIES 8
#define FLATS (3 * BODIES) /* a rider, its mount and what it holds */
#define BODY_FAR 12.0f
#define ROUND_FAR 30.0f /* round ones are gone here, and fade from */
#define ROUND_FADE 22.0f
#define ROUND_DARK 0.5f
#define BODY_DARK 0.35f
#define SLANT 0.8f /* a shadow's most length along the ground, by height */
#define STEP_UP 0.6f
#define DROP 3.0f /* no shadow on a floor farther than this below */
#define RADIUS 0.4f /* where the ground is measured, round the feet */
#define STEEPEST (1.2f * RADIUS)
#define ABOVE 0.02f
#define RAISE 0.25f /* the most a plane is raised over steps */
#define SAMPLES 3 /* characters measured a frame, but for us */
#define STALE 120 /* frames */
#define UNIT (1.0f / 256.0f)
#define TEXELS 32
#define VERTEX 16
#define IOFF (MOST * 4 * VERTEX)
#define GEO_BYTES (IOFF + MOST * 12)

struct ground {
	u32 owner, made, used; /* the frames it was measured and drawn */
	int floor, body;
	float at[3]; /* the feet when it was measured */
	float h, sx, sz; /* the plane's height there, and its slopes */
	float wide;
};

/* a character to shade, with its mount when it has one */
struct caster {
	u32 owner, id;
	float at[3], depth, opaque;
	struct ground *g;
};

static struct ground g_ground[MOST];
static struct gear_flat g_flat[FLATS];
static u32 g_nflat, g_nround, g_tick;
static float g_org[3];
static u8 *g_geo[2];
static C3D_Tex g_tex;
static int g_ready; /* 1 with the texture and buffers made, -1 failed */

void shadows_clear(void)
{
	memset(g_ground, 0, sizeof(g_ground));
	g_nflat = g_nround = 0;
}

/* where a texel is among its tile's 64, x and y taking turns by bit */
static u32 in_tile(u32 x, u32 y)
{
	u32 at = 0;

	for (u32 b = 0; b < 3; ++b)
		at |= ((x >> b) & 1) << (2 * b) | ((y >> b) & 1) << (2 * b + 1);
	return at;
}

static int make_ready(void)
{
	u8 *out;

	if (g_ready)
		return g_ready > 0;
	g_ready = -1;
	for (int i = 0; i < 2; ++i) {
		g_geo[i] = linearAlloc(GEO_BYTES);
		if (!g_geo[i])
			return 0;
	}
	if (!C3D_TexInit(&g_tex, TEXELS, TEXELS, GPU_A8))
		return 0;
	out = g_tex.data;
	for (u32 y = 0; y < TEXELS; ++y)
		for (u32 x = 0; x < TEXELS; ++x) {
			float half = (TEXELS - 1) / 2.0f;
			float dx = (x - half) / half, dy = (y - half) / half;
			float in = fmaxf(0.0f, 1.0f - dx * dx - dy * dy);
			u32 tile = y / 8 * (TEXELS / 8) + x / 8;

			out[64 * tile + in_tile(x & 7, y & 7)] =
				(u8)(255.0f * in * (2.0f - in));
		}
	C3D_TexFlush(&g_tex);
	C3D_TexSetFilter(&g_tex, GPU_LINEAR, GPU_LINEAR);
	g_ready = 1;
	return 1;
}

static struct ground *ground_of(u32 owner)
{
	struct ground *old = &g_ground[0];

	for (int i = 0; i < MOST; ++i) {
		if (g_ground[i].owner == owner)
			return &g_ground[i];
		if (g_ground[i].used < old->used)
			old = &g_ground[i];
	}
	memset(old, 0, sizeof(*old));
	old->owner = owner;
	return old;
}

/* The plane under a caster: its height at the feet, and three round them */
static void measure(struct caster *c, float up)
{
	static const float round[3][2] = { { 1.0f, 0.0f },
					   { -0.5f, 0.8660254f },
					   { -0.5f, -0.8660254f } };
	struct ground *g = c->g;
	float rise[3] = { 0.0f }, off = 0.0f;
	int on[3] = { 0 };

	memcpy(g->at, c->at, sizeof(g->at));
	g->made = g_tick;
	g->wide = gear_width(c->id);
	g->sx = g->sz = 0.0f;
	g->floor = col_floor(c->at[0], c->at[1], c->at[2], STEP_UP, 1, &g->h) &&
		   (c->at[1] - g->h) * up < DROP;
	if (!g->floor)
		return;
	for (int i = 0; i < 3; ++i) {
		float h;

		/* past a ledge or a wall, the ground counts as level */
		if (!col_floor(c->at[0] + RADIUS * round[i][0], c->at[1],
			       c->at[2] + RADIUS * round[i][1], STEP_UP, 1,
			       &h) ||
		    fabsf(h - g->h) > STEEPEST)
			continue;
		on[i] = 1;
		rise[i] = h - g->h;
		h = rise[i] * 2.0f / (3.0f * RADIUS);
		g->sx += h * round[i][0];
		g->sz += h * round[i][1];
	}
	/*
	 * Steps and kerbs stand out of the plane and would hide the shadow.
	 * It is raised by how far off the plane they are, which is nothing
	 * on a smooth slope.
	 */
	for (int i = 0; i < 3; ++i)
		if (on[i])
			off = fmaxf(off, fabsf(rise[i] -
					       RADIUS * (g->sx * round[i][0] +
							 g->sz * round[i][1])));
	g->h += up * fminf(RAISE, 2.0f * off);
}

/* 1 when it has moved, more so far away, or was measured long ago */
static int moved(const struct caster *c)
{
	const struct ground *g = c->g;
	float dx = c->at[0] - g->at[0], dy = c->at[1] - g->at[1];
	float dz = c->at[2] - g->at[2], far = 0.2f + 0.05f * c->depth;

	return !g->made || g_tick - g->made > STALE ||
	       dx * dx + dy * dy + dz * dz > far * far;
}

static float height_at(const struct ground *g, float x, float z)
{
	return g->h + g->sx * (x - g->at[0]) + g->sz * (z - g->at[2]);
}

/*
 * The matrix that presses a point onto the ground's plane, away from the
 * light: X - (N + t)(N . (X - P)), where t leans along the ground
 */
static void flatten(C3D_Mtx *m, const struct caster *c,
		    const struct shadow_view *v)
{
	float n[3] = { -c->g->sx * v->up, v->up, -c->g->sz * v->up };
	float len = sqrtf(n[0] * n[0] + 1.0f + n[2] * n[2]);
	float on[3] = { c->at[0], height_at(c->g, c->at[0], c->at[2]),
			c->at[2] };
	float t[3], away = 0.0f, lean = 0.0f, plane = ABOVE;

	for (int i = 0; i < 3; ++i) {
		n[i] /= len;
		away += n[i] * v->light[i];
		plane += n[i] * on[i];
	}
	away = fmaxf(away, 0.05f);
	for (int i = 0; i < 3; ++i) {
		t[i] = v->light[i] / away - n[i];
		lean += t[i] * t[i];
	}
	lean = sqrtf(lean);
	lean = lean > SLANT ? SLANT / lean : 1.0f;
	Mtx_Identity(m);
	for (int i = 0; i < 3; ++i) {
		float d = n[i] + t[i] * lean;

		m->r[i].x -= d * n[0];
		m->r[i].y -= d * n[1];
		m->r[i].z -= d * n[2];
		m->r[i].w = d * plane;
	}
}

/* the drawn characters by owner, with where each one's feet are */
static u32 casters(struct caster *out, const struct gear_drawn *d, u32 n)
{
	u32 count = 0;

	for (u32 i = 0; i < n; ++i) {
		u32 owner = d[i].id & SHADOW_OWNER, k = 0;
		u32 kind = d[i].id & ~SHADOW_OWNER;

		/* a rod or a chair is no caster, a mount is for its rider */
		if (kind && kind != SHADOW_MOUNT)
			continue;
		while (k < count && out[k].owner != owner)
			++k;
		if (k == count)
			++count;
		else if (!kind)
			continue;
		out[k].owner = owner;
		out[k].id = d[i].id;
		out[k].depth = d[i].depth;
		out[k].opaque = d[i].opaque;
		memcpy(out[k].at, d[i].at, sizeof(out[k].at));
	}
	return count;
}

/*
 * Picks who gets a body-shaped shadow. One that had it last frame counts
 * as a little nearer, so two at the same distance do not take turns.
 */
static void pick_bodies(struct caster *c, u32 n, const struct shadow_view *v)
{
	u8 body[MOST] = { 0 };
	int left = v->others < BODIES - 2 ? v->others : BODIES - 2;

	for (u32 i = 0; i < n; ++i)
		body[i] = v->mode == SHADOWS_MIXED && c[i].depth < BODY_FAR &&
			  (c[i].owner == v->me || c[i].owner == v->target);
	while (v->mode == SHADOWS_MIXED && left-- > 0) {
		float best = BODY_FAR;
		int who = -1;

		for (u32 i = 0; i < n; ++i) {
			float d = c[i].depth * (c[i].g->body ? 0.85f : 1.0f);

			if (body[i] || !c[i].g->floor || d >= best)
				continue;
			best = d;
			who = (int)i;
		}
		if (who < 0)
			break;
		body[who] = 1;
	}
	for (u32 i = 0; i < n; ++i)
		c[i].g->body = body[i];
}

static void add_round(u8 *geo, const struct caster *c)
{
	static const s8 corner[4][2] = {
		{ -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, 1 }
	};
	float fade = (ROUND_FAR - c->depth) / (ROUND_FAR - ROUND_FADE);
	u32 alpha = (u32)(255.0f * ROUND_DARK * c->opaque *
			  fminf(1.0f, fmaxf(0.0f, fade)));
	u16 *index = (u16 *)(geo + IOFF) + 6 * g_nround;
	u8 *q = geo + 4 * VERTEX * g_nround;
	u16 first = (u16)(4 * g_nround);

	if (!alpha)
		return;
	for (int k = 0; k < 4; ++k, q += VERTEX) {
		float x = c->at[0] + corner[k][0] * c->g->wide;
		float z = c->at[2] + corner[k][1] * c->g->wide;
		s16 *w = (s16 *)q;

		w[0] = (s16)((x - g_org[0]) / UNIT);
		w[1] = (s16)((height_at(c->g, x, z) - g_org[1]) / UNIT);
		w[2] = (s16)((z - g_org[2]) / UNIT);
		w[3] = 0;
		w[4] = (s16)(corner[k][0] * 32767);
		w[5] = (s16)(corner[k][1] * 32767);
		q[12] = q[13] = q[14] = 0;
		q[15] = (u8)alpha;
	}
	index[0] = first;
	index[1] = first + 1;
	index[2] = first + 2;
	index[3] = first;
	index[4] = first + 2;
	index[5] = first + 3;
	++g_nround;
}

void shadows_step(const struct shadow_view *v)
{
	static struct gear_drawn drawn[MOST];
	static struct caster c[MOST];
	static u32 turn;
	int samples = SAMPLES;
	u32 nd, n;
	u8 *geo;

	g_nflat = g_nround = 0;
	if (v->mode == SHADOWS_OFF || !col_ready() || !make_ready())
		return;
	++g_tick;
	nd = gear_drawn(drawn, MOST, ROUND_FAR);
	n = casters(c, drawn, nd);
	for (u32 i = 0; i < n; ++i) {
		c[i].g = ground_of(c[i].owner);
		c[i].g->used = g_tick;
		if (c[i].owner == v->me && moved(&c[i]))
			measure(&c[i], v->up);
	}
	/* from another one each frame, so none waits for long */
	++turn;
	for (u32 k = 0; k < n && samples; ++k) {
		struct caster *who = &c[(turn + k) % n];

		if (!moved(who))
			continue;
		measure(who, v->up);
		--samples;
	}
	pick_bodies(c, n, v);
	for (int k = 0; k < 3; ++k)
		g_org[k] = roundf(v->eye[k]);
	geo = g_geo[g_tick & 1];
	for (u32 i = 0; i < n; ++i) {
		if (!c[i].g->floor)
			continue;
		if (!c[i].g->body) {
			add_round(geo, &c[i]);
			continue;
		}
		for (u32 k = 0; k < nd && g_nflat < FLATS; ++k) {
			if ((drawn[k].id & SHADOW_OWNER) != c[i].owner)
				continue;
			g_flat[g_nflat].id = drawn[k].id;
			flatten(&g_flat[g_nflat++].to_ground, &c[i], v);
		}
	}
	if (g_nround)
		GSPGPU_FlushDataCache(geo, GEO_BYTES);
}

int shadows_quads(struct shadow_quads *q)
{
	if (!g_nround)
		return 0;
	q->geo = g_geo[g_tick & 1];
	q->ioff = IOFF;
	q->count = g_nround;
	memcpy(q->org, g_org, sizeof(q->org));
	q->scale = UNIT;
	q->tex = &g_tex;
	return 1;
}

int shadows_bodies(const C3D_Mtx *proj, const C3D_Mtx *view, u32 *draws,
		   u32 *tris)
{
	if (!g_nflat)
		return 0;
	gear_draw_flat(proj, view, g_flat, g_nflat, BODY_DARK, draws, tris);
	return 1;
}
