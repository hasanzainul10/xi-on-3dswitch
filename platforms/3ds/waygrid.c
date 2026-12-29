/*
 * Paths on foot over a zone's floors. The file (tools/walkgrid3ds.py)
 * lays a grid over the zone and gives each square its floors, each with
 * its height and the ways one can walk from it. A* goes along those
 * ways only, so a cliff or a wall between two squares is never crossed.
 * Going by a wall or up a steep slope costs more, so that a path keeps
 * to open ground where it can. The path is then pulled straight where
 * the straight line costs no more.
 *
 * An older file has only which squares are walkable: each is a floor at
 * height 0 that leads to every one beside it.
 */
#include "datadir.h"
#include "waygrid.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HEIGHT 0.25f /* a unit of a floor's height */
/* the most floors: the search takes 5 bytes a floor beside the grid */
#define MOST_FLOORS 300000
/* squares looked through round a place off the grid for one on it */
#define SNAP 12
/* the most floors over each other at a path's end */
#define ENDS 4
#define STRAIGHT 20
#define DIAGONAL 28
/* a slope steeper than half a unit a unit costs more, by this much */
#define STEEP 3
#define HEAP_MOST (1 << 16)
#define HEAD_BYTES 24
/* the most squares a path takes before it is pulled straight */
#define PATH_MOST 8192
/* lines that cost more in a row before no longer one is tried */
#define PULL_MISSES 4

static Thread g_thread;
static LightEvent g_event;
static LightLock g_lock;
static int g_quit; /* __atomic */

/* the question and the answer, under g_lock */
static struct {
	int asked;
	u16 zone;
	float x, y, z, to_x, to_z;
} g_ask;
static struct {
	int n;
	float xz[WAYGRID_POINTS][2];
	float to[2];
} g_found;

/*
 * the thread's own: the zone's grid. A run is floors in squares side by
 * side; a floor is known by its number, in the runs' order.
 */
static u16 g_zone = 0xFFFF;
static struct run {
	u16 x, z, n;
	int first;
} *g_runs;
static int *g_rows; /* each row's first run, and the runs' count */
static u8 *g_high; /* each floor's height in HEIGHT units, its low 8 bits */
static u8 *g_ways; /* a bit for each of WAY's directions */
static u8 *g_open; /* squares to the nearest edge, up to OPEN_MOST */
static float (*g_places)[3]; /* places with floors at several heights */
static int g_nfloors, g_nruns, g_nplaces;
static int g_w, g_h;
static float g_x0, g_z0, g_cell;

/* the directions; the one back from d is d ^ 1 */
static const int WAY[8][2] = { { 1, 0 }, { -1, 0 },  { 0, 1 },	{ 0, -1 },
			       { 1, 1 }, { -1, -1 }, { 1, -1 }, { -1, 1 } };

/* what a step by an edge costs more, in twentieths, by how near it is */
#define OPEN_MOST 3
static const u8 EDGE[OPEN_MOST + 1] = { 30, 12, 4, 0 };

static void forget(void)
{
	free(g_runs);
	free(g_rows);
	free(g_high);
	free(g_ways);
	free(g_open);
	free(g_places);
	g_runs = NULL;
	g_rows = NULL;
	g_high = NULL;
	g_ways = NULL;
	g_open = NULL;
	g_places = NULL;
	g_nfloors = 0;
	g_nruns = 0;
	g_nplaces = 0;
}

static int apart(u8 a, u8 b)
{
	return abs((s8)(u8)(a - b));
}

/* the run floor i is in */
static const struct run *run_of(int i)
{
	int lo = 0, hi = g_nruns - 1;

	while (lo < hi) {
		int mid = (lo + hi + 1) / 2;

		if (g_runs[mid].first <= i)
			lo = mid;
		else
			hi = mid - 1;
	}
	return &g_runs[lo];
}

/* the floor at square x, z nearest height y, or -1 */
static int floor_at(int x, int z, u8 y)
{
	int best = -1;

	if (z < 0 || z >= g_h)
		return -1;
	for (int r = g_rows[z]; r < g_rows[z + 1]; ++r) {
		unsigned int in = (unsigned int)(x - g_runs[r].x);
		int i = g_runs[r].first + (int)in;

		if (in < g_runs[r].n &&
		    (best < 0 || apart(g_high[i], y) < apart(g_high[best], y)))
			best = i;
	}
	return best;
}

