/* SPDX-License-Identifier: MIT */
#include <string.h>

#include <nds.h>

#include "page.h"
#include "ui_tabs.h"

#define TABS_Y 23
/* the tabs' width, and the column the first starts at */
#define TAB_W (PAGE_COLS / TABS)
#define TABS_X ((PAGE_COLS - TABS * TAB_W) / 2)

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
	    touch_x / 8 >= TABS_X && touch_x / 8 < TABS_X + TABS * TAB_W)
		shown = (touch_x / 8 - TABS_X) / TAB_W;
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
	page_clear(TABS_Y, TABS_Y + 1);
	for (k = 0; k < TABS; k++) {
		bool lit = k == (int)shown;
		int x = TABS_X + k * TAB_W;

		page_frame(x, TABS_Y, TAB_W, 1, lit);
		page_text(TABS_Y, x + (TAB_W - (int)strlen(names[k])) / 2,
			  names[k], lit ? 0xFFD870FFu : 0xC0C0C0FFu);
	}
}
