/* SPDX-License-Identifier: MIT */
/*
 * The top screen's HUD, drawn as sprites over the map: our HP, MP and
 * TP, the target's window, the cast bar, the newest log lines, the
 * cross bar's four slots and the target's name over its head. Colours
 * are 0xRRGGBBAA, shown as the nearest of the HUD's palette.
 */
#ifndef XINDS_HUD_H
#define XINDS_HUD_H

#include <stdbool.h>
#include <stdint.h>

/* bank G mapped as sprite memory, and the HUD's palette (OBJ 15) */
void hud_init(void);
/* our name and stats: hp and mp as numbers, their bars in percent */
void hud_me(const char *name, int hp, int hpp, int mp, int mpp, int tp);
/* the target's window; name NULL hides it */
void hud_target(const char *name, int hpp, uint32_t colour);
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
/* a name with its middle at screen pixel x, y; name NULL hides it */
void hud_label(const char *name, int x, int y);
/* the HUD's OAM entries, once a frame after npc_draw() */
void hud_draw(void);
/* the lines changed since the last vertical blank, into VRAM */
void hud_vblank(void);

#endif
