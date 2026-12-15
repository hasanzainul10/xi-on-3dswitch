/*
 * A ship's place on its route, as FFXiMain (30251227_0) works it out.
 * A move runs the ship along a path, its time eased (0x100558e0), from
 * the path's last point to its first, or the other way with flag 8. The
 * path is a Catmull-Rom spline spaced by the length of each step
 * (0x100633c0, 0x100636a0). The ship faces where it goes when flag 2 or
 * 4 is set, turned by the move's angle, and with flag 2 alone it tips
 * as it climbs (0x1005e7d0).
 */
#include "ship.h"

#include <math.h>
#include <string.h>

#define FLAG_TURN 6
#define FLAG_FLAT 4
#define FLAG_FORWARD 8
/* the client's shortest step */
#define MIN_STEP 0.01f
/* how far either side of a point the path's direction is taken */
#define LOOK 1e-3f

u32 ship_read(struct ship_route *r, const u8 *b, u32 size)
{
	u32 at = 4 + 8 * SHIP_SCHEDULES;

	memset(r, 0, sizeof(*r));
	if (size < at)
		return 0;
	memcpy(&r->npaths, b, 4);
	if (r->npaths > SHIP_PATHS)
		return 0;
	for (int s = 0; s < SHIP_SCHEDULES; ++s) {
		memcpy(&r->seq[s].nmoves, b + 4 + 8 * s, 4);
		memcpy(&r->seq[s].ticks, b + 8 + 8 * s, 4);
	}
	for (u32 k = 0; k < r->npaths; ++k) {
		u32 n;

		if (at + 4 > size)
			return 0;
		memcpy(&n, b + at, 4);
		at += 4;
		if (n < 2 || n > (size - at) / 12)
			return 0;
		r->path[k].n = n;
		r->path[k].p = (const float *)(b + at);
		at += 12 * n;
	}
	for (int s = 0; s < SHIP_SCHEDULES; ++s) {
		u32 n = r->seq[s].nmoves;

		if (n > (size - at) / sizeof(struct ship_move))
			return 0;
		r->seq[s].move = (const struct ship_move *)(b + at);
		for (u32 k = 0; k < n; ++k)
			if (r->seq[s].move[k].path >= r->npaths)
				return 0;
		at += n * sizeof(struct ship_move);
	}
	return at;
}

static float ease(float t, int easing)
{
	const float pi = (float)M_PI;

	switch (easing) {
	case 1:
		return sinf(t * pi * 0.5f);
	case 2:
		return 1.0f - cosf(t * pi * 0.5f);
	case 3:
		/* the client compares t * 2 pi, not t, with a half */
		if (t * 2.0f * pi > 0.5f)
			return 1.0f - 0.5f * sinf(t * pi);
		return 0.5f * sinf(t * pi);
	case 4:
		return 0.5f - 0.5f * cosf(t * pi);
	default:
		return t;
	}
}

/* point k of a path, the ends carried on one step past each end */
static void point(const float *p, u32 n, int k, float out[3])
{
	for (int i = 0; i < 3; ++i) {
		if (k < 0)
			out[i] = 2.0f * p[i] - p[3 + i];
		else if (k >= (int)n)
			out[i] = 2.0f * p[3 * (n - 1) + i] - p[3 * (n - 2) + i];
		else
			out[i] = p[3 * k + i];
	}
}

/* step k's length, from point k to k + 1, the ends' as their neighbour's */
static float step(const float *p, u32 n, int k)
{
	float a[3], b[3], d;

	if (k < 0)
		k = 0;
	if (k > (int)n - 2)
		k = (int)n - 2;
	point(p, n, k, a);
	point(p, n, k + 1, b);
	d = sqrtf((b[0] - a[0]) * (b[0] - a[0]) +
		  (b[1] - a[1]) * (b[1] - a[1]) +
		  (b[2] - a[2]) * (b[2] - a[2]));
	return d < MIN_STEP ? MIN_STEP : d;
}

/*
 * The spline at u, 0 the first point and 1 the last: the step u falls
 * in by length, then that step's weights for its four points, from the
 * steps before and after it (0x100633c0's matrix).
 */
