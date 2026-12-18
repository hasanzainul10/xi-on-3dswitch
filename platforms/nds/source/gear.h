/* SPDX-License-Identifier: MIT */
#ifndef XINDS_GEAR_H
#define XINDS_GEAR_H

#include <stdbool.h>
#include <stdint.h>

/*
 * A character put together from layers: its race, face and armour, and
 * its weapons while it fights or shoots, or the chocobo it rides. The
 * layers are
 * tools/gearpack_nds.py's g/ folder, in the data folder. Zero the whole of
 * one before filling it, as two are compared byte by byte.
 */
/* gear_look's work */
enum { GEAR_CRAFT = 1, GEAR_FISH, GEAR_EMOTE };

struct gear_look {
	uint8_t race, face;
	/* the battle kind it holds (gear_kind()); 0 out of battle */
	uint8_t kind;
	/* its ranged weapon's class (gear_shot()) while shooting, else 0 */
	uint8_t shot;
	/* 1 on a mount, drawn without weapons; kind and shot are then 0 */
	uint8_t ride;
	/* the mount's number; 0 is the chocobo (the 0x0AE list's numbers) */
	uint8_t mount;
	/* GEAR_CRAFT, GEAR_FISH or GEAR_EMOTE while at it, else 0 */
	uint8_t work;
	/* the emote (motion.h, from MOTION_NAMED) while GEAR_EMOTE */
	uint8_t emote;
	uint16_t armour[5]; /* head, body, hands, legs, feet models */
	/* main hand, off hand and ranged, drawn fighting or shooting */
	uint16_t weapon[3];
};

/*
 * The battle kind of a main-hand model on a race (tools/gear3ds.py's
 * battle/<race>.xk, a byte a model; model 0, none, is hand to hand),
 * or -1 when it is not known.
 */
int gear_kind(int race, uint16_t main);

/*
 * The class of a ranged model on a race (g/<race>/shot.tab, a byte a
 * model; model 0 is a thrown thing), 0 when it cannot be shot or is not
 * known.
 */
int gear_shot(int race, uint16_t ranged);

/* files read from the card and looks let go, since last asked */
void gear_counts(int *reads, int *dropped);

/* each frame, first: the frame's budget of files read from the card */
void gear_frame(void);
/*
 * Whether a file may still be read from the card this frame: the first
 * may, the rest while the frame's time for reading lasts (sprites share
 * it)
 */
bool gear_may_load(void);
/*
 * Whether every layer of a look is there. A weapon without a layer for
 * the kind is left out.
 */
bool gear_ready(const struct gear_look *look);

/*
 * Puts a look together in a motion's (motion.h) frame and a drawn
 * facing (0 s to 4 n) as 64 x 64 8-bit colour indexes, row by row, and
 * its 256 colours (BGR555, 0 unused). Each slot has 15 colours of its
 * own, eight slots at most;
 * a pixel just outside the character is its neighbour's colour plus
 * GEAR_SHADE, a darker one. False when a layer is missing.
 */
#define GEAR_SHADE 128
bool gear_draw(const struct gear_look *look, int motion, int frame, int facing,
	       uint8_t *pix, uint16_t *pal);

/* A motion's frames for a race's layers, 0 when there are none. */
int gear_frames(const struct gear_look *look, int motion);

/* How long one cycle of a motion takes, in ms: 0 when there is none. */
int gear_cycle_ms(const struct gear_look *look, int motion);

#endif
