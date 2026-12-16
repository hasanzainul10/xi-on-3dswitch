/* SPDX-License-Identifier: MIT */
#ifndef XINDS_MOTION_H
#define XINDS_MOTION_H

#include <stdint.h>

/*
 * The motions the client plays. Sprite and layer files name theirs
 * (tools/monster_nds.py, tools/gearpack_nds.py), and a file without one
 * is drawn in its idle.
 */
enum {
	MOTION_IDLE,
	MOTION_WALK,
	MOTION_RUN,
	MOTION_BATTLE,
	MOTION_DYING,
	MOTION_DEAD,
	MOTION_CAST,
	MOTION_REST,
	/* a ranged shot: the weapon drawn, the aim held, the shot let go */
	MOTION_DRAW,
	MOTION_AIM,
	MOTION_SHOT,
	/* the three swings, played once each */
	MOTION_ATTACK0,
	MOTION_ATTACK1,
	MOTION_ATTACK2,
	/* a synthesis: knelt down to, held while it lasts, got up from */
	MOTION_KNEEL,
	MOTION_SYNTH,
	MOTION_GETUP,
	/*
	 * fishing: the cast, the wait, the catch and the pose after it, the
	 * rod and the line breaking, a monster, giving up, the pose after
	 * the rod breaks, and the fight
	 */
	MOTION_FISH_CAST,
	MOTION_FISH_WAIT,
	MOTION_FISH_CATCH,
	MOTION_FISH_DONE,
	MOTION_ROD_BREAK,
	MOTION_LINE_BREAK,
	MOTION_FISH_MONSTER,
	MOTION_FISH_STOP,
	MOTION_FISH_BROKEN,
	MOTION_FIGHT,
	MOTION_FIGHT2,
	MOTION_FIGHT3,
	MOTIONS
};

/*
 * The emotes' motions (emote.c) come after the fixed ones: MOTIONS and
 * on, each named in motion.c's table. A file that lacks one is drawn in
 * its idle.
 */
#define MOTION_NAMED MOTIONS

/* The id of the emote motion with a name (4 bytes: 3 letters, 0), or -1. */
int motion_named(const char *name);

/*
 * Where a motion is in a file's table of count entries, stride bytes
 * apart, each starting with its 4-byte name: -1 when it is not there.
 */
int motion_find(const uint8_t *table, int count, int stride, int motion);

#endif
