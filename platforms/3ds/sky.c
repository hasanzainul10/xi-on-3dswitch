/*
 * The zone's skies (sky.h). The file is a head and records of 76 bytes:
 * a weather's four letters, its time in minutes, the eight colours as
 * red, green, blue and a byte not used, their eight heights, and the
 * fog's colour; in "XS3S0002" then the world's tint, the characters'
 * and where the fog starts and ends, 92 bytes.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "datadir.h"
#include "iolock.h"
#include "sky.h"

#define RECORD_1 76
#define RECORD_2 92
#define DAY (24 * 60)

static unsigned char *g_sky;
static unsigned int g_count, g_record = RECORD_1;

int sky_zone(int zone)
{
	char path[160];
	unsigned char head[12];
	FILE *f;

	free(g_sky);
	g_sky = NULL;
	g_count = 0;
	data_path(path, sizeof(path), "zones/%d.sky", zone);
	f = io_fopen(path, "rb");
	if (!f)
		return 0;
	if (fread(head, sizeof(head), 1, f) == 1 &&
	    (!memcmp(head, "XS3S0001", 8) || !memcmp(head, "XS3S0002", 8))) {
		g_record = head[7] == '2' ? RECORD_2 : RECORD_1;
		g_count = head[8] | head[9] << 8;
		g_sky = malloc(g_record * g_count);
		if (!g_sky || fread(g_sky, g_record, g_count, f) != g_count) {
			free(g_sky);
			g_sky = NULL;
			g_count = 0;
		}
	}
	fclose(f);
	return g_sky != NULL;
}

static int minutes_of(const unsigned char *r)
{
	return r[4] | r[5] << 8;
}

/* a colour of 0xRRGGBB, part a of the way from p to q */
static unsigned int blend(const unsigned char *p, const unsigned char *q,
			  float a)
{
	unsigned int c = 0;

	for (int i = 0; i < 3; ++i)
		c = c << 8 | (unsigned int)(p[i] + (q[i] - p[i]) * a + 0.5f);
	return c;
}

/*
 * The records of weather either side of hour, and how far from the first
 * to the second it is: 0 when the zone has no sky
 */
static int either_side(float hour, const char *weather,
		       const unsigned char **pbefore,
		       const unsigned char **pafter, float *pa)
{
	const unsigned char *before = NULL, *after = NULL;
	const unsigned char *first = NULL, *end = g_sky + g_record * g_count;
	const unsigned char *last;
	float now = hour * 60.0f, a, span, from;

	if (!g_sky)
		return 0;
	for (const unsigned char *r = g_sky; r < end && !first; r += g_record)
		if (!memcmp(r, weather, 4))
			first = r;
	if (!first)
		first = g_sky;
	/*
	 * the weather's records are together, by time: the last at or before
	 * now, and the first after; round midnight, the ones at the ends
	 */
	last = first;
	while (last + g_record < end && !memcmp(last + g_record, first, 4))
		last += g_record;
	for (const unsigned char *r = first; r <= last; r += g_record) {
		if (minutes_of(r) <= now)
			before = r;
		else if (!after)
			after = r;
	}
	if (!before)
		before = last;
	if (!after)
		after = first;
	from = (float)minutes_of(before);
	span = (float)minutes_of(after) - from;
	if (span <= 0.0f)
		span += DAY;
	a = now - from;
	if (a < 0.0f)
		a += DAY;
	a = span > 0.0f ? a / span : 0.0f;
	*pbefore = before;
	*pafter = after;
	*pa = a > 1.0f ? 1.0f : a;
	return 1;
}

int sky_at(float hour, const char *weather, unsigned int colour[SKY_COLOURS],
	   float height[SKY_COLOURS])
{
	const unsigned char *before, *after;
	float a;

	if (!either_side(hour, weather, &before, &after, &a))
		return 0;
	for (int i = 0; i < SKY_COLOURS; ++i) {
		float h0, h1;

		colour[i] = blend(before + 8 + 4 * i, after + 8 + 4 * i, a);
		memcpy(&h0, before + 40 + 4 * i, 4);
		memcpy(&h1, after + 40 + 4 * i, 4);
		height[i] = h0 + (h1 - h0) * a;
	}
	return 1;
}

int sky_lighting(float hour, const char *weather, struct sky_light *out)
{
	const unsigned char *before, *after;
	float a, s0, s1, e0, e1;

	if (g_record < RECORD_2 ||
	    !either_side(hour, weather, &before, &after, &a))
		return 0;
	out->fog = blend(before + 72, after + 72, a);
	out->world = blend(before + 76, after + 76, a);
	out->people = blend(before + 80, after + 80, a);
	memcpy(&s0, before + 84, 4);
	memcpy(&s1, after + 84, 4);
	memcpy(&e0, before + 88, 4);
	memcpy(&e1, after + 88, 4);
	out->fog_start = s0 + (s1 - s0) * a;
	out->fog_end = e0 + (e1 - e0) * a;
	return 1;
}
