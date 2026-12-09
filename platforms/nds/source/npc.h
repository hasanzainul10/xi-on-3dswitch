/* SPDX-License-Identifier: MIT */
#ifndef XINDS_NPC_H
#define XINDS_NPC_H

#include <stdbool.h>

/* Loads a zone's npcs.bin from tools/npcpack_nds.py. 0 on success. */
int npc_open(const char *dir);

/*
 * Puts the NPCs in view of a screen whose top left is map pixel (x, y)
 * into OAM. remask redraws every sprite's mask against the map, after
 * chunks load or a roof is hidden.
 */
void npc_draw(int x, int y, bool remask);

/* The name of the NPC whose feet are nearest map pixel (x, y), or NULL. */
const char *npc_near(int x, int y, int reach);

#endif
