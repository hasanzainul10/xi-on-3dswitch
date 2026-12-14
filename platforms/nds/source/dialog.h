/* SPDX-License-Identifier: MIT */
/*
 * Talking to NPCs on the DS. An event the server begins runs its script
 * (3DS event.c and talk.c). Its lines show in the top screen's talk window
 * (hud.h), and A goes on. Its choices take the bottom screen's tab: the
 * D-pad, A and touches pick one, B cancels. Cutscene cameras are left out,
 * so the map holds still. NPC lines outside events show in the talk window
 * and the log.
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
/* it shows a line, which leaves the bottom screen's tab up */
bool dialog_reading(void);
/* the buttons while it does; returns down without those it took */
uint32_t dialog_input(uint32_t down, int touch_y);
/* the choices or the number asked for, in place of the tab */
void dialog_draw(void);

#endif
