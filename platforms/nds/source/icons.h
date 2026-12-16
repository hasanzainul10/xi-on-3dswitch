/* SPDX-License-Identifier: MIT */
/*
 * Items' icons, from the 3DS's item_icons.bin, for the description band
 * on the top screen. Only the index stays in RAM; an icon is read from
 * the card when it is asked for.
 */
#ifndef XINDS_ICONS_H
#define XINDS_ICONS_H

#include <stdbool.h>
#include <stdint.h>

/* the icon's edge in pixels */
#define ICON_PX 16

void icons_init(void);
/*
 * item's icon into px, ICON_PX by ICON_PX RGBA4 (red in the top 4 bits),
 * rows top first; false for none
 */
bool icon_read(uint16_t item, uint16_t *px);

#endif
