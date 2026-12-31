/* SPDX-License-Identifier: MIT */
/*
 * The main menu, on the bottom screen's Menu tab. While it is open the
 * D-pad moves its cursor instead of walking.
 */
#ifndef XINDS_MENU_H
#define XINDS_MENU_H

#include <stdbool.h>
#include <stdint.h>

#include "group.h"

bool menu_open(void);
int menu_page(void);
struct xi_zone;

/*
 * START opens it; the D-pad, A, B, Y and touches work it while it is open.
 * L or R held and a face button puts the entry at the cursor on the
 * cross bar.
 * z is NULL before we are in a zone. Returns down without the buttons
 * it took.
 */
uint32_t menu_input(struct xi_zone *z, uint32_t down, uint32_t held,
		    int touch_x, int touch_y);
void menu_draw(void);
enum menu_list {
	MENU_MAGIC,
	MENU_ABILITY,
	MENU_SKILL,
	MENU_ITEMS,
	MENU_TRUST,
};
/* the menu opened on a list whose entries A uses on the target */
void menu_command(struct xi_zone *z, enum menu_list list);
/*
 * The menu opened on More's Mog House squares each time the server opens
 * the Moogle's menu (0x02E) in our own Mog House. Called every frame.
 */
void menu_moogle(struct xi_zone *z);
/* the menu opened on one of the group pages (group.h) */
void menu_group(struct xi_zone *z, enum group_page page);

#endif
