/* SPDX-License-Identifier: MIT */
/*
 * The command menu: A on a target opens a list of what may be done to
 * it, as in the game. Attack or Check run at once. Magic, Abilities,
 * Weapon Skills, Items and Trust open the menu's list, where A uses the
 * entry on the target. An NPC has no list: A talks to it (battle.c).
 */
#ifndef XINDS_COMMAND_H
#define XINDS_COMMAND_H

#include <stdbool.h>
#include <stdint.h>

struct xi_zone;

/* opens the list for the target; false when none is targeted */
bool command_open_for(struct xi_zone *z);
bool command_open(void);
void command_close(void);
/* closes the list when the target is gone */
void command_poll(struct xi_zone *z);
/* returns down without the buttons the list took */
uint32_t command_input(uint32_t down, int touch_y);
void command_draw(void);

#endif
