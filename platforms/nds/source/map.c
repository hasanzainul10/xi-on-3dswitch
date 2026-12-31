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
 * A chunk is 450 KB unpacked, too much to load in one frame: as the
 * view reaches it, its slot is cleared and map_work() loads it a slice
 * at a time in what is left of each frame, so the screen never waits.
 * The first view of a zone loads at once.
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

#include "gallery.h"
#include "lz11.h"
#include "map.h"
#include "map3d.h"
#include "pak.h"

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
	/* wanted: its chunk is still to load */
	bool loaded, roofs, wanted;
	int32_t near, roof_near;
	uint16_t nroofs;
	uint16_t ids[MAX_ROOFS];
	uint16_t depth[AREA];
	uint8_t roof_pix[AREA];
	uint8_t roof_num[AREA];
	uint16_t roof_depth[AREA];
};

/* the 2D map's four chunks, made for the first zone without a 3D map */
static struct slot *slots;
/* the zone has a 3D map (map3d.h) */
static bool three_d;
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
static void drop_job(void);
static int bg_map, bg_roof;
/* the first view of a zone is loaded at once; a chunk finished since */
static bool fill_now, fresh;
/* what map_vblank() writes: the backgrounds' scale and first pixel */
static struct {
	int16_t step;
	int32_t x, y;
} next;

static void *read_file(const char *path, size_t *len)
{
	return card_read(path, len);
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
	drop_job();
	for (i = 0; slots && i < 4; i++) {
		slots[i].col = slots[i].row = INT32_MIN;
		slots[i].loaded = slots[i].wanted = false;
	}
}

/* Sets up the two layers and their chunks, once: a zone change keeps them. */
static int open_layers(void)
{
	int i;

	if (slots) {
		REG_DISPCNT |= DISPLAY_BG2_ACTIVE | DISPLAY_BG3_ACTIVE;
		return 0;
	}
	slots = calloc(4, sizeof(*slots));
	if (!slots)
		return -1;
	for (i = 0; i < 4; i++)
		slots[i].col = slots[i].row = INT32_MIN;
	bg_map = bgInit(2, BgType_Bmp8, BgSize_B8_512x512, 0, 0);
	bg_roof = bgInit(3, BgType_Bmp8, BgSize_B8_512x512, 16, 0);
	bgWrapOn(bg_map);
	bgWrapOn(bg_roof);
	next.step = 256;
	bgSetPriority(bg_map, 3);
	bgSetPriority(bg_roof, 2);
	return 0;
}

