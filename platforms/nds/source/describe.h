/* SPDX-License-Identifier: MIT */
/*
 * What an item, a spell or an ability is, from the game's own text, put
 * in the band at the foot of the top screen while a list's cursor is on
 * it. A page calls these each frame it is drawn; the band goes by itself
 * when they stop.
 */
#ifndef XINDS_DESCRIBE_H
#define XINDS_DESCRIBE_H

#include <stdint.h>

void describe_item(uint16_t id);
/* the item's text, or NULL when the card has none for it */
const char *describe_item_text(uint16_t id);
void describe_spell(uint16_t id);
/* kind is the list's (ABIL_JOB, ABIL_SKILL ...), id the row's */
void describe_ability(int kind, uint16_t id);

#endif
