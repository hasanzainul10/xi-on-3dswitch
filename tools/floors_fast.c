/* SPDX-License-Identifier: MIT */
/*
 * tools/map_nds.py's Floors.fill() and Floors.share(), in C: the same
 * levels in the same slots, many times faster. map_nds.py loads it
 * through tools/cbuild.py and runs its own loops when it cannot.
 *
 * The levels are a (down, across, count) grid of doubles, NaN for an
 * empty slot. A square keeps a height in its first empty slot unless
 * one it has is within `same` of it, so the order heights come in
 * matters: both functions take them in the Python's order.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT
#endif

static void add(double *slot, int count, double h, double same)
{
	int i;

	for (i = 0; i < count; i++)
		if (fabs(slot[i] - h) < same)
			return;
	for (i = 0; i < count; i++)
		if (isnan(slot[i])) {
			slot[i] = h;
			return;
		}
}

/*
 * Each triangle's height at the middle of every quarter square it
 * covers. tris holds n triangles of three (x, y, z) corners.
 */
EXPORT void floors_fill(const double *tris, long n, double x0, double z0,
			double *levels, long down, long across, int count,
			double same)
{
	long t;

	for (t = 0; t < n; t++) {
		const double *c = tris + t * 9;
		double x[3], y[3], z[3], area;
		long c0, c1, r0, r1, i, j;

		for (i = 0; i < 3; i++) {
			x[i] = c[i * 3] - x0;
			y[i] = c[i * 3 + 1];
			z[i] = c[i * 3 + 2] - z0;
		}
		c0 = (long)floor(fmin(fmin(x[0], x[1]), x[2]));
		c1 = (long)ceil(fmax(fmax(x[0], x[1]), x[2]));
		r0 = (long)floor(fmin(fmin(z[0], z[1]), z[2]));
		r1 = (long)ceil(fmax(fmax(z[0], z[1]), z[2]));
		area = (x[1] - x[0]) * (z[2] - z[0]) -
		       (x[2] - x[0]) * (z[1] - z[0]);
		if (fabs(area) < 1e-9)
			continue;
		for (j = r0 * 2; j < r1 * 2; j++) {
			double gz = (double)j / 2 + 0.25;

			for (i = c0 * 2; i < c1 * 2; i++) {
				double gx = (double)i / 2 + 0.25;
				double w0, w1, w2, h;
				long row = r0 + (j - r0 * 2) / 2;
				long col = c0 + (i - c0 * 2) / 2;

				w0 = ((x[1] - gx) * (z[2] - gz) -
				      (x[2] - gx) * (z[1] - gz)) / area;
				w1 = ((x[2] - gx) * (z[0] - gz) -
				      (x[0] - gx) * (z[2] - gz)) / area;
				w2 = 1 - w0 - w1;
				if (w0 < -1e-6 || w1 < -1e-6 || w2 < -1e-6)
					continue;
				if (row < 0 || row >= down || col < 0 ||
				    col >= across)
					continue;
				h = w0 * y[0] + w1 * y[1] + w2 * y[2];
				add(levels + (row * across + col) * count,
				    count, h, same);
			}
		}
	}
}

/*
 * Each square with a level takes its four neighbours' levels as they
 * were before. Returns -1 when out of memory.
 */
EXPORT int floors_share(double *levels, long down, long across, int count,
			double same)
{
	static const int step[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 },
					 { 0, -1 } };
	size_t size = (size_t)down * across * count * sizeof(double);
	double *before = malloc(size);
	long row, col;
	int s, k;

	if (!before)
		return -1;
	memcpy(before, levels, size);
	for (row = 0; row < down; row++)
		for (col = 0; col < across; col++) {
			double *slot = levels + (row * across + col) * count;

			if (isnan(before[(row * across + col) * count]))
				continue;
			for (s = 0; s < 4; s++) {
				long r = row + step[s][0], c = col + step[s][1];
				const double *near;

				if (r < 0 || r >= down || c < 0 || c >= across)
					continue;
				near = before + (r * across + c) * count;
				for (k = 0; k < count; k++)
					if (!isnan(near[k]))
						add(slot, count, near[k], same);
			}
		}
	free(before);
	return 0;
}
