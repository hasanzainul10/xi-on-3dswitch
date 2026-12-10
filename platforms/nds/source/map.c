// SPDX-License-Identifier: MIT
/*
 * The map of a zone, from tools/mappack_nds.py, on two 512 x 512 8-bit
 * bitmap backgrounds that wrap. Chunks are 256 x 256, so four fit in
 * each, and the chunk at (col, row) always goes to slot (col & 1,
 * row & 1). The screen is smaller than a chunk, so the four slots always
 * hold every chunk in view.
 *
 * The depths, and the roofs' pixels and numbers, stay in main RAM. The
 * sprites are masked against the depths.
 *
 * A map may be drawn coarser than the sprites, as fields are to fit on
 * the card: each of its pixels then covers 2 x 2 (or 4 x 4) map pixels,
 * and the backgrounds scale it up. Map pixels, as the rest of the
 * client sees them, are always MAP_SCALE a yalm. Chunks, rooms and
 * depths are in the map's own pixels.
 *
 * A room (tools/rooms_nds.py) is a picture of its own, drawn as a
 * dollhouse. While the player is in one, the roof layer shows it in
 * place of the roofs, and its depths mask the sprites.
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
/* map pixels a yalm, 8.8 fixed, as the sprites are drawn */
#define MAP_SCALE (16 << 8)
#define AREA (CHUNK * CHUNK)
#define NONE 0xFFFF
#define MAX_ROOFS 255
/* how far (1/256 yalm) above or below a room's floor is still in it */
#define ROOM_HEIGHT (3 * 256)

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
/* how many times the map's own pixels halve map pixels, a shift */
static int coarse;
static int16_t axes[9];
static int32_t origin[2];
static int16_t c0, r0, cols, rows;
static uint8_t *present;

/* a room: its squares (whole yalms), floor and picture, as rooms.bin */
struct room {
	int16_t x0, z0, w, h;
	int32_t level, at[2], near;
	uint16_t pw, ph;
	uint8_t *squares;
};

static struct room *rooms;
static int nrooms;
/* the room shown, 1 + its number, 0 for none; its pixels and depths */
static int shown;
static uint8_t *room_data, *room_pix;
static uint16_t *room_depth;

static void open_rooms(void);
static int bg_map, bg_roof;
/* what map_vblank() writes: the backgrounds' scale and first pixel */
static struct {
	int16_t step;
	int32_t x, y;
} next;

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

/* Lets go of the zone's map and rooms: a map with no chunks is left. */
static void close_map(void)
{
	int i;

	for (i = 0; i < nrooms; i++)
		free(rooms[i].squares);
	free(rooms);
	rooms = NULL;
	nrooms = 0;
	free(room_data);
	room_data = NULL;
	shown = 0;
	free(present);
	present = NULL;
	cols = rows = 0;
	for (i = 0; i < 4; i++) {
		slots[i].col = slots[i].row = INT32_MIN;
		slots[i].loaded = false;
	}
}

/* Sets up the two layers, once: a zone change keeps them. */
static void open_layers(void)
{
	static bool done;

	if (done)
		return;
	done = true;
	bg_map = bgInit(2, BgType_Bmp8, BgSize_B8_512x512, 0, 0);
	bg_roof = bgInit(3, BgType_Bmp8, BgSize_B8_512x512, 16, 0);
	bgWrapOn(bg_map);
	bgWrapOn(bg_roof);
	next.step = 256;
	bgSetPriority(bg_map, 3);
	bgSetPriority(bg_roof, 2);
}

