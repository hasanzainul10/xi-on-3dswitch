/* SPDX-License-Identifier: MIT */
/*
 * The bottom screen's tabs: the row of their names on the last line,
 * a line of what the buttons do above it, and the tab shown on the rest
 * (page.h's TAB_Y and TAB_ROWS).
 */
#ifndef XINDS_UI_TABS_H
#define XINDS_UI_TABS_H

#include <stdint.h>

enum tab { TAB_LOG, TAB_MENU, TAB_PARTY, TAB_MAP, TAB_INFO, TABS };

enum tab tab_shown(void);
void tab_show(enum tab tab);
/*
 * SELECT moves to the next tab and a touch on the tab row picks one.
 * True when the tab changed, so that it is drawn afresh.
 */
bool tabs_input(uint32_t down, int touch_x, int touch_y);
/* the tab row, and hint (what the buttons do) above it if not NULL */
void tabs_draw(const char *hint);

#endif
