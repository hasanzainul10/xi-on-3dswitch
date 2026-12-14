/* SPDX-License-Identifier: MIT */
/*
 * The window art both screens draw boxes with: 4-bit tiles and their 16
 * colours, from ui.bin (tools/ui_nds.py), or flat ones in the same
 * colours without it.
 */
#ifndef XINDS_FRAME_H
#define XINDS_FRAME_H

#include <nds/ndstypes.h>

/*
 * The tiles: an empty one; a box's nine (top left, top, top right and so
 * on), plain then lit; a one-row box's left, middle and right, plain then
 * lit; a thin box's nine, plain then lit, its edge clear of the text on its
 * top row.
 */
enum {
	FRAME_EMPTY,
	FRAME_BOX = 1,
	FRAME_BOX_LIT = 10,
	FRAME_ROW = 19,
	FRAME_ROW_LIT = 22,
	FRAME_THIN = 25,
	FRAME_THIN_LIT = 34,
	FRAME_TILES = 43,
};

/* the palette's text colours, for text drawn into a box's tiles */
enum { FRAME_WHITE = 1, FRAME_GOLD = 2, FRAME_GREY = 3 };

/* ui.bin read, if it is there */
void frame_load(const char *path);
/* FRAME_TILES tiles of 16 half words each */
const u16 *frame_tiles(void);
const u16 *frame_palette(void);
/* the tile at column x, row y of a box w by h tiles */
int frame_piece(int x, int y, int w, int h, int lit);
/* the same of a thin box */
int frame_thin_piece(int x, int y, int w, int h, int lit);

#endif
