/*
 * The normals of a character's piece, worked out from its triangles.
 *
 * The packs (tools/gear3ds.py) hold no normals, but each vertex ends in
 * two bytes that are always 0. The normal goes there, in the space of the
 * vertex's first bone, so that chars.v.pica turns it with the bone.
 *
 * Many meshes are one half of a body, drawn again mirrored. The game
 * winds plain triangles one way, and mirroring turns them the other way.
 * The packs don't say which are mirrored, but a mirrored triangle has a
 * twin before it: the same corners in the same order, but for the sign
 * of one axis or the bones. A sword's two sides are twins too, but wound
 * alike, so their corners come in the other order.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "normals.h"

#define VERTEX 44
#define SLOTS_AT 40
#define NORMAL_AT 42
#define NONE 0xFFFFFFFFu

/* a place on the body, shared by every vertex there */
struct node {
	const float *v;
	uint32_t bones; /* its first bone, and its second times 256 */
	uint32_t next, twin_next;
	uint32_t twin; /* the first node with its numbers but for signs */
	float at[3], n[3];
};

struct triangle {
	uint32_t node[3], next;
};

struct table {
	struct node *node;
	uint32_t nnodes, mask;
	uint32_t *head, *twin_head;
	struct triangle *tri;
	uint32_t ntris, tri_mask;
	uint32_t *tri_head;
};

/* the bits of x, with -0 as 0 and no sign when plain is 0 */
static uint32_t bits_of(float x, int plain)
{
	uint32_t u;

	x = plain ? x + 0.0f : fabsf(x);
	memcpy(&u, &x, 4);
	return u;
}

static uint32_t hash_of(const float *v, int n, int plain, uint32_t h)
{
	for (int i = 0; i < n; ++i) {
		h = (h ^ bits_of(v[i], plain)) * 0x9E3779B1u;
		h ^= h >> 15;
	}
	return h;
}

static int same(const float *a, const float *b, int n, int plain)
{
	for (int i = 0; i < n; ++i)
		if (plain ? a[i] != b[i] : fabsf(a[i]) != fabsf(b[i]))
			return 0;
	return 1;
}

/* the bones of a vertex: its slots are there times 3 */
static uint32_t bones_of(const struct normal_group *g, const uint8_t *v,
			 uint32_t nbones)
{
	uint32_t a = g->slots[v[SLOTS_AT] / 3];
	uint32_t b = g->slots[v[SLOTS_AT + 1] / 3];

	return (a < nbones ? a : 0) | (b < nbones ? b : 0) << 8;
}

static uint32_t find_node(const struct table *t, const float *v, uint32_t bones)
{
	uint32_t i = t->head[hash_of(v, 8, 1, bones) & t->mask];

	while (i != NONE && (t->node[i].bones != bones ||
			     !same(t->node[i].v, v, 8, 1)))
		i = t->node[i].next;
	return i;
}

static void add_node(struct table *t, const float *v, uint32_t bones,
		     const float *rest)
{
	const float *a = rest + 12 * (bones & 255);
	const float *b = rest + 12 * (bones >> 8);
	uint32_t h = hash_of(v, 8, 1, bones) & t->mask;
	uint32_t w = hash_of(v, 8, 0, 0) & t->mask;
	struct node *n = &t->node[t->nnodes];
	uint32_t i = t->twin_head[w];

	n->v = v;
	n->bones = bones;
	for (int r = 0; r < 3; ++r, a += 4, b += 4) {
		n->n[r] = 0.0f;
		n->at[r] = a[0] * v[0] + a[1] * v[1] + a[2] * v[2] +
			   a[3] * v[3] + b[0] * v[4] + b[1] * v[5] +
			   b[2] * v[6] + b[3] * v[7];
	}
	while (i != NONE && !same(t->node[i].v, v, 8, 0))
		i = t->node[i].twin_next;
	n->twin = i != NONE ? t->node[i].twin : t->nnodes;
	n->next = t->head[h];
	t->head[h] = t->nnodes;
	n->twin_next = t->twin_head[w];
	t->twin_head[w] = t->nnodes++;
}

/*
 * 1 when b is a mirrored: other bones, or the sign of one axis. Two axes
 * are half a turn, which a pole's sides are to each other.
 */
static int mirror_of(const struct table *t, const struct triangle *a,
		     const struct triangle *b)
{
	int most = 0;

	for (int c = 0; c < 3; ++c) {
		const struct node *m = &t->node[a->node[c]];
		const struct node *n = &t->node[b->node[c]];
		int flips[2] = { 0, 0 };

		if (m->twin != n->twin)
			return 0;
		if (m->bones != n->bones)
			return 1;
		for (int i = 0; i < 8; ++i)
			flips[i / 4] += m->v[i] != n->v[i];
		for (int i = 0; i < 2; ++i)
			if (flips[i] > most)
				most = flips[i];
	}
	return most == 1;
}

