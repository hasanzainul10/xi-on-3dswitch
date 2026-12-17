/* SPDX-License-Identifier: MIT */
/*
 * Our bags, a page of the menu: move an item to another bag, throw it
 * away, or have the server sort the bag. The Items page borrows the
 * actions list, with using the item added to it. The Mog Safes, the
 * Storage and the Mog Locker are offered only in our own Mog House.
 */
#ifndef XINDS_BAGS_H
#define XINDS_BAGS_H

#include <stdbool.h>
#include <stdint.h>

struct xi_zone;

/* the inventory, its cursor on the row at */
void bags_open(struct xi_zone *z, int at);
/*
 * The actions for the inventory's slot; B or any of them closes it. target
 * is the party member to offer it on, -1 for none.
 */
void bags_act(struct xi_zone *z, int slot, int target);
bool bags_shown(void);
void bags_close(void);
/* the buttons and a touch; B at the bag's list closes it */
void bags_input(struct xi_zone *z, uint32_t down, int touch_y);
void bags_draw(struct xi_zone *z);

#endif
