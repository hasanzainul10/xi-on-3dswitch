/*
 * The zone's own sky (see skydome.h). The game places each thing by the
 * camera: most in the world's axes, and the sun and the moon on a circle
 * round it, square to the camera. Here each is drawn nearer and smaller
 * by as much, to fit inside the draw distance, which changes it on no
 * pixel. When the weather changes one sky fades into the next.
 */
#include "iolock.h"
#include "skydome.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.14159265f
#define TEXTURES 24
#define KEYS 8
#define NO_CURVE 0xFF
#define NO_TEXTURE 0xFFFF
#define WEEKDAYS 8
#define PHASES 12
#define PHASE_DAYS 7
/* how far the game puts the sun and the moon (FFXiMain 0x1003c590) */
#define SUN_FAR 1000.0f
#define MOON_FAR 900.0f
#define TICKS 60.0 /* a second */
#define FADE_SECONDS 2.0f
/* a piece's corner, from its middle, in its greatest half side */
#define CORNER 1.74f

/* the orders of the game's cloud layers, the higher one farther */
#define CLOUDS_FROM 30000.0f
#define CLOUDS_TO 45000.0f

enum { ON_CAMERA, ON_SUN, ON_MOON };
/* along the axes it hangs in, facing the camera, or its x axis at it */
enum { AXES, FACES, AIMS };
enum { ADDED, BLENDED, DARKENING };
enum { C_ALPHA, C_FADES, C_RED, C_GREEN, C_BLUE, CURVES };

struct curve {
	u32 n;
	float keys[KEYS][2];
};

struct gen {
	char folder[4];
	u16 piece, npieces;
	u8 hangs, faces, blend, phased, weekdays, phases, flare, none;
	u8 curve[CURVES];
	u8 spare; /* set here: a cloud layer with a nearer one */
	u8 pad[2];
	float order, at[3], turn[3], rate[3], size[3], scroll[2];
	u8 colour[4];
	u16 frames, cols;
	float cell[2];
	u8 weekday[WEEKDAYS][4], phase[PHASES][4];
	float flare_at[2];
	u8 flare_colour[4];
};
_Static_assert(sizeof(struct gen) == 192, "a .dome generator");

struct file_piece {
	u16 tex, verts, indices, pad;
	float org[3], scale, uvs[2], uvo[2];
};
_Static_assert(sizeof(struct file_piece) == 40, "a .dome piece");

static C3D_Tex g_tex[TEXTURES];
static u32 g_ntex, g_ncurves, g_npieces, g_ngens;
static struct curve *g_curves; /* the block the next two are in */
static struct dome_piece *g_pieces;
static struct gen *g_gens;
static u8 *g_geo;
/* the sky shown, the one it fades from, and how far it has come (0 to 1) */
static char g_to[4], g_from[4];
static float g_come;

/* the highest order first, and those of one order as the file has them */
static void sort_gens(void)
{
	for (u32 i = 1; i < g_ngens; ++i) {
		struct gen g = g_gens[i];
		u32 k = i;

		for (; k > 0 && g_gens[k - 1].order < g.order; --k)
			g_gens[k] = g_gens[k - 1];
		g_gens[k] = g;
	}
}

static int is_cloud(const struct gen *g)
{
	return g->hangs == ON_CAMERA && !g->flare && g->order >= CLOUDS_FROM &&
	       g->order < CLOUDS_TO;
}

static void mark_spares(void)
{
	for (u32 i = 0; i < g_ngens; ++i) {
		struct gen *g = &g_gens[i];

		g->spare = 0;
		for (u32 k = 0; k < g_ngens && is_cloud(g); ++k)
			if (is_cloud(&g_gens[k]) &&
			    g_gens[k].order < g->order &&
			    !memcmp(g_gens[k].folder, g->folder, 4))
				g->spare = 1;
	}
}

static void let_go(void (*bury)(C3D_Tex *tex, u8 *geo))
{
	static C3D_Tex none;

	for (u32 i = 0; i < g_ntex; ++i)
		bury(&g_tex[i], NULL);
	if (g_geo)
		bury(&none, g_geo);
	free(g_curves);
	g_curves = NULL;
	g_geo = NULL;
	g_ntex = g_ncurves = g_npieces = g_ngens = 0;
	memset(g_to, 0, sizeof(g_to));
}

