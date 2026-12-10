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
	/* the three swings, played once each */
	MOTION_ATTACK0,
	MOTION_ATTACK1,
	MOTION_ATTACK2,
	MOTIONS
};

/*
 * Where a motion is in a file's table of count entries, stride bytes
 * apart, each starting with its 4-byte name: -1 when it is not there.
 */
int motion_find(const uint8_t *table, int count, int stride, int motion);

#endif
