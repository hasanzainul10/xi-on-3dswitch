/*
 * The zone's collision mesh (collide.h). The file is a head, an index
 * of where each cell's triangles are, and the cells: a height, then 20
 * bytes a triangle, nine 16-bit numbers in 1/32 units from the cell's
 * corner and height, and a flag word. CACHED cells are kept, the least
 * lately used read again over.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "collide.h"
#include "datadir.h"

#define CACHED 24
#define UNIT (1.0f / 32.0f)
#define RECORD 20
#define SEE_THROUGH 1
#define MAP_SHIFT 8 /* a triangle's map, in its flags */
#define MAP_MASK 0x1F
#define KIND_SHIFT 4 /* its surface's kind (XC3C0002) */
#define KIND_MASK 0xF
#define MAP_ABOVE 10.0f /* how far above a point the game looks down from */
/* the least a floor's normal points up: steeper is a wall, not a floor */
#define WALKABLE 0.6f

static FILE *g_file;
static float g_x0, g_z0, g_cell, g_up = 1.0f;
/* the file's version: 2 keeps the surfaces' kinds */
static int g_version;
static unsigned int g_across, g_down;
/* where each cell's triangles are, and how many */
static unsigned int *g_index;

/*
 * A cell's triangles are also listed by SUB x SUB squares of it, each in
 * every square its box reaches, so a query tests only those near it.
 */
#define SUB 8

static struct cell {
	int k; /* its number, -1 for none */
	unsigned int count, used;
	float base;
	short *tris;
	/* the squares' lists, one after another, and where each starts */
	unsigned int *order;
	unsigned int starts[SUB * SUB + 1];
} g_cache[CACHED];
static unsigned int g_tick;
static int g_reads; /* cells read since col_reads() */

static unsigned int rd32(const unsigned char *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (unsigned int)p[3] << 24;
}

static void forget(void)
{
	for (int i = 0; i < CACHED; ++i) {
		free(g_cache[i].tris);
		free(g_cache[i].order);
		g_cache[i].tris = NULL;
		g_cache[i].order = NULL;
		g_cache[i].k = -1;
	}
	free(g_index);
	g_index = NULL;
	if (g_file)
		fclose(g_file);
	g_file = NULL;
}

int col_zone(int zone, float up)
{
	char path[160];

	data_path(path, sizeof(path), "zones/%d.col", zone);
	return col_file(path, up);
}

int col_file(const char *path, float up)
{
	unsigned char head[28];
	unsigned int cells;

	forget();
	g_up = up;
	g_file = fopen(path, "rb");
	if (!g_file)
		return 0;
	if (fread(head, sizeof(head), 1, g_file) != 1 ||
	    memcmp(head, "XC3C000", 7) || head[7] < '1' || head[7] > '2') {
		forget();
		return 0;
	}
	g_version = head[7] - '0';
	memcpy(&g_x0, head + 8, 4);
	memcpy(&g_z0, head + 12, 4);
	memcpy(&g_cell, head + 16, 4);
	g_across = head[20] | head[21] << 8;
	g_down = head[22] | head[23] << 8;
	cells = g_across * g_down;
	g_index = malloc(8 * cells);
	if (!g_index || g_cell <= 0.0f ||
	    fread(g_index, 8, cells, g_file) != cells) {
		forget();
		return 0;
	}
	for (unsigned int k = 0; k < 2 * cells; ++k)
		g_index[k] = rd32((unsigned char *)&g_index[k]);
	return 1;
}

int col_ready(void)
{
	return g_index != NULL;
}

/*
 * A box in cell k's own units (1/32 from its corner and height). It lets
 * most triangles be passed over with whole numbers, before corners()
 * and its floats: the DS has no FPU.
 */
struct box {
	int lo[3], hi[3];
};

/* The squares a span of a cell's units reaches along one axis. */
static void squares(int lo, int hi, int *first, int *last)
{
	int size = (int)(g_cell / UNIT) / SUB;

	*first = size > 0 ? lo / size : 0;
	*last = size > 0 ? hi / size : SUB - 1;
	*first = *first < 0 ? 0 : *first > SUB - 1 ? SUB - 1 : *first;
	*last = *last < 0 ? 0 : *last > SUB - 1 ? SUB - 1 : *last;
}

