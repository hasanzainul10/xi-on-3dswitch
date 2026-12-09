// SPDX-License-Identifier: MIT
/*
 * The map of a zone, from tools/mappack_nds.py, on two 512 x 512 8-bit
 * bitmap backgrounds that wrap. Chunks are 256 x 256, so four fit in
 * each, and the chunk at (col, row) always goes to slot (col & 1,
 * row & 1). The screen is smaller than a chunk, so the four slots always
 * hold every chunk in view.
 *
 * The depths, and the roofs' pixels and numbers, stay in main RAM. The
 * sprites are masked against the depths. A hidden roof is blended over
 * the map inside window 0, which is set to the roof's bounding box, so
 * the floors under it show through.
 */
#include <math.h>
#include <sys/param.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nds.h>

#include "lz11.h"
#include "map.h"

#define CHUNK 256
#define AREA (CHUNK * CHUNK)
#define NONE 0xFFFF
#define MAX_ROOFS 255

struct slot {
	int col, row;
	bool loaded, roofs;
	int32_t near, roof_near;
	uint16_t nroofs;
	uint16_t ids[MAX_ROOFS];
	uint16_t depth[AREA];
	uint8_t roof_pix[AREA];
	uint8_t roof_num[AREA];
	uint16_t roof_depth[AREA];
};

static struct slot slots[4];
static char folder[64];
static int scale;
static int16_t axes[9];
static int32_t origin[2];
static int16_t c0, r0, cols, rows;
static uint8_t *present;
static int hidden;
static int bg_map, bg_roof;
static int view_x, view_y, view_zoom = 256;
/* what map_vblank() writes: window 0, the blending, the backgrounds' scale */
static struct {
	int left, top, right, bottom;
	uint16_t blend;
	int16_t step;
	int32_t x, y;
} next;

/* The hidden roof's bounding box in map pixels, found when it changes. */
static int box[4];
static bool box_stale;

/* The hidden roof's weight, of 16, against the map's 16 - ROOF_ALPHA. */
#define ROOF_ALPHA 6
#define ROOF_BLEND \
	(BLEND_ALPHA | BLEND_SRC_BG3 | BLEND_DST_BG2 | BLEND_DST_BACKDROP)

static void *read_file(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	void *data;

	if (!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	*len = ftell(f);
	fseek(f, 0, SEEK_SET);
	data = malloc(*len);
	if (data && fread(data, 1, *len, f) != *len) {
		free(data);
		data = NULL;
	}
	fclose(f);
	return data;
}

static int u16_at(const uint8_t *p)
{
	return p[0] | p[1] << 8;
}

static int32_t s32_at(const uint8_t *p)
{
	return (int32_t)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24);
}

int map_open(const char *dir)
{
	char path[96];
	size_t len;
	uint8_t *data;
	int i, cells;

	snprintf(folder, sizeof(folder), "%s", dir);
	snprintf(path, sizeof(path), "%s/map.bin", dir);
	data = read_file(path, &len);
	if (!data || len < 554 || memcmp(data, "XNM1", 4))
		return -1;
	scale = u16_at(data + 4);
	for (i = 0; i < 9; i++)
		axes[i] = (int16_t)u16_at(data + 6 + 2 * i);
	origin[0] = s32_at(data + 24);
	origin[1] = s32_at(data + 28);
	c0 = (int16_t)u16_at(data + 32);
	r0 = (int16_t)u16_at(data + 34);
	cols = (int16_t)u16_at(data + 36);
	rows = (int16_t)u16_at(data + 38);
	cells = cols * rows;
	if (len < 554 + (size_t)cells)
		return -1;
	for (i = 0; i < 256; i++)
		BG_PALETTE[i] = u16_at(data + 42 + 2 * i);
	BG_PALETTE[0] = 0;
	present = malloc(cells);
	memcpy(present, data + 554, cells);
	free(data);

	bg_map = bgInit(2, BgType_Bmp8, BgSize_B8_512x512, 0, 0);
	bg_roof = bgInit(3, BgType_Bmp8, BgSize_B8_512x512, 16, 0);
	bgWrapOn(bg_map);
	bgWrapOn(bg_roof);
	next.step = 256;
	bgSetPriority(bg_map, 3);
	bgSetPriority(bg_roof, 2);
	REG_BLDALPHA = ROOF_ALPHA | (16 - ROOF_ALPHA) << 8;
	REG_BLDCNT = 0;
	/* Blending inside window 0 only, everything shown everywhere. */
	REG_WININ = 0x3F;
	REG_WINOUT = 0x1F;
	windowEnable(WINDOW_0);
	for (i = 0; i < 4; i++)
		slots[i].col = slots[i].row = INT32_MIN;
	return 0;
}

