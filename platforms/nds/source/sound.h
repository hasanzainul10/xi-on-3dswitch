/* SPDX-License-Identifier: MIT */
/*
 * The game's sound effects (tools/sfx_nds.py's se.pak), played by the
 * DS's sound channels through maxmod, which music.c starts.
 */
#ifndef XINDS_SOUND_H
#define XINDS_SOUND_H

#include <stdint.h>

#include <maxmod9.h>

#include "../../3ds/net/xinet.h"

/* the menus' effects, as the game's (se 1 to 4) */
enum {
	SOUND_MOVE = 1, /* the cursor to another item */
	SOUND_CONFIRM, /* an item picked */
	SOUND_CANCEL, /* back, or a window shut */
	SOUND_ERROR, /* what cannot be done */
};

/* what a monster or player does that it is heard doing */
enum { SOUND_ATTACKS, SOUND_IS_HIT, SOUND_DIES };

/* Plays effect n at once. */
/* Fills in what maxmod's start-up needs for the effects. */
void sound_init(mm_ds_system *sys);

/*
 * Where sound_frame is (0 when it is not running), for the "stuck at"
 * text: 1 start, 2 reading a piece, 3 installing, 4 in the sound engine,
 * 5 after it, 6 starting a read, 7 the death scan.
 */
int sound_at(void);

void sound_play(uint32_t n);

/* Stops every effect and drops those waiting to play. */
void sound_silence(void);

/* Plays effect n ms from now. */
void sound_later(uint32_t n, uint32_t ms);

/*
 * The sounds entity id makes as it does something, if it is near enough
 * to hear: a monster's own cry (monster_sounds.bin), a player's voice
 * by race and face.
 */
void sound_heard(const struct xi_zone *z, uint32_t id, int action);

/*
 * Plays the sounds that are due, and those of anyone near who just
 * died: once a frame.
 */
void sound_frame(const struct xi_zone *z);

#endif
