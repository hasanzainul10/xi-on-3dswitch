/* SPDX-License-Identifier: MIT */
/*
 * Weather on the top screen with no polygons: rain, snow and dust as a
 * few hardware sprites, and lightning as a flash of the screen.
 */
#ifndef XINDS_WEATHER_H
#define XINDS_WEATHER_H

#include <stdbool.h>

#include <nds.h>

/* the OAM entries weather takes, after the HUD's and before the ghost's */
#define WEATHER_SPRITES 16
#define WEATHER_OAM (SPRITE_COUNT - 2 - WEATHER_SPRITES)

/* Reads the Config setting. */
void weather_init(void);
/*
 * Once a frame, after the HUD: moves and places the sprites for a
 * weather number (0x00A, 0x057). shown is false indoors and while
 * loading, which clears them.
 */
void weather_frame(int weather, bool shown);
/* The lightning's brightness this frame, 0 to 16. */
int weather_flash(void);
bool weather_on(void);
void weather_set_on(bool on);

#endif