static int read_textures(FILE *f, u32 n)
{
	static const GPU_TEXCOLOR format[] = { GPU_RGB565, GPU_RGBA4,
					       GPU_RGBA8 };

	if (n > TEXTURES)
		return 0;
	for (u32 i = 0; i < n; ++i) {
		C3D_Tex *tex = &g_tex[i];
		u32 h[4];

		if (fread(h, sizeof(h), 1, f) != 1 || h[0] > 2 ||
		    !C3D_TexInit(tex, h[1], h[2], format[h[0]]))
			return 0;
		++g_ntex;
		if (h[3] != tex->size || fread(tex->data, h[3], 1, f) != 1)
			return 0;
		C3D_TexFlush(tex);
		C3D_TexSetFilter(tex, GPU_LINEAR, GPU_LINEAR);
	}
	return 1;
}

/* room: what is left of the file, more than the meshes need */
static int read_pieces(FILE *f, u32 room)
{
	u32 at = 0;

	g_geo = linearAlloc(room);
	if (!g_geo)
		return 0;
	for (u32 i = 0; i < g_npieces; ++i) {
		struct dome_piece *p = &g_pieces[i];
		struct file_piece h;
		u32 size;

		if (fread(&h, sizeof(h), 1, f) != 1)
			return 0;
		size = 16u * h.verts + ((2u * h.indices + 3u) & ~3u);
		if (at + size > room || fread(g_geo + at, size, 1, f) != 1 ||
		    (h.tex >= g_ntex && h.tex != NO_TEXTURE))
			return 0;
		p->tex = h.tex == NO_TEXTURE ? NULL : &g_tex[h.tex];
		p->verts = h.verts;
		p->indices = h.indices;
		p->voff = at;
		p->ioff = at + 16u * h.verts;
		p->scale = h.scale;
		memcpy(p->org, h.org, sizeof(p->org));
		memcpy(p->uvs, h.uvs, sizeof(p->uvs));
		memcpy(p->uvo, h.uvo, sizeof(p->uvo));
		at += size;
	}
	GSPGPU_FlushDataCache(g_geo, room);
	return 1;
}

static int generators_hold(void)
{
	for (u32 i = 0; i < g_ngens; ++i) {
		const struct gen *g = &g_gens[i];

		if ((u32)g->piece + g->npieces > g_npieces || !g->cols)
			return 0;
		for (int c = 0; c < CURVES; ++c)
			if (g->curve[c] != NO_CURVE && g->curve[c] >= g_ncurves)
				return 0;
	}
	return 1;
}

static int read_dome(FILE *f, u32 size)
{
	u8 head[16];
	u16 n[4];
	size_t curves, pieces;

	if (fread(head, sizeof(head), 1, f) != 1 || memcmp(head, "XD3S0001", 8))
		return 0;
	memcpy(n, head + 8, sizeof(n));
	if (!read_textures(f, n[0]))
		return 0;
	curves = n[1] * sizeof(struct curve);
	pieces = n[2] * sizeof(struct dome_piece);
	g_curves = malloc(curves + pieces + n[3] * sizeof(struct gen));
	if (!g_curves)
		return 0;
	g_pieces = (struct dome_piece *)((u8 *)g_curves + curves);
	g_gens = (struct gen *)((u8 *)g_pieces + pieces);
	g_ncurves = n[1];
	g_npieces = n[2];
	g_ngens = n[3];
	if (g_ncurves && fread(g_curves, curves, 1, f) != 1)
		return 0;
	if (!read_pieces(f, size - (u32)ftell(f)) ||
	    fread(g_gens, sizeof(struct gen), g_ngens, f) != g_ngens ||
	    !generators_hold())
		return 0;
	sort_gens();
	mark_spares();
	return 1;
}

int dome_load(const char *path, u32 reserve,
	      void (*bury)(C3D_Tex *tex, u8 *geo))
{
	FILE *f;
	long size;
	int ok;

	let_go(bury);
	f = io_fopen(path, "rb");
	if (!f)
		return 0;
	fseek(f, 0, SEEK_END);
	size = ftell(f);
	fseek(f, 0, SEEK_SET);
	ok = size > 0 && linearSpaceFree() > reserve + (u32)size &&
	     read_dome(f, (u32)size);
	fclose(f);
	if (!ok)
		let_go(bury);
	return ok;
}

int dome_have(void)
{
	return g_ngens > 0;
}

const u8 *dome_geometry(void)
{
	return g_geo;
}

