/* SPDX-License-Identifier: MIT */
/* The 3D map (map3d.h). mesh.bin's layout is in tools/mesh_nds.py. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nds.h>

#include "../../3ds/net/xinet.h"
#include "lz11.h"
#include "map3d.h"
#include "page.h"
#include "pak.h"

#define CHUNK 256
#define HEAD 32
#define ENTRY 24
#define VIEW_HEAD 48
/*
 * a list's kind, and a chunk's roof cover: for each cell of CELL pixels,
 * how much deeper than the chunk's least the nearest roof is
 */
#define KIND_ROOF 1
#define CELL 16
#define CELLS (CHUNK / CELL)
#define NO_ROOF 0xFFFF
/* how much nearer than the player a roof is to be over them, in pixels */
#define OVER 16
/* the frames the player is out from under roofs before they show again */
#define ROOFS_BACK 20
#define MAX_VIEWS 4
/* polygon ids: a sprite's, and the see-through copy's, which must differ */
#define SPRITE_ID 3
#define GHOST_ID 4
/* chunks loaded at once, and how far past the screen a chunk is drawn */
#define CACHE 32
/* a list's pieces at most, SEGMENT pixels square (tools/mesh_nds.py) */
#define PIECES 16
#define MARGIN 128
/* how far in front of and behind the view's middle the camera sees */
#define DEPTH_RANGE 4096
/* how far behind the camera's nearest a sprite in front is drawn */
#define FRONT_GAP 256
/* GXSTAT: the geometry engine is running commands */
#define GE_BUSY (1u << 27)
/*
 * texture memory, banks A to D in LCD mode: the map's textures fill A to
 * C, and D is the characters' (npc.c)
 */
#define TEXTURE_LCD ((uint16_t *)0x06800000)
#define TEXTURE_BYTES (384 * 1024)
#define COPY_STEP 4096

struct entry {
	int16_t col, row;
	int32_t depth;
	uint32_t at, n, whole;
	uint8_t kind;
};

static char path[96];
/* mesh.bin, open while its zone is: a chunk is read with one seek */
static FILE *file;
/* a view: the camera's turn, axes and origin, and its chunks' table */
struct view {
	int turn;
	int16_t axes[9];
	int32_t origin[2];
	uint32_t chunks, at, roofed, roofs_at;
};

static struct view views[MAX_VIEWS];
static int nviews, scale;
/* a place to stand, from mesh.bin */
static int32_t start[3];
/* the view drawn, and the one the player turned to, kept across zones */
static int shown, turned;
static struct entry *entries;
static int nentries;
/*
 * the view's chunks with roofs, column and row each, by row then column,
 * and the one the player is in, read from the file when they enter it
 */
static uint8_t *cover;
static int ncover;
static uint32_t cover_at;
static int here_col = INT32_MIN, here_row;
static int32_t here_least;
static uint16_t here[CELLS * CELLS];
static bool here_roofed;
/* whether the roofs are drawn, and frames since the player left them */
static bool roofs = true;
/* the frame is left out, as the geometry engine is behind; how often */
static bool behind;
static uint32_t skipped;
static int out_from_under;
/* the player's depth, the middle of what the camera sees */
static int32_t player_depth;
static bool have_player;
static uint32_t lists_at;
static bool on;
/* a loaded list, and the frame it was last drawn in */
/* a list's pieces: each its own list, and what it covers in map pixels */
struct piece {
	const uint32_t *list;
	int32_t box[4];
};

static struct {
	int e;
	uint32_t *list;
	uint32_t drawn;
	int npieces;
	struct piece pieces[PIECES];
} cache[CACHE];
static uint32_t frame;
/* the last view's corner and middle depth, which sprites are drawn by */
static int at_x, at_y;
static int32_t at_depth;
/* the entry the last view wanted and did not have, or -1 */
static int wanted = -1;

static int16_t s16_at(const uint8_t *p)
{
	return (int16_t)(p[0] | p[1] << 8);
}

