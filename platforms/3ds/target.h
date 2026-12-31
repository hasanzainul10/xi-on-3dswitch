/* SPDX-License-Identifier: MIT */
/*
 * The target: picking it from the zone's characters, its name's
 * colour, and fighting it. The 3DS and DS clients share these. me is
 * where we stand, and yaw the way "ahead" looks for the first target
 * picked: on the 3DS the camera's, on the DS the screen's up.
 */
#pragma once

#include <3ds.h>

#include "net/xinet.h"

/* monsters this near can be targeted */
#define TARGET_REACH 30.0f

/* names' colours: players, NPCs, monsters free, ours and others' */
#define TAG_PLAYER 0xECE8ECFFu
#define TAG_NPC 0xB0E8B0FFu
#define TAG_MONSTER 0xE8E8B0FFu
#define TAG_OURS 0xE87070FFu
#define TAG_THEIRS 0xE870E8FFu

/* the entity we target (its index, -1 for none), and whether we fight it */
extern int g_target, g_engaged;
/* what we fight, by id: B takes the target back to it from a member's */
extern u32 g_fought;

/* alive and shown, and not us: a monster, an NPC or another player */
int target_ok(const struct xi_zone *z, int i);
int target_is_monster(const struct xi_zone *z, int i);
/* us, or one of our party in the zone with us */
int target_in_party(const struct xi_zone *z, int i);
float target_distance(const struct xi_zone *z, const float me[3], int i);
/* whether we or our party have claimed monster e */
int target_claimed(const struct xi_zone *z, const struct xi_entity *e);
/* the colour of e's name */
u32 target_colour(const struct xi_zone *z, const struct xi_entity *e);
/*
 * The next monster to target, by distance: dir 1 the nearest farther
 * than the target, -1 the farthest nearer, going round at either end.
 * The party is left out. With no target, the nearest ahead comes first,
 * or with a yaw of NAN the nearest.
 */
void target_step(const struct xi_zone *z, const float me[3], float yaw,
		 int dir);
/*
 * The next target to the right on the screen (dir 1) or to the left (-1),
 * going round at either end. where gives entity i's place across the
 * screen, or 0 when it is off it: those are left out, as the party is.
 * From a target off the screen it starts at the edge. 0 when there is
 * none to go to, the target kept.
 */
int target_side(const struct xi_zone *z, const float me[3], int dir,
		int (*where)(const struct xi_zone *z, int i, int *x));
/* us and our party in turn: dir 1 down the list, -1 up it */
void target_party_step(const struct xi_zone *z, int dir);
/* the target attacked (0x01A), picking one first if none; or let go of */
void target_fight(struct xi_zone *z, const float me[3], float yaw, int on);
