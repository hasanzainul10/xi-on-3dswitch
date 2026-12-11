/* SPDX-License-Identifier: MIT */
/*
 * The data folder's packs (tools/cardpack_nds.py): a folder's files kept
 * in one file, <folder>.pak, beside it. A card's FAT finds a name by
 * reading its folder through, which on a DSi's card is slow for folders
 * of hundreds of files; a pack finds it in its index, kept in memory.
 */
#ifndef XINDS_PAK_H
#define XINDS_PAK_H

#include <stddef.h>
#include <stdint.h>

/*
 * The file at path, read whole into the heap: from its folder's pack if
 * there is one, else from the folder. NULL when it is not there.
 */
uint8_t *card_read(const char *path, size_t *len);

#endif
