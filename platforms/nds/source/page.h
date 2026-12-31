/* SPDX-License-Identifier: MIT */
/*
 * The bottom screen's text, on the libnds console, over boxes of the
 * window art: what page.c gives the DS beside the 3DS's page.h. The
 * party (party.c) is at the top, PARTY_ROWS rows from PARTY_Y. The tab
 * shown has TAB_ROWS rows from TAB_Y: under the party, or from the top
 * when the page is tall, as the menu is. HINT_Y and the row after it say
 * what the buttons do, and the last row is the tab row (ui_tabs.c).
 */
#ifndef XINDS_PAGE_H
#define XINDS_PAGE_H

#include <stdbool.h>
#include <stdint.h>

#include "../../3ds/page.h"

/*
 * The sub screen's VRAM, banks H and I (48 KB): the console's font, the
 * bars and the window art from 0, the console's map at 32 KB and the
 * frames' at 34 KB.
 */
#define PAGE_MAP_BASE 16
#define PAGE_COLS 32
#define PARTY_Y 0
#define PARTY_ROWS 6
#define TAB_Y (page_tall ? 0 : 7)
#define TAB_ROWS (page_tall ? HINT_Y : TAB_LOW_ROWS)
/* the tab's rows when it is under the party */
#define TAB_LOW_ROWS 13
#define HINT_Y 21
/* page_list()'s rows, for the 3DS's fixed number of them */
#undef PAGE_ROWS
#define PAGE_ROWS (TAB_ROWS - 5)

/* whether the tab has the party's rows too: page_set_tall() sets it */
extern bool page_tall;

/* the console and the frames set up on the sub screen */
void page_init(void);
/* the window art from the file at path (frame.h), once data is mounted */
void page_art(const char *path);
/* the tab with or without the party's rows, emptied when that changes */
void page_set_tall(bool tall);
/* the rows from first up to end emptied, their frames too */
void page_clear(int from, int to);
/* text at a row and column in a 0xRRGGBBAA colour, cut at the edge */
void page_text(int row, int col, const char *text, uint32_t colour);
/*
 * a box of the window art, w by h characters, behind the text; one row
 * high it is a button
 */
void page_frame(int col, int row, int w, int h, bool lit);
/* a box with a thin edge, for text on its top row */
void page_card(int col, int row, int w, int h, bool lit);
/* the tab emptied: title and corner on a bar, a window under them */
void page_window(const char *title, const char *corner);
/*
 * what the buttons do, on the two lines under the tab, with the DS's L
 * and R for the 3DS's ZL and ZR. page_list() shows its keys there.
 */
void page_keys(const char *keys);
/*
 * a character of the console's font: an 8 x 8 tile at 4 bits a pixel,
 * 1 where it is drawn and 0 elsewhere
 */
const u16 *page_glyph(char ch);
/*
 * a bar cells characters long from row, col, percent of it in colour
 * and the rest dark
 */
void page_bar(int row, int col, int cells, int percent, uint32_t colour);
/*
 * text's next line, wrapped as page_wrap() does, into line (PAGE_COLS + 1
 * bytes). Returns where the one after starts.
 */
const char *page_line(const char *text, char *line);
/*
 * text wrapped at spaces and line breaks, its lines from skip on, at
 * most rows of them from row, a column in from each edge. Returns how many
 * lines it makes in all.
 */
int page_wrap(int row, int rows, int skip, const char *text,
	      uint32_t colour);
/*
 * a line of the start (signing in, a problem), white on the next row of
 * the bottom screen, and in the log
 */
void page_say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* the row of page_list()'s under a touch at pixel y, or -1 */
int page_row_at(int py, int n, int top);

/* Writes the log's waiting lines to the card. */
void log_flush(void);

#endif