static float curve_at(u8 c, float t)
{
	const float (*k)[2] = g_curves[c].keys;
	u32 n = g_curves[c].n < KEYS ? g_curves[c].n : KEYS, i = 1;

	if (n < 2 || t <= k[0][0])
		return k[0][1];
	while (i < n - 1 && k[i][0] < t)
		++i;
	if (t >= k[i][0])
		return k[i][1];
	return k[i - 1][1] + (k[i][1] - k[i - 1][1]) * (t - k[i - 1][0]) /
				     (k[i][0] - k[i - 1][0]);
}

/* colour i of a list of n, out of the one before it by k */
static void from_last(const u8 (*list)[4], u32 i, u32 n, float k, float *out)
{
	const u8 *was = list[(i + n - 1) % n], *now = list[i];

	for (int c = 0; c < 4; ++c)
		out[c] = (float)was[c] + (float)(now[c] - was[c]) * k;
}

static void colour_of(const struct gen *g, const struct dome_view *v,
		      float share, u8 *rgba)
{
	float c[4], by[4], t = v->hour / 24.0f;
	u64 day = (u64)v->day;
	/* a day's colours come in over its first hour */
	float in = fminf(1.0f, (float)(v->day - floor(v->day)) * 24.0f);

	for (int i = 0; i < 4; ++i)
		c[i] = g->colour[i];
	if (g->weekdays)
		from_last(g->weekday, day % WEEKDAYS, WEEKDAYS, in, c);
	if (g->phases) {
		u32 days = day % (PHASES * PHASE_DAYS);

		/* a phase lasts a week, and comes in on its first day */
		from_last(g->phase, days / PHASE_DAYS, PHASES,
			  days % PHASE_DAYS ? 1.0f : in, by);
		for (int i = 0; i < 4; ++i)
			c[i] *= by[i] / 128.0f;
	}
	for (int i = 0; i < 3; ++i)
		if (g->curve[C_RED + i] != NO_CURVE)
			c[i] = curve_at(g->curve[C_RED + i], t) * 255.0f;
	if (g->curve[C_FADES] != NO_CURVE)
		c[3] *= curve_at(g->curve[C_FADES], t);
	c[3] *= share;
	for (int i = 0; i < 4; ++i)
		rgba[i] = (u8)fmaxf(0.0f, fminf(255.0f, c[i] + 0.5f));
}

static C3D_FVec column(const C3D_Mtx *m, int c)
{
	return FVec4_New(m->r[0].c[3 - c], m->r[1].c[3 - c], m->r[2].c[3 - c],
			 0.0f);
}

/* axes with x from a place the camera sees towards the camera */
static void aim(C3D_FVec to, C3D_FVec *a)
{
	to.w = 0.0f;
	a[0] = FVec3_Normalize(FVec3_Scale(to, -1.0f));
	a[2] = FVec3_Cross(a[0], FVec3_New(0.0f, -1.0f, 0.0f));
	if (FVec3_Magnitude(a[2]) < 0.001f)
		a[2] = FVec3_New(0.0f, 0.0f, -1.0f);
	a[2] = FVec3_Normalize(a[2]);
	a[1] = FVec3_Cross(a[2], a[0]);
}

/* turns axes a and b about the third */
static void spin(C3D_FVec *a, C3D_FVec *b, float turn)
{
	float c = cosf(turn), s = sinf(turn);
	C3D_FVec was = *a;

	*a = FVec4_Add(FVec4_Scale(was, c), FVec4_Scale(*b, s));
	*b = FVec4_Subtract(FVec4_Scale(*b, c), FVec4_Scale(was, s));
}

/* where g is from the camera, the game's y down */
static void place_of(const struct gen *g, float hour, float *at)
{
	float a = 2.0f * PI * hour / 24.0f;
	float far = g->hangs == ON_SUN ? SUN_FAR : MOON_FAR;

	memcpy(at, g->at, 3 * sizeof(*at));
	if (g->hangs == ON_CAMERA)
		return;
	if (g->hangs == ON_SUN)
		a += PI;
	at[0] -= sinf(a) * far;
	at[1] -= cosf(a) * far;
}

/* how far g's farthest corner is from the camera */
static float reach_of(const struct gen *g, const float *at)
{
	float big = fmaxf(fabsf(g->size[0]),
			  fmaxf(fabsf(g->size[1]), fabsf(g->size[2])));
	float most = 0.0f;

	for (u32 i = 0; i < g->npieces; ++i) {
		const struct dome_piece *p = &g_pieces[g->piece + i];
		float org = sqrtf(p->org[0] * p->org[0] +
				  p->org[1] * p->org[1] +
				  p->org[2] * p->org[2]);

		most = fmaxf(most, org + p->scale * 32767.0f * CORNER);
	}
	return most * big +
	       sqrtf(at[0] * at[0] + at[1] * at[1] + at[2] * at[2]);
}

