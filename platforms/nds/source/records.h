/* SPDX-License-Identifier: MIT */
/*
 * Records of Eminence and Unity, pages of the menu, as
 * platforms/3ds/zone_main.c's. The records are named from
 * tools/chronicle3ds.py's chronicle_roe.bin.
 */
#ifndef XINDS_RECORDS_H
#define XINDS_RECORDS_H

#include <stdbool.h>
#include <stdint.h>

struct xi_zone;

enum records_page {
	RECORDS_ROE,
	RECORDS_UNITY,
};

void records_open(struct xi_zone *z, enum records_page page);
bool records_shown(void);
/* also frees what was read from the card */
void records_close(void);
/*
 * The buttons and a touch; B at the page's first closes it. Returns our
 * Unity's leader when Unity Lists is chosen, for the caller to search
 * its members, else 0.
 */
int records_input(struct xi_zone *z, uint32_t down, int touch_y);
void records_draw(struct xi_zone *z);
/* a record's name, for the server's messages about it */
const char *records_name(uint32_t id);
/* Each frame: says a set objective whose count went up, in the log. */
void records_poll(const struct xi_zone *z);

#endif
