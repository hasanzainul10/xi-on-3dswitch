/* SPDX-License-Identifier: MIT */
#ifndef XINDS_GEAR_H
#define XINDS_GEAR_H

#include <stdbool.h>
#include <stdint.h>

/*
 * A character put together from layers: its race, face and armour. The
 * layers are tools/gearpack_nds.py's g/ folder, in the data folder.
 */
struct gear_look {
	uint8_t race, face;
	uint16_t armour[5]; /* head, body, hands, legs, feet models */
};

/* Whether every layer of a look is there. */
/* each frame, first: the frame's budget of files read from the card */
void gear_frame(void);
/*
 * Whether a file may still be read from the card this frame: the first
 * may, the rest while the frame's time for reading lasts (sprites share
 * it)
 */
bool gear_may_load(void);
bool gear_ready(const struct gear_look *look);

/*
 * Puts a look together in a motion's (motion.h) frame and a drawn
 * facing (0 s to 4 n) as 64 x 64 8-bit colour indexes, row by row, and
 * its 256 colours (BGR555, 0 unused). Each slot has 15 colours of its
 * own; a pixel just outside the character is its neighbour's colour plus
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
