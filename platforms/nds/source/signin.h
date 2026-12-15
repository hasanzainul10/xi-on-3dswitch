/* SPDX-License-Identifier: MIT */
/*
 * The page before the game: the server, the user and the password typed
 * on the touch screen, then the character. It is how a player with no
 * login.txt, or one that fails, gets in.
 */
#ifndef XINDS_SIGNIN_H
#define XINDS_SIGNIN_H

#include <stdbool.h>

/*
 * Runs the page, showing why (or NULL) as its first message. True once a
 * character is in its zone (net_zone() has it), false if the player chose
 * to look around with no server.
 */
bool signin_run(const char *why);

#endif
