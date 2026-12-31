/* SPDX-License-Identifier: MIT */
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <nds.h>

#include "../../3ds/chatlog.h"
#include "../../3ds/datadir.h"
#include "../../3ds/gmap.h"
#include "../../3ds/net/xinet.h"
#include "../../3ds/target.h"
#include "data.h"
#include "map.h"
#include "mapview.h"
#include "page.h"
#include "reserve.h"

#define SIDE 256
#define ROWS 192
/* the map's rows: the last eight are the hint's */
#define VIEW (ROWS - 8)
/* a map's file (tools/gamemap_nds.py): its head, then its tiles */
#define HEAD 1024
#define TILE 64
#define TILE_BYTES (TILE * TILE)
/* the tiles a row of the screen can touch */
#define TILES (SIDE / TILE + 1)
#define SIZES 3
/* marks: a dot this many pixels each way from its middle */
#define DOT 2
#define MARKS 16
/* the camera's look, a line of pixels this far from our dot */
#define LOOK_FROM 3
#define LOOK_TO 7

static bool shown;
static int bg;
/* the map's size on the screen: 256 square shifted by this */
static int size = 1;
/* the map in VRAM, its file and how many sizes that has */
static const struct game_map *loaded;
static int file = -1, sizes;
/* the map that could not be read, not tried again while it is ours */
static const struct game_map *failed;
/* the pixel of the map at the screen's corner: even, as VRAM's writes are */
static int left, top;
/* nothing drawn yet */
static bool blank;
/* the palette's nearest to white, black, red and blue */
static u8 white, black, red, blue;
static u16 colours[256];
/* what the marks cover, put back before they move */
static struct {
	int x, y;
	u8 under[(2 * DOT + 1) * (2 * DOT + 1)];
} marks[MARKS];
static int nmarks;

bool mapview_shown(void)
{
	return shown;
}

static void shut(void)
{
	if (file >= 0)
		close(file);
	file = -1;
	loaded = NULL;
}

void mapview_show(bool on)
{
	if (on == shown)
		return;
	shown = on;
	shut();
	failed = NULL;
	blank = false;
	nmarks = 0;
	if (on) {
		videoSetModeSub(MODE_5_2D);
		bg = bgInitSub(3, BgType_Bmp8, BgSize_B8_256x256, 0, 0);
		dmaFillHalfWords(0, bgGetGfxPtr(bg), SIDE * ROWS);
		return;
	}
	videoSetModeSub(MODE_0_2D);
	page_init();
	g_tab_dirty = 1;
}

static int distance(u16 c, int r, int g, int b)
{
	int dr = (c & 31) - r, dg = (c >> 5 & 31) - g, db = (c >> 10 & 31) - b;

	return dr * dr + dg * dg + db * db;
}

static u8 nearest(int r, int g, int b)
{
	int i, best = 0;

	for (i = 1; i < 256; i++)
		if (distance(colours[i], r, g, b) <
		    distance(colours[best], r, g, b))
			best = i;
	return (u8)best;
}

void mapview_zoom(void)
{
	size = (size + 1) % SIZES;
	shut();
	g_tab_dirty = 1;
}

/* halfwords copied by the CPU: DMA would miss what the cache holds */
static void copy16(u16 *to, const void *from, int halfwords)
{
	const u8 *b = from;
	int i;

	for (i = 0; i < halfwords; i++)
		to[i] = b[2 * i] | b[2 * i + 1] << 8;
}

static bool read_at(long at, void *to, int n)
{
	return lseek(file, at, SEEK_SET) == at && read(file, to, n) == n;
}

/*
 * The screen's pixels from x, y, w by h (all even), from the tiles under
 * them. A map without the largest size shows the one below it doubled.
 */
static bool draw_part(int x, int y, int w, int h)
{
	int from = size < sizes ? size : sizes - 1;
	int twice = size - from, across = (SIDE << from) / TILE;
	int x0 = (left + x) >> twice, x1 = (left + x + w) >> twice;
	int y0 = (top + y) >> twice, y1 = (top + y + h) >> twice;
	int first = x0 / TILE, count = (x1 - 1) / TILE - first + 1;
	u16 *vram = bgGetGfxPtr(bg);
	long base = HEAD;
	u8 *buf, *own = NULL;
	bool ok = true;
	int i, row;

	for (i = 0; i < from; i++)
		base += (long)(SIDE << i) * (SIDE << i);
	buf = reserve_block();
	if (!buf)
		buf = own = malloc(TILES * TILE_BYTES);
	if (!buf)
		return false;
	for (row = y0; row < y1 && ok; row++) {
		int in = row % TILE, px = x0;
		u8 line[SIDE], *to = line;
		u16 *at = vram + (((row << twice) - top) * SIDE + x) / 2;

		if (row == y0 || !in)
			ok = read_at(
				base + (long)(row / TILE * across + first) *
						TILE_BYTES,
				buf, count * TILE_BYTES);
		while (px < x1) {
			int n = TILE - px % TILE;
			const u8 *tile = buf + (px / TILE - first) * TILE_BYTES;

			if (n > x1 - px)
				n = x1 - px;
			memcpy(to, tile + in * TILE + px % TILE, n);
			to += n;
			px += n;
		}
		if (!twice) {
			copy16(at, line, w / 2);
			continue;
		}
		for (i = 0; i < w / 2; i++)
			at[i] = at[i + SIDE / 2] = line[i] * 0x101;
	}
	free(own);
	return ok;
}

