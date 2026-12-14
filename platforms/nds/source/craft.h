/* SPDX-License-Identifier: MIT */
/*
 * Synthesis, a page of the menu: a crystal and up to 8 ingredients from
 * the inventory, and the result told in the log and on the top screen.
 */
#ifndef XINDS_CRAFT_H
#define XINDS_CRAFT_H

#include <stdbool.h>
#include <stdint.h>

struct xi_zone;

bool craft_crystal(uint16_t id);
/* the page, with the crystal in inventory slot crystal, or -1 */
void craft_open(struct xi_zone *z, int crystal);
bool craft_shown(void);
void craft_close(void);
/* the buttons and a touch; B closes it */
void craft_input(struct xi_zone *z, uint32_t down, int touch_y);
void craft_draw(struct xi_zone *z);
/* each frame: ends our synthesis and tells its result */
void craft_poll(struct xi_zone *z);
/* we are at a synthesis: we do not walk */
bool craft_busy(const struct xi_zone *z);

#endif
