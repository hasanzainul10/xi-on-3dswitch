/* SPDX-License-Identifier: MIT */
/*
 * The camera that follows our character. Drift and Stay let it walk
 * freely in a box about the middle of the screen and scroll when it
 * pushes past an edge; Drift then eases back to it once it stands
 * still. Centred keeps it in the middle, a little behind.
 */
#ifndef XINDS_CAMERA_H
#define XINDS_CAMERA_H

#include <stdbool.h>

enum camera_mode { CAMERA_DRIFT, CAMERA_STAY, CAMERA_CENTRED, CAMERAS };

/* The mode, from settings.txt (camera=drift, stay or centred). */
enum camera_mode camera_mode(void);

/* Sets the mode and saves it in settings.txt. */
void camera_set_mode(enum camera_mode mode);

/* The mode's name, as the settings and the menu show it. */
const char *camera_name(enum camera_mode mode);

/*
 * Whether a 3D map's camera swings round behind the character as it
 * walks (settings.txt's follow=on), or stays where it is turned.
 */
bool camera_follows(void);

/* Sets whether it follows, and saves it in settings.txt. */
void camera_set_follows(bool on);

/*
 * The Log tab's L3 and R3 buttons: the camera locked on the target (it
 * turns to face it), and the view from the character's eyes.
 */
bool camera_locked(void);
void camera_set_locked(bool on);
bool camera_first(void);
void camera_set_first(bool on);

/* Puts the camera on the character at map pixel cx, cy at once. */
void camera_snap(int cx, int cy);

/*
 * Moves the camera after the character at map pixel cx, cy, which
 * walked (moving) or not, dt seconds on: the map pixel the camera is
 * on in *x, *y.
 */
void camera_follow(int cx, int cy, bool moving, float dt, int *x, int *y);

#endif
