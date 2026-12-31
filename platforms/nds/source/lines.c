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

/*
 * A table of boxes by zone: lines.bin holds the zone lines, submaps.bin
 * the sub-maps, with the sub-map's number where a line's name is.
 */
struct table {
	const char *file, *magic;
	uint8_t *bin;
	const struct line *boxes;
	uint32_t n;
};

static struct table line_table = {"lines.bin", "XL3L0001"};
static struct table submap_table = {"submaps.bin", "XS3B0001"};
static bool in_line;
/* the sub-map we stand in, as the server was last told */
static int submap;

/* Reads a table once: every zone's boxes are in it. */
static void load(struct table *t)
{
	char path[64];
	long size;
	FILE *f;

	if (t->bin)
		return;
	snprintf(path, sizeof(path), "%s/zones/%s", data_dir(), t->file);
	f = fopen(path, "rb");
	if (!f)
		return;
	fseek(f, 0, SEEK_END);
	size = ftell(f);
	fseek(f, 0, SEEK_SET);
	t->bin = size > 12 ? malloc(size) : NULL;
	if (t->bin && (fread(t->bin, 1, size, f) != (size_t)size ||
		       memcmp(t->bin, t->magic, 8))) {
		free(t->bin);
		t->bin = NULL;
	}
	fclose(f);
}

/* Takes zone's boxes out of the table. */
static void open_table(struct table *t, int zone)
{
	uint32_t n, i, *index;

	load(t);
	t->boxes = NULL;
	t->n = 0;
	if (!t->bin)
		return;
	memcpy(&n, t->bin + 8, 4);
	index = (uint32_t *)(t->bin + 12);
	for (i = 0; i < n; i++) {
		if (index[3 * i] == (uint32_t)zone) {
			t->n = index[3 * i + 2];
			t->boxes = (const struct line *)(index + 3 * n) +
				   index[3 * i + 1];
			return;
		}
	}
}

void lines_arrived(void)
{
	in_line = true;
}

void lines_open(int zone)
{
	lines_arrived();
	open_table(&line_table, zone);
	open_table(&submap_table, zone);
	submap = 0;
}

static bool in_box(const struct line *l, const float pos[3])
{
	float dx = pos[0] - l->at[0], dz = pos[2] - l->at[2];
	float reach = l->half[0] + l->half[2], c, s;

	/* the DS works out sines slowly: most boxes are too far for any */
	if (fabsf(dx) > reach || fabsf(dz) > reach)
		return false;
	c = cosf(l->turn);
	s = sinf(l->turn);
	return fabsf(dx * c - dz * s) <= l->half[0] &&
	       fabsf(pos[1] - l->at[1]) <= l->half[1] &&
	       fabsf(dx * s + dz * c) <= l->half[2];
}

void lines_check(struct xi_zone *z)
{
	const struct line *l = line_table.boxes;
	bool in = false;
	uint32_t i;
	int now = 0;
	uint16_t number;

	for (i = 0; i < line_table.n && !in; i++) {
		in = in_box(&l[i], z->pos);
		if (in && !in_line)
			xi_zone_line(z, l[i].name);
	}
	in_line = in;

	l = submap_table.boxes;
	for (i = 0; i < submap_table.n && !now; i++) {
		if (in_box(&l[i], z->pos)) {
			memcpy(&number, l[i].name, 2);
			now = number;
		}
	}
	if (now != submap) {
		submap = now;
		xi_zone_submap(z, (uint16_t)now);
	}
}
