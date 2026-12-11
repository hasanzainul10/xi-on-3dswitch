/* SPDX-License-Identifier: MIT */
#include <string.h>

#include <nds.h>

#include "page.h"
#include "ui_tabs.h"

#define TABS_Y 23
#define TAB_W (PAGE_COLS / TABS)

static const char *const names[TABS] = { "Log", "Menu", "Party", "Map",
					  "Info" };
static enum tab shown;

enum tab tab_shown(void)
{
	return shown;
}

void tab_show(enum tab tab)
{
	shown = tab;
	page_clear(TAB_Y, TAB_Y + TAB_ROWS);
}

bool tabs_input(uint32_t down, int touch_x, int touch_y)
{
	enum tab was = shown;

	if (down & KEY_SELECT)
		shown = (shown + 1) % TABS;
	if (down & KEY_TOUCH && touch_y / 8 == TABS_Y &&
	    touch_x / 8 < TABS * TAB_W)
		shown = touch_x / 8 / TAB_W;
	if (shown == was)
		return false;
	tab_show(shown);
	return true;
}

void tabs_draw(const char *hint)
{
	int k;

	if (hint)
		page_keys(hint);
	for (k = 0; k < TABS; k++) {
		bool lit = k == (int)shown;
		char cell[TAB_W + 1];
		int pad = (TAB_W - (int)strlen(names[k])) / 2;

		memset(cell, ' ', TAB_W);
		cell[TAB_W] = 0;
		memcpy(cell + pad, names[k], strlen(names[k]));
		page_text(TABS_Y, k * TAB_W, cell,
			  lit ? 0xFFD870FFu : 0xC0C0C0FFu, lit);
	}
	/* the columns the tabs leave at the end */
	page_text(TABS_Y, TABS * TAB_W, "  ", 0xC0C0C0FFu, false);
}
