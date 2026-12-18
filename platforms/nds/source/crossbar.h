/* SPDX-License-Identifier: MIT */
/*
 * The cross bar on the DS: L or R held is a layer of eight slots, used
 * with the D-pad and A, B, X and Y. L or R tapped and held again is a
 * second set. They are the 3DS's ZL and ZR layers and their doubled ones
 * (hotbar.c), so a hotbar.cfg from the 3DS works here, and are kept in
 * the data folder's hotbar.cfg. A slot is set from a menu list: L or R
 * held and one of those buttons puts the entry at the cursor there.
 */
#ifndef XINDS_CROSSBAR_H
#define XINDS_CROSSBAR_H

#include <stdbool.h>
#include <stdint.h>

#include "../../3ds/hotbar.h"

struct xi_zone;

void crossbar_init(void);
/*
 * Whether the bar is always on the screen: off, it shows only while L or
 * R is held. Kept in the settings.
 */
bool crossbar_shown(void);
/* /macro book n: preset n of the bar, as the 3DS's; says which */
void crossbar_book(int n);
void crossbar_toggle(void);
/* the buttons that use a slot while L or R is held */
#define XBAR_KEYS                                                           \
	(KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT | KEY_A | KEY_B | KEY_X | \
	 KEY_Y)

/*
 * The layer held: 1 L, 2 R, or 3 and 4 for L and R tapped and held again
 * within HB_TWICE_MS, the second sets (the 3DS's ZL and ZR doubled). 0
 * when neither is held. Called once a frame.
 */
int crossbar_layer(uint32_t held, uint32_t down);
/* the layer crossbar_layer() last found, if its button is still held */
int crossbar_held(uint32_t held);
/* a layer, 1 to 4: the button pressed's slot, or -1 */
int crossbar_slot(int layer, uint32_t down);
/* slot k of a layer set to s, and kept */
void crossbar_set(int layer, int k, struct hb_slot s);
/*
 * The macro of that name and one line: the one we have, or a new one.
 * Its number for a slot's id, or -1 when the list is full.
 */
int crossbar_macro(const char *name, const char *line);
/* the slot used: its command on the target */
void crossbar_use(struct xi_zone *z, int layer, int k);
/*
 * The slots of L's and R's layers on the HUD (hud_bar()), each frame;
 * held is the layer, as crossbar_layer() gives it. z is NULL offline.
 */
void crossbar_draw(const struct xi_zone *z, int held);

#endif
