/* SPDX-License-Identifier: MIT */
/*
 * The zone loading screen. The top screen goes black and the bottom one
 * shows the zone's name and a bar, from a zone change until the new zone
 * is open, we are in it, and the map near us has loaded.
 */
#ifndef XINDS_LOADING_H
#define XINDS_LOADING_H

#include <stdbool.h>

/* Starts the screen, or names the zone of one already showing (0: none). */
void loading_begin(int zone);
/*
 * One step of a zone's open done, of steps: moves the bar and keeps the
 * music fed, as the open takes several frames' time.
 */
void loading_step(int step, int steps);
/*
 * Once a frame. ready says the zone is open, we are in it and the map's
 * chunks near us are in. Ends the screen after some ready frames, or
 * after a time limit.
 */
void loading_tick(bool ready);
bool loading_shown(void);
/* Draws the bottom screen's part, in place of the tab. */
void loading_draw(void);
/* The top screen's darkening, 16 black to 0. */
int loading_dark(void);

#endif
