/* SPDX-License-Identifier: MIT */
/* The window art (frame.h). */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include <nds.h>

#include "frame.h"

#define COLOURS 16
/* the palette's fill and edges, as tools/ui_nds.py lays them out */
#define FILL 4
#define LIT_FILL 6
#define EDGE 9

static u16 tiles[FRAME_TILES * 16];
static u16 palette[COLOURS];
static bool ready;

static void put(int k, int x, int y, int c)
{
	tiles[k * 16 + y * 2 + x / 4] |= c << (x % 4 * 4);
}

/* a tile of a box: flat, with a line at the sides it has */
static void flat(int k, int fill, bool top, bool bottom, bool left, bool right)
{
	int x, y;

	for (y = 0; y < 8; y++)
		for (x = 0; x < 8; x++) {
			bool edge = (top && !y) || (bottom && y == 7) ||
				    (left && !x) || (right && x == 7);

			put(k, x, y, edge ? EDGE : fill);
		}
}

/* without ui.bin: the 3DS client's colours, flat */
static void build(void)
{
	static const u16 colours[COLOURS] = {
		RGB15(3, 4, 7),	   RGB15(31, 31, 31), RGB15(31, 27, 14),
		RGB15(18, 18, 20), RGB15(4, 5, 11),   RGB15(4, 5, 11),
		RGB15(10, 9, 12),  RGB15(10, 9, 12),  RGB15(12, 12, 14),
		RGB15(20, 20, 22),
	};
	int k;

	memcpy(palette, colours, sizeof(palette));
	memset(tiles, 0, sizeof(tiles));
	for (k = 0; k < 9; k++) {
		bool top = k < 3, bottom = k > 5, left = !(k % 3),
		     right = k % 3 == 2;

		flat(FRAME_BOX + k, FILL, top, bottom, left, right);
		flat(FRAME_BOX_LIT + k, LIT_FILL, top, bottom, left, right);
		flat(FRAME_THIN + k, FILL, top, bottom, left, right);
		flat(FRAME_THIN_LIT + k, LIT_FILL, top, bottom, left, right);
	}
	for (k = 0; k < 3; k++) {
		flat(FRAME_ROW + k, FILL, true, true, !k, k == 2);
		flat(FRAME_ROW_LIT + k, LIT_FILL, true, true, !k, k == 2);
	}
}

void frame_load(const char *path)
{
	static u16 t[FRAME_TILES * 16], p[COLOURS];
	u16 head[4];
	FILE *f = fopen(path, "rb");

	ready = false;
	build();
	ready = true;
	if (!f)
		return;
	if (fread(head, 1, sizeof(head), f) == sizeof(head) &&
	    !memcmp(head, "XNUI", 4) && head[2] == FRAME_TILES &&
	    fread(p, 1, sizeof(p), f) == sizeof(p) &&
	    fread(t, 1, sizeof(t), f) == sizeof(t)) {
		memcpy(palette, p, sizeof(palette));
		memcpy(tiles, t, sizeof(tiles));
	}
	fclose(f);
}

const u16 *frame_tiles(void)
{
	if (!ready) {
		build();
		ready = true;
	}
	return tiles;
}

const u16 *frame_palette(void)
{
	frame_tiles();
	return palette;
}

int frame_thin_piece(int x, int y, int w, int h, int lit)
{
	int column = !x ? 0 : x == w - 1 ? 2 : 1;
	int row = !y ? 0 : y == h - 1 ? 2 : 1;

	return (lit ? FRAME_THIN_LIT : FRAME_THIN) + row * 3 + column;
}

int frame_piece(int x, int y, int w, int h, int lit)
{
	int column = !x ? 0 : x == w - 1 ? 2 : 1;
	int row = !y ? 0 : y == h - 1 ? 2 : 1;

	if (h == 1)
		return (lit ? FRAME_ROW_LIT : FRAME_ROW) + column;
	return (lit ? FRAME_BOX_LIT : FRAME_BOX) + row * 3 + column;
}
