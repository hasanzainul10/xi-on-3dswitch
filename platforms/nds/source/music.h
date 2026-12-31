/* SPDX-License-Identifier: MIT */
/*
 * The zone's music, streamed from the card (tools/music_nds.py): a DSi
 * plays music/<n>.xmu, 22050 Hz stereo, a DS music_ds/, 16384 Hz mono.
 */
#ifndef XINDS_MUSIC_H
#define XINDS_MUSIC_H

#include <stdbool.h>
#include <stdint.h>

#include "../../3ds/net/xinet.h"

/* Starts the sound system, once. */
void music_init(void);

/* Plays track n, from its start; 0 stops. The one playing goes on. */
void music_play(int n);

/*
 * The track for what goes on in the zone: dead, fighting with a party
 * or alone, or the day's or the night's, as the server named them.
 */
void music_pick(const struct xi_zone *z, bool dead);

/* Reads and decodes what the stream will want next: once a frame. */
void music_frame(void);

/* Feeds the stream from the ring: call from the vblank interrupt. */
void music_irq(void);

/*
 * The frames of music the stream wanted and did not have since the last
 * call: a gap heard, as when the card or a zone's loading held it up.
 */
uint32_t music_short(void);

/* the timer ticks reading and decoding took since the last call */
void music_took(uint32_t *reading, uint32_t *decoding);

#endif
