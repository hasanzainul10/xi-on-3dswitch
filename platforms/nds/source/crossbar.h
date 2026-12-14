/* SPDX-License-Identifier: MIT */
/*
 * The cross bar on the DS: L or R held is a layer of four slots, used
 * with A, B, X and Y. They are the face buttons' half of the 3DS's ZL
 * and ZR layers (hotbar.c), so a hotbar.cfg from the 3DS works here, and
 * are kept in the data folder's hotbar.cfg. A slot is set from a menu
 * list: L or R held and a face button puts the entry at the cursor there.
 */
#ifndef XINDS_CROSSBAR_H
#define XINDS_CROSSBAR_H

#include <stdint.h>

#include "../../3ds/hotbar.h"

struct xi_zone;

void crossbar_init(void);
/* layer 1 (L) or 2 (R): the face button pressed's slot, or -1 */
int crossbar_slot(int layer, uint32_t down);
/* slot k of a layer set to s, and kept */
void crossbar_set(int layer, int k, struct hb_slot s);
/* the slot used: its command on the target */
void crossbar_use(struct xi_zone *z, int layer, int k);
/*
 * The slots of L's and R's layers on the HUD (hud_bar()), each frame;
 * held 1 (L) or 2 (R) is the button down, 0 neither. z is NULL offline.
 */
void crossbar_draw(const struct xi_zone *z, int held);

#endif
