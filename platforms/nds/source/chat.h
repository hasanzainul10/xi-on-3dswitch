/* SPDX-License-Identifier: MIT */
/*
 * Chat on the DS: the server's lines into the log (the 3DS's
 * chatlog.c), the Log tab, and our own lines typed on libnds's keyboard
 * on the bottom screen. A touch on the Log tab opens the keyboard. L
 * and R pick where the line goes, Enter says it and B puts the keyboard
 * away.
 */
#ifndef XINDS_CHAT_H
#define XINDS_CHAT_H

#include <stdbool.h>
#include <stdint.h>

struct xi_zone;

/* the keyboard set up beside the console, hidden */
void chat_init(void);
/* the lines the server sent since the last call, into the log */
void chat_poll(struct xi_zone *z);
bool chat_typing(void);
/*
 * A line said: kind as xi_zone_say's, 3 a tell to to. It shows in the
 * log, as the server does not send our own lines back.
 */
void chat_say(struct xi_zone *z, int kind, const char *to,
	      const char *line);
/* the console's rows the keyboard leaves to show: 24 while it is away */
int chat_rows(void);
/*
 * A touch at row touch_y of the Log tab opens the keyboard, and the keys
 * work it while it is open. z is NULL offline, where our lines only go
 * to the log.
 */
void chat_input(struct xi_zone *z, uint32_t down, int touch_y);
/* the Log tab, with the line being typed while the keyboard is open */
void chat_draw(void);

#endif