/* A triangle's span of a cell's units along axis j: x 0 or z 2. */
static void span(const short *t, int j, int *lo, int *hi)
{
	*lo = *hi = t[j];
	for (int n = 1; n < 3; ++n) {
		if (t[3 * n + j] < *lo)
			*lo = t[3 * n + j];
		if (t[3 * n + j] > *hi)
			*hi = t[3 * n + j];
	}
}

/*
 * Lists cell c's triangles by square: counted, then placed. Without the
 * memory, order stays NULL and queries test every triangle.
 */
static void list_squares(struct cell *c)
{
	unsigned int fill[SUB * SUB], total = 0;

	memset(c->starts, 0, sizeof(c->starts));
	for (int pass = 0; pass < 2; ++pass) {
		for (unsigned int i = 0; i < c->count; ++i) {
			const short *t = c->tris + i * (RECORD / 2);
			int lo, hi, x0, x1, z0, z1;

			span(t, 0, &lo, &hi);
			squares(lo, hi, &x0, &x1);
			span(t, 2, &lo, &hi);
			squares(lo, hi, &z0, &z1);
			for (int z = z0; z <= z1; ++z)
				for (int x = x0; x <= x1; ++x) {
					int q = z * SUB + x;

					if (pass)
						c->order[fill[q]++] = i;
					else
						c->starts[q + 1]++;
				}
		}
		if (pass)
			break;
		for (int q = 0; q < SUB * SUB; ++q)
			c->starts[q + 1] += c->starts[q];
		total = c->starts[SUB * SUB];
		c->order = malloc(sizeof(*c->order) * (total ? total : 1));
		if (!c->order)
			return;
		memcpy(fill, c->starts, sizeof(fill));
	}
}

/*
 * The triangles of a cell whose square a box reaches, in turn: start
 * with near_start(), then each near_next() gives one, until it is 0.
 * A triangle in two of the squares comes twice.
 */
struct near {
	const struct cell *c;
	int x0, x1, z0, z1, x, z;
	unsigned int at, end;
};

static void near_start(struct near *it, const struct cell *c,
		       const struct box *b)
{
	memset(it, 0, sizeof(*it));
	it->c = c;
	if (!c)
		return;
	if (!c->order) {
		it->end = c->count;
		return;
	}
	squares(b->lo[0], b->hi[0], &it->x0, &it->x1);
	squares(b->lo[2], b->hi[2], &it->z0, &it->z1);
	it->z = it->z0;
	it->x = it->x0 - 1;
}

static int near_next(struct near *it, unsigned int *i)
{
	const struct cell *c = it->c;

	if (!c)
		return 0;
	if (!c->order) {
		if (it->at >= it->end)
			return 0;
		*i = it->at++;
		return 1;
	}
	while (it->x < it->x0 || it->at >= c->starts[it->z * SUB + it->x + 1]) {
		if (++it->x > it->x1) {
			it->x = it->x0;
			if (++it->z > it->z1)
				return 0;
		}
		it->at = c->starts[it->z * SUB + it->x];
	}
	*i = c->order[it->at++];
	return 1;
}

/* cell k's triangles, read when they are not kept; NULL when it has none */
static struct cell *cell(int k)
{
	struct cell *old = &g_cache[0];
	unsigned char b[4];

	for (int i = 0; i < CACHED; ++i) {
		if (g_cache[i].k == k) {
			g_cache[i].used = ++g_tick;
			return g_cache[i].count ? &g_cache[i] : NULL;
		}
		if (g_cache[i].used < old->used)
			old = &g_cache[i];
	}
	free(old->tris);
	free(old->order);
	old->tris = NULL;
	old->order = NULL;
	old->k = k;
	old->used = ++g_tick;
	old->count = g_index[2 * k + 1];
	if (!old->count)
		return NULL;
	old->tris = malloc(RECORD * old->count);
	++g_reads;
	if (!old->tris || fseek(g_file, g_index[2 * k], SEEK_SET) ||
	    fread(b, 4, 1, g_file) != 1 ||
	    fread(old->tris, RECORD, old->count, g_file) != old->count) {
		free(old->tris);
		old->tris = NULL;
		old->count = 0;
		return NULL;
	}
	memcpy(&old->base, b, 4);
	list_squares(old);
	return old;
}

