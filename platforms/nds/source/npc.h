/* SPDX-License-Identifier: MIT */
#ifndef XINDS_NPC_H
#define XINDS_NPC_H

#include <stdbool.h>
#include <stdint.h>

#include "gear.h"
#include "motion.h"

/* the sprites of models: this plus the model's number */
#define NPC_MODEL 0x10000

/*
 * Loads a zone's npcs.bin from tools/npcpack_nds.py, in place of the
 * zone's open. 0 on success.
 */
int npc_open(const char *dir);

/* Whether the pack's own list of NPCs is drawn: offline it is. */
/*
 * On a 3D map, places the zone's listed NPCs again if the camera has
 * moved. npc_draw() faces those it draws.
 */
void npc_turned(void);

/*
 * The place of the zone's i-th listed NPC (1/256 yalm), for where the
 * offline viewer starts in a zone other than its own. False past the
 * last.
 */
bool npc_listed_place(int i, int32_t pos[3]);

void npc_show_listed(bool show);

/*
 * The sprite for a race (1 to 8) and Look (face, then the eight slots):
 * the pack's sprite of that race and Look, else the race's in plain
 * clothes, which is also what a NULL Look gets. -1 for none.
 */
int npc_sprite(int race, const uint16_t look[9]);

/* The sprite of a monster's or NPC's model; -1 for none. */
int npc_model_sprite(int model);

/*
 * Shows a character this frame: id names it from frame to frame, pos is
 * its place (1/256 yalm), yaw its facing (radians, the game's: 0 east).
 * It is put together from look's layers when they are all there, else
 * drawn as sprite (-1 for none), in a motion (motion.h) at phase (0 to
 * 65535 through its cycle). Call it before npc_draw, each frame.
 */
void npc_add(uint32_t id, const int32_t pos[3], float yaw, int sprite,
	     const struct gear_look *look, int motion, uint16_t phase,
	     const char *name);

/*
 * Puts the characters in view of a screen whose top left is map pixel
 * (x, y), zoom (256 for 1) screen pixels to a map pixel, into OAM.
 * remask draws every sprite against the map again, after chunks load or
 * a roof changes.
 */
void npc_draw(int x, int y, int zoom, bool remask);

/*
 * Copies the sprites' changed palettes to VRAM. Call it in the vertical
 * blank: the palettes are unseen while they are written.
 */
void npc_vblank(void);
/* Sends every character's textures to video memory again. */
void npc_refresh(void);

/*
 * How long one cycle of a sprite's motion takes at its own speed, in ms:
 * 0 when it has no such motion.
 */
int npc_cycle_ms(int sprite, int motion);

/*
 * What drawing the characters took since the last call: pictures drawn
 * again, how many of those dressed or not there, how many plain ones
 * were unpacked, and the system counter's ticks for it all.
 */
struct npc_work {
	uint32_t drawn, dressed, missing, unpacked, ticks;
};
struct npc_work npc_worked(void);

/*
 * Where a place in the zone shows on the top screen, for something with
 * no sprite, and its depth as map_project() gives it: false when it is
 * off the screen
 */
bool npc_at(const int32_t pos[3], int *sx, int *sy, int *depth);
/*
 * Where character id's head was at the last npc_draw(), the same way:
 * false when it was not drawn, or is so far off the screen that a name
 * over it would not show.
 */
bool npc_head(uint32_t id, int *sx, int *sy, int *depth);

/* The name of the character whose feet are nearest map pixel (x, y). */
const char *npc_near(int x, int y, int reach);

/*
 * The character (the player) whose pixels the map hides still show,
 * see-through, on top. 0 for none.
 */
void npc_ghost(uint32_t id);

/*
 * The VRAM of effect cell k (0 to NPC_FX_CELLS - 1): 64 x 64 in 16
 * colours, lent to fx.c. NULL past the last.
 */
#define NPC_FX_CELLS 6
uint16_t *npc_fx_cell(int k);

/* the OAM entries after the characters', for the effects' cells */
#define NPC_FX_OAM 24

/*
 * With a 3D map: where the effects' cells start in texture memory, after
 * the characters', and their two palettes in texture palette memory
 * (bytes)
 */
#define NPC_FX_TEX 0x78000
#define NPC_FX_PALETTE 0x1800
/* the same for the names over heads (hud.c), after the effects' */
#define NPC_NAME_TEX 0x7B000
#define NPC_NAME_PALETTE 0x1840

/*
 * On the 2D map: how much nearer each sprite row above the feet is, in
 * 1/256 of 1/16 yalm: tan(30 degrees), the camera's pitch, over 16
 * pixels a yalm, times 16; and how much nearer the floor gets each row
 * below them. The 3D map stands pictures up facing its camera.
 */
#define NPC_ROW_NEARER 148
#define NPC_FLOOR_NEARER 443

#endif
