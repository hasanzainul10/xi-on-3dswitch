/* SPDX-License-Identifier: MIT */
#ifndef XINDS_NPC_H
#define XINDS_NPC_H

#include <stdbool.h>
#include <stdint.h>

/* Loads a zone's npcs.bin from tools/npcpack_nds.py. 0 on success. */
int npc_open(const char *dir);

/*
 * Puts the NPCs in view of a screen whose top left is map pixel (x, y)
 * into OAM. remask redraws every sprite's mask against the map, after
 * chunks load or a roof is hidden.
 */
void npc_draw(int x, int y, bool remask);

/*
 * Shows a player this frame, at a place (1/256 yalm) and facing yaw
 * (radians, the game's: 0 east), drawn as race (1 to 8) in plain clothes.
 * Call it before npc_draw, each frame.
 */
void npc_add_player(const int32_t pos[3], float yaw, int race);

/* The name of the NPC whose feet are nearest map pixel (x, y), or NULL. */
const char *npc_near(int x, int y, int reach);

#endif