/* the floor way d from floor i at x, z, or -1 */
static int beside(int i, int x, int z, int d)
{
	if (!(g_ways[i] >> d & 1))
		return -1;
	return floor_at(x + WAY[d][0], z + WAY[d][1], g_high[i]);
}

/* how far each floor is from an edge, from the floors with a way shut */
static int find_open(void)
{
	g_open = malloc(g_nfloors);
	if (!g_open)
		return 0;
	for (int i = 0; i < g_nfloors; ++i)
		g_open[i] = g_ways[i] == 0xFF ? OPEN_MOST : 0;
	for (int near = 0; near < OPEN_MOST - 1; ++near)
		for (int r = 0; r < g_nruns; ++r)
			for (int k = 0; k < g_runs[r].n; ++k) {
				int i = g_runs[r].first + k;

				for (int d = 0; g_open[i] == near && d < 8;
				     ++d) {
					int j = beside(i, g_runs[r].x + k,
						       g_runs[r].z, d);

					if (j >= 0 && g_open[j] > near + 1)
						g_open[j] = (u8)(near + 1);
				}
			}
	return 1;
}

/* numbers the runs' floors and gives each run its row: 1 when they fit */
static int number_runs(void)
{
	int n = 0;

	for (int z = 0; z < g_h; ++z) {
		if (g_rows[z] < 0 || g_rows[z] > g_rows[z + 1] ||
		    g_rows[z + 1] > g_nruns)
			return 0;
		for (int r = g_rows[z]; r < g_rows[z + 1]; ++r) {
			g_runs[r].z = (u16)z;
			g_runs[r].first = n;
			n += g_runs[r].n;
		}
	}
	return n == g_nfloors;
}

static int load_floors(FILE *f)
{
	u32 count[2], places;

	if (fread(count, 4, 2, f) != 2 || !count[0] ||
	    count[0] > MOST_FLOORS || count[1] > count[0])
		return 0;
	g_nfloors = (int)count[0];
	g_nruns = (int)count[1];
	g_rows = malloc((g_h + 1) * sizeof(*g_rows));
	g_runs = malloc(g_nruns * sizeof(*g_runs));
	g_high = malloc(g_nfloors);
	g_ways = malloc(g_nfloors);
	if (!g_rows || !g_runs || !g_high || !g_ways ||
	    fread(g_rows, 4, g_h + 1, f) != (size_t)g_h + 1)
		return 0;
	for (int r = 0; r < g_nruns; ++r) {
		u16 run[2];

		if (fread(run, 2, 2, f) != 2)
			return 0;
		g_runs[r].x = run[0];
		g_runs[r].n = run[1];
	}
	if (!number_runs() ||
	    fread(g_high, 1, g_nfloors, f) != (size_t)g_nfloors ||
	    fread(g_ways, 1, g_nfloors, f) != (size_t)g_nfloors)
		return 0;
	if (fread(&places, 4, 1, f) == 1 && places && places < 65536) {
		g_places = malloc(places * sizeof(*g_places));
		if (g_places &&
		    fread(g_places, sizeof(*g_places), places, f) == places)
			g_nplaces = (int)places;
	}
	return 1;
}

/* an older file's bits: 1 when square x, z is walkable */
static int bit_at(const u8 *bits, int x, int z)
{
	return x >= 0 && z >= 0 && x < g_w && z < g_h &&
	       bits[z * ((g_w + 7) / 8) + x / 8] >> (x % 8) & 1;
}

