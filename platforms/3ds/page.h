/*
 * The list pages of zone_main.c, shared with the pages made in other
 * files (menus.c): a title, a window of rows with the cursor's lit and a
 * line of what the buttons do. Each row is a left and a right text.
 */
#pragma once

#include <3ds.h>

#define PAGE_ROWS 8

struct row {
	char left[64], right[32];
	u32 colour;
	u16 icon; /* an item whose icon shows before it; 0 for none */
	u8 bar; /* 1 and a percentage, a bar under the row; 0 none */
	u8 crest; /* 1 and a cell of Chronicle's crests before it; 0 none */
	/* ui.pak's 16-pixel picture before it (a spell's element), or NULL */
	const char *image;
	/* else two letters on a colour before it (an ability's kind) */
	char tag[3];
	u32 tag_colour;
	u8 job; /* a job's icon (tools/macros3ds.py), plus 1; 0 none */
	u8 art; /* 1 XI on Anything's crystal, 2 the XIFO emblem; 0 none */
	u8 head; /* a heading over the rows after it, never lit */
};

typedef void (*row_of)(int k, struct row *r);

/* The page of n rows, row k made by row(k), at lit and top first shown */
void page_list(const char *title, const char *corner, int n, int at, int top,
	       row_of row, const char *empty, const char *keys);
/* The D-pad, L and R moving the cursor at over n rows, rows a page */
void list_move(u32 down, int n, int rows, int *at, int *top);
/* A count's next step up or down: 1, then 10 from 10, and so on */
u32 count_step(u32 count, int up);
const char *item_name(u16 id);
/* A line to zone_log.txt, as printf */
void log_line(const char *fmt, ...);
/* A line said, on the Main tab's log and the chat tabs of its kind */
void chat_line(u8 kind, const char *line);