static uint32_t u32_at(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

/* n bytes of mesh.bin from byte at into out. 0 when they were read. */
static int read_at(uint32_t at, uint32_t n, void *out)
{
	return file && !fseek(file, (long)at, SEEK_SET) &&
		       fread(out, 1, n, file) == n ?
		       0 :
		       -1;
}

static void free_cache(void)
{
	int i;

	for (i = 0; i < CACHE; i++) {
		free(cache[i].list);
		cache[i].list = NULL;
		cache[i].e = -1;
	}
}

void map3d_close(void)
{
	if (!on)
		return;
	on = false;
	if (file)
		fclose(file);
	file = NULL;
	free_cache();
	free(entries);
	entries = NULL;
	nentries = 0;
	REG_DISPCNT &= ~(ENABLE_3D | DISPLAY_BG0_ACTIVE);
	vramSetBankF(VRAM_F_SPRITE_EXT_PALETTE);
	vramSetPrimaryBanks(VRAM_A_MAIN_BG_0x06000000,
			    VRAM_B_MAIN_BG_0x06020000,
			    VRAM_C_MAIN_BG_0x06040000,
			    VRAM_D_MAIN_BG_0x06060000);
}

/* Copies the textures into texture memory, a step at a time. */
static int load_textures(uint32_t bytes)
{
	uint8_t *step = malloc(COPY_STEP);
	uint32_t at;
	int bad = 0;

	if (!step || bytes > TEXTURE_BYTES) {
		free(step);
		return -1;
	}
	vramSetPrimaryBanks(VRAM_A_LCD, VRAM_B_LCD, VRAM_C_LCD, VRAM_D_LCD);
	for (at = 0; at < bytes && !bad; at += COPY_STEP) {
		uint32_t n = bytes - at < COPY_STEP ? bytes - at : COPY_STEP;

		bad = read_at(HEAD + at, n, step);
		if (!bad) {
			DC_FlushRange(step, n);
			dmaCopyHalfWords(3, step, TEXTURE_LCD + at / 2, n);
		}
	}
	vramSetPrimaryBanks(VRAM_A_TEXTURE_SLOT0, VRAM_B_TEXTURE_SLOT1,
			    VRAM_C_TEXTURE_SLOT2, VRAM_D_TEXTURE_SLOT3);
	free(step);
	return bad;
}

static void start_3d(void)
{
	static bool done;

	if (!done) {
		done = true;
		glInit();
		glEnable(GL_TEXTURE_2D | GL_BLEND);
		glClearColor(0, 0, 0, 31);
		glClearPolyID(63);
		glClearDepth(GL_MAX_DEPTH);
		glViewport(0, 0, 255, 191);
	}
	REG_BG0CNT = BG_PRIORITY(3);
	REG_DISPCNT |= ENABLE_3D | DISPLAY_BG0_ACTIVE;
	vramSetBankF(VRAM_F_TEX_PALETTE);
}

/* Reads view v's chunk table: it is the one drawn from now on. */
static int use_view(int v)
{
	const struct view *w = &views[v];
	uint8_t *table;
	int i;

	free_cache();
	free(entries);
	entries = NULL;
	nentries = 0;
	free(cover);
	cover = NULL;
	ncover = 0;
	table = malloc((size_t)w->chunks * ENTRY);
	entries = malloc(sizeof(*entries) * w->chunks);
	if (!table || !entries || read_at(w->at, w->chunks * ENTRY, table)) {
		log_line("%s: no room for view %d's %lu chunks\n", path, v,
			 (unsigned long)w->chunks);
		free(table);
		free(entries);
		entries = NULL;
		return -1;
	}
	nentries = (int)w->chunks;
	for (i = 0; i < nentries; i++) {
		const uint8_t *p = table + i * ENTRY;

		entries[i].col = s16_at(p);
		entries[i].row = s16_at(p + 2);
		entries[i].depth = (int32_t)u32_at(p + 4);
		entries[i].at = u32_at(p + 8);
		entries[i].n = u32_at(p + 12);
		entries[i].whole = u32_at(p + 16);
		entries[i].kind = p[20];
	}
	free(table);
	lists_at = w->at + w->chunks * ENTRY;
	cover = w->roofed ? malloc((size_t)w->roofed * 4) : NULL;
	if (cover && !read_at(w->roofs_at, w->roofed * 4, cover))
		ncover = (int)w->roofed;
	cover_at = w->roofs_at;
	here_col = INT32_MIN;
	shown = v;
	wanted = -1;
	return 0;
}

int map3d_open(const char *dir)
{
	uint8_t head[HEAD], at[VIEW_HEAD];
	uint32_t tex_bytes;
	uint64_t t = xi_ms();
	int i, k;

	map3d_close();
	snprintf(path, sizeof(path), "%s/mesh.bin", dir);
	file = fopen(path, "rb");
	if (read_at(0, HEAD, head) || memcmp(head, "XN3D", 4) ||
	    s16_at(head + 4) != 6) {
		if (file)
			fclose(file);
		file = NULL;
		return -1;
	}
	nviews = s16_at(head + 6);
	scale = (uint16_t)s16_at(head + 10);
	tex_bytes = u32_at(head + 12);
	for (i = 0; i < 3; i++)
		start[i] = (int32_t)u32_at(head + 16 + 4 * i);
	if (nviews < 1 || nviews > MAX_VIEWS)
		nviews = 0;
	for (i = 0; i < nviews; i++) {
		struct view *w = &views[i];

		if (read_at(HEAD + tex_bytes + i * VIEW_HEAD, VIEW_HEAD, at)) {
			nviews = 0;
			break;
		}
		w->turn = s16_at(at);
		for (k = 0; k < 9; k++)
			w->axes[k] = s16_at(at + 4 + 2 * k);
		w->origin[0] = (int32_t)u32_at(at + 22);
		w->origin[1] = (int32_t)u32_at(at + 26);
		w->chunks = u32_at(at + 30);
		w->at = u32_at(at + 34);
		w->roofed = u32_at(at + 38);
		w->roofs_at = u32_at(at + 42);
	}
	if (!nviews || use_view(turned % nviews) || load_textures(tex_bytes)) {
		log_line("%s: did not open\n", path);
		fclose(file);
		file = NULL;
		free(entries);
		entries = NULL;
		return -1;
	}
	on = true;
	start_3d();
	log_line("%s: %d views, %lu KB of textures, %lu ms\n", path, nviews,
		 (unsigned long)(tex_bytes >> 10),
		 (unsigned long)(xi_ms() - t));
	return 0;
}

int map3d_turn(int step)
{
	int v;

	if (!on || nviews < 2)
		return -1;
	v = ((shown + step) % nviews + nviews) % nviews;
	if (use_view(v)) {
		/* the view before, which fitted then */
		use_view(turned);
		return -1;
	}
	turned = v;
	log_line("view %d: turn %d\n", v, views[v].turn);
	return 0;
}

void map3d_start(int32_t pos[3])
{
	memcpy(pos, start, sizeof(start));
}

int map3d_shown(void)
{
	return shown;
}

void map3d_camera(int16_t axes[9], int32_t origin[2], int *px_scale)
{
	const struct view *w = &views[shown];

	memcpy(axes, w->axes, sizeof(w->axes));
	origin[0] = w->origin[0];
	origin[1] = w->origin[1];
	*px_scale = scale;
}

/* The first entry at or after (row, col), in the table's order. */
static int first_at(int row, int col)
{
	int lo = 0, hi = nentries;

	while (lo < hi) {
		int mid = (lo + hi) / 2;
		const struct entry *e = &entries[mid];

		if (e->row < row || (e->row == row && e->col < col))
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo;
}

static int cached(int e)
{
	int i;

	for (i = 0; i < CACHE; i++) {
		if (cache[i].e == e)
			return i;
	}
	return -1;
}

/*
 * Finds a loaded list's pieces: how many, then each one's box (4 x s16,
 * pixels from the chunk's middle) and its own list. False if they do
 * not fit what was loaded.
 */
static bool find_pieces(int c, const struct entry *e, const uint32_t *list)
{
	uint32_t words = e->whole / 4, at = 1;
	int mid_x = e->col * CHUNK + CHUNK / 2;
	int mid_y = e->row * CHUNK + CHUNK / 2;
	int k, n = words ? (int)list[0] : 0;

	if (n > PIECES)
		return false;
	for (k = 0; k < n; k++) {
		struct piece *p = &cache[c].pieces[k];
		const int16_t *box = (const int16_t *)&list[at];

		if (at + 3 > words || at + 3 + list[at + 2] > words)
			return false;
		p->box[0] = mid_x + box[0];
		p->box[1] = mid_y + box[1];
		p->box[2] = mid_x + box[2];
		p->box[3] = mid_y + box[3];
		p->list = &list[at + 2];
		at += 3 + list[at + 2];
	}
	cache[c].npieces = n;
	return true;
}

/* Whether a box covers any of the screen from (x, y). */
static bool on_screen(const int32_t *b, int x, int y)
{
	return b[2] >= x && b[0] < x + SCREEN_WIDTH && b[3] >= y &&
	       b[1] < y + SCREEN_HEIGHT;
}

static void draw(int c, int x, int y, int32_t depth)
{
	const struct entry *e = &entries[cache[c].e];
	int k;

	glPushMatrix();
	glTranslatef32(inttof32(e->col * CHUNK + CHUNK / 2 - x),
		       inttof32(e->row * CHUNK + CHUNK / 2 - y),
		       inttof32(depth - e->depth));
	glScalef32(inttof32(256), inttof32(256), inttof32(-256));
	/* the geometry engine is slow: only the pieces on screen */
	for (k = 0; k < cache[c].npieces; k++) {
		if (on_screen(cache[c].pieces[k].box, x, y))
			glCallList(cache[c].pieces[k].list);
	}
	glPopMatrix(1);
	cache[c].drawn = frame;
}

void map3d_view(int x, int y)
{
	int row, i, c, best = -1, far = INT32_MAX;
	int c0 = (x - MARGIN) >> 8, c1 = (x + SCREEN_WIDTH + MARGIN) >> 8;
	int r0 = (y - MARGIN) >> 8, r1 = (y + SCREEN_HEIGHT + MARGIN) >> 8;
	int mx = x + SCREEN_WIDTH / 2, my = y + SCREEN_HEIGHT / 2;
	int32_t depth = 0;

	if (!on)
		return;
	frame++;
	wanted = -1;
	/*
	 * the geometry engine still waiting to swap the last frame: once one
	 * frame is late, each next one would wait a frame for the FIFO, so
	 * this one is left out and the engine catches up
	 */
	behind = GFX_STATUS & GE_BUSY;
	if (behind) {
		skipped++;
		return;
	}
	/*
	 * the camera sees DEPTH_RANGE either side of the player, or without
	 * one, of the chunk nearest the view's middle
	 */
	for (row = r0; row <= r1 && !have_player; row++) {
		for (i = first_at(row, c0);
		     i < nentries && entries[i].row == row &&
		     entries[i].col <= c1;
		     i++) {
			int dx = entries[i].col * CHUNK + CHUNK / 2 - mx;
			int dy = entries[i].row * CHUNK + CHUNK / 2 - my;

			if (dx * dx + dy * dy < far) {
				far = dx * dx + dy * dy;
				depth = entries[i].depth;
			}
		}
	}
	if (have_player)
		depth = player_depth;
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glOrthof32(0, inttof32(SCREEN_WIDTH), inttof32(SCREEN_HEIGHT), 0,
		   inttof32(-DEPTH_RANGE), inttof32(DEPTH_RANGE));
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	far = INT32_MAX;
	for (row = r0; row <= r1; row++) {
		for (i = first_at(row, c0);
		     i < nentries && entries[i].row == row &&
		     entries[i].col <= c1;
		     i++) {
			int dx, dy;

			if (entries[i].kind == KIND_ROOF && !roofs)
				continue;
			c = cached(i);
			if (c >= 0) {
				draw(c, x, y, depth);
				continue;
			}
			dx = entries[i].col * CHUNK + CHUNK / 2 - mx;
			dy = entries[i].row * CHUNK + CHUNK / 2 - my;
			if (dx * dx + dy * dy < far) {
				far = dx * dx + dy * dy;
				best = i;
			}
		}
	}
	wanted = best;
	at_x = x;
	at_y = y;
	at_depth = depth;
}

bool map3d_drawn_at(int x, int y)
{
	int i;

	if (!on || x < 0 || y < 0)
		return false;
	i = first_at(y >> 8, x >> 8);
	return i < nentries && entries[i].row == y >> 8 &&
	       entries[i].col == x >> 8;
}

/* Reads the roof cover of the chunk at (col, row), if it has roofs. */
static void enter(int col, int row)
{
	int lo = 0, hi = ncover;

	here_col = col;
	here_row = row;
	here_roofed = false;
	while (lo < hi) {
		int mid = (lo + hi) / 2;
		const uint8_t *c = cover + mid * 4;
		int r = s16_at(c + 2), cc = s16_at(c);

		if (r < row || (r == row && cc < col))
			lo = mid + 1;
		else
			hi = mid;
	}
	if (lo == ncover || s16_at(cover + lo * 4) != col ||
	    s16_at(cover + lo * 4 + 2) != row)
		return;
	here_roofed =
		!read_at(cover_at + ncover * 4 + lo * 4, 4, &here_least) &&
		!read_at(cover_at + ncover * 8 + lo * sizeof(here),
			 sizeof(here), here);
}

/* Whether a roof is over map pixel (x, y) and nearer than depth. */
static bool covered(int x, int y, int32_t depth)
{
	int k;

	if (x < 0 || y < 0)
		return false;
	if (x >> 8 != here_col || y >> 8 != here_row)
		enter(x >> 8, y >> 8);
	if (!here_roofed)
		return false;
	k = ((y & (CHUNK - 1)) / CELL) * CELLS + (x & (CHUNK - 1)) / CELL;
	return here[k] != NO_ROOF && here_least + here[k] < depth - OVER;
}

void map3d_player(int x, int y, int32_t depth)
{
	player_depth = depth;
	have_player = true;
	if (covered(x, y, depth)) {
		roofs = false;
		out_from_under = 0;
	} else if (!roofs && ++out_from_under >= ROOFS_BACK) {
		roofs = true;
	}
}

int32_t map3d_player_depth(void)
{
	return player_depth;
}

uint32_t map3d_behind(void)
{
	uint32_t n = skipped;

	skipped = 0;
	return n;
}

void map3d_flush(void)
{
	if (on && !behind)
		glFlush(0);
}

void map3d_sprite(const struct map3d_sprite *s)
{
	/* rows from the top, the feet and the bottom, and their depths */
	int ys[3] = { s->top, s->top + s->feet, s->top + s->h };
	int32_t ds[3] = { s->depth - s->feet * s->rise / 256,
			  s->depth,
			  s->depth - (s->h - s->feet) * s->fall / 256 };
	int x0 = (s->left - at_x) * 16, x1 = (s->left + s->w - at_x) * 16;
	int u0 = s->flip ? s->w : 0, u1 = s->flip ? 0 : s->w;
	int i;

	if (!on || behind)
		return;
	glPushMatrix();
	if (s->front)
		glTranslatef32(0, 0, inttof32(DEPTH_RANGE - FRONT_GAP));
	glScalef32(inttof32(256), inttof32(256), inttof32(-256));
	GFX_POLY_FORMAT = POLY_ALPHA(s->alpha) | POLY_CULL_NONE |
			  POLY_ID(s->alpha == 31 ? SPRITE_ID : GHOST_ID);
	GFX_TEX_FORMAT = s->texture;
	GFX_PAL_FORMAT = s->palette;
	glColor3b(255, 255, 255);
	glBegin(GL_QUADS);
	for (i = 0; i < 2; i++) {
		int y0 = (ys[i] - at_y) * 16, y1 = (ys[i + 1] - at_y) * 16;
		int z0 = (ds[i] - at_depth) * 16;
		int z1 = (ds[i + 1] - at_depth) * 16;
		int t0 = (ys[i] - s->top) << 4, t1 = (ys[i + 1] - s->top) << 4;

		glTexCoord2t16(u0 << 4, t0);
		glVertex3v16(x0, y0, z0);
		glTexCoord2t16(u1 << 4, t0);
		glVertex3v16(x1, y0, z0);
		glTexCoord2t16(u1 << 4, t1);
		glVertex3v16(x1, y1, z1);
		glTexCoord2t16(u0 << 4, t1);
		glVertex3v16(x0, y1, z1);
	}
	glEnd();
	glPopMatrix(1);
}

bool map3d_work(void)
{
	const struct entry *e;
	uint8_t *packed;
	uint32_t *list;
	int i, c = 0;

	if (!on || wanted < 0)
		return false;
	e = &entries[wanted];
	/* the slot drawn longest ago, or an empty one */
	for (i = 0; i < CACHE; i++) {
		if (cache[i].e < 0) {
			c = i;
			break;
		}
		if (cache[i].drawn < cache[c].drawn)
			c = i;
	}
	if (cache[c].e >= 0 && cache[c].drawn == frame)
		return false;
	free(cache[c].list);
	cache[c].list = NULL;
	cache[c].e = -1;
	packed = malloc(e->n);
	list = malloc(e->whole);
	if (packed && list && !read_at(lists_at + e->at, e->n, packed) &&
	    lz11_size(packed, e->n) == e->whole &&
	    !lz11_decode(packed, e->n, (uint8_t *)list) &&
	    find_pieces(c, e, list)) {
		DC_FlushRange(list, e->whole);
		cache[c].list = list;
		cache[c].e = wanted;
		cache[c].drawn = frame;
		list = NULL;
	}
	free(packed);
	free(list);
	wanted = -1;
	return true;
}
