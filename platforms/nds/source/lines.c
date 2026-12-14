/* SPDX-License-Identifier: MIT */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "data.h"
#include "lines.h"

/* a box: its name, middle, turn (radians) and half sizes */
struct line {
	char name[4];
	float at[3], turn, half[3];
};

static uint8_t *bin;
static const struct line *lines;
static uint32_t nlines;
static bool in_line;

/* Reads lines.bin once: every zone's lines are in it. */
static void load(void)
{
	static bool tried;
	char path[64];
	long size;
	FILE *f;

	if (tried)
		return;
	tried = true;
	snprintf(path, sizeof(path), "%s/zones/lines.bin", data_dir());
	f = fopen(path, "rb");
	if (!f)
		return;
	fseek(f, 0, SEEK_END);
	size = ftell(f);
	fseek(f, 0, SEEK_SET);
	bin = size > 12 ? malloc(size) : NULL;
	if (bin && (fread(bin, 1, size, f) != (size_t)size ||
		    memcmp(bin, "XL3L0001", 8))) {
		free(bin);
		bin = NULL;
	}
	fclose(f);
}

void lines_arrived(void)
{
	in_line = true;
}

void lines_open(int zone)
{
	uint32_t n, i, *index;

	load();
	lines = NULL;
	nlines = 0;
	lines_arrived();
	if (!bin)
		return;
	memcpy(&n, bin + 8, 4);
	index = (uint32_t *)(bin + 12);
	for (i = 0; i < n; i++) {
		if (index[3 * i] == (uint32_t)zone) {
			nlines = index[3 * i + 2];
			lines = (const struct line *)(index + 3 * n) +
				index[3 * i + 1];
			return;
		}
	}
}

static bool in_box(const struct line *l, const float pos[3])
{
	float dx = pos[0] - l->at[0], dz = pos[2] - l->at[2];
	float c = cosf(l->turn), s = sinf(l->turn);

	return fabsf(dx * c - dz * s) <= l->half[0] &&
	       fabsf(pos[1] - l->at[1]) <= l->half[1] &&
	       fabsf(dx * s + dz * c) <= l->half[2];
}

void lines_check(struct xi_zone *z)
{
	bool in = false;
	uint32_t i;

	for (i = 0; i < nlines && !in; i++) {
		in = in_box(&lines[i], z->pos);
		if (in && !in_line)
			xi_zone_line(z, lines[i].name);
	}
	in_line = in;
}
