/* SPDX-License-Identifier: MIT */
/*
 * Targeting and battle on the DS. L or R tapped picks the next target
 * (3DS target.c), B lets it go, and A opens the command menu for it
 * (command.h). The battle's lines (3DS battletext.c) go to the log, and an
 * attack plays its actor's swing or shot.
 */
#ifndef XINDS_BATTLE_H
#define XINDS_BATTLE_H

#include <stdbool.h>
#include <stdint.h>

struct xi_zone;

/* the game's names and battle messages read from the data folder */
void battle_init(void);
/* the battle's news since the last call: lines, swings, a lost target */
void battle_poll(struct xi_zone *z);
/*
 * The buttons: down pressed this frame, held still down, up let go. The
 * cross bar's layer (crossbar_layer()) while L or R is held past a tap,
 * else 0.
 */
int battle_input(struct xi_zone *z, uint32_t down, uint32_t held,
		 uint32_t up);
/* a ranged attack on the monster targeted */
void battle_shoot(struct xi_zone *z);
/* fights the target (face it first), or stops */
void battle_attack(struct xi_zone *z, int on);
/* talks to the target */
void battle_talk(struct xi_zone *z);
/*
 * The swing or shot character id plays (motion.h), with its phase (0 to
 * 65535); -1 when it plays none.
 */
int battle_motion(uint32_t id, uint16_t *phase);
/* How long ms id has played its motion, 0 when it plays none. */
uint32_t battle_elapsed(uint32_t id);
/* Ends the motion id plays. */
void battle_stop(uint32_t id);

#endif
