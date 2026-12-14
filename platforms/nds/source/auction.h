/* SPDX-License-Identifier: MIT */
/*
 * The auction house: buying, selling and our goods on sale. It opens
 * when the server says we are at a counter. shop.c shows it as its own.
 */
#ifndef XINDS_AUCTION_H
#define XINDS_AUCTION_H

#include <stdbool.h>
#include <stdint.h>

struct xi_zone;

/* Each frame: true when the counter opened and the page should show */
bool auction_poll(struct xi_zone *z);
/* false once the page was left */
bool auction_input(uint32_t down, int touch_x, int touch_y);
void auction_draw(void);
void auction_close(void);

#endif