static int load_bits(FILE *f)
{
	size_t size = (size_t)(g_w + 7) / 8 * g_h;
	u8 *bits = malloc(size);
	int n = 0, r = 0, ok = 0;

	if (!bits || fread(bits, 1, size, f) != size)
		goto done;
	for (int z = 0; z < g_h; ++z)
		for (int x = 0; x < g_w; ++x)
			if (bit_at(bits, x, z)) {
				++n;
				r += !bit_at(bits, x - 1, z);
			}
	if (!n || n > MOST_FLOORS)
		goto done;
	g_nfloors = n;
	g_nruns = r;
	g_rows = malloc((g_h + 1) * sizeof(*g_rows));
	g_runs = calloc(r, sizeof(*g_runs));
	g_high = calloc(n, 1);
	g_ways = calloc(n, 1);
	if (!g_rows || !g_runs || !g_high || !g_ways)
		goto done;
	n = 0;
	r = 0;
	for (int z = 0; z < g_h; ++z) {
		g_rows[z] = r;
		for (int x = 0; x < g_w; ++x) {
			if (!bit_at(bits, x, z))
				continue;
			if (!bit_at(bits, x - 1, z))
				g_runs[r++].x = (u16)x;
			++g_runs[r - 1].n;
			for (int d = 0; d < 8; ++d)
				if (bit_at(bits, x + WAY[d][0], z) &&
				    bit_at(bits, x, z + WAY[d][1]) &&
				    bit_at(bits, x + WAY[d][0], z + WAY[d][1]))
					g_ways[n] |= (u8)(1 << d);
			++n;
		}
	}
	g_rows[g_h] = r;
	ok = number_runs();
done:
	free(bits);
	return ok;
}

static void load(u16 zone)
{
	char path[48];
	FILE *f;
	u8 head[HEAD_BYTES];
	u16 across, down;
	int ok = 0;

	forget();
	g_zone = zone;
	data_path(path, sizeof(path), "walk/%u.wg", zone);
	f = fopen(path, "rb");
	if (!f)
		return;
	if (fread(head, 1, sizeof(head), f) == sizeof(head)) {
		memcpy(&g_x0, head + 8, 4);
		memcpy(&g_z0, head + 12, 4);
		memcpy(&g_cell, head + 16, 4);
		memcpy(&across, head + 20, 2);
		memcpy(&down, head + 22, 2);
		g_w = across;
		g_h = down;
		if (!memcmp(head, "XW3G0002", 8))
			ok = load_floors(f);
		else if (!memcmp(head, "XW3G0001", 8))
			ok = load_bits(f);
	}
	fclose(f);
	if (!ok || !find_open())
		forget();
}

static void middle(int i, float xz[2])
{
	const struct run *r = run_of(i);

	xz[0] = g_x0 + (r->x + i - r->first + 0.5f) * g_cell;
	xz[1] = g_z0 + (r->z + 0.5f) * g_cell;
}

/*
 * The floors nearest x, z within SNAP into out: one with its height y
 * known, else all those over each other there. How many.
 */
static int snap(float x, const float *y, float z, int *out)
{
	int cx = (int)floorf((x - g_x0) / g_cell);
	int cz = (int)floorf((z - g_z0) / g_cell), n = 0;
	u8 high = y ? (u8)(int)lrintf(*y / HEIGHT) : 0;
	float best = 1e9f;

	for (int v = cz - SNAP; v <= cz + SNAP; ++v) {
		if (v < 0 || v >= g_h)
			continue;
		for (int r = g_rows[v]; r < g_rows[v + 1]; ++r)
			for (int u = cx - SNAP; u <= cx + SNAP; ++u) {
				int in = u - g_runs[r].x;
				int i = g_runs[r].first + in;
				float dx, dz, off;

				if (in < 0 || in >= g_runs[r].n)
					continue;
				dx = g_x0 + (u + 0.5f) * g_cell - x;
				dz = g_z0 + (v + 0.5f) * g_cell - z;
				off = sqrtf(dx * dx + dz * dz);
				if (y)
					off += 2.0f * HEIGHT *
					       apart(g_high[i], high);
				if (off < best)
					n = 0;
				if (off < best || (off == best && n < ENDS)) {
					best = off;
					out[n++] = i;
				}
			}
	}
	return n;
}

/* the height of the place at x, z when the file has it, else NULL */
static const float *place_height(float x, float z)
{
	for (int i = 0; i < g_nplaces; ++i)
		if (fabsf(g_places[i][0] - x) < 0.1f &&
		    fabsf(g_places[i][2] - z) < 0.1f)
			return &g_places[i][1];
	return NULL;
}

static u32 guess(int x, int z, int to_x, int to_z)
{
	int dx = abs(x - to_x), dz = abs(z - to_z);
	int lo = dx < dz ? dx : dz, hi = dx < dz ? dz : dx;

	return (u32)(DIAGONAL * lo + STRAIGHT * (hi - lo));
}

