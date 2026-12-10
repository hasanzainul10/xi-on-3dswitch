/* SPDX-License-Identifier: MIT */
#include <stdio.h>

#include <nds.h>

#include "menu.h"
#include "page.h"
#include "ui_tabs.h"

static const char *const items[] = { "Magic",  "Abilities", "Weapon Skills",
				     "Items",  "Equipment", "Status",
				     "Party" };
#define ITEMS ((int)(sizeof(items) / sizeof(*items)))

static bool open;
static int at, top;

bool menu_open(void)
{
	return open && tab_shown() == TAB_MENU;
}

static void item_row(int k, struct row *r)
{
	snprintf(r->left, sizeof(r->left), "%s", items[k]);
}

void menu_input(uint32_t down, int touch_x, int touch_y)
{
	int k;

	(void)touch_x;
	if (down & KEY_X) {
		open = true;
		tab_show(TAB_MENU);
		return;
	}
	if (tab_shown() != TAB_MENU)
		return;
	if (down & KEY_TOUCH) {
		k = page_row_at(touch_y, ITEMS, top);
		if (k >= 0) {
			at = k;
			open = true;
		}
	}
	if (!open)
		return;
	list_move(down, ITEMS, PAGE_ROWS, &at, &top);
	if (down & KEY_B)
		open = false;
}

void menu_draw(void)
{
	page_list("Menu", NULL, ITEMS, open ? at : -1, top, item_row, NULL,
		  open ? "A choose  B close" : "X or a touch opens");
}
