/* SPDX-License-Identifier: MIT */
/*
 * Talking to NPCs on the DS. An event the server begins runs its script
 * (3DS event.c and talk.c). Its lines show in the top screen's talk window
 * (hud.h), and A goes on. Its choices take the bottom screen's tab: the
 * D-pad, A and touches pick one, B cancels. Text it asks for is typed on
 * the keyboard of chat. Its cutscenes are cutscene.h's. NPC lines outside
 * events show in the talk window and the log.
 */
#ifndef XINDS_DIALOG_H
#define XINDS_DIALOG_H

#include <stdbool.h>
#include <stdint.h>

struct xi_zone;

/* the names events read: zones, and items counted ("fire crystals") */
void dialog_init(void);
/* a zone's name, "" for one we do not have */
const char *dialog_zone_name(int zone);
/* a zone entered: its scripts and lines opened */
void dialog_zone(int zone);
/* each frame: an event begun or run, and what NPCs said */
void dialog_poll(struct xi_zone *z);
/* an event shows a line or asks something */
bool dialog_open(void);
/* it shows a line, which leaves the bottom screen's tab up */
bool dialog_reading(void);
/* it asks for text, so the keyboard has the whole bottom screen */
bool dialog_typing(void);
/* the buttons while it does; returns down without those it took */
uint32_t dialog_input(uint32_t down, int touch_x, int touch_y);
/* the choices or the number asked for, in place of the tab */
void dialog_draw(void);
/* an item this event's text named in text, or 0 */
uint16_t dialog_item_in(const char *text);
/* true while a line is read that names an item the tab can describe */
bool dialog_item_shown(void);

#endif
