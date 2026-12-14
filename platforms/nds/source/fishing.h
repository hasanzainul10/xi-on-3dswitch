/* SPDX-License-Identifier: MIT */
/*
 * Fishing: the cast, the wait for a bite and the fight (3DS fish.h),
 * shown on the top screen. While a fish fights, left, right, A and B
 * are its own.
 */
#ifndef XINDS_FISHING_H
#define XINDS_FISHING_H

#include <stdbool.h>
#include <stdint.h>

struct xi_zone;

/* casts a line, with a rod worn and water ahead of us; else says why not */
void fishing_cast(struct xi_zone *z);
/*
 * Each frame: asks for a bite, runs the fight and lets go at its end.
 * Returns down without the buttons the fight took.
 */
uint32_t fishing_poll(struct xi_zone *z, uint32_t down);
/* we have a line out: we do not walk */
bool fishing_busy(const struct xi_zone *z);
/* a zone change: the line is gone */
void fishing_reset(void);

#endif