static bool there(int col, int row)
{
	col -= c0;
	row -= r0;
	return col >= 0 && row >= 0 && col < cols && row < rows &&
	       present[row * cols + col];
}

/* The u16 of a slot's first pixel in a 512 x 512 bitmap. */
static uint16_t *slot_vram(int bg, int col, int row)
{
	return bgGetGfxPtr(bg) + (row & 1) * CHUNK * 256 + (col & 1) * 128;
}

static void put_pixels(int bg, int col, int row, const uint8_t *pix)
{
	uint16_t *dst = slot_vram(bg, col, row);
	int x, y;

	for (y = 0; y < CHUNK; y++, dst += 256, pix += CHUNK) {
		for (x = 0; x < CHUNK / 2; x++)
			dst[x] = pix[2 * x] | pix[2 * x + 1] << 8;
	}
}

static void clear_pixels(int bg, int col, int row)
{
	uint16_t *dst = slot_vram(bg, col, row);
	int y;

	for (y = 0; y < CHUNK; y++, dst += 256)
		memset(dst, 0, CHUNK);
}

static void find_box(void)
{
	int i, j, x, y;

	box[0] = box[1] = INT32_MAX;
	box[2] = box[3] = INT32_MIN;
	box_stale = false;
	for (i = 0; hidden && i < 4; i++) {
		struct slot *s = &slots[i];
		const uint8_t *num = s->roof_num;
		int k = 0;

		if (!s->loaded || !s->roofs)
			continue;
		for (j = 0; j < s->nroofs; j++) {
			if (s->ids[j] == hidden)
				k = j + 1;
		}
		if (!k)
			continue;
		for (y = 0; y < CHUNK; y++, num += CHUNK) {
			for (x = 0; x < CHUNK; x++) {
				if (num[x] != k)
					continue;
				box[0] = MIN(box[0], s->col * CHUNK + x);
				box[1] = MIN(box[1], s->row * CHUNK + y);
				box[2] = MAX(box[2], s->col * CHUNK + x + 1);
				box[3] = MAX(box[3], s->row * CHUNK + y + 1);
			}
		}
	}
}

/* A map pixel's place on screen, along one axis, at the view's zoom. */
static int on_screen(int at, int view)
{
	return (at - view) * view_zoom >> 8;
}

/* Sets window 0 to the hidden roof's box on screen. */
static void update_window(void)
{
	int x0, y0, x1, y1;

	if (box_stale)
		find_box();
	x0 = MAX(on_screen(box[0], view_x), 0);
	y0 = MAX(on_screen(box[1], view_y), 0);
	x1 = MIN(on_screen(box[2], view_x), SCREEN_WIDTH - 1);
	y1 = MIN(on_screen(box[3], view_y), SCREEN_HEIGHT);
	if (box[0] > box[2] || x0 >= x1 || y0 >= y1) {
		next.blend = 0;
		return;
	}
	next.left = x0;
	next.top = y0;
	next.right = x1;
	next.bottom = y1;
	next.blend = ROOF_BLEND;
}

bool map_roof_size(int *w, int *h)
{
	if (box_stale)
		find_box();
	if (!hidden || box[0] > box[2])
		return false;
	*w = box[2] - box[0];
	*h = box[3] - box[1];
	return true;
}

void map_vblank(void)
{
	windowSetBounds(WINDOW_0, next.left, next.top, next.right, next.bottom);
	REG_BLDCNT = next.blend;
	REG_BG2PA = REG_BG3PA = next.step;
	REG_BG2PB = REG_BG3PB = 0;
	REG_BG2PC = REG_BG3PC = 0;
	REG_BG2PD = REG_BG3PD = next.step;
	REG_BG2X = REG_BG3X = next.x;
	REG_BG2Y = REG_BG3Y = next.y;
}

