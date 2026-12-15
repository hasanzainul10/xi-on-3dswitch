/* SPDX-License-Identifier: MIT */
/*
 * Joining a Wi-Fi network. The console's own saved connection is tried
 * when nothing was chosen here; the page lists what is in range and
 * takes the key, for a console that has none saved or a new place.
 */
#ifndef XINDS_WIFI_H
#define XINDS_WIFI_H

#include <stdbool.h>
#include <stddef.h>

/*
 * Starts Wi-Fi and joins the network chosen on the page last time
 * (wifi.txt), else the console's saved one. True once joined; false with
 * the reason in err.
 */
bool wifi_connect(char *err, size_t errn);

/* Asks to join the same network again, as a dropped link needs. */
void wifi_rejoin(void);

/* The page: networks in range, the key if needed. True once joined. */
bool wifi_page(void);

/* The address we were given, as text. */
const char *wifi_address(void);

#endif