static void spline(const float *p, u32 n, float u, float out[3])
{
	float total = 0.0f, sum = 0.0f, s = 1.0f, a, b, c, A, B, na, nb, w[4];
	float s2, s3, q[3];
	int k = (int)n - 2;

	for (u32 i = 0; i + 1 < n; ++i)
		total += step(p, n, (int)i);
	for (u32 i = 0; i + 1 < n; ++i) {
		float len = step(p, n, (int)i) / total;

		sum += len;
		if (u <= sum) {
			k = (int)i;
			s = (u - (sum - len)) / len;
			break;
		}
	}
	a = step(p, n, k - 1);
	b = step(p, n, k);
	c = step(p, n, k + 1);
	A = a / (a + b);
	B = b / (b + c);
	na = 1.0f - A;
	nb = 1.0f - B;
	s2 = s * s;
	s3 = s2 * s;
	w[0] = (-s3 + 2.0f * s2 - s) * na * na / A;
	w[1] = s3 * (na + A * B) / A - s2 * (2.0f * na + A * B) / A +
	       s * (1.0f - 2.0f * A) / A + 1.0f;
	w[2] = -s3 * (na + A * B) / nb +
	       s2 * (2.0f * na - B + 2.0f * A * B) / nb + s * A;
	w[3] = (s3 - s2) * B * B / nb;
	out[0] = out[1] = out[2] = 0.0f;
	for (int j = 0; j < 4; ++j) {
		point(p, n, k - 1 + j, q);
		for (int i = 0; i < 3; ++i)
			out[i] += w[j] * q[i];
	}
}

/* the path's u at tick t of a move */
static float move_u(const struct ship_move *m, float t)
{
	float left = m->ticks ? 1.0f - t / (float)m->ticks : 0.0f;

	if (left < 0.0f)
		left = 0.0f;
	if (left > 1.0f)
		left = 1.0f;
	return ease(m->flags & FLAG_FORWARD ? 1.0f - left : left, m->easing);
}

/* which way a move takes the ship at tick t: its heading and tilt */
static void move_heading(const struct ship_route *r, const struct ship_move *m,
			 float t, float *heading, float *tilt)
{
	const float *p = r->path[m->path].p;
	u32 n = r->path[m->path].n;
	float u = move_u(m, t), lo = u - LOOK, hi = u + LOOK, a[3], b[3];
	float dx, dy, dz;

	if (lo < 0.0f)
		lo = 0.0f;
	if (hi > 1.0f)
		hi = 1.0f;
	spline(p, n, lo, a);
	spline(p, n, hi, b);
	/* u falls as time goes on, unless the move runs forward */
	if (!(m->flags & FLAG_FORWARD)) {
		float swap[3];

		memcpy(swap, a, sizeof(swap));
		memcpy(a, b, sizeof(a));
		memcpy(b, swap, sizeof(b));
	}
	dx = b[0] - a[0];
	dy = b[1] - a[1];
	dz = b[2] - a[2];
	*heading = m->angle - atan2f(dz, dx);
	*tilt = m->flags & FLAG_FLAT ? 0.0f :
				       atan2f(dy, sqrtf(dx * dx + dz * dz));
}

int ship_pose(const struct ship_route *r, int seq, float tick, float pos[3],
	      float *heading, float *tilt, int *turned)
{
	const struct ship_move *move;
	u32 n, k = 0;
	float t;

	if (seq < 0 || seq >= SHIP_SCHEDULES || !r->seq[seq].nmoves)
		return 0;
	move = r->seq[seq].move;
	n = r->seq[seq].nmoves;
	for (u32 i = 0; i < n; ++i)
		if ((float)move[i].start <= tick)
			k = i;
	t = tick - (float)move[k].start;
	if (t < 0.0f)
		t = 0.0f;
	if (t > (float)move[k].ticks)
		t = (float)move[k].ticks;
	spline(r->path[move[k].path].p, r->path[move[k].path].n,
	       move_u(&move[k], t), pos);
	/*
	 * A move that does not turn the ship leaves it as the last one that
	 * did, at its end; the first moves, as the next that does.
	 */
	*turned = 1;
	for (int i = (int)k; i >= 0; --i) {
		if (move[i].flags & FLAG_TURN) {
			move_heading(r, &move[i],
				     i == (int)k ? t : move[i].ticks, heading,
				     tilt);
			return 1;
		}
	}
	for (u32 i = k + 1; i < n; ++i) {
		if (move[i].flags & FLAG_TURN) {
			move_heading(r, &move[i], 0.0f, heading, tilt);
			return 1;
		}
	}
	*turned = 0;
	return 1;
}
