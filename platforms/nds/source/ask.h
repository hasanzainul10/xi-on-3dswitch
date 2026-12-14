/* SPDX-License-Identifier: MIT */
/*
 * One line asked for on the keyboard, for a page that needs a price, a
 * count or a name. It takes the whole bottom screen while it is open.
 */
#ifndef XINDS_ASK_H
#define XINDS_ASK_H

#include <stdbool.h>
#include <stdint.h>

enum ask_result { ASK_TYPING, ASK_SENT, ASK_DROPPED };

/* what is shown over the line; number starts on the digits */
void ask_open(const char *what, bool number);
bool ask_typing(void);
/* the line's state after this frame's buttons and touch */
enum ask_result ask_input(uint32_t down, int x, int y);
/* the line typed, as last sent */
const char *ask_text(void);
/* put away unsent, when something else takes the screen */
void ask_close(void);
void ask_draw(void);

#endif
