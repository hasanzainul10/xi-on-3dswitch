/* SPDX-License-Identifier: MIT */
/*
 * Whose names show over their heads, as the 3DS client's Config does
 * it: for each group, always, only while targeted, or never. Kept in
 * settings.txt as names_players=shown, target or hidden, and so on.
 */
#ifndef XINDS_NAMETAG_H
#define XINDS_NAMETAG_H

#include <stdbool.h>

#include "../../3ds/net/xinet.h"

enum nametag_group {
	NAMETAG_PLAYERS,
	NAMETAG_PARTY,
	NAMETAG_NPCS,
	NAMETAG_MONSTERS,
	NAMETAG_OURS,
	NAMETAG_GROUPS
};

enum nametag_show {
	NAMETAG_SHOWN,
	NAMETAG_TARGET,
	NAMETAG_HIDDEN,
	NAMETAG_SHOWS
};

enum nametag_show nametag_show(enum nametag_group group);

/* How big names are drawn: letters 8, 6 or 5 pixels wide. */
enum nametag_size {
	NAMETAG_NORMAL,
	NAMETAG_SMALL,
	NAMETAG_TINY,
	NAMETAG_SIZES
};
enum nametag_size nametag_size(void);
void nametag_set_size(enum nametag_size size);
const char *nametag_size_name(enum nametag_size size);

/* Sets a group's choice and saves it in settings.txt. */
void nametag_set(enum nametag_group group, enum nametag_show show);

/* The group's name and a choice's, as the menu shows them. */
const char *nametag_group_name(enum nametag_group group);
const char *nametag_show_name(enum nametag_show show);

/* Whether entity i's name shows, with target the entity targeted. */
bool nametag_shown(const struct xi_zone *z, int i, int target);

#endif