/* triangle i of cell c, numbered k, in the world */
static void corners(const struct cell *c, int k, unsigned int i, float p[3][3],
		    unsigned int *flags)
{
	const short *t = c->tris + i * (RECORD / 2);
	float x = g_x0 + (k % g_across) * g_cell;
	float z = g_z0 + (k / g_across) * g_cell;

	for (int n = 0; n < 3; ++n) {
		p[n][0] = x + t[3 * n] * UNIT;
		p[n][1] = c->base + t[3 * n + 1] * UNIT;
		p[n][2] = z + t[3 * n + 2] * UNIT;
	}
	*flags = (unsigned short)t[9];
}

/* a in cell c's units, to the nearest */
static void units(const struct cell *c, int k, const float a[3], int out[3])
{
	float o[3] = { g_x0 + (k % g_across) * g_cell, c->base,
		       g_z0 + (k / g_across) * g_cell };

	for (int j = 0; j < 3; ++j)
		out[j] = (int)lrintf((a[j] - o[j]) / UNIT);
}

/* The box around a and b in cell c's units. With height 0, any height. */
static void box_of(const struct cell *c, int k, const float a[3],
		   const float b[3], int height, struct box *out)
{
	float o[3] = { g_x0 + (k % g_across) * g_cell, c->base,
		       g_z0 + (k / g_across) * g_cell };

	for (int j = 0; j < 3; ++j) {
		float u = (a[j] - o[j]) / UNIT, v = (b[j] - o[j]) / UNIT;

		out->lo[j] = (int)floorf(fminf(u, v)) - 1;
		out->hi[j] = (int)ceilf(fmaxf(u, v)) + 1;
	}
	if (!height) {
		out->lo[1] = -0x10000;
		out->hi[1] = 0x10000;
	}
}

/* Whether triangle i of cell c may meet box b. When not, it does not. */
static int may_meet(const struct cell *c, unsigned int i, const struct box *b)
{
	const short *t = c->tris + i * (RECORD / 2);

	for (int j = 0; j < 3; ++j) {
		int lo = t[j], hi = t[j];

		if (t[3 + j] < lo)
			lo = t[3 + j];
		if (t[3 + j] > hi)
			hi = t[3 + j];
		if (t[6 + j] < lo)
			lo = t[6 + j];
		if (t[6 + j] > hi)
			hi = t[6 + j];
		if (hi < b->lo[j] || lo > b->hi[j])
			return 0;
	}
	return 1;
}

static int cell_of(float x, float z)
{
	int cx = (int)floorf((x - g_x0) / g_cell);
	int cz = (int)floorf((z - g_z0) / g_cell);

	if (cx < 0 || cz < 0 || cx >= (int)g_across || cz >= (int)g_down)
		return -1;
	return cz * g_across + cx;
}

/* the height of triangle p over x, z seen from above; 0 when not over */
static int over(float p[3][3], float x, float z, float *h)
{
	float d = (p[1][2] - p[2][2]) * (p[0][0] - p[2][0]) +
		  (p[2][0] - p[1][0]) * (p[0][2] - p[2][2]);
	float a, e;

	if (fabsf(d) < 1e-9f)
		return 0;
	a = ((p[1][2] - p[2][2]) * (x - p[2][0]) +
	     (p[2][0] - p[1][0]) * (z - p[2][2])) /
	    d;
	e = ((p[2][2] - p[0][2]) * (x - p[2][0]) +
	     (p[0][0] - p[2][0]) * (z - p[2][2])) /
	    d;
	if (a < 0.0f || e < 0.0f || a + e > 1.0f)
		return 0;
	*h = a * p[0][1] + e * p[1][1] + (1.0f - a - e) * p[2][1];
	return 1;
}

/* how much of triangle p's normal points up, from 0 to 1 */
static float flatness(float p[3][3])
{
	float u[3], v[3], n[3], l;

	for (int j = 0; j < 3; ++j) {
		u[j] = p[1][j] - p[0][j];
		v[j] = p[2][j] - p[0][j];
	}
	n[0] = u[1] * v[2] - u[2] * v[1];
	n[1] = u[2] * v[0] - u[0] * v[2];
	n[2] = u[0] * v[1] - u[1] * v[0];
	l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
	return l > 0.0f ? fabsf(n[1]) / l : 0.0f;
}

