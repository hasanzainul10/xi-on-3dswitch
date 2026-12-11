/* SPDX-License-Identifier: MIT */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "collide.h"
#include "gmap.h"

struct game_map *g_gmaps;
u32 g_ngmaps;

void gmap_load(const char *path)
{
	static int loaded;
	u8 head[12];
	u32 n;
	FILE *f;

	if (loaded)
		return;
	loaded = 1;
	f = fopen(path, "rb");
	if (!f)
		return;
	if (fread(head, 12, 1, f) == 1 && !memcmp(head, "XM3M0001", 8)) {
		memcpy(&n, head + 8, 4);
		g_gmaps = n < 4096 ? malloc(n * sizeof(*g_gmaps)) : NULL;
		if (g_gmaps && fread(g_gmaps, sizeof(*g_gmaps), n, f) == n) {
			g_ngmaps = n;
		} else {
			free(g_gmaps);
			g_gmaps = NULL;
		}
	}
	fclose(f);
}

const struct game_map *gmap_find(int zone, int number)
{
	for (u32 i = 0; i < g_ngmaps; ++i)
		if (g_gmaps[i].zone == zone && g_gmaps[i].number == number)
			return &g_gmaps[i];
	return NULL;
}

const struct game_map *gmap_ours(int zone, const float me[3])
{
	static int number;
	const struct game_map *m;
	int on = col_map(me[0], me[1], me[2]);

	if (on >= 0)
		number = on;
	m = gmap_find(zone, number);
	return m || !number ? m : gmap_find(zone, 0);
}

void gmap_texel(const struct game_map *m, const float p[3], float *x,
		float *y)
{
	*x = (float)((int)(p[0] * m->scale / 5.0f + 0.5f) - m->ox);
	*y = (float)(-(int)(p[2] * m->scale / 5.0f + 0.5f) - m->oy);
}

void gmap_square(const struct game_map *m, const float p[3], char *out,
		 size_t size)
{
	float x, y;

	gmap_texel(m, p, &x, &y);
	snprintf(out, size, "(%c-%d)", 'A' + (int)floorf((x - 16.0f) / 32.0f),
		 (int)floorf((y - 16.0f) / 32.0f) + 1);
}