int map_open(const char *dir)
{
	char path[96];
	size_t len;
	uint8_t *data;
	int i, cells;

	open_layers();
	close_map();
	snprintf(folder, sizeof(folder), "%s", dir);
	snprintf(path, sizeof(path), "%s/map.bin", dir);
	data = read_file(path, &len);
	if (!data || len < 554 || memcmp(data, "XNM1", 4)) {
		free(data);
		return -1;
	}
	scale = u16_at(data + 4);
	for (i = 0; i < 9; i++)
		axes[i] = (int16_t)u16_at(data + 6 + 2 * i);
	origin[0] = s32_at(data + 24);
	origin[1] = s32_at(data + 28);
	for (coarse = 0; scale > 0 && scale < MAP_SCALE && coarse < 2;
	     coarse++)
		scale <<= 1;
	origin[0] <<= coarse;
	origin[1] <<= coarse;
	c0 = (int16_t)u16_at(data + 32);
	r0 = (int16_t)u16_at(data + 34);
	cols = (int16_t)u16_at(data + 36);
	rows = (int16_t)u16_at(data + 38);
	cells = cols * rows;
	if (len < 554 + (size_t)cells) {
		free(data);
		cols = rows = 0;
		return -1;
	}
	for (i = 0; i < 256; i++)
		BG_PALETTE[i] = u16_at(data + 42 + 2 * i);
	BG_PALETTE[0] = 0;
	present = malloc(cells);
	if (!present) {
		free(data);
		cols = rows = 0;
		return -1;
	}
	memcpy(present, data + 554, cells);
	free(data);
	open_rooms();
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

/* Writes the room's pixels over a slot to the roof layer. */
static void put_room(const struct slot *s)
{
	const struct room *r = &rooms[shown - 1];
	uint16_t *dst = slot_vram(bg_roof, s->col, s->row);
	int x, y;

	for (y = 0; y < CHUNK; y++, dst += 256) {
		int ry = s->row * CHUNK + y - r->at[1];
		const uint8_t *row = room_pix + ry * r->pw;

		for (x = 0; x < CHUNK; x += 2) {
			int rx = s->col * CHUNK + x - r->at[0];
			int a = 0, b = 0;

			if (ry >= 0 && ry < r->ph) {
				if (rx >= 0 && rx < r->pw)
					a = row[rx];
				if (rx + 1 >= 0 && rx + 1 < r->pw)
					b = row[rx + 1];
			}
			dst[x / 2] = a | b << 8;
		}
	}
}

/* Fills a slot of the roof layer: the room shown, or the roofs. */
static void put_layer3(struct slot *s)
{
	if (shown)
		put_room(s);
	else if (s->roofs)
		put_pixels(bg_roof, s->col, s->row, s->roof_pix);
	else
		clear_pixels(bg_roof, s->col, s->row);
}

void map_vblank(void)
{
	REG_BG2PA = REG_BG3PA = next.step;
	REG_BG2PB = REG_BG3PB = 0;
	REG_BG2PC = REG_BG3PC = 0;
	REG_BG2PD = REG_BG3PD = next.step;
	REG_BG2X = REG_BG3X = next.x;
	REG_BG2Y = REG_BG3Y = next.y;
}

/* a chunk as it unpacks: where each piece of its file goes */
struct unpack {
	struct slot *s;
	int step;
	bool bad, stepped;
	uint8_t head[16];
};

/* the map pixels of the chunk unpacking, on their way to VRAM */
static uint8_t chunk_pix[AREA];

static uint8_t *next_piece(void *ctx, size_t *len)
{
	struct unpack *u = ctx;
	struct slot *s = u->s;

	switch (u->step++) {
	case 0:
		*len = sizeof(u->head);
		return u->head;
	case 1:
		s->roofs = u16_at(u->head + 4) & 1;
		s->nroofs = u16_at(u->head + 6);
		u->stepped = !memcmp(u->head, "XNC2", 4);
		if ((!u->stepped && memcmp(u->head, "XNC1", 4)) ||
		    s->nroofs > MAX_ROOFS) {
			u->bad = true;
			return NULL;
		}
		*len = 2 * s->nroofs;
		return (uint8_t *)s->ids;
	case 2:
		*len = AREA;
		return chunk_pix;
	case 3:
		*len = sizeof(s->depth);
		return (uint8_t *)s->depth;
	case 4:
		*len = AREA;
		return s->roofs ? s->roof_pix : NULL;
	case 5:
		*len = AREA;
		return s->roof_num;
	case 6:
		*len = sizeof(s->roof_depth);
		return (uint8_t *)s->roof_depth;
	default:
		return NULL;
	}
}

/*
 * Adds up depths stored as each less the one on its left (XNC2, XNP2),
 * w a row.
 */
static void add_steps(uint16_t *depth, int w, int h)
{
	int x, y;

	for (y = 0; y < h; y++, depth += w) {
		for (x = 1; x < w; x++)
			depth[x] += depth[x - 1];
	}
}

/*
 * Loads a chunk into its slot, unpacking it in place: a whole chunk
 * is 450 KB unpacked, too much to hold twice beside a room.
 */
static void load(int col, int row)
{
	struct slot *s = &slots[(row & 1) * 2 + (col & 1)];
	struct unpack u = { .s = s };
	char path[96];
	uint8_t *src;
	size_t len;

	s->col = col;
	s->row = row;
	s->loaded = false;
	snprintf(path, sizeof(path), "%s/c%d_%d.bin", folder, col, row);
	src = there(col, row) ? read_file(path, &len) : NULL;
	if (!src || lz11_decode_to(src, len, next_piece, &u) || u.bad ||
	    u.step < 4) {
		free(src);
		s->roofs = false;
		s->nroofs = 0;
		clear_pixels(bg_map, col, row);
		clear_pixels(bg_roof, col, row);
		return;
	}
	free(src);
	if (u.stepped) {
		add_steps(s->depth, CHUNK, CHUNK);
		if (s->roofs)
			add_steps(s->roof_depth, CHUNK, CHUNK);
	}
	s->near = s32_at(u.head + 8);
	s->roof_near = s32_at(u.head + 12);
	put_pixels(bg_map, col, row, chunk_pix);
	put_layer3(s);
	s->loaded = true;
}

bool map_view(int x, int y, int zoom)
{
	bool changed = false;
	int col, row, w = (SCREEN_WIDTH << 8) / zoom;
	int h = (SCREEN_HEIGHT << 8) / zoom;
	/* the map's own pixels */
	int mx = x >> coarse, my = y >> coarse;

	w = (w >> coarse) + 1;
	h = (h >> coarse) + 1;
	for (row = my >> 8; row <= (my + h - 1) >> 8; row++) {
		for (col = mx >> 8; col <= (mx + w - 1) >> 8; col++) {
			struct slot *s = &slots[(row & 1) * 2 + (col & 1)];

			if (s->col != col || s->row != row) {
				load(col, row);
				changed = true;
			}
		}
	}
	/*
	 * the map's own pixels a screen pixel steps, and the first, 8 bits
	 * a pixel
	 */
	next.step = ((1 << 16) / zoom) >> coarse;
	next.x = ((x << 8) >> coarse) & ((512 << 8) - 1);
	next.y = ((y << 8) >> coarse) & ((512 << 8) - 1);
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
	struct slot *s;
	int at;
	int32_t d = MAP_FAR;

	x >>= coarse;
	y >>= coarse;
	s = slot_at(x, y);
	at = (y & 255) * CHUNK + (x & 255);

	if (!s)
		return MAP_FAR;
	if (s->depth[at] != NONE)
		d = s->near + s->depth[at];
	if (shown) {
		const struct room *r = &rooms[shown - 1];
		int rx = x - r->at[0], ry = y - r->at[1];

		if (rx >= 0 && ry >= 0 && rx < r->pw && ry < r->ph &&
		    room_depth[ry * r->pw + rx] != NONE)
			d = r->near + room_depth[ry * r->pw + rx];
		return d;
	}
	if (s->roofs && s->roof_num[at] && s->roof_depth[at] != NONE &&
	    s->roof_near + s->roof_depth[at] < d)
		d = s->roof_near + s->roof_depth[at];
	return d;
}

/* Reads rooms.bin, if the map has one. */
static void open_rooms(void)
{
	char path[96];
	size_t len, at = 8;
	uint8_t *data;
	int i;

	snprintf(path, sizeof(path), "%s/rooms.bin", folder);
	data = read_file(path, &len);
	if (!data || len < 8 || memcmp(data, "XNR1", 4)) {
		free(data);
		return;
	}
	nrooms = u16_at(data + 4);
	rooms = calloc(nrooms, sizeof(*rooms));
	for (i = 0; rooms && i < nrooms && at + 28 <= len; i++) {
		struct room *r = &rooms[i];
		const uint8_t *p = data + at;
		size_t cells;

		r->x0 = (int16_t)u16_at(p);
		r->z0 = (int16_t)u16_at(p + 2);
		r->w = (int16_t)u16_at(p + 4);
		r->h = (int16_t)u16_at(p + 6);
		r->level = s32_at(p + 8);
		r->at[0] = s32_at(p + 12);
		r->at[1] = s32_at(p + 16);
		r->pw = u16_at(p + 20);
		r->ph = u16_at(p + 22);
		r->near = s32_at(p + 24);
		cells = (size_t)r->w * r->h;
		at += 28;
		if (at + cells > len)
			break;
		r->squares = malloc(cells);
		if (r->squares)
			memcpy(r->squares, data + at, cells);
		at += cells;
	}
	nrooms = rooms ? i : 0;
	free(data);
}

int map_room_at(const int32_t pos[3])
{
	int x = pos[0] >> 8, z = pos[2] >> 8, i;

	for (i = 0; i < nrooms; i++) {
		const struct room *r = &rooms[i];
		int col = x - r->x0, row = z - r->z0;

		if (r->squares && col >= 0 && row >= 0 && col < r->w &&
		    row < r->h && r->squares[row * r->w + col] &&
		    abs(pos[1] - r->level) < ROOM_HEIGHT)
			return i + 1;
	}
	return 0;
}

/*
 * Reads room n's picture into one buffer that it keeps: a chunk needs
 * room to unpack while a room is shown. Pictures are an even number of
 * pixels wide, so the depths after the pixels are 2-byte aligned.
 */
static bool load_room(int n)
{
	const struct room *r = &rooms[n];
	char path[96];
	size_t len, area = (size_t)r->pw * r->ph;
	uint8_t *src;

	snprintf(path, sizeof(path), "%s/r%d.bin", folder, n);
	src = read_file(path, &len);
	room_data = src && !(area & 1) && lz11_size(src, len) == 4 + 3 * area ?
			    malloc(4 + 3 * area) :
			    NULL;
	if (!room_data || lz11_decode(src, len, room_data) ||
	    (memcmp(room_data, "XNP1", 4) && memcmp(room_data, "XNP2", 4))) {
		free(src);
		free(room_data);
		room_data = NULL;
		return false;
	}
	free(src);
	room_pix = room_data + 4;
	room_depth = (uint16_t *)(room_data + 4 + area);
	if (!memcmp(room_data, "XNP2", 4))
		add_steps(room_depth, r->pw, r->ph);
	return true;
}

bool map_show_room(int room)
{
	int i;

	if (room == shown)
		return false;
	free(room_data);
	room_data = NULL;
	shown = room > 0 && room <= nrooms && load_room(room - 1) ? room : 0;
	for (i = 0; i < 4; i++) {
		if (slots[i].loaded)
			put_layer3(&slots[i]);
	}
	return true;
}
