/* SPDX-License-Identifier: MIT */
/*
 * What an event script (3DS event.c) does besides talking: its cutscenes'
 * cameras, fades and sounds (tools/cutscenes3ds.py's zones/cut<n>.bin),
 * and the actors it puts on marks, turns, hides and shows. Emotes and
 * other motions are left out, as the sprites have none for them.
 */
#ifndef XINDS_CUTSCENE_H
#define XINDS_CUTSCENE_H

#include <stdbool.h>
#include <stdint.h>

struct xi_zone;

/* A zone left: its actors and cutscene are forgotten. */
void cutscene_reset(void);
/* Each frame, after dialog_poll(). dt is in seconds. */
void cutscene_poll(struct xi_zone *z, float dt);
/* An event runs, so we stay where it has us. */
bool cutscene_running(void);
/* The event has a scene: a camera path, or another area's map. */
bool cutscene_filmed(void);
/* How faded the 3D screen is: below 0 to black, above 0 to white, to 16. */
int cutscene_fade(void);
/* The event hides actor id. */
bool cutscene_hides(uint32_t id);
/* the area a scene shows, or 0 when it is our own zone's */
int cutscene_area(void);
/* The event shows actor id, which the server hides. */
bool cutscene_shows(uint32_t id);

#endif
