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

/* Takes what the server sent. False once the zone has ended. */
bool net_poll(void);

/* Our character's race, 1 to 8. */
int net_race(void);

#endif
