/* SPDX-License-Identifier: MIT */
/* See icons.h. */
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nds.h>

#include "data.h"
#include "icons.h"
#include "page.h"

/* the file's icons are RGBA4, in the PICA200's 8 by 8 tiles */
#define ICON_BYTES (ICON_PX * ICON_PX * 2)

/* the file is opened only to read an icon, as the DS can hold few open */
static char path[64];
static u16 *index_of;
static u32 count;

void icons_init(void)
{
	FILE *file;
	u8 head[16];
	u32 px;

	snprintf(path, sizeof(path), "%s/item_icons.bin", data_dir());
	const char *step = "open";

	file = fopen(path, "rb");
	if (!file)
		goto fail;
	step = "head";
	if (fread(head, 1, 16, file) != 16 || memcmp(head, "XI3C0001", 8))
		goto fail;
	memcpy(&count, head + 8, 4);
	memcpy(&px, head + 12, 4);
	step = "heap";
	index_of = px == ICON_PX ? malloc(4 * (size_t)count) : NULL;
	if (!index_of)
		goto fail;
	step = "index";
	if (fread(index_of, 4, count, file) != count)
		goto fail;
	fclose(file);
	log_line("%s: %lu icons\n", path, (unsigned long)count);
	return;
fail:
	log_line("%s: not read at %s, errno %d\n", path, step, errno);
	free(index_of);
	index_of = NULL;
	count = 0;
	if (file)
		fclose(file);
}

/* where item's icon is among the file's, or -1 (index: 2 words each) */
static int place_of(u16 item)
{
	u32 lo = 0, hi = count;

	while (lo < hi) {
		u32 mid = (lo + hi) / 2;
		u16 number = index_of[2 * mid];

		if (number == item)
			return (int)mid;
		if (number < item)
			lo = mid + 1;
		else
			hi = mid;
	}
	return -1;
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
	int place = count && item && item != 0xFFFF ? place_of(item) : -1;
	FILE *file;
	bool read;

	if (place < 0)
		return false;
	file = fopen(path, "rb");
	read = file &&
	       !fseek(file, 16 + 4 * (long)count + (long)place * ICON_BYTES,
		      SEEK_SET) &&
	       fread(buf, 1, ICON_BYTES, file) == ICON_BYTES;
	if (file)
		fclose(file);
	if (!read)
		return false;
	for (int y = 0; y < ICON_PX; y++)
		for (int x = 0; x < ICON_PX; x++)
			px[y * ICON_PX + x] = texel(buf, x, y);
	return true;
}
