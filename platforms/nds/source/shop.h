/* SPDX-License-Identifier: MIT */
/*
 * The bottom screen's pages for what is bought, traded and asked: NPC
 * and guild shops, a server script's menu, trading with an NPC or a
 * player, a party invite, leaving the Mog House, logging out and the
 * pages of market.h and auction.h. While one is open the buttons are its own.
 */
#ifndef XINDS_SHOP_H
#define XINDS_SHOP_H

#include <stdbool.h>
#include <stdint.h>

struct xi_zone;

/* Each frame: opens what the server asks for */
void shop_poll(struct xi_zone *z);
/* offers items to the targeted NPC, or asks a targeted player to trade */
void shop_trade(struct xi_zone *z);
/* asks whether to leave the Mog House, from the Config page */
void shop_leave_house(struct xi_zone *z);
/* asks whether to log out, from More */
void shop_logout(struct xi_zone *z);
/* true once after the answer was yes */
bool shop_logout_asked(void);
/* the delivery box, from our Mog House */
void shop_dbox(struct xi_zone *z);
/* the bazaar of the player at entity index */
void shop_bazaar(struct xi_zone *z, int index);
/* our bazaar's prices */
void shop_prices(struct xi_zone *z);
/* a zone change: what was open is over */
void shop_close(void);
bool shop_open(void);
/* returns down without the buttons the page took */
uint32_t shop_input(uint32_t down, int touch_x, int touch_y);
void shop_draw(void);

#endif
