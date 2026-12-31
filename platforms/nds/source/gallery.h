/* SPDX-License-Identifier: MIT */
/*
 * The pictures photo mode took, a page of the menu: the list on the bottom
 * screen, and the one at the cursor over the whole top screen.
 */
#ifndef XINDS_GALLERY_H
#define XINDS_GALLERY_H

#include <stdbool.h>
#include <stdint.h>

/* Lists the photos folder. False, with a chat line, when the map is 2D. */
bool gallery_open(void);
bool gallery_shown(void);
void gallery_close(void);
/* the buttons and a touch; B closes it */
void gallery_input(uint32_t down, int touch_y);
void gallery_draw(void);

/*
 * Call once a frame in the vertical blank. ok is whether the top screen
 * is free for a picture. While true, the picture has bank D, and the hooks
 * that copy to it must wait.
 */
bool gallery_vblank(bool ok);
/* Reads some of the picture at the cursor from the card, once a frame. */
void gallery_work(void);
/* Gives bank D back to the 3D engine: call it before a map opens. */
void gallery_release(void);

#endif