int map_open(const char *dir)
{
	char path[96];
	size_t len;
	uint8_t *data;
	int i, cells;

	gallery_release();
	close_map();
	snprintf(folder, sizeof(folder), "%s", dir);
	/* a 3D map needs nothing of the 2D one's, nor its rooms */
	three_d = !map3d_open(dir);
	if (three_d) {
		map3d_camera(axes, origin, &scale);
		coarse = 0;
		REG_DISPCNT &= ~(DISPLAY_BG2_ACTIVE | DISPLAY_BG3_ACTIVE);
		return 0;
	}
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
	if (open_layers())
		return -1;
	fill_now = true;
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

/* Writes rows y0 to y1 (not included) of a chunk's pixels to VRAM. */
static void put_rows(int bg, int col, int row, const uint8_t *pix, int y0,
		     int y1)
{
	uint16_t *dst = slot_vram(bg, col, row) + y0 * 256;
	int x, y;

	for (pix += y0 * CHUNK, y = y0; y < y1; y++, dst += 256, pix += CHUNK) {
		for (x = 0; x < CHUNK / 2; x++)
			dst[x] = pix[2 * x] | pix[2 * x + 1] << 8;
	}
}

static void clear_rows(int bg, int col, int row, int y0, int y1)
{
	uint16_t *dst = slot_vram(bg, col, row) + y0 * 256;
	int y;

	for (y = y0; y < y1; y++, dst += 256)
		memset(dst, 0, CHUNK);
}

static void clear_pixels(int bg, int col, int row)
{
	clear_rows(bg, col, row, 0, CHUNK);
}

/* Writes rows y0 to y1 of the room's pixels over a slot, roof layer. */
static void put_room(const struct slot *s, int y0, int y1)
{
	const struct room *r = &rooms[shown - 1];
	uint16_t *dst = slot_vram(bg_roof, s->col, s->row) + y0 * 256;
	int x, y;

	for (y = y0; y < y1; y++, dst += 256) {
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

/* Fills rows of a slot of the roof layer: the room shown, or the roofs. */
static void put_layer3_rows(struct slot *s, int y0, int y1)
{
	if (shown)
		put_room(s, y0, y1);
	else if (s->roofs)
		put_rows(bg_roof, s->col, s->row, s->roof_pix, y0, y1);
	else
		clear_rows(bg_roof, s->col, s->row, y0, y1);
}

static void put_layer3(struct slot *s)
{
	put_layer3_rows(s, 0, CHUNK);
}

void map_vblank(void)
{
	if (three_d)
		return;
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
 * Adds up rows y0 to y1 of depths stored as each less the one on its
 * left (XNC2, XNP2), w a row.
 */
static void add_steps_rows(uint16_t *depth, int w, int y0, int y1)
{
	int x, y;

	for (depth += y0 * w, y = y0; y < y1; y++, depth += w) {
		for (x = 1; x < w; x++)
			depth[x] += depth[x - 1];
	}
}

static void add_steps(uint16_t *depth, int w, int h)
{
	add_steps_rows(depth, w, 0, h);
}

/*
 * The bytes of the card read, of output unpacked, and rows of the other
 * steps, that one slice of a chunk's loading does.
 */
#define READ_SLICE (8 * 1024)
#define UNPACK_SLICE (4 * 1024)
#define ROW_SLICE 32
/* the last screen line map_work() may still start a slice on */
#define LAST_LINE 176

/* the chunk loading: its slot, file, and how far it has gone */
static struct {
	struct slot *s;
	enum { READ, UNPACK, STEPS, PIXELS, ROOFS } phase;
	char path[96];
	uint8_t *src;
	uint32_t len, got;
	/* rows of the step at hand, and of the ground shown so far */
	int rows, shown_rows;
	struct unpack u;
	struct lz11_stream z;
} job;

/* chunk loads begun, and given up before they were done */
static int loads_begun, loads_dropped;

void map_loads(int *begun, int *dropped, int *behind)
{
	*begun = loads_begun;
	*dropped = loads_dropped;
	*behind = (int)map3d_behind();
	loads_begun = loads_dropped = 0;
}

bool map_ready(void)
{
	int i;

	if (three_d)
		return map3d_ready();
	if (job.s)
		return false;
	for (i = 0; slots && i < 4; i++)
		if (slots[i].wanted)
			return false;
	return true;
}

static void drop_job(void)
{
	free(job.src);
	job.src = NULL;
	job.s = NULL;
}

/* Gives up a slot's chunk: none of it shows, and nothing is masked by it. */
static void empty(struct slot *s)
{
	s->roofs = false;
	s->nroofs = 0;
	s->loaded = s->wanted = false;
	clear_pixels(bg_map, s->col, s->row);
	clear_pixels(bg_roof, s->col, s->row);
}

/* Starts loading a slot's chunk. False when there is none to load. */
static bool begin(struct slot *s)
{
	long n;

	snprintf(job.path, sizeof(job.path), "%s/c%d_%d.bin", folder, s->col,
		 s->row);
	n = there(s->col, s->row) ? card_size(job.path) : -1;
	job.src = n > 0 ? malloc(n) : NULL;
	if (!job.src) {
		empty(s);
		return false;
	}
	loads_begun++;
	job.s = s;
	job.len = (uint32_t)n;
	job.got = 0;
	job.rows = job.shown_rows = 0;
	job.phase = READ;
	return true;
}

/*
 * Does one slice of the chunk loading. False when it is done, or has
 * failed and the slot is left empty.
 */
static bool slice(void)
{
	struct slot *s = job.s;
	uint32_t n;
	int r;

	switch (job.phase) {
	case READ:
		n = MIN(READ_SLICE, job.len - job.got);
		if (card_part(job.path, job.got, n, job.src + job.got))
			break;
		job.got += n;
		if (job.got < job.len)
			return true;
		memset(&job.u, 0, sizeof(job.u));
		job.u.s = s;
		if (lz11_stream_start(&job.z, job.src, job.len, next_piece,
				      &job.u))
			break;
		job.phase = UNPACK;
		return true;
	case UNPACK:
		/*
		 * the ground's pixels come first in the file: they are shown
		 * while the depths and roofs unpack
		 */
		if (job.u.step > 2 && job.shown_rows < CHUNK) {
			put_rows(bg_map, s->col, s->row, chunk_pix,
				 job.shown_rows, job.shown_rows + ROW_SLICE);
			job.shown_rows += ROW_SLICE;
			return true;
		}
		r = lz11_stream_run(&job.z, UNPACK_SLICE);
		if (r < 0 || job.u.bad)
			break;
		if (!r)
			return true;
		if (job.u.step < 4)
			break;
		free(job.src);
		job.src = NULL;
		s->near = s32_at(job.u.head + 8);
		s->roof_near = s32_at(job.u.head + 12);
		job.phase = job.u.stepped ? STEPS : PIXELS;
		return true;
	case STEPS:
		add_steps_rows(s->depth, CHUNK, job.rows, job.rows + ROW_SLICE);
		if (s->roofs)
			add_steps_rows(s->roof_depth, CHUNK, job.rows,
				       job.rows + ROW_SLICE);
		job.rows += ROW_SLICE;
		if (job.rows == CHUNK) {
			job.rows = 0;
			job.phase = PIXELS;
		}
		return true;
	case PIXELS:
		if (job.shown_rows < CHUNK) {
			put_rows(bg_map, s->col, s->row, chunk_pix,
				 job.shown_rows, job.shown_rows + ROW_SLICE);
			job.shown_rows += ROW_SLICE;
			return true;
		}
		job.rows = 0;
		job.phase = ROOFS;
		return true;
	case ROOFS:
		put_layer3_rows(s, job.rows, job.rows + ROW_SLICE);
		job.rows += ROW_SLICE;
		if (job.rows < CHUNK)
			return true;
		s->loaded = true;
		s->wanted = false;
		fresh = true;
		drop_job();
		return false;
	}
	drop_job();
	empty(s);
	return false;
}

/* the view's middle, in the map's own pixels, as map_view() last set */
static int view_mx, view_my;

/* The slot whose chunk is wanted nearest the view's middle, or NULL. */
static struct slot *wanted(void)
{
	struct slot *best = NULL;
	int i, far = INT32_MAX;

	for (i = 0; i < 4; i++) {
		struct slot *s = &slots[i];
		int dx = s->col * CHUNK + CHUNK / 2 - view_mx;
		int dy = s->row * CHUNK + CHUNK / 2 - view_my;

		if (s->wanted && dx * dx + dy * dy < far) {
			far = dx * dx + dy * dy;
			best = s;
		}
	}
	return best;
}

/* Does a slice when there is loading to do. False when there is none. */
static bool work_once(void)
{
	struct slot *s;

	while (!job.s) {
		s = wanted();
		if (!s)
			return false;
		begin(s);
	}
	slice();
	return true;
}

void map_work(void)
{
	/* past the last visible line already: wait for the next frame */
	bool started = REG_VCOUNT < SCREEN_HEIGHT;

	if (three_d) {
		if (map3d_work())
			loads_begun++;
		return;
	}
	if (!slots)
		return;
	for (;;) {
		int line = REG_VCOUNT;

		if (line < SCREEN_HEIGHT)
			started = true;
		if (started && line >= LAST_LINE)
			return;
		if (!work_once())
			return;
	}
}

bool map_view(int x, int y, int zoom)
{
	bool changed = fresh;
	int col, row, w = (SCREEN_WIDTH << 8) / zoom;
	int h = (SCREEN_HEIGHT << 8) / zoom;
	/* the map's own pixels */
	int mx = x >> coarse, my = y >> coarse;

	if (three_d) {
		map3d_view();
		return false;
	}
	if (!slots)
		return false;
	fresh = false;
	w = (w >> coarse) + 1;
	h = (h >> coarse) + 1;
	view_mx = mx + w / 2;
	view_my = my + h / 2;
	for (row = my >> 8; row <= (my + h - 1) >> 8; row++) {
		for (col = mx >> 8; col <= (mx + w - 1) >> 8; col++) {
			struct slot *s = &slots[(row & 1) * 2 + (col & 1)];

			if (s->col == col && s->row == row)
				continue;
			if (job.s == s) {
				loads_dropped++;
				drop_job();
			}
			s->col = col;
			s->row = row;
			empty(s);
			s->wanted = true;
			changed = true;
		}
	}
	/* a zone's first view waits for its chunks */
	while (fill_now && work_once())
		;
	fill_now = false;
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
	if (three_d) {
		map3d_project(pos, x, y, depth);
		return;
	}
	/* along() is in 2^-20 yalm and scale in 2^-8 pixels a yalm. */
	*x = (int)((along(pos, axes) * scale) >> 28) - origin[0];
	*y = (int)((-along(pos, axes + 3) * scale) >> 28) - origin[1];
	*depth = (int)(along(pos, axes + 6) >> 16);
}

bool map_set_yaw(float degrees)
{
	if (!three_d)
		return false;
	map3d_set_yaw(degrees);
	map3d_camera(axes, origin, &scale);
	return true;
}

bool map_camera_moved(void)
{
	return three_d && map3d_camera_moved();
}

void map_tilt(float degrees, int closer)
{
	if (!three_d)
		return;
	map3d_tilt(degrees, closer);
	map3d_camera(axes, origin, &scale);
}

void map_first(bool on)
{
	if (!three_d)
		return;
	map3d_first(on);
	map3d_camera(axes, origin, &scale);
}

int map_sprite_scale(int depth)
{
	return three_d ? map3d_scale(depth) : 256;
}

bool map_is_3d(void)
{
	return three_d;
}

float map_yaw(void)
{
	return map3d_yaw();
}

void map_player(const int32_t pos[3])
{
	if (three_d)
		map3d_player(pos);
}

void map_flush(void)
{
	if (three_d)
		map3d_flush();
}

bool map_start(int32_t pos[3])
{
	if (!three_d)
		return false;
	map3d_start(pos);
	return true;
}

bool map_drawn_at(const int32_t pos[3])
{
	int x, y, depth;

	if (three_d)
		return map3d_has(pos);
	map_project(pos, &x, &y, &depth);
	return there(x >> 8, y >> 8);
}

void map_ground(float right[2], float ahead[2])
{
	float len = sqrtf((float)axes[6] * axes[6] + (float)axes[8] * axes[8]);

	right[0] = axes[0] / 4096.0f;
	right[1] = axes[2] / 4096.0f;
	ahead[0] = len ? axes[6] / len : 0;
	ahead[1] = len ? axes[8] / len : 1;
}

/* the tangent of a 16th of a turn, by 4096 */
#define TAN_16TH 1697

int map_facing(float yaw)
{
	/* the ground's part of the depth axis, 4096 long, for one view */
	static int32_t of[2], ahead[2];
	int angle = (int)(yaw * (DEGREES_IN_CIRCLE / (2 * (float)M_PI)));
	int vx = cosLerp(angle), vz = -sinLerp(angle), sx, sy, k;

	if (axes[6] != of[0] || axes[8] != of[1]) {
		float ax = axes[6], az = axes[8];
		float len = sqrtf(ax * ax + az * az);

		of[0] = axes[6];
		of[1] = axes[8];
		ahead[0] = (int32_t)(ax / len * 4096);
		ahead[1] = (int32_t)(az / len * 4096);
	}
	sx = (vx * axes[0] + vz * axes[2]) >> 12;
	sy = (vx * ahead[0] + vz * ahead[1]) >> 12;
	/* k counts eighths of a turn from screen right, anticlockwise */
	if (abs(sy) * 4096 < abs(sx) * TAN_16TH)
		k = sx > 0 ? 0 : 4;
	else if (abs(sx) * 4096 < abs(sy) * TAN_16TH)
		k = sy > 0 ? 2 : 6;
	else if (sx > 0)
		k = sy > 0 ? 1 : 7;
	else
		k = sy > 0 ? 3 : 5;
	return (k + 2) % 8;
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

	if (three_d || !slots)
		return MAP_FAR;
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

	if (room == shown || three_d || !slots)
		return false;
	free(room_data);
	room_data = NULL;
	shown = room > 0 && room <= nrooms && load_room(room - 1) ? room : 0;
	for (i = 0; i < 4; i++) {
		if (slots[i].loaded)
			put_layer3(&slots[i]);
	}
	/* a chunk loading writes its roof layer anew */
	if (job.s && job.phase == ROOFS)
		job.rows = 0;
	return true;
}
