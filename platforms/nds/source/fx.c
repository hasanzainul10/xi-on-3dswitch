/* SPDX-License-Identifier: MIT */
/*
 * The effects (fx.h). An .xfx is a head (frames a second, frames, the
 * glow's and the dark's 16 colours), its sounds, where each frame's
 * record is, and
 * the records: each frame's 64 x 64 cells, each on a step of the line
 * from the caster (0) to the target (STEPS), its layer and its place
 * from that step, drawn with the caster to the left. The head stays in
 * memory while an effect plays; a frame's record and cells are read
 * from the card when it is reached, into the cells npc.c lends.
 *
 * Glow cells are semi-transparent sprites, which the display adds to
 * the map (EVA and EVB 16, main.c), behind the characters; dark cells
 * are drawn as they are.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nds.h>

#include "data.h"
#include "fx.h"
#include "lz11.h"
#include "map.h"
#include "map3d.h"
#include "npc.h"
#include "page.h"
#include "pak.h"
#include "sound.h"

#define HEAD 72
#define STEPS 20
#define CELL 64
#define CELL_BYTES (CELL * CELL / 2)
#define CELL_ENTRY 16
/* a frame's cells at most, and the palettes the layers take */
#define MOST_CELLS 32
#define GLOW_PALETTE 12
#define DARK_PALETTE 13
/*
 * With a 3D map: the glow's alpha, as the 3D engine blends and cannot
 * add; the 16-colour texture format; and texture memory's bank D
 */
#define GLOW_ALPHA 20
#define TEX_16 3
#define TEX_D 0x60000
/* how many effects play at once: a new one takes the oldest's place */
#define PLAYS 2
#define MOST_FRAMES 1024
/* the biggest effect file kept whole: a DS's heap is small */
#define BLOB_MAX (160 * 1024)
#define BLOB_MAX_DS (48 * 1024)
/* the nearest an effect is drawn to the camera (1/16 yalm), in 3D */
#define FX_NEAREST 32

struct play {
	bool on;
	char path[96];
	uint32_t caster, target;
	int cx, cy, tx, ty;
	/* the caster's and target's depths, as map_project()'s */
	int32_t cd, td;
	/* the places for an id that is not seen (1/256 yalm), if placed */
	int32_t from[3], to[3];
	bool placed;
	uint64_t start;
	int fps, frames, shown;
	uint32_t *starts;
	/* the whole file, when it fits: frames then cost no card reads */
	uint8_t *blob;
	size_t blob_len;
	uint16_t palette[2][16];
	/* the frame shown's cells: step, layer, place, VRAM cell, or -1 */
	int ncells;
	struct cell {
		uint8_t step, layer;
		int16_t dx, dy;
		int8_t vram;
	} cells[MOST_CELLS];
};

static struct play plays[PLAYS];
/* which effect holds each VRAM cell, -1 for none */
static int8_t owner[NPC_FX_CELLS] = { -1, -1, -1, -1, -1, -1 };
static uint8_t packed[CELL_BYTES + CELL_BYTES / 8 + 16];
static uint8_t pixels[CELL_BYTES];
/*
 * With a 3D map, the cells as 16-colour textures and the two palettes,
 * kept here until the vblank writes them, and which are to be written
 */
static uint8_t tex_cells[NPC_FX_CELLS][CELL_BYTES];
static uint16_t tex_palette[2][16];
static uint8_t cells_dirty;
static bool palette_dirty;

