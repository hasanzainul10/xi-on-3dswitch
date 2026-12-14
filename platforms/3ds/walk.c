/*
 * The server says where a character is a few times a second at most,
 * and less often for NPCs and trusts. Moving at its speed to each new
 * place and stopping there looked choppy, so each character is drawn
 * a little in the past, between the last places it was given. How far
 * in the past follows how often its updates come, so the next place is
 * nearly always known before the last is reached.
 *
 * Only characters seen lately have a walker; the one not seen longest
 * gives its walker up to a new one.
 */
#include "walk.h"

#include <math.h>
#include <string.h>

#ifndef WALKERS
#define WALKERS 256
#endif
#define ENTITIES 4096
/* enough for MOST_DELAY at the closest updates */
#define SAMPLES 10
/* farther than this and the place is taken at once (a warp, a zone) */
#define JUMP 15.0f
/* the gap between updates assumed at first, and the most counted */
#define FIRST_GAP 0.4f
#define LONGEST_GAP 2.0f
/*
 * How far in the past a character is drawn: its gap times this. The gap
 * takes a longer one at once and comes down slowly, so an update a
 * little late does not stop it.
 */
#define BEHIND 1.15f
#define GAP_EASE 0.05f
#define LEAST_DELAY 0.1f
#define MOST_DELAY 1.0f
/*
 * the delay moves toward its mark at most this many seconds a second, so
 * the character slows or hurries a little and never steps back
 */
#define DELAY_DRIFT 0.3f
/*
 * A run plays at its own speed when the character goes its motion speed
 * base a second; a walk covers WALK_SHARE as much ground (measured from
 * the feet of the races' wlk and run). Below WALK_BELOW of that it
 * walks.
 */
#define WALK_SHARE 0.375f
#define WALK_BELOW 0.6f
#define LEAST_RATE 0.5f
#define MOST_RATE 1.6f

struct walker {
	int entity; /* -1 for a free one */
	int n; /* samples, oldest first */
	float x[SAMPLES], z[SAMPLES], when[SAMPLES];
	float gap; /* the time between updates, smoothed */
	float delay; /* how far in the past it is drawn */
	float last_used;
};

static struct walker g_walker[WALKERS];
static s16 g_of[ENTITIES]; /* each entity's walker, plus 1 */
static u64 g_start;
static int g_ready;

static float seconds(u64 now_ms)
{
	if (!g_ready) {
		for (int i = 0; i < WALKERS; ++i)
			g_walker[i].entity = -1;
		g_start = now_ms;
		g_ready = 1;
	}
	return (float)(now_ms - g_start) * 0.001f;
}

static struct walker *walker_of(int i, float now)
{
	struct walker *w, *oldest = &g_walker[0];

	if (i < 0 || i >= ENTITIES)
		return NULL;
	if (g_of[i])
		return &g_walker[g_of[i] - 1];
	for (int k = 0; k < WALKERS; ++k) {
		w = &g_walker[k];
		if (w->entity < 0) {
			oldest = w;
			break;
		}
		if (w->last_used < oldest->last_used)
			oldest = w;
	}
	if (oldest->entity >= 0)
		g_of[oldest->entity] = 0;
	memset(oldest, 0, sizeof(*oldest));
	oldest->entity = i;
	oldest->gap = FIRST_GAP;
	oldest->delay = FIRST_GAP * BEHIND;
	oldest->last_used = now;
	g_of[i] = (s16)(oldest - g_walker + 1);
	return oldest;
}

static void only(struct walker *w, float x, float z, float now)
{
	w->n = 1;
	w->x[0] = x;
	w->z[0] = z;
	w->when[0] = now;
}

void walk_reset(int i, float x, float z)
{
	float now = seconds(osGetTime());
	struct walker *w = walker_of(i, now);

	if (w)
		only(w, x, z, now);
}

/* a new place from the server, at now; the drawing is delay behind */
static void add(struct walker *w, float x, float z, float now, float delay)
{
	float last = w->when[w->n - 1], dx = x - w->x[w->n - 1],
	      dz = z - w->z[w->n - 1];

	if (dx * dx + dz * dz > JUMP * JUMP) {
		only(w, x, z, now);
		return;
	}
	if (now - last < LONGEST_GAP)
		w->gap = fmaxf(now - last,
			       w->gap + GAP_EASE * (now - last - w->gap));
	/*
	 * Standing at its last place, it sets off from there now, not from
	 * when it got there: else it would cover the whole way at once.
	 */
	if (now - delay > last)
		w->when[w->n - 1] = now - delay;
	if (w->n == SAMPLES) {
		memmove(w->x, w->x + 1, sizeof(w->x[0]) * (SAMPLES - 1));
		memmove(w->z, w->z + 1, sizeof(w->z[0]) * (SAMPLES - 1));
		memmove(w->when, w->when + 1,
			sizeof(w->when[0]) * (SAMPLES - 1));
		--w->n;
	}
	w->x[w->n] = x;
	w->z[w->n] = z;
	w->when[w->n] = now;
	++w->n;
}

int walk_step(int i, float x, float z, u64 now_ms, float at[2], float *pace)
{
	float now = seconds(now_ms), mark, drift, delay, t;
	struct walker *w = walker_of(i, now);

	*pace = 0.0f;
	at[0] = x;
	at[1] = z;
	if (!w)
		return 0;
	mark = fminf(MOST_DELAY, fmaxf(LEAST_DELAY, w->gap * BEHIND));
	drift = DELAY_DRIFT * fminf(0.1f, now - w->last_used);
	w->delay += fminf(drift, fmaxf(-drift, mark - w->delay));
	delay = w->delay;
	w->last_used = now;
	if (!w->n)
		only(w, x, z, now);
	else if (fabsf(x - w->x[w->n - 1]) > 1e-3f ||
		 fabsf(z - w->z[w->n - 1]) > 1e-3f)
		add(w, x, z, now, delay);
	t = now - delay;
	if (t >= w->when[w->n - 1] || w->n == 1) {
		at[0] = w->x[w->n - 1];
		at[1] = w->z[w->n - 1];
		return 0;
	}
	for (int k = w->n - 1; k > 0; --k) {
		float t0 = w->when[k - 1], t1 = w->when[k], a, dx, dz;

		if (t < t0 && k > 1)
			continue;
		a = t1 > t0 ? fmaxf(0.0f, (t - t0) / (t1 - t0)) : 1.0f;
		dx = w->x[k] - w->x[k - 1];
		dz = w->z[k] - w->z[k - 1];
		at[0] = w->x[k - 1] + a * dx;
		at[1] = w->z[k - 1] + a * dz;
		if (t1 > t0)
			*pace = sqrtf(dx * dx + dz * dz) / (t1 - t0);
		return *pace > 0.05f;
	}
	return 0;
}

int walk_walks(float pace, u8 base, float *rate)
{
	float full = (base ? base : 40) * 0.1f;
	int walk = pace < full * WALK_BELOW;
	float r = pace / (walk ? full * WALK_SHARE : full);

	*rate = fminf(MOST_RATE, fmaxf(LEAST_RATE, r));
	return walk;
}
