/* SPDX-License-Identifier: MIT */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nds.h>

#include "../../3ds/chatlog.h"
#include "../../3ds/datadir.h"
#include "../../3ds/gmap.h"
#include "../../3ds/net/xinet.h"
#include "../../3ds/target.h"
#include "chat.h"
#include "data.h"
#include "lz11.h"
#include "map.h"
#include "mapview.h"
#include "page.h"
#include "reserve.h"

#define SIDE 256
#define ROWS 192
#define HEAD (8 + 256 * 2)
/* marks: a dot this many pixels each way from its middle */
#define DOT 2
#define MARKS 16
/* the camera's look, a line of pixels this far from our dot */
#define LOOK_FROM 3
#define LOOK_TO 7

static bool shown;
static int bg;
/* the map in VRAM, and the first of its rows that shows */
static const struct game_map *loaded;
static int top = -1;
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

void mapview_show(bool on)
{
	if (on == shown)
		return;
	shown = on;
	loaded = NULL;
	top = -1;
	nmarks = 0;
	if (on) {
		videoSetModeSub(MODE_5_2D);
		bg = bgInitSub(3, BgType_Bmp8, BgSize_B8_256x256, 0, 0);
		dmaFillHalfWords(0, bgGetGfxPtr(bg), SIDE * ROWS);
		return;
	}
	videoSetModeSub(MODE_0_2D);
	page_init();
	chat_init();
	/* Y on the map opens the keyboard before the map gives way */
	if (chat_typing())
		keyboardShow();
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

/* the rows decoded, a row at a time, those that show copied to VRAM */
struct rows {
	u8 line[SIDE];
	int row;
	u16 *vram;
};

/* halfwords copied by the CPU: DMA would miss what the cache holds */
static void copy16(u16 *to, const void *from, int halfwords)
{
	const u8 *b = from;
	int i;

	for (i = 0; i < halfwords; i++)
		to[i] = b[2 * i] | b[2 * i + 1] << 8;
}

static uint8_t *next_row(void *ctx, size_t *len)
{
	struct rows *r = ctx;

	if (r->row > top && r->row <= top + ROWS)
		copy16(r->vram + (r->row - 1 - top) * SIDE / 2, r->line,
		       SIDE / 2);
	if (r->row++ >= top + ROWS) {
		*len = 0;
		return NULL;
	}
	*len = SIDE;
	return r->line;
}

/* map m's rows from first into VRAM: false when it cannot be read */
static bool load(const struct game_map *m, int first)
{
	static struct rows r;
	char path[64];
	u8 *buf, *own = NULL;
	long size;
	bool ok;
	FILE *f;

	snprintf(path, sizeof(path), "%s/gmap/%u_%u.bin", data_dir(), m->zone,
		 m->number);
	f = fopen(path, "rb");
	if (!f)
		return false;
	fseek(f, 0, SEEK_END);
	size = ftell(f);
	fseek(f, 0, SEEK_SET);
	buf = size <= RESERVE ? reserve_block() : NULL;
	if (!buf)
		buf = own = malloc(size);
	ok = buf && size > HEAD && fread(buf, 1, size, f) == (size_t)size &&
	     !memcmp(buf, "XNGM", 4);
	fclose(f);
	if (ok) {
		memcpy(colours, buf + 8, sizeof(colours));
		copy16(BG_PALETTE_SUB, colours, 256);
		white = nearest(31, 31, 31);
		black = nearest(0, 0, 0);
		red = nearest(31, 6, 6);
		blue = nearest(8, 16, 31);
		top = first;
		r.row = 0;
		r.vram = bgGetGfxPtr(bg);
		ok = !lz11_decode_to(buf + HEAD, size - HEAD, next_row, &r);
		/* the last row is copied on the call after it */
		next_row(&r, &(size_t){ 0 });
	}
	free(own);
	if (!ok)
		log_line("%s: not shown\n", path);
	return ok;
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
	    sy >= ROWS - DOT)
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

/* a dot of colour c ringed in black at the map's texel (512 square) */
static void mark(const struct game_map *m, const float p[3], u8 c)
{
	float tx, ty;

	gmap_texel(m, p, &tx, &ty);
	mark_at((int)tx / 2, (int)ty / 2 - top, c, true);
}

/* A line from our dot the way the camera looks. */
static void mark_look(const struct game_map *m, const float p[3])
{
	float right[2], ahead[2], q[3], x0, y0, x1, y1, len;
	int d;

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
	for (d = LOOK_FROM; d <= LOOK_TO; d++)
		mark_at((int)(x0 / 2 + x1 / len * d),
			(int)(y0 / 2 + y1 / len * d) - top, black, false);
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

void mapview_draw(int zone, const float *me, const struct xi_zone *z)
{
	const struct game_map *m;
	char line[PAGE_COLS + 1];
	float mx, my;
	int first, i;

	if (!shown)
		return;
	gmap_load(DATA_FILE("gmap/maps.bin"));
	m = me ? gmap_ours(zone, me) : gmap_find(zone, 0);
	if (!m) {
		if (loaded || top < 0)
			dmaFillHalfWords(0, bgGetGfxPtr(bg), SIDE * ROWS);
		loaded = NULL;
		top = 0;
		return;
	}
	first = (SIDE - ROWS) / 2;
	if (me) {
		gmap_texel(m, me, &mx, &my);
		first = (int)my / 2 - ROWS / 2;
	}
	first = first < 0 ? 0 : first > SIDE - ROWS ? SIDE - ROWS : first;
	/* rows come again only for a map or a step of a quarter screen */
	if (m != loaded || abs(first - top) >= ROWS / 4) {
		nmarks = 0;
		if (!load(m, first)) {
			loaded = NULL;
			return;
		}
		loaded = m;
	} else {
		unmark();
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
	line[0] = 0;
	if (me)
		gmap_square(m, me, line, sizeof(line));
	snprintf(line + strlen(line), sizeof(line) - strlen(line),
		 "%sSELECT: next tab", line[0] ? "  " : "");
	text(0, ROWS - 8, line);
}