int col_floor(float x, float y, float z, float step, int steep, float *h)
{
	int k = col_ready() ? cell_of(x, z) : -1;
	struct cell *c = k >= 0 ? cell(k) : NULL;
	float best = 0.0f, pt[3] = { x, 0.0f, z };
	struct box bx;
	struct near it;
	unsigned int i;
	int found = 0;

	if (c)
		box_of(c, k, pt, pt, 0, &bx);
	for (near_start(&it, c, &bx); near_next(&it, &i);) {
		float p[3][3], at, rise;
		unsigned int flags;

		if (!may_meet(c, i, &bx))
			continue;
		corners(c, k, i, p, &flags);
		if (!over(p, x, z, &at) || (!steep && flatness(p) < WALKABLE))
			continue;
		rise = (at - y) * g_up;
		if (rise <= step && (!found || rise > best)) {
			best = rise;
			*h = at;
			found = 1;
		}
	}
	return found;
}

int col_surface(float x, float y, float z)
{
	int k = col_ready() ? cell_of(x, z) : -1;
	struct cell *c = k >= 0 ? cell(k) : NULL;
	float best = 0.0f, pt[3] = { x, 0.0f, z };
	struct box bx;
	struct near it;
	unsigned int i;
	int kind = -1;

	if (g_version < 2)
		return -2;
	if (c)
		box_of(c, k, pt, pt, 0, &bx);
	for (near_start(&it, c, &bx); near_next(&it, &i);) {
		float p[3][3], at, rise;
		unsigned int flags;

		if (!may_meet(c, i, &bx))
			continue;
		corners(c, k, i, p, &flags);
		if (!over(p, x, z, &at))
			continue;
		rise = (at - y) * g_up;
		if (rise <= 0.0f && (kind < 0 || rise > best)) {
			best = rise;
			kind = (flags >> KIND_SHIFT) & KIND_MASK;
		}
	}
	return kind;
}

int col_map(float x, float y, float z)
{
	int k = col_ready() ? cell_of(x, z) : -1;
	struct cell *c = k >= 0 ? cell(k) : NULL;
	float best = 0.0f, pt[3] = { x, 0.0f, z };
	struct box bx;
	struct near it;
	unsigned int i;
	int map = -1;

	if (c)
		box_of(c, k, pt, pt, 0, &bx);
	for (near_start(&it, c, &bx); near_next(&it, &i);) {
		float p[3][3], at, rise;
		unsigned int flags;

		if (!may_meet(c, i, &bx))
			continue;
		corners(c, k, i, p, &flags);
		if (!over(p, x, z, &at))
			continue;
		rise = (at - y) * g_up;
		if (rise <= MAP_ABOVE && (map < 0 || rise > best)) {
			best = rise;
			map = (flags >> MAP_SHIFT) & MAP_MASK;
		}
	}
	return map;
}

/* the part of d along a at which it crosses triangle p (Moller-Trumbore) */
static int crosses(float p[3][3], const float a[3], const float d[3], float *k)
{
	float e1[3], e2[3], q[3], r[3], o[3], det, u, w;

	for (int j = 0; j < 3; ++j) {
		e1[j] = p[1][j] - p[0][j];
		e2[j] = p[2][j] - p[0][j];
		o[j] = a[j] - p[0][j];
	}
	q[0] = d[1] * e2[2] - d[2] * e2[1];
	q[1] = d[2] * e2[0] - d[0] * e2[2];
	q[2] = d[0] * e2[1] - d[1] * e2[0];
	det = e1[0] * q[0] + e1[1] * q[1] + e1[2] * q[2];
	if (fabsf(det) < 1e-9f)
		return 0;
	u = (o[0] * q[0] + o[1] * q[1] + o[2] * q[2]) / det;
	if (u < 0.0f || u > 1.0f)
		return 0;
	r[0] = o[1] * e1[2] - o[2] * e1[1];
	r[1] = o[2] * e1[0] - o[0] * e1[2];
	r[2] = o[0] * e1[1] - o[1] * e1[0];
	w = (d[0] * r[0] + d[1] * r[1] + d[2] * r[2]) / det;
	if (w < 0.0f || u + w > 1.0f)
		return 0;
	*k = (e2[0] * r[0] + e2[1] * r[1] + e2[2] * r[2]) / det;
	return *k >= 0.0f;
}

