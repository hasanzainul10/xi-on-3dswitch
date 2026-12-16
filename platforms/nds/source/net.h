/* SPDX-License-Identifier: MIT */
#ifndef XINDS_NET_H
#define XINDS_NET_H

#include <stdbool.h>

#include "../../3ds/net/xinet.h"

/*
 * Whether there is a login file: sd:/xinds/login.txt, or login.txt in
 * NitroFS. Its four lines are the server's address, the user, the
 * password, and which character (0 for the first).
 */
bool net_configured(void);

/*
 * Connects to the access point the console's settings name, signs in
 * and enters the zone, printing how it goes. NULL on failure.
 */
struct xi_zone *net_start(void);

/*
 * The sign-in page's way in. The fields are 0 the server, 1 the user and
 * 2 the password: net_field() gives the text to edit and its size, and
 * stops the start's progress lines, which the page draws itself.
 */
char *net_field(int i, size_t *size);
/* Writes the fields to login.txt, for the next start. False if it can't. */
bool net_save(void);
/* Joins Wi-Fi and signs in, then lists the characters. False, with err. */
bool net_signin(char *err, size_t errn);
int net_characters(void);
/* A character's name, and its race in *race. */
const char *net_character(int i, int *race);
/* Enters the zone as character pick. False, with err. */
bool net_enter(int pick, char *err, size_t errn);

/* The zone net_start() or net_enter() began, or NULL. */
struct xi_zone *net_zone(void);

/* Takes what the server sent. False once the zone has ended. */
bool net_poll(void);
/*
 * Ends the zone as a logout the server has begun: net_poll says false
 * with the zone's logged_out set. The server still finishes its own
 * countdown.
 */
void net_leave(void);
/* Why the zone ended, after net_poll said false. */
const char *net_error(void);

/* Our character's race, 1 to 8. */
int net_race(void);

#endif
