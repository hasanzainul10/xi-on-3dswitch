/* SPDX-License-Identifier: MIT */
/*
 * tools/vfx_nds.py's triangle loop, built by tools/cbuild.py: a recorded
 * effect's batch drawn into the light it adds and the colour and cover
 * it blends, as the Python does it, much faster.
 */
#include <math.h>
#include <stdint.h>

#define ATEST 1
#define ADDED 2
#define ALPHA_4X 8

static float clampf(float v, float lo, float hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

/*
 * Draws ntri triangles (idx, 3 a triangle) of a batch: corners at x, y
 * (pixels), their texture coordinates uv (2 a corner) and colours col
 * (RGBA 0 to 1, 4 a corner). tex is th x tw texels of RGBA floats, rows
 * top first, or NULL. An added batch's light goes into glow (3 a
 * pixel); any other's colour and cover into rgb (3) and cover (1), each
 * over what is there. Colours are doubled, as the game's are made;
 * alpha is doubled again with ALPHA_4X.
 */
void draw_batch(float *glow, float *rgb, float *cover, int w, int h,
		const float *x, const float *y, const float *uv,
		const float *col, const uint16_t *idx, int ntri,
		const float *tex, int tw, int th, int flags)
{
	int t;

	for (t = 0; t < ntri; t++) {
		int a = idx[3 * t], b = idx[3 * t + 1], c = idx[3 * t + 2];
		float den = (y[b] - y[c]) * (x[a] - x[c]) +
			    (x[c] - x[b]) * (y[a] - y[c]);
		int x0, x1, y0, y1, px, py;

		if (fabsf(den) < 1e-9f)
			continue;
		x0 = (int)floorf(fminf(x[a], fminf(x[b], x[c])));
		x1 = (int)ceilf(fmaxf(x[a], fmaxf(x[b], x[c])));
		y0 = (int)floorf(fminf(y[a], fminf(y[b], y[c])));
		y1 = (int)ceilf(fmaxf(y[a], fmaxf(y[b], y[c])));
		x0 = x0 < 0 ? 0 : x0;
		y0 = y0 < 0 ? 0 : y0;
		x1 = x1 > w - 1 ? w - 1 : x1;
		y1 = y1 > h - 1 ? h - 1 : y1;
		for (py = y0; py <= y1; py++) {
			for (px = x0; px <= x1; px++) {
				float fx = px + 0.5f, fy = py + 0.5f;
				float wa = ((y[b] - y[c]) * (fx - x[c]) +
					    (x[c] - x[b]) * (fy - y[c])) /
					   den;
				float wb = ((y[c] - y[a]) * (fx - x[c]) +
					    (x[a] - x[c]) * (fy - y[c])) /
					   den;
				float wc = 1 - wa - wb, k[4], al;
				int i, at = py * w + px;

				if (wa < 0 || wb < 0 || wc < 0)
					continue;
				for (i = 0; i < 4; i++)
					k[i] = wa * col[4 * a + i] +
					       wb * col[4 * b + i] +
					       wc * col[4 * c + i];
				if (tex) {
					float u = wa * uv[2 * a] +
						  wb * uv[2 * b] +
						  wc * uv[2 * c];
					float v = wa * uv[2 * a + 1] +
						  wb * uv[2 * b + 1] +
						  wc * uv[2 * c + 1];
					int tx = (int)floorf(u * tw) % tw;
					int ty = (int)floorf(v * th) % th;
					const float *s;

					tx += tx < 0 ? tw : 0;
					ty += ty < 0 ? th : 0;
					s = tex + 4 * (ty * tw + tx);
					for (i = 0; i < 4; i++)
						k[i] *= s[i];
				}
				al = k[3] * (flags & ALPHA_4X ? 2 : 1);
				al = clampf(al, 0, 1);
				if (flags & ATEST && al < 0.5f)
					continue;
				for (i = 0; i < 3; i++)
					k[i] = clampf(k[i] * 2, 0, 4);
				if (flags & ADDED) {
					for (i = 0; i < 3; i++)
						glow[3 * at + i] += k[i] * al;
					continue;
				}
				for (i = 0; i < 3; i++)
					rgb[3 * at + i] =
						rgb[3 * at + i] * (1 - al) +
						k[i] * al;
				cover[at] = cover[at] * (1 - al) + al;
			}
		}
	}
}