/*
 * Whether the line between a and b, rounded to cell units, clearly passes
 * by the box around triangle t. may_meet() has tried the box's own axes.
 */
static int passes(const short *t, const int a[3], const int b[3])
{
	int m[3], d[3], e[3];

	/* all doubled, to keep the box's middle whole */
	for (int j = 0; j < 3; ++j) {
		int lo = t[j], hi = t[j];

		if (t[3 + j] < lo)
			lo = t[3 + j];
		if (t[3 + j] > hi)
			hi = t[3 + j];
		if (t[6 + j] < lo)
			lo = t[6 + j];
		if (t[6 + j] > hi)
			hi = t[6 + j];
		/* a unit more each way, for the rounding */
		m[j] = a[j] + b[j] - lo - hi;
		d[j] = b[j] - a[j];
		e[j] = hi - lo + 2;
	}
	for (int j = 0; j < 3; ++j) {
		int u = (j + 1) % 3, v = (j + 2) % 3;
		long long off = (long long)m[u] * d[v] -
				(long long)m[v] * d[u];
		long long most = (long long)e[u] * abs(d[v]) +
				 (long long)e[v] * abs(d[u]);

		if (llabs(off) > most)
			return 1;
	}
	return 0;
}

/*
 * Whether a and b, rounded to cell units, are clearly on one side of
 * triangle t's plane, so the line between them cannot cross it. It is
 * whole numbers, as the DS has no FPU and crosses() is its slowest part.
 */
static int beside(const short *t, const int a[3], const int b[3])
{
	int u[3], v[3];
	long long n[3], from = 0, to = 0, slack = 0;

	for (int j = 0; j < 3; ++j) {
		u[j] = t[3 + j] - t[j];
		v[j] = t[6 + j] - t[j];
	}
	n[0] = (long long)u[1] * v[2] - (long long)u[2] * v[1];
	n[1] = (long long)u[2] * v[0] - (long long)u[0] * v[2];
	n[2] = (long long)u[0] * v[1] - (long long)u[1] * v[0];
	for (int j = 0; j < 3; ++j) {
		from += n[j] * (a[j] - t[j]);
		to += n[j] * (b[j] - t[j]);
		/* the most the rounding can move either sum */
		slack += n[j] < 0 ? -n[j] : n[j];
	}
	return (from > slack && to > slack) || (from < -slack && to < -slack);
}

float col_ray(const float a[3], const float b[3], int camera)
{
	float d[3], hit = 1.0f;
	int x0, x1, z0, z1;

	if (!col_ready())
		return 1.0f;
	for (int j = 0; j < 3; ++j)
		d[j] = b[j] - a[j];
	x0 = (int)floorf((fminf(a[0], b[0]) - g_x0) / g_cell);
	x1 = (int)floorf((fmaxf(a[0], b[0]) - g_x0) / g_cell);
	z0 = (int)floorf((fminf(a[2], b[2]) - g_z0) / g_cell);
	z1 = (int)floorf((fmaxf(a[2], b[2]) - g_z0) / g_cell);
	for (int cz = z0 < 0 ? 0 : z0; cz <= z1 && cz < (int)g_down; ++cz)
		for (int cx = x0 < 0 ? 0 : x0; cx <= x1 && cx < (int)g_across;
		     ++cx) {
			int k = cz * g_across + cx;
			struct cell *c = cell(k);
			struct box bx;
			struct near it;
			unsigned int i;
			int from[3], to[3];

			if (c) {
				box_of(c, k, a, b, 1, &bx);
				units(c, k, a, from);
				units(c, k, b, to);
			}
			for (near_start(&it, c, &bx); near_next(&it, &i);) {
				float p[3][3], at;
				unsigned int flags;

				const short *t = c->tris + i * (RECORD / 2);

				if (!may_meet(c, i, &bx) ||
				    (camera && t[9] & SEE_THROUGH) ||
				    passes(t, from, to) || beside(t, from, to))
					continue;
				corners(c, k, i, p, &flags);
				if (crosses(p, a, d, &at) && at < hit)
					hit = at;
			}
		}
	return hit;
}

int col_reads(void)
{
	int n = g_reads;

	g_reads = 0;
	return n;
}
