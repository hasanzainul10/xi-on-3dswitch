/* SPDX-License-Identifier: MIT */
/*
 * Spell, ability and hit effects (tools/vfx_nds.py's fx.pak): pictures
 * of the PC's own, played between a caster and a target. Their glow is
 * added to the map below it; their dark parts are drawn as they are.
 */
#ifndef XINDS_FX_H
#define XINDS_FX_H

#include <stdbool.h>
#include <stdint.h>

#include "../../3ds/net/xinet.h"

/*
 * Plays effect n (an action's animation) from the caster at one map
 * pixel to the target at another, with its recorded sounds. Ids that
 * are not 0 are followed in the zone as they move.
 */
void fx_play(int n, uint32_t caster, uint32_t target, int cx, int cy, int tx,
	     int ty);

/*
 * Moves the effects on and puts their cells in OAM, the map's view at x,
 * y: once a frame, after the characters.
 */
void fx_draw(const struct xi_zone *z, int x, int y);

/* Whether an effect is playing. */
bool fx_playing(void);

/* Writes the effects' cells and palettes for a 3D map, in the vblank. */
void fx_vblank(void);

#endif