static void place(const struct gen *g, const struct dome_view *v, C3D_Mtx *mv)
{
	static const u8 order[] = { 1, 0, 2 }; /* about y, then x, then z */
	C3D_FVec a[3], to;
	float at[3], k;

	place_of(g, v->hour, at);
	k = v->far / reach_of(g, at);
	to = Mtx_MultiplyFVec4(v->view,
			       FVec4_New(v->eye[0] + at[0] * k,
					 v->eye[1] - v->up * at[1] * k,
					 v->eye[2] + at[2] * k, 1.0f));
	if (g->faces == AIMS) {
		aim(to, a);
	} else if (g->hangs != ON_CAMERA || g->faces == FACES) {
		a[0] = FVec4_New(1.0f, 0.0f, 0.0f, 0.0f);
		a[1] = FVec4_New(0.0f, -1.0f, 0.0f, 0.0f);
		a[2] = FVec4_New(0.0f, 0.0f, -1.0f, 0.0f);
	} else {
		a[0] = column(v->view, 0);
		a[1] = FVec4_Scale(column(v->view, 1), -v->up);
		a[2] = column(v->view, 2);
	}
	for (int i = 0; i < 3; ++i) {
		int c = order[i];
		float turn = (float)fmod(g->turn[c] + g->rate[c] * v->seconds *
							      TICKS,
					 2.0 * PI);

		if (turn != 0.0f)
			spin(&a[(c + 1) % 3], &a[(c + 2) % 3], turn);
	}
	for (int c = 0; c < 3; ++c)
		a[c] = FVec4_Scale(a[c], g->size[c] * k);
	mv->r[0] = FVec4_New(a[0].x, a[1].x, a[2].x, to.x);
	mv->r[1] = FVec4_New(a[0].y, a[1].y, a[2].y, to.y);
	mv->r[2] = FVec4_New(a[0].z, a[1].z, a[2].z, to.z);
	mv->r[3] = FVec4_New(0.0f, 0.0f, 0.0f, 1.0f);
}

/* how much of a weather's sky shows */
static float share_of(const char *folder)
{
	float to = memcmp(folder, g_to, 4) ? 0.0f : g_come;
	float from = memcmp(folder, g_from, 4) ? 0.0f : 1.0f - g_come;

	return to + from;
}

static void step(const struct dome_view *v)
{
	if (!g_to[0]) {
		memcpy(g_to, v->weather, 4);
		memcpy(g_from, v->weather, 4);
		g_come = 1.0f;
	} else if (memcmp(g_to, v->weather, 4)) {
		memcpy(g_from, g_to, 4);
		memcpy(g_to, v->weather, 4);
		g_come = 0.0f;
	}
	g_come = fminf(1.0f, g_come + v->dt / FADE_SECONDS);
}

u32 dome_draws(const struct dome_view *v, struct dome_draw out[DOME_DRAWS])
{
	u32 n = 0;

	step(v);
	for (u32 i = 0; i < g_ngens && n < DOME_DRAWS; ++i) {
		const struct gen *g = &g_gens[i];
		struct dome_draw *d = &out[n];
		float share = share_of(g->folder);

		if (share <= 0.0f || g->flare || (g->spare && v->one_cloud))
			continue;
		colour_of(g, v, share, d->rgba);
		if (!d->rgba[3] || (g->blend == ADDED && !d->rgba[0] &&
				    !d->rgba[1] && !d->rgba[2]))
			continue;
		place(g, v, &d->mv);
		for (int c = 0; c < 2; ++c)
			d->shift[c] = (float)fmod(g->scroll[c] * v->seconds *
							  TICKS,
						  1.0);
		if (g->phased) {
			u32 frame = (u32)((u64)v->day / PHASE_DAYS % PHASES);

			if (frame < g->frames) {
				d->shift[0] += (float)(frame % g->cols) *
					       g->cell[0];
				d->shift[1] += (float)(frame / g->cols) *
					       g->cell[1];
			}
		}
		d->piece = &g_pieces[g->piece];
		d->npieces = g->npieces;
		d->blend = g->blend;
		++n;
	}
	return n;
}
