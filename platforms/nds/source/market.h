/* SPDX-License-Identifier: MIT */
/*
 * The delivery box, a player's bazaar and our own: the pages that move
 * items between players. shop.c shows them as its own.
 */
#ifndef XINDS_MARKET_H
#define XINDS_MARKET_H

#include <stdbool.h>
#include <stdint.h>

struct xi_zone;

/* the delivery box, from our Mog House */
void market_dbox(struct xi_zone *z);
/* the bazaar of the player at entity index */
void market_bazaar(struct xi_zone *z, int index);
/* our bazaar's prices: it shuts to buyers until the page is left */
void market_prices(struct xi_zone *z);
/* Each frame, with or without a page: says what happened */
void market_poll(struct xi_zone *z);
/* false once the page was left */
bool market_input(uint32_t down, int touch_x, int touch_y);
void market_draw(void);
/* shuts the box or reopens our bazaar, as the page shown needs */
void market_close(void);

#endif
