/* SPDX-License-Identifier: MIT */
/*
 * The page before the game: the sign-in profiles (profile.h), as on the
 * 3DS. A signs in with one, Y edits it, X twice forgets it, and New
 * profile types a server, a user and a password in on the touch screen.
 * Then the character.
 */
#ifndef XINDS_SIGNIN_H
#define XINDS_SIGNIN_H

#include <stdbool.h>

/*
 * Signs in with the only profile, when there is one with a password,
 * without the page. True once a character is in its zone; *tried says
 * whether it signed in at all.
 */
bool signin_saved(bool *tried);

/*
 * Runs the page, showing why (or NULL) as its first message. True once a
 * character is in its zone (net_zone() has it), false if the player chose
 * to look around with no server.
 */
bool signin_run(const char *why);

#endif
