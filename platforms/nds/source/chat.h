/* SPDX-License-Identifier: MIT */
/*
 * Chat on the DS: the server's lines into the log (the 3DS's
 * chatlog.c), the Log tab, and our own lines typed on the keyboard
 * (keys.h). A touch on the Log tab opens it. L and R pick where the line
 * goes, Send says it and B puts the keyboard away.
 */
#ifndef XINDS_CHAT_H
#define XINDS_CHAT_H

#include <stdbool.h>
#include <stdint.h>

struct xi_zone;

/* the lines the server sent since the last call, into the log */
void chat_poll(struct xi_zone *z);
/* the keyboard has the whole bottom screen */
bool chat_typing(void);
/* the keyboard opened on a tell to name */
void chat_open_tell(const char *name);
/* the keyboard put away, the line dropped */
void chat_close(void);
/*
 * A line said: kind as xi_zone_say's, 3 a tell to to. It shows in the
 * log, as the server does not send our own lines back.
 */
void chat_say(struct xi_zone *z, int kind, const char *to,
	      const char *line);
/*
 * A touch at pixel touch_x, touch_y of the Log tab opens the keyboard,
 * and the keys work it while it is open. z is NULL offline, where our
 * lines only go to the log.
 */
void chat_input(struct xi_zone *z, uint32_t down, int touch_x, int touch_y);
/* the Log tab, or the keyboard */
void chat_draw(void);

#endif
