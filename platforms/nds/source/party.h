/* SPDX-License-Identifier: MIT */
/*
 * Us and our party on the bottom screen, as the 3DS shows them: each
 * one's name, HP, MP and TP, with bars, at the top (page.h's PARTY_Y).
 */
#ifndef XINDS_PARTY_H
#define XINDS_PARTY_H

struct xi_zone;

/* z NULL draws made-up members, for the offline viewer */
void party_draw(const struct xi_zone *z);

#endif
