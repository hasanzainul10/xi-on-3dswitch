/* SPDX-License-Identifier: MIT */
/* See icons.h. */
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nds.h>

#include "../../3ds/fartable.h"
#include "data.h"
#include "icons.h"
#include "page.h"

/* the file's icons are RGBA4, in the PICA200's 8 by 8 tiles */
#define ICON_BYTES (ICON_PX * ICON_PX * 2)

/* its index stays on the card: in RAM it would take 88 KB the map needs */
static struct far_table icons;

void icons_init(void)
{
	char path[64];
	u8 head[16];
	u32 px;

	snprintf(path, sizeof(path), "%s/item_icons.bin", data_dir());
	if (!far_open(&icons, path, head, sizeof(head))) {
		log_line("%s: not read, errno %d\n", path, errno);
		return;
	}
	icons.row = 4;
	memcpy(&px, head + 12, 4);
	if (memcmp(head, "XI3C0001", 8) || px != ICON_PX) {
		log_line("%s: not an icon file\n", path);
		far_close(&icons);
		return;
	}
	log_line("%s: %lu icons\n", path, (unsigned long)icons.n);
}

static int morton(int x, int y)
{
	return (x & 1) | (y & 1) << 1 | (x & 2) << 1 | (y & 2) << 2 |
	       (x & 4) << 2 | (y & 4) << 3;
}

/* the texel at x, y (top row 0): the file keeps rows bottom first */
static u16 texel(const u16 *t, int x, int y)
{
	int yb = ICON_PX - 1 - y;

	return t[((yb / 8) * 2 + x / 8) * 64 + morton(x & 7, yb & 7)];
}

bool icon_read(uint16_t item, uint16_t *px)
{
	u16 buf[ICON_PX * ICON_PX];
	u8 row[16];
	int place;

	if (!item || item == 0xFFFF)
		return false;
	place = far_row(&icons, item, row);
	if (place < 0 ||
	    far_read(&icons, 16 + 4 * icons.n + (u32)place * ICON_BYTES, buf,
		     ICON_BYTES) != ICON_BYTES)
		return false;
	for (int y = 0; y < ICON_PX; y++)
		for (int x = 0; x < ICON_PX; x++)
			px[y * ICON_PX + x] = texel(buf, x, y);
	return true;
}