static uint32_t u32_at(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static void stop(int i)
{
	int k;

	free(plays[i].starts);
	plays[i].starts = NULL;
	free(plays[i].blob);
	plays[i].blob = NULL;
	plays[i].on = false;
	for (k = 0; k < NPC_FX_CELLS; k++) {
		if (owner[k] == i)
			owner[k] = -1;
	}
}

/*
 * n bytes of an effect's file at at: in its blob, else read into
 * scratch. NULL when they are not there.
 */
static const uint8_t *view(const struct play *p, uint32_t at, uint32_t n,
			   uint8_t *scratch)
{
	if (p->blob) {
		if (at > p->blob_len || n > p->blob_len - at)
			return NULL;
		return p->blob + at;
	}
	return card_part(p->path, at, n, scratch) ? NULL : scratch;
}

/*
 * An effect's recorded sounds, after its head: each its milliseconds
 * and effect, played in its time. The frames' table follows them (at
 * *table). False when they cannot be read.
 */
static bool recorded(const char *path, int n, uint32_t *table)
{
	uint8_t sound[8];
	int i;

	for (i = 0; i < n; i++) {
		if (card_part(path, HEAD + 4 + 8 * i, 8, sound))
			return false;
		sound_later(u32_at(sound + 4), u32_at(sound));
	}
	*table = HEAD + 4 + 8 * n;
	return true;
}

/* A place (1/256 yalm) as a map pixel and its depth, as place_of(). */
static void seen_at(const int32_t at[3], int *x, int *y, int32_t *depth)
{
	int d;

	map_project(at, x, y, &d);
	*depth = d;
}

void fx_play(int n, uint32_t caster, uint32_t target, const int32_t from[3],
	     const int32_t to[3])
{
	/* the first few effects asked for, logged */
	static int logged;
	struct play *p = &plays[0];
	uint8_t head[HEAD + 4];
	const uint8_t *rows;
	uint32_t table;
	long size;
	int i;

	for (i = 0; i < PLAYS; i++) {
		if (!plays[i].on) {
			p = &plays[i];
			break;
		}
		if (plays[i].start < p->start)
			p = &plays[i];
	}
	i = (int)(p - plays);
	stop(i);
	snprintf(p->path, sizeof(p->path), "%s/fx/%d.xfx", data_dir(), n);
	if (card_part(p->path, 0, HEAD + 4, head) || memcmp(head, "XFX1", 4)) {
		if (logged < 8 && ++logged)
			log_line("effect %d: not on the card\n", n);
		return;
	}
	if (logged < 8 && ++logged)
		log_line("effect %d: played\n", n);
	p->fps = head[4];
	p->frames = head[6] | head[7] << 8;
	if (!p->fps || !p->frames || p->frames > MOST_FRAMES)
		return;
	size = card_size(p->path);
	if (size > 0 && size <= (isDSiMode() ? BLOB_MAX : BLOB_MAX_DS))
		p->blob = card_read(p->path, &p->blob_len);
	p->starts = malloc(4 * (p->frames + 1));
	if (!p->starts ||
	    !recorded(p->path, head[HEAD] | head[HEAD + 1] << 8, &table) ||
	    !(rows = view(p, table, 4 * (p->frames + 1),
			  (uint8_t *)p->starts))) {
		stop(i);
		return;
	}
	if (rows != (uint8_t *)p->starts)
		memcpy(p->starts, rows, 4 * (p->frames + 1));
	memcpy(p->palette, head + 8, sizeof(p->palette));
	p->caster = caster;
	p->target = target;
	memset(p->from, 0, sizeof(p->from));
	memset(p->to, 0, sizeof(p->to));
	if (from)
		memcpy(p->from, from, sizeof(p->from));
	if (to)
		memcpy(p->to, to, sizeof(p->to));
	p->placed = from && to;
	seen_at(p->from, &p->cx, &p->cy, &p->cd);
	seen_at(p->to, &p->tx, &p->ty, &p->td);
	p->start = xi_ms();
	p->shown = -1;
	p->ncells = 0;
	p->on = true;
}

bool fx_playing(void)
{
	int i;

	for (i = 0; i < PLAYS; i++) {
		if (plays[i].on)
			return true;
	}
	return false;
}

/* A free VRAM cell for effect i, or -1. */
static int take_cell(int i)
{
	int k;

	for (k = 0; k < NPC_FX_CELLS; k++) {
		if (owner[k] < 0) {
			owner[k] = (int8_t)i;
			return k;
		}
	}
	return -1;
}

/*
 * Unpacks a cell's picture, len bytes at src, into its VRAM, in 8 x 8
 * tiles of 4 bits, or for a 3D map into its texture, as the rows are.
 */
static bool put_cell(const uint8_t *src, uint32_t len, int k)
{
	uint16_t *vram = npc_fx_cell(k);
	int x, y;

	if (!vram || len > sizeof(packed) || lz11_size(src, len) != CELL_BYTES)
		return false;
	if (map_is_3d()) {
		if (lz11_decode(src, len, tex_cells[k]))
			return false;
		cells_dirty |= 1 << k;
		return true;
	}
	if (lz11_decode(src, len, pixels))
		return false;
	for (y = 0; y < CELL; y++) {
		for (x = 0; x < CELL; x += 4) {
			const uint8_t *row = pixels + y * (CELL / 2) + x / 2;
			int tile = (y >> 3) * 8 + (x >> 3);

			vram[tile * 16 + (y & 7) * 2 + ((x & 7) >> 2)] =
				row[0] | row[1] << 8;
		}
	}
	return true;
}

/*
 * Reads frame f of effect i: its cells into VRAM. From the card, the
 * frame's record and its pictures, which lie one after the other, are
 * each read in one go: every read waits on the card.
 */
static void load_frame(int i, int f)
{
	struct play *p = &plays[i];
	static uint8_t span[NPC_FX_CELLS * sizeof(packed)];
	uint8_t record[4 + MOST_CELLS * CELL_ENTRY];
	const uint8_t *rec, *entries, *pics = NULL;
	uint32_t lo = 0xFFFFFFFFu, hi = 0;
	int n, c, k;

	for (k = 0; k < NPC_FX_CELLS; k++) {
		if (owner[k] == i)
			owner[k] = -1;
	}
	p->ncells = 0;
	rec = view(p, p->starts[f], sizeof(record), record);
	if (!rec) {
		uint8_t count[4];

		rec = view(p, p->starts[f], 4, count);
		if (!rec)
			return;
		n = rec[0] | rec[1] << 8;
		n = n > MOST_CELLS ? MOST_CELLS : n;
		memcpy(record, rec, 2);
		if (!view(p, p->starts[f] + 4, n * CELL_ENTRY, record + 4))
			return;
		rec = record;
	}
	n = rec[0] | rec[1] << 8;
	n = n > MOST_CELLS ? MOST_CELLS : n;
	entries = rec + 4;
	for (c = 0; !p->blob && c < n && c < NPC_FX_CELLS; c++) {
		uint32_t at = u32_at(entries + c * CELL_ENTRY + 8);
		uint32_t len = u32_at(entries + c * CELL_ENTRY + 12);

		if (len > sizeof(packed))
			continue;
		lo = at < lo ? at : lo;
		hi = at + len > hi ? at + len : hi;
	}
	if (hi > lo && hi - lo <= sizeof(span))
		pics = view(p, lo, hi - lo, span);
	for (c = 0; c < n; c++) {
		const uint8_t *e = entries + c * CELL_ENTRY;
		uint32_t at = u32_at(e + 8), len = u32_at(e + 12);
		const uint8_t *src = NULL;
		struct cell *cell = &p->cells[p->ncells];

		k = take_cell(i);
		if (k < 0)
			break;
		if (len > sizeof(packed))
			src = NULL;
		else if (pics && at >= lo && at + len <= hi)
			src = pics + (at - lo);
		else
			src = view(p, at, len, packed);
		if (!src || !put_cell(src, len, k)) {
			owner[k] = -1;
			continue;
		}
		cell->step = e[0];
		cell->layer = e[1];
		cell->dx = (int16_t)(e[4] | e[5] << 8);
		cell->dy = (int16_t)(e[6] | e[7] << 8);
		cell->vram = (int8_t)k;
		p->ncells++;
	}
}

/*
 * Where entity id stands, as a map pixel, and its depth; false when it
 * is not seen.
 */
static bool place_of(const struct xi_zone *z, uint32_t id, int *x, int *y,
		     int32_t *depth)
{
	int32_t at[3];
	int i, d;

	if (z && id && id == z->login->character) {
		for (i = 0; i < 3; i++)
			at[i] = (int32_t)(z->pos[i] * 256);
		map_project(at, x, y, &d);
		*depth = d;
		return true;
	}
	for (i = 0; z && id && i < XI_ENTITIES; i++) {
		const struct xi_entity *e = &z->entity[i];

		if (!e->seen || e->id != id)
			continue;
		at[0] = (int32_t)(e->pos[0] * 256);
		at[1] = (int32_t)(e->pos[1] * 256);
		at[2] = (int32_t)(e->pos[2] * 256);
		map_project(at, x, y, &d);
		*depth = d;
		return true;
	}
	return false;
}

/* Stands a cell in the 3D map, at the depth of its step on the line. */
static void stand(const struct play *p, const struct cell *cell)
{
	bool flip = p->tx < p->cx;
	int ax = p->cx + (p->tx - p->cx) * cell->step / STEPS;
	int ay = p->cy + (p->ty - p->cy) * cell->step / STEPS;
	struct map3d_sprite s = {
		.x = ax,
		.y = ay,
		.dx = flip ? -cell->dx - CELL : cell->dx,
		.dy = cell->dy,
		.w = CELL,
		.h = CELL,
		.depth = p->cd + (p->td - p->cd) * cell->step / STEPS,
		.texture = (NPC_FX_TEX + cell->vram * CELL_BYTES) >> 3 |
			   3 << 20 | 3 << 23 | TEX_16 << 26 | 1 << 29,
		.palette = (NPC_FX_PALETTE + cell->layer * 32) / 16,
		.flip = flip,
		.alpha = cell->layer ? 31 : GLOW_ALPHA,
	};

	/* nearer than this, an effect would fill the screen */
	if (s.depth < FX_NEAREST)
		return;
	map3d_sprite(&s);
}

void fx_refresh(void)
{
	cells_dirty = (1 << NPC_FX_CELLS) - 1;
}

void fx_vblank(void)
{
	int k;

	if (!map_is_3d() || (!cells_dirty && !palette_dirty))
		return;
	if (cells_dirty) {
		vramSetBankD(VRAM_D_LCD);
		for (k = 0; k < NPC_FX_CELLS; k++) {
			uint16_t *to = VRAM_D + (NPC_FX_TEX - TEX_D) / 2 +
				       k * CELL_BYTES / 2;

			if (!(cells_dirty & 1 << k))
				continue;
			DC_FlushRange(tex_cells[k], CELL_BYTES);
			dmaCopyHalfWords(3, tex_cells[k], to, CELL_BYTES);
		}
		vramSetBankD(VRAM_D_TEXTURE_SLOT3);
		cells_dirty = 0;
	}
	if (palette_dirty) {
		const uint16_t *from = &tex_palette[0][0];

		vramSetBankF(VRAM_F_LCD);
		for (k = 0; k < 32; k++)
			VRAM_F[NPC_FX_PALETTE / 2 + k] = from[k];
		vramSetBankF(VRAM_F_TEX_PALETTE);
		palette_dirty = false;
	}
}

void fx_draw(const struct xi_zone *z, int x, int y)
{
	int i, c, o = NPC_FX_OAM;
	bool three_d = map_is_3d();

	for (i = 0; i < PLAYS; i++) {
		struct play *p = &plays[i];
		int f;

		if (!p->on)
			continue;
		f = (int)((xi_ms() - p->start) * p->fps / 1000);
		if (f >= p->frames) {
			stop(i);
			continue;
		}
		/* the camera moves: places are seen anew each frame */
		if (!place_of(z, p->caster, &p->cx, &p->cy, &p->cd) &&
		    p->placed)
			seen_at(p->from, &p->cx, &p->cy, &p->cd);
		if (!place_of(z, p->target, &p->tx, &p->ty, &p->td) &&
		    p->placed)
			seen_at(p->to, &p->tx, &p->ty, &p->td);
		if (f != p->shown) {
			p->shown = f;
			load_frame(i, f);
			for (c = 0; c < 16; c++) {
				SPRITE_PALETTE[GLOW_PALETTE * 16 + c] =
					p->palette[0][c];
				SPRITE_PALETTE[DARK_PALETTE * 16 + c] =
					p->palette[1][c];
			}
			memcpy(tex_palette, p->palette, sizeof(tex_palette));
			palette_dirty = true;
		}
		if (three_d) {
			for (c = 0; c < p->ncells; c++)
				stand(p, &p->cells[c]);
			continue;
		}
		for (c = 0; c < p->ncells && o < NPC_FX_OAM + NPC_FX_CELLS;
		     c++) {
			const struct cell *cell = &p->cells[c];
			/* drawn with the caster to the left: mirrored if not */
			bool flip = p->tx < p->cx;
			int ax = p->cx + (p->tx - p->cx) * cell->step / STEPS;
			int ay = p->cy + (p->ty - p->cy) * cell->step / STEPS;
			int sx = flip ? ax - cell->dx - CELL : ax + cell->dx;

			oamSet(&oamMain, o, sx - x, ay + cell->dy - y, 1,
			       cell->layer ? DARK_PALETTE : GLOW_PALETTE,
			       SpriteSize_64x64, SpriteColorFormat_16Color,
			       npc_fx_cell(cell->vram), -1, false, false, flip,
			       false, false);
			if (!cell->layer)
				oamSetBlendMode(&oamMain, o,
						SpriteMode_Blended);
			o++;
		}
	}
	for (; o < NPC_FX_OAM + NPC_FX_CELLS; o++)
		oamClearSprite(&oamMain, o);
}