static void load(int col, int row)
{
	struct slot *s = &slots[(row & 1) * 2 + (col & 1)];
	char path[96];
	uint8_t *src, *data, *p;
	size_t len, size;

	s->col = col;
	s->row = row;
	s->loaded = false;
	box_stale = true;
	s->roofs = false;
	s->nroofs = 0;
	snprintf(path, sizeof(path), "%s/c%d_%d.bin", folder, col, row);
	src = there(col, row) ? read_file(path, &len) : NULL;
	size = src ? lz11_size(src, len) : 0;
	data = size ? malloc(size) : NULL;
	if (!data || lz11_decode(src, len, data) || size < 16 ||
	    memcmp(data, "XNC1", 4)) {
		free(src);
		free(data);
		clear_pixels(bg_map, col, row);
		clear_pixels(bg_roof, col, row);
		return;
	}
	free(src);
	s->roofs = u16_at(data + 4) & 1;
	s->nroofs = u16_at(data + 6);
	s->near = s32_at(data + 8);
	s->roof_near = s32_at(data + 12);
	if (s->nroofs > MAX_ROOFS)
		s->nroofs = MAX_ROOFS;
	p = data + 16;
	for (int i = 0; i < s->nroofs; i++, p += 2)
		s->ids[i] = u16_at(p);
	put_pixels(bg_map, col, row, p);
	memcpy(s->depth, p + AREA, sizeof(s->depth));
	if (s->roofs) {
		p += 3 * AREA;
		memcpy(s->roof_pix, p, AREA);
		memcpy(s->roof_num, p + AREA, AREA);
		memcpy(s->roof_depth, p + 2 * AREA, sizeof(s->roof_depth));
		put_pixels(bg_roof, col, row, s->roof_pix);
	} else {
		clear_pixels(bg_roof, col, row);
	}
	s->loaded = true;
	free(data);
}

bool map_view(int x, int y, int zoom)
{
	bool changed = false;
	int col, row, w = (SCREEN_WIDTH << 8) / zoom;
	int h = (SCREEN_HEIGHT << 8) / zoom;

	for (row = y >> 8; row <= (y + h - 1) >> 8; row++) {
		for (col = x >> 8; col <= (x + w - 1) >> 8; col++) {
			struct slot *s = &slots[(row & 1) * 2 + (col & 1)];

			if (s->col != col || s->row != row) {
				load(col, row);
				changed = true;
			}
		}
	}
	/* the map pixels a screen pixel steps, and the first, 8 bits a pixel */
	next.step = (1 << 16) / zoom;
	next.x = (x & 511) << 8;
	next.y = (y & 511) << 8;
	view_x = x;
	view_y = y;
	view_zoom = zoom;
	update_window();
	return changed;
}

static int64_t along(const int32_t pos[3], const int16_t *axis)
{
	return (int64_t)pos[0] * axis[0] + (int64_t)pos[1] * axis[1] +
	       (int64_t)pos[2] * axis[2];
}

void map_project(const int32_t pos[3], int *x, int *y, int *depth)
{
	/* along() is in 2^-20 yalm and scale in 2^-8 pixels a yalm. */
	*x = (int)((along(pos, axes) * scale) >> 28) - origin[0];
	*y = (int)((-along(pos, axes + 3) * scale) >> 28) - origin[1];
	*depth = (int)(along(pos, axes + 6) >> 16);
}

int map_facing(float yaw)
{
	float ax = axes[6], az = axes[8], len = sqrtf(ax * ax + az * az);
	float vx = cosf(yaw), vz = -sinf(yaw);
	float sx = vx * axes[0] + vz * axes[2];
	float sy = (vx * ax + vz * az) / len * 4096;
	int k = (int)lroundf(atan2f(sy, sx) / (float)(M_PI / 4));

	/* k counts eighths of a turn from screen right, anticlockwise */
	return (k + 10) % 8;
}

static struct slot *slot_at(int x, int y)
{
	struct slot *s = &slots[((y >> 8) & 1) * 2 + ((x >> 8) & 1)];

	if (!s->loaded || s->col != x >> 8 || s->row != y >> 8)
		return NULL;
	return s;
}

int32_t map_depth(int x, int y)
{
	struct slot *s = slot_at(x, y);
	int at = (y & 255) * CHUNK + (x & 255);
	int32_t d = MAP_FAR;

	if (!s)
		return MAP_FAR;
	if (s->depth[at] != NONE)
		d = s->near + s->depth[at];
	if (s->roofs && s->roof_num[at] &&
	    s->ids[s->roof_num[at] - 1] != hidden &&
	    s->roof_depth[at] != NONE && s->roof_near + s->roof_depth[at] < d)
		d = s->roof_near + s->roof_depth[at];
	return d;
}

int map_roof_at(int x, int y)
{
	struct slot *s = slot_at(x, y);
	int n;

	if (!s || !s->roofs)
		return 0;
	n = s->roof_num[(y & 255) * CHUNK + (x & 255)];
	return n ? s->ids[n - 1] : 0;
}

bool map_hide_roof(int roof)
{
	if (roof == hidden)
		return false;
	hidden = roof;
	box_stale = true;
	update_window();
	return true;
}