/* The picture in VRAM moved by dx, dy (even), and the rest drawn. */
static bool scroll(int dx, int dy)
{
	u16 *vram = bgGetGfxPtr(bg);
	int w = SIDE - abs(dx), h = VIEW - abs(dy), i, k;

	for (i = 0; i < h; i++) {
		int y = dy > 0 ? i : h - 1 - i;
		u16 *to = vram + ((y + (dy < 0 ? -dy : 0)) * SIDE +
				  (dx < 0 ? -dx : 0)) /
					 2;
		const u16 *from = vram + ((y + (dy > 0 ? dy : 0)) * SIDE +
					  (dx > 0 ? dx : 0)) /
						 2;

		if (dx >= 0)
			for (k = 0; k < w / 2; k++)
				to[k] = from[k];
		else
			for (k = w / 2 - 1; k >= 0; k--)
				to[k] = from[k];
	}
	return (!dx || draw_part(dx > 0 ? w : 0, 0, SIDE - w, VIEW)) &&
	       (!dy || draw_part(0, dy > 0 ? h : 0, SIDE, VIEW - h));
}

/* Map m's file opened and its colours shown: false when it cannot be read */
static bool open_map(const struct game_map *m)
{
	u8 head[8 + sizeof(colours)];
	char path[64];

	shut();
	snprintf(path, sizeof(path), "%s/gmap/%u_%u.bin", data_dir(), m->zone,
		 m->number);
	file = open(path, O_RDONLY);
	if (file < 0 || !read_at(0, head, sizeof(head)) ||
	    memcmp(head, "XNG2", 4)) {
		log_line("%s: not shown\n", path);
		return false;
	}
	sizes = head[4];
	memcpy(colours, head + 8, sizeof(colours));
	copy16(BG_PALETTE_SUB, colours, 256);
	white = nearest(31, 31, 31);
	black = nearest(0, 0, 0);
	red = nearest(31, 6, 6);
	blue = nearest(8, 16, 31);
	return sizes > 0 && sizes <= SIZES;
}

static u8 get(int x, int y)
{
	u16 w = ((u16 *)bgGetGfxPtr(bg))[(y * SIDE + x) / 2];

	return x & 1 ? w >> 8 : w & 0xFF;
}

/* VRAM takes no byte writes: the halfword with it is written */
static void set(int x, int y, u8 c)
{
	u16 *w = (u16 *)bgGetGfxPtr(bg) + (y * SIDE + x) / 2;

	if (x < 0 || x >= SIDE || y < 0 || y >= ROWS)
		return;
	*w = x & 1 ? (*w & 0xFF) | c << 8 : (*w & 0xFF00) | c;
}

static void unmark(void)
{
	int k, i, x, y;

	for (k = nmarks - 1; k >= 0; k--)
		for (i = 0, y = -DOT; y <= DOT; y++)
			for (x = -DOT; x <= DOT; x++, i++)
				set(marks[k].x + x, marks[k].y + y,
				    marks[k].under[i]);
	nmarks = 0;
}

/*
 * Colour c at pixel (sx, sy): a dot ringed in black when ring, else the
 * one pixel.
 */
static void mark_at(int sx, int sy, u8 c, bool ring)
{
	int k = nmarks, i = 0, x, y;

	if (k == MARKS || sx < DOT || sx >= SIDE - DOT || sy < DOT ||
	    sy >= VIEW - DOT)
		return;
	marks[k].x = sx;
	marks[k].y = sy;
	for (y = -DOT; y <= DOT; y++)
		for (x = -DOT; x <= DOT; x++, i++) {
			marks[k].under[i] = get(sx + x, sy + y);
			if (!ring && (x || y))
				continue;
			set(sx + x, sy + y,
			    abs(x) == DOT || abs(y) == DOT ? black : c);
		}
	nmarks++;
}

