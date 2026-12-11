/* SPDX-License-Identifier: MIT */
/*
 * Defeat: whether we are dead, going back to our home point, and a
 * Raise or Tractor offered (0x0F9) and answered. The 3DS and DS clients
 * share these; each asks the player its own way.
 */
#pragma once

#include <3ds.h>

#include "net/xinet.h"

/* a Raise (1) or a Tractor (2) offered and not yet answered, else 0 */
extern int g_res_prompt;

int revive_dead(const struct xi_zone *z);
/*
 * Each frame: an offer that came while we are dead sets g_res_prompt,
 * and getting up clears it. 1 when g_res_prompt changed.
 */
int revive_poll(const struct xi_zone *z);
/* the offer answered: yes or no */
void revive_answer(struct xi_zone *z, int yes);
/* back to our home point */
void revive_home(struct xi_zone *z);
