/* SPDX-License-Identifier: MIT */
/*
 * The pages for playing with others, under More: the party and its
 * treasure pool, the player search, our linkshell's message and a
 * player checked. Trading and party invites are shop.h's.
 */
#ifndef XINDS_GROUP_H
#define XINDS_GROUP_H

#include <stdbool.h>
#include <stdint.h>

struct xi_zone;

enum group_page {
	GROUP_PARTY,
	GROUP_SEARCH,
	GROUP_LINKSHELL,
	GROUP_CHECK,
};

void group_open(struct xi_zone *z, enum group_page page);
/* the search's results: the members of the Unity led by leader */
void group_unity(struct xi_zone *z, int leader);
/* whether we may ask entity t to our party, and asking it */
bool group_can_invite(struct xi_zone *z, int t);
void group_invite(struct xi_zone *z, int t);
bool group_shown(void);
void group_close(void);
/* the keyboard has the whole bottom screen */
bool group_typing(void);
/* the keyboard put away, the line dropped */
void group_type_end(void);
/*
 * Each frame: says the group's news in the log and runs a search asked
 * for. True when a player's check came and GROUP_CHECK should be opened.
 */
bool group_poll(struct xi_zone *z);
/* the page's buttons and touches; B on a first page closes it */
void group_input(struct xi_zone *z, uint32_t down, int touch_x, int touch_y);
/* the page, or the keyboard */
void group_draw(struct xi_zone *z);
/* the Party tab: the party page's rows, to look at */
void group_tab_draw(struct xi_zone *z);

#endif