/* what the step from floor i to j, way d, costs */
static u32 step_cost(int i, int j, int d)
{
	int c = d < 4 ? STRAIGHT : DIAGONAL;
	/* the rise, and half the step's length, in HEIGHT units */
	float half = (d < 4 ? 0.5f : 0.707f) * g_cell / HEIGHT;
	float over = apart(g_high[i], g_high[j]) - half;
	int cost = c + EDGE[g_open[j]] * c / STRAIGHT;

	if (over > 0.0f)
		cost += (int)(over / half * 0.5f * STEEP * c);
	return (u32)cost;
}

/* what the straight line from floor a to b costs, ~0 when shut */
static u32 line_cost(int a, int b)
{
	const struct run *ra = run_of(a), *rb = run_of(b);
	int x = ra->x + a - ra->first, z = ra->z;
	int tx = rb->x + b - rb->first, tz = rb->z;
	int dx = abs(tx - x), dz = -abs(tz - z);
	int sx = x < tx ? 1 : -1, sz = z < tz ? 1 : -1, e = dx + dz;
	u32 cost = 0;

	while (x != tx || z != tz) {
		int mx = 2 * e >= dz ? sx : 0, mz = 2 * e <= dx ? sz : 0;
		int d = 0, to;

		while (WAY[d][0] != mx || WAY[d][1] != mz)
			++d;
		to = beside(a, x, z, d);
		if (to < 0)
			return ~0u;
		cost += step_cost(a, to, d);
		if (mx)
			e += dz;
		if (mz)
			e += dx;
		x += mx;
		z += mz;
		a = to;
	}
	return a == b ? cost : ~0u;
}

struct entry {
	u32 f;
	int i;
};

static void push(struct entry *h, int *n, u32 f, int i)
{
	int k = (*n)++;

	while (k > 0 && h[(k - 1) / 2].f > f) {
		h[k] = h[(k - 1) / 2];
		k = (k - 1) / 2;
	}
	h[k] = (struct entry){ f, i };
}

static struct entry pop(struct entry *h, int *n)
{
	struct entry top = h[0], last = h[--*n];
	int k = 0;

	for (;;) {
		int c = 2 * k + 1;

		if (c >= *n)
			break;
		if (c + 1 < *n && h[c + 1].f < h[c].f)
			++c;
		if (h[c].f >= last.f)
			break;
		h[k] = h[c];
		k = c;
	}
	h[k] = last;
	return top;
}

/*
 * path (squares, from its start) pulled straight: a point is left out
 * when the straight line past it costs no more. How many are left.
 */
static int pull(int *path, int n, const u32 *cost)
{
	int kept = 1;

	for (int i = 0; i < n - 1;) {
		int next = i + 1, misses = 0;

		for (int k = i + 2; k < n && misses < PULL_MISSES; ++k) {
			u32 most = cost[path[k]] - cost[path[i]] +
				   STRAIGHT / 10;

			if (line_cost(path[i], path[k]) <= most) {
				next = k;
				misses = 0;
			} else {
				++misses;
			}
		}
		i = next;
		/* kept is never past i, so nothing still read is lost */
		path[kept++] = path[i];
	}
	return kept;
}

/*
 * The path from a to one of the ends (floors over each other) into out
 * (floors, a first): how many, 0 none
 */
static int search(int a, const int *ends, int nends, int *out, int most)
{
	const struct run *r = run_of(ends[0]);
	int to_x = r->x + ends[0] - r->first, to_z = r->z;
	int nheap = 0, n = 0, found = -1;
	u32 *cost = malloc(g_nfloors * sizeof(*cost));
	/* the way each floor was come to by */
	u8 *came = malloc(g_nfloors);
	struct entry *heap = malloc(HEAP_MOST * sizeof(*heap));

	if (!cost || !came || !heap)
		goto done;
	memset(cost, 0xFF, g_nfloors * sizeof(*cost));
	cost[a] = 0;
	push(heap, &nheap, 0, a);
	while (nheap && found < 0) {
		struct entry e = pop(heap, &nheap);
		int x, z;

		r = run_of(e.i);
		x = r->x + e.i - r->first;
		z = r->z;
		for (int k = 0; k < nends; ++k)
			if (e.i == ends[k])
				found = e.i;
		if (e.i != a && e.f != cost[e.i] + guess(x, z, to_x, to_z))
			continue;
		for (int d = 0; d < 8 && found < 0; ++d) {
			int v = beside(e.i, x, z, d);
			u32 c;

			if (v < 0 || nheap == HEAP_MOST)
				continue;
			c = cost[e.i] + step_cost(e.i, v, d);
			if (c >= cost[v])
				continue;
			cost[v] = c;
			came[v] = (u8)d;
			push(heap, &nheap,
			     c + guess(x + WAY[d][0], z + WAY[d][1], to_x,
				       to_z),
			     v);
		}
	}
	if (found < 0)
		goto done;
	/* back from the end; a path too long for out is none */
	for (int i = found;;) {
		if (n == most || i < 0) {
			n = 0;
			goto done;
		}
		out[n++] = i;
		if (i == a)
			break;
		r = run_of(i);
		i = beside(i, r->x + i - r->first, r->z, came[i] ^ 1);
	}
	for (int i = 0; i < n / 2; ++i) {
		int t = out[i];

		out[i] = out[n - 1 - i];
		out[n - 1 - i] = t;
	}
	n = pull(out, n, cost);
done:
	free(cost);
	free(came);
	free(heap);
	return n;
}

