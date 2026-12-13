/* SPDX-License-Identifier: MIT */
/*
 * The top screen's HUD, drawn as sprites over the map: names and the
 * target's HP over heads, the cast bar, the newest log lines and
 * the cross bar's four slots. Our own HP, MP and TP are the bottom
 * screen's (party.c). Colours are 0xRRGGBBAA, shown as the nearest of
 * the HUD's palette.
 */
#ifndef XINDS_HUD_H
#define XINDS_HUD_H

#include <stdbool.h>
#include <stdint.h>

/* bank G mapped as sprite memory, and the HUD's palette (OBJ 15) */
void hud_init(void);
/* the cast bar; what NULL hides it */
void hud_cast(const char *what, int percent);
/* a line at the bottom of the log, the older moving up; they fade */
void hud_log(const char *line, uint32_t colour);
/*
 * the cross bar's slots, up, left, right and down, under the cast bar:
 * at the left for L's, at the right (right true) for R's. names NULL
 * hides them. A slot not ready is grey.
 */
void hud_slots(const char *const names[4], const bool ready[4], bool right);
/* how many names show over heads at once */
#define HUD_LABELS 8
/*
 * name tag k: a name in white with its HP bar (hpp -1 for none) under
 * it, over screen pixel x, y; name NULL hides it
 */
void hud_label(int k, const char *name, int hpp, int x, int y);
/* the HUD's OAM entries, once a frame after npc_draw() */
void hud_draw(void);
/* the lines changed since the last vertical blank, into VRAM */
void hud_vblank(void);

#endif
