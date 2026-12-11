/* SPDX-License-Identifier: MIT */
/*
 * Room kept on the heap for what needs a large block now and then: an
 * event's script blocks (up to about 54 KB each), a game map's file. On
 * a DS's 4 MB the sprite and gear caches fill the rest.
 */
#ifndef XINDS_RESERVE_H
#define XINDS_RESERVE_H

#include <stdbool.h>
#include <stddef.h>

#define RESERVE (96 * 1024)

/* the block taken (keep true), or freed for others to allocate */
void reserve_keep(bool keep);
/* the block while it is kept, RESERVE bytes, or NULL */
void *reserve_block(void);

#endif