/* the screen pixel of the map's texel (512 square) x, y */
static void on_screen(float x, float y, int *sx, int *sy)
{
	*sx = (int)(x * (1 << size) / 2) - left;
	*sy = (int)(y * (1 << size) / 2) - top;
}

/* a dot of colour c ringed in black at the place p */
static void mark(const struct game_map *m, const float p[3], u8 c)
{
	float tx, ty;
	int sx, sy;

	gmap_texel(m, p, &tx, &ty);
	on_screen(tx, ty, &sx, &sy);
	mark_at(sx, sy, c, true);
}

/* A line from our dot the way the camera looks. */
static void mark_look(const struct game_map *m, const float p[3])
{
	float right[2], ahead[2], q[3], x0, y0, x1, y1, len;
	int sx, sy, d;

	map_ground(right, ahead);
	q[0] = p[0] + ahead[0] * 16;
	q[1] = p[1];
	q[2] = p[2] + ahead[1] * 16;
	gmap_texel(m, p, &x0, &y0);
	gmap_texel(m, q, &x1, &y1);
	x1 -= x0;
	y1 -= y0;
	len = sqrtf(x1 * x1 + y1 * y1);
	if (len < 0.01f)
		return;
	on_screen(x0, y0, &sx, &sy);
	for (d = LOOK_FROM; d <= LOOK_TO; d++)
		mark_at(sx + (int)lroundf(x1 / len * d),
			sy + (int)lroundf(y1 / len * d), black, false);
}

/* text in the console's font, white on black, at pixel x, y */
static void text(int x, int y, const char *s)
{
	int i, j, k;

	for (k = 0; s[k] && x + 8 <= SIDE; k++, x += 8) {
		const u16 *g = page_glyph(s[k]);

		for (j = 0; j < 8; j++)
			for (i = 0; i < 8; i++)
				set(x + i, y + j,
				    g[j * 2 + i / 4] >> (i % 4 * 4) & 0xF ?
					    white :
					    black);
	}
}

/* a corner of the screen kept inside the map, and even */
static int inside(int at, int screen)
{
	int most = (SIDE << size) - screen;

	return (at < 0 ? 0 : at > most ? most : at) & ~1;
}

void mapview_draw(int zone, const float *me, const struct xi_zone *z)
{
	const struct game_map *m;
	char line[PAGE_COLS + 1], square[8];
	float mx, my;
	int want_left, want_top, i;
	bool ok = true;

	if (!shown)
		return;
	gmap_load(DATA_FILE("gmap/maps.bin"));
	m = me ? gmap_ours(zone, me) : gmap_find(zone, 0);
	if (!m || m == failed) {
		if (!blank)
			dmaFillHalfWords(0, bgGetGfxPtr(bg), SIDE * ROWS);
		blank = true;
		nmarks = 0;
		shut();
		return;
	}
	/* the part that shows, round us and inside the map */
	mx = 256;
	my = 256;
	if (me)
		gmap_texel(m, me, &mx, &my);
	want_left = inside((int)(mx * (1 << size) / 2) - SIDE / 2, SIDE);
	want_top = inside((int)(my * (1 << size) / 2) - VIEW / 2, VIEW);
	unmark();
	if (m != loaded) {
		left = want_left;
		top = want_top;
		ok = open_map(m) && draw_part(0, 0, SIDE, VIEW);
		loaded = m;
		blank = false;
	} else if (abs(want_left - left) >= SIDE / 6 ||
		   abs(want_top - top) >= VIEW / 6) {
		int dx = want_left - left, dy = want_top - top;

		left = want_left;
		top = want_top;
		ok = abs(dx) < SIDE && abs(dy) < VIEW ?
			     scroll(dx, dy) :
			     draw_part(0, 0, SIDE, VIEW);
	}
	if (!ok) {
		failed = m;
		g_tab_dirty = 1;
		return;
	}
	for (i = 0; z && i < z->nmembers; i++) {
		const struct xi_member *p = &z->member[i];

		if (p->id != z->login->character && p->index < XI_ENTITIES &&
		    z->entity[p->index].seen)
			mark(m, z->entity[p->index].pos, blue);
	}
	if (z && g_target >= 0)
		mark(m, z->entity[g_target].pos, red);
	if (me && map_is_3d())
		mark_look(m, me);
	if (me)
		mark(m, me, white);
	square[0] = 0;
	if (me)
		gmap_square(m, me, square, sizeof(square));
	snprintf(line, sizeof(line), "%-7sSELECT: tab  Touch: zoom ", square);
	text(0, ROWS - 8, line);
}
