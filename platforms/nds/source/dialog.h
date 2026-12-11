/* SPDX-License-Identifier: MIT */
/*
 * Talking to NPCs on the DS. An event the server begins runs its script
 * (3DS event.c and talk.c), and its lines and choices take the bottom
 * screen's tab while it runs: A goes on, the D-pad, A and touches pick a
 * choice, B cancels one. Cutscene cameras are left out, so the map holds
 * still. NPC lines outside events go to the log.
 */
#ifndef XINDS_DIALOG_H
#define XINDS_DIALOG_H

#include <stdbool.h>
#include <stdint.h>

struct xi_zone;

/* the names events read: zones, and items counted ("fire crystals") */
void dialog_init(void);
/* a zone entered: its scripts and lines opened */
void dialog_zone(int zone);
/* each frame: an event begun or run, and what NPCs said */
void dialog_poll(struct xi_zone *z);
/* an event shows a line or asks something */
bool dialog_open(void);
/* the buttons while it does; returns down without those it took */
uint32_t dialog_input(uint32_t down, int touch_y);
/* the line or the choices, in place of the tab */
void dialog_draw(void);

#endif
