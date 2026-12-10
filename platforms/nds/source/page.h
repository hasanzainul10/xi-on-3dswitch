/* SPDX-License-Identifier: MIT */
/*
 * The bottom screen's text, on the libnds console: what page.c gives
 * the DS beside the 3DS's page.h. Rows 0 to TAB_ROWS - 1 belong to the
 * tab shown, the next two to what the buttons do, and the last to the
 * tab row (ui_tabs.c).
 */
#ifndef XINDS_PAGE_H
#define XINDS_PAGE_H

#include <stdbool.h>
#include <stdint.h>

#include "../../3ds/page.h"

/*
 * The sub screen's VRAM, banks H and I (48 KB): the console's font and
 * its lit copy from 0, the keyboard's tiles from 16 KB (chat.c), the
 * console's map at 32 KB and the keyboard's from 34 KB.
 */
#define PAGE_MAP_BASE 16
#define PAGE_COLS 32
#define TAB_ROWS 21

/* the console set up on the sub screen, with its colours and lit font */
void page_init(void);
/* rows from to to - 1 emptied */
void page_clear(int from, int to);
/*
 * text at a row and column in a 0xRRGGBBAA colour, cut at the screen's
 * edge, on the lit row's colour when lit
 */
void page_text(int row, int col, const char *text, uint32_t colour,
	       bool lit);
/*
 * what the buttons do, on the two lines under the tab, with the DS's L
 * and R for the 3DS's ZL and ZR. page_list() shows its keys there.
 */
void page_keys(const char *keys);
/* the console's layer, as bgInitSub() names it */
int page_bg(void);
/*
 * a character of the console's font: an 8 x 8 tile at 4 bits a pixel,
 * 1 where it is drawn and 0 elsewhere
 */
const u16 *page_glyph(char ch);
/* the row of page_list()'s under a touch at pixel y, or -1 */
int page_row_at(int py, int n, int top);

#endif