/* adds a triangle's normal, as long as twice its area, to its corners */
static void add_triangle(struct table *t, const uint32_t node[3])
{
	struct triangle *q = &t->tri[t->ntris];
	struct node *p[3];
	float u[3], v[3], n[3], side = -1.0f;
	uint32_t h = 0;

	for (int c = 0; c < 3; ++c) {
		q->node[c] = node[c];
		p[c] = &t->node[node[c]];
		h = (h ^ p[c]->twin) * 0x9E3779B1u;
		h ^= h >> 15;
	}
	h &= t->tri_mask;
	for (uint32_t i = t->tri_head[h]; i != NONE; i = t->tri[i].next)
		if (mirror_of(t, &t->tri[i], q)) {
			side = 1.0f;
			break;
		}
	q->next = t->tri_head[h];
	t->tri_head[h] = t->ntris++;
	for (int i = 0; i < 3; ++i) {
		u[i] = (p[1]->at[i] - p[0]->at[i]) * side;
		v[i] = p[2]->at[i] - p[0]->at[i];
	}
	n[0] = u[1] * v[2] - u[2] * v[1];
	n[1] = u[2] * v[0] - u[0] * v[2];
	n[2] = u[0] * v[1] - u[1] * v[0];
	for (int c = 0; c < 3; ++c)
		for (int i = 0; i < 3; ++i)
			p[c]->n[i] += n[i];
}

static uint8_t byte_of(float x)
{
	return (uint8_t)(x * 127.0f + 128.5f);
}

/*
 * A normal, turned into its first bone's space, as two bytes: the point
 * where it meets an octahedron, unfolded into a square
 */
static void write_normal(uint8_t *out, const struct node *node,
			 const float *rest)
{
	const float *m = rest + 12 * (node->bones & 255), *n = node->n;
	float p[3], sum = 0.0f;

	for (int i = 0; i < 3; ++i) {
		p[i] = m[i] * n[0] + m[4 + i] * n[1] + m[8 + i] * n[2];
		sum += fabsf(p[i]);
	}
	if (!(sum > 0.0f)) {
		out[0] = out[1] = 128;
		return;
	}
	for (int i = 0; i < 3; ++i)
		p[i] /= sum;
	if (p[2] < 0.0f) {
		float x = p[0], y = p[1];

		p[0] = copysignf(1.0f - fabsf(y), x);
		p[1] = copysignf(1.0f - fabsf(x), y);
	}
	out[0] = byte_of(p[0]);
	out[1] = byte_of(p[1]);
}

static void free_table(struct table *t)
{
	free(t->node);
	free(t->head);
	free(t->tri);
	free(t->tri_head);
}

/* the power of two at or over n */
static uint32_t round_up(uint32_t n)
{
	uint32_t size = 16;

	while (size < n)
		size *= 2;
	return size;
}

static int make_table(struct table *t, uint32_t room, uint32_t tris)
{
	uint32_t size = round_up(room), tri_size = round_up(tris);

	memset(t, 0, sizeof(*t));
	t->mask = size - 1;
	t->tri_mask = tri_size - 1;
	t->node = malloc(room * sizeof(*t->node));
	t->head = malloc(2 * size * sizeof(*t->head));
	t->tri = malloc(tris * sizeof(*t->tri));
	t->tri_head = malloc(tri_size * sizeof(*t->tri_head));
	if (!t->node || !t->head || !t->tri || !t->tri_head) {
		free_table(t);
		return 0;
	}
	t->twin_head = t->head + size;
	memset(t->head, 0xFF, 2 * size * sizeof(*t->head));
	memset(t->tri_head, 0xFF, tri_size * sizeof(*t->tri_head));
	return 1;
}

int piece_normals(const struct normal_group *group, uint32_t ngroups,
		  uint32_t nwhole, const struct normal_run *run, uint32_t nruns,
		  const float *rest, uint32_t nbones)
{
	struct table t;
	uint32_t total = 0, tris = 0;

	for (uint32_t g = 0; g < nwhole; ++g)
		total += group[g].nverts;
	for (uint32_t r = 0; r < nruns; ++r)
		tris += run[r].count / 3;
	if (!make_table(&t, total + 1, tris + 1))
		return 0;
	for (uint32_t g = 0; g < nwhole; ++g)
		for (uint32_t i = 0; i < group[g].nverts; ++i) {
			const uint8_t *v = group[g].verts + i * VERTEX;
			uint32_t bones = bones_of(&group[g], v, nbones);

			if (find_node(&t, (const float *)v, bones) == NONE)
				add_node(&t, (const float *)v, bones, rest);
		}
	for (uint32_t r = 0; r < nruns; ++r) {
		const struct normal_group *g = &group[run[r].group];

		for (uint32_t i = 0; i + 2 < run[r].count; i += 3) {
			uint32_t n[3];

			for (int c = 0; c < 3; ++c) {
				const uint8_t *v = g->verts +
						   run[r].index[i + c] * VERTEX;

				n[c] = find_node(&t, (const float *)v,
						 bones_of(g, v, nbones));
			}
			add_triangle(&t, n);
		}
	}
	for (uint32_t g = 0; g < ngroups; ++g)
		for (uint32_t i = 0; i < group[g].nverts; ++i) {
			uint8_t *v = group[g].verts + i * VERTEX;
			uint32_t n = find_node(&t, (const float *)v,
					       bones_of(&group[g], v, nbones));

			if (n != NONE)
				write_normal(v + NORMAL_AT, &t.node[n], rest);
		}
	free_table(&t);
	return 1;
}
