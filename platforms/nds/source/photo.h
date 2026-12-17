/*
 * Photo mode: the 3D view without the interface, saved as a BMP in the
 * card's photos folder.
 */
#ifndef XI_NDS_PHOTO_H
#define XI_NDS_PHOTO_H

#include <stdbool.h>
#include <stdint.h>

/* Starts photo mode. False, with a chat line, when the map is not 3D. */
bool photo_enter(void);
/* True from photo_enter() until B. */
bool photo_active(void);
/* True while a picture is being taken: the view must not move. */
bool photo_busy(void);
/* Takes the keys in photo mode: A takes a picture, B leaves. */
void photo_keys(uint32_t *held, uint32_t *down);
/* Call once a frame in the vertical blank, after the textures' hooks. */
void photo_vblank(void);

#endif
