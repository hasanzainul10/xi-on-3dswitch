/* SPDX-License-Identifier: MIT */
/*
 * The main menu, on the bottom screen's Menu tab. While it is open the
 * D-pad moves its cursor instead of walking.
 */
#ifndef XINDS_MENU_H
#define XINDS_MENU_H

#include <stdbool.h>
#include <stdint.h>

bool menu_open(void);
/* X opens it; the D-pad, A, B and touches work it while it is open */
void menu_input(uint32_t down, int touch_x, int touch_y);
void menu_draw(void);

#endif
