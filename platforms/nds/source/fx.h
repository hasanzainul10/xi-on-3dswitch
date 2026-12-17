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
 * Plays effect n (an action's animation) from the caster to the target,
 * with its recorded sounds. Ids that are not 0 are followed in the zone
 * as they move; from and to (1/256 yalm, or NULL) are the places used
 * for an id that is 0 or not seen.
 */
void fx_play(int n, uint32_t caster, uint32_t target, const int32_t from[3],
	     const int32_t to[3]);

/*
 * Moves the effects on and puts their cells in OAM, the map's view at x,
 * y: once a frame, after the characters.
 */
void fx_draw(const struct xi_zone *z, int x, int y);

/* Whether an effect is playing. */
bool fx_playing(void);

/* Writes the effects' cells and palettes for a 3D map, in the vblank. */
void fx_vblank(void);
/* Sends every cell to video memory again. */
void fx_refresh(void);

#endif