static void answer(u16 zone, const float from[3], float tx, float tz)
{
	static int path[PATH_MOST];
	int a[ENDS], b[ENDS], n = 0;

	if (zone != g_zone)
		load(zone);
	if (g_nfloors && snap(from[0], &from[1], from[2], a)) {
		int ends = snap(tx, place_height(tx, tz), tz, b);

		if (ends)
			n = search(a[0], b, ends, path, PATH_MOST);
	}
	LightLock_Lock(&g_lock);
	g_found.n = n < WAYGRID_POINTS ? n : WAYGRID_POINTS;
	for (int i = 0; i < g_found.n; ++i)
		middle(path[i], g_found.xz[i]);
	g_found.to[0] = tx;
	g_found.to[1] = tz;
	LightLock_Unlock(&g_lock);
}

static void finder(void *arg)
{
	(void)arg;
	while (!__atomic_load_n(&g_quit, __ATOMIC_ACQUIRE)) {
		u16 zone;
		float from[3], tx, tz;
		int asked;

		LightEvent_Wait(&g_event);
		LightLock_Lock(&g_lock);
		asked = g_ask.asked;
		g_ask.asked = 0;
		zone = g_ask.zone;
		from[0] = g_ask.x;
		from[1] = g_ask.y;
		from[2] = g_ask.z;
		tx = g_ask.to_x;
		tz = g_ask.to_z;
		LightLock_Unlock(&g_lock);
		if (asked)
			answer(zone, from, tx, tz);
	}
}

int waygrid_start(void)
{
	s32 prio = 0x30;

	if (g_thread)
		return 1;
	LightLock_Init(&g_lock);
	LightEvent_Init(&g_event, RESET_ONESHOT);
	svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
	/* the New 3DS's third core when it can, else after the main thread */
	g_thread = threadCreate(finder, NULL, 16 * 1024, prio + 1, 2, false);
	if (!g_thread)
		g_thread = threadCreate(finder, NULL, 16 * 1024, prio + 1, -2,
					false);
	return g_thread != NULL;
}

void waygrid_stop(void)
{
	if (!g_thread)
		return;
	__atomic_store_n(&g_quit, 1, __ATOMIC_RELEASE);
	LightEvent_Signal(&g_event);
	threadJoin(g_thread, U64_MAX);
	threadFree(g_thread);
	g_thread = NULL;
	forget();
	g_zone = 0xFFFF;
}

void waygrid_ask(u16 zone, const float from[3], float to_x, float to_z)
{
	if (!g_thread)
		return;
	LightLock_Lock(&g_lock);
	g_ask.asked = 1;
	g_ask.zone = zone;
	g_ask.x = from[0];
	g_ask.y = from[1];
	g_ask.z = from[2];
	g_ask.to_x = to_x;
	g_ask.to_z = to_z;
	LightLock_Unlock(&g_lock);
	LightEvent_Signal(&g_event);
}

int waygrid_path(float xz[][2], float to[2])
{
	int n;

	LightLock_Lock(&g_lock);
	n = g_found.n;
	memcpy(xz, g_found.xz, (size_t)n * sizeof(g_found.xz[0]));
	to[0] = g_found.to[0];
	to[1] = g_found.to[1];
	LightLock_Unlock(&g_lock);
	return n;
}
