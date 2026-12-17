/* SPDX-License-Identifier: MIT */
/*
 * A survival guide's page (event 8500): the guides we have been to, and
 * the fare to travel to one. A home point crystal's menu (events 8700
 * up) shares it. Both are the 3DS client's.
 */
#ifndef XINDS_SGUIDE_H
#define XINDS_SGUIDE_H

#include <stdbool.h>
#include <stdint.h>

struct xi_zone;

/* Opens the page for the zone's event when it is ours; else false. */
bool sguide_start(struct xi_zone *z);
bool sguide_shown(void);
/* The buttons and a touch. Answers the server and closes on a choice. */
void sguide_input(struct xi_zone *z, uint32_t down, int touch_y);
void sguide_draw(struct xi_zone *z);
void sguide_close(void);

#endif
