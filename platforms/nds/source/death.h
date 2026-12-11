/* SPDX-License-Identifier: MIT */
/*
 * Defeat on the DS (3DS revive.c): while we are dead the bottom screen
 * asks whether to return to our home point, and a Raise or Tractor
 * offered asks first, A for yes and B for no.
 */
#ifndef XINDS_DEATH_H
#define XINDS_DEATH_H

#include <stdbool.h>
#include <stdint.h>

struct xi_zone;

void death_poll(struct xi_zone *z);
/* we are dead, or an offer waits */
bool death_open(void);
/* the buttons while it is open; returns down without those it took */
uint32_t death_input(uint32_t down);
/* the question, in place of the tab */
void death_draw(void);

#endif
