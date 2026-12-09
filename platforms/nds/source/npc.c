// SPDX-License-Identifier: MIT
/*
 * NPCs as 64 x 64 16-colour sprites. Each sprite is drawn once from
 * tools/npcpack_nds.py's pictures when it comes into view, and players
 * every frame, with the pixels that the map or a roof covers left out.
 * That mask is what puts an NPC behind a counter or under an arch, since
 * the map is one flat picture.
 * Each sprite on screen takes one of 16 OBJ palettes, so at most 16 NPCs
 * show at once: the nearest ones.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nds.h>

#include "lz11.h"
#include "map.h"
#include "npc.h"

#define SIZE 64
#define FEET_X 32
#define FEET_Y 56
#define DRAWN 5
#define FRAME (SIZE * SIZE)
/* a picture's bytes: 4 bits a pixel */
#define PICTURE (FRAME / 2)
/* where a sprite file's motions, then its pictures' places, start */
#define MOTIONS_AT 40
#define SHOWN 16
#define CACHED 24
#define PLAYERS 16
/* how far behind the map a pixel may be and still show, in 1/16 yalm */
#define SLACK 5
/*
 * How much nearer each sprite row above the feet is, in 1/256 of 1/16
 * yalm: tan(30 degrees), the camera's pitch, over 16 pixels a yalm,
 * times 16.
 */
#define ROW_NEARER 148
/* how much nearer the floor gets each row below the feet, likewise */
#define FLOOR_NEARER 443

struct npc {
	int32_t pos[3];
	uint8_t facing, motion;
	uint16_t sprite, phase;
	char name[24];
	int x, y, depth;
	int slot;
};

/* a sprite's file, as it is: its pictures are unpacked when drawn */
struct cached {
	int sprite;
	unsigned int used;
	uint8_t *data;
	long len;
};

/* the zone's NPCs, then this frame's players */
static struct npc *npcs;
static int count, sprites, players;
static char folder[64];
static struct cached cache[CACHED];
static unsigned int ticks;
static int slot_npc[SHOWN];

int npc_open(const char *dir)
{
	char path[96];
	uint8_t head[8], rec[40];
	FILE *f;
	int i;

	snprintf(folder, sizeof(folder), "%s", dir);
	snprintf(path, sizeof(path), "%s/npcs.bin", dir);
	f = fopen(path, "rb");
	if (!f)
		return -1;
	if (fread(head, 1, 8, f) != 8 || memcmp(head, "XNN1", 4)) {
		fclose(f);
		return -1;
	}
	count = head[4] | head[5] << 8;
	sprites = head[6] | head[7] << 8;
	npcs = calloc(count + PLAYERS, sizeof(*npcs));
	for (i = 0; i < count && fread(rec, 1, sizeof(rec), f) == sizeof(rec);
	     i++) {
		struct npc *n = &npcs[i];

		memcpy(n->pos, rec, 12);
		n->facing = rec[12];
		n->sprite = rec[14] | rec[15] << 8;
		memcpy(n->name, rec + 16, 24);
		n->name[23] = 0;
		n->slot = -1;
		map_project(n->pos, &n->x, &n->y, &n->depth);
	}
	count = i;
	fclose(f);
	for (i = 0; i < PLAYERS; i++)
		npcs[count + i].slot = -1;
	for (i = 0; i < CACHED; i++)
		cache[i].sprite = -1;
	for (i = 0; i < SHOWN; i++)
		slot_npc[i] = -1;
	oamInit(&oamMain, SpriteMapping_1D_128, false);
	return 0;
}

static uint32_t u32_at(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Whether a sprite file's head and its pictures' places fit in it. */
static bool sane(const uint8_t *d, long len)
{
	int motions, pictures = 0, i;

	if (len < MOTIONS_AT || memcmp(d, "XNS2", 4))
		return false;
	motions = d[4];
	if (len < MOTIONS_AT + 4 * motions)
		return false;
	for (i = 0; i < motions; i++)
		pictures += d[MOTIONS_AT + 4 * i] * DRAWN;
	if (len < MOTIONS_AT + 4 * motions + 4 * (pictures + 1))
		return false;
	return u32_at(d + MOTIONS_AT + 4 * motions + 4 * pictures) <=
	       (uint32_t)len;
}

/* A sprite's file, loaded if it is not cached. */
static const struct cached *sprite_file(int sprite)
{
	struct cached *c = &cache[0];
	char path[96];
	FILE *f;
	int i;

	for (i = 0; i < CACHED; i++) {
		if (cache[i].sprite == sprite) {
			cache[i].used = ++ticks;
			return &cache[i];
		}
		if (cache[i].used < c->used)
			c = &cache[i];
	}
	free(c->data);
	c->data = NULL;
	c->sprite = -1;
	snprintf(path, sizeof(path), "%s/s%d.bin", folder, sprite);
	f = fopen(path, "rb");
	if (!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	c->len = ftell(f);
	fseek(f, 0, SEEK_SET);
	c->data = malloc(c->len);
	if (c->data && fread(c->data, 1, c->len, f) == (size_t)c->len &&
	    sane(c->data, c->len)) {
		c->sprite = sprite;
		c->used = ++ticks;
	} else {
		free(c->data);
		c->data = NULL;
	}
	fclose(f);
	return c->sprite == sprite ? c : NULL;
}

/* A motion's frames in a sprite file, 0 when it has none. */
static int frames_of(const struct cached *c, int motion)
{
	return motion < c->data[4] ? c->data[MOTIONS_AT + 4 * motion] : 0;
}

/* Unpacks one picture of a sprite file into out. False when it fails. */
static bool picture(const struct cached *c, int motion, int frame, int facing,
		    uint8_t *out)
{
	const uint8_t *d = c->data, *places = d + MOTIONS_AT + 4 * d[4];
	uint32_t at, end;
	int k = 0, i;

	for (i = 0; i < motion; i++)
		k += frames_of(c, i) * DRAWN;
	k += frame * DRAWN + facing;
	at = u32_at(places + 4 * k);
	end = u32_at(places + 4 * k + 4);
	return at < end && end <= (uint32_t)c->len &&
	       lz11_size(d + at, end - at) == PICTURE &&
	       !lz11_decode(d + at, end - at, out);
}

/*
 * Puts the pixels of a picture that the map does not cover into 64 x 64
 * 4-bit tiles: 8 x 8 tiles, two pixels a byte, the left one low.
 */
static void mask(uint16_t *tiles, const struct npc *n, const uint8_t *pix,
		 bool flip)
{
	int left = n->x - FEET_X, x, y;

	for (y = 0; y < SIZE; y++) {
		int nearer = y < FEET_Y ? ROW_NEARER : -FLOOR_NEARER;
		int32_t d = n->depth - (FEET_Y - y) * nearer / 256;
		int my = n->y - FEET_Y + y;

		for (x = 0; x < SIZE; x++) {
			int c = pix[(y * SIZE + x) / 2];
			int mx = left + (flip ? SIZE - 1 - x : x);
			int at;

			c = (c >> ((x & 1) * 4)) & 15;
			if (!c || d > map_depth(mx, my) + SLACK)
				continue;
			at = ((y >> 3) * 8 + (x >> 3)) * 32 + (y & 7) * 4 +
			     ((x & 7) >> 1);
			tiles[at >> 1] |= c << ((at & 1) * 8 + (x & 1) * 4);
		}
	}
}

/* Draws an NPC into a sprite slot's tiles and palette. */
static void draw_slot(int slot, const struct npc *n)
{
	/* nw, w and sw are ne, e and se mirrored */
	static const uint8_t drawn[8] = { 0, 1, 2, 3, 4, 3, 2, 1 };
	static uint8_t pix[PICTURE];
	uint16_t tiles[FRAME / 4];
	uint16_t *vram = SPRITE_GFX + slot * (FRAME / 4);
	uint16_t *pal = SPRITE_PALETTE + slot * 16;
	const struct cached *c = sprite_file(n->sprite);
	int motion = n->motion, frames, i;

	memset(tiles, 0, sizeof(tiles));
	if (c && !frames_of(c, motion))
		motion = NPC_IDLE;
	frames = c ? frames_of(c, motion) : 0;
	if (frames && picture(c, motion, n->phase * frames >> 16,
			      drawn[n->facing & 7], pix)) {
		for (i = 0; i < 16; i++)
			pal[i] = c->data[8 + 2 * i] | c->data[9 + 2 * i] << 8;
		mask(tiles, n, pix, n->facing >= DRAWN);
	}
	for (i = 0; i < FRAME / 4; i++)
		vram[i] = tiles[i];
}

static bool in_view(const struct npc *n, int x, int y)
{
	int left = n->x - FEET_X - x, top = n->y - FEET_Y - y;

	return left > -SIZE && left < SCREEN_WIDTH && top > -SIZE &&
	       top < SCREEN_HEIGHT;
}

void npc_add_player(const int32_t pos[3], float yaw, int race, int motion,
		    uint16_t phase)
{
	struct npc *n;

	if (!npcs || players == PLAYERS || race < 1 || race > 8)
		return;
	n = &npcs[count + players++];
	memcpy(n->pos, pos, sizeof(n->pos));
	n->facing = map_facing(yaw);
	n->sprite = sprites + race - 1;
	n->motion = motion;
	n->phase = phase;
	n->name[0] = 0;
	map_project(n->pos, &n->x, &n->y, &n->depth);
}

void npc_draw(int x, int y, bool remask)
{
	int seen[SHOWN], nseen = 0, i, j;

	/* the nearest SHOWN in view, nearest first */
	for (i = 0; i < count + players; i++) {
		if (!in_view(&npcs[i], x, y))
			continue;
		for (j = nseen; j > 0; j--) {
			if (npcs[seen[j - 1]].depth <= npcs[i].depth)
				break;
			if (j < SHOWN)
				seen[j] = seen[j - 1];
		}
		if (j < SHOWN) {
			seen[j] = i;
			if (nseen < SHOWN)
				nseen++;
		}
	}
	/* free the slots of NPCs no longer shown */
	for (i = 0; i < SHOWN; i++) {
		int keep = 0;

		for (j = 0; j < nseen; j++)
			keep |= seen[j] == slot_npc[i];
		if (!keep && slot_npc[i] >= 0) {
			npcs[slot_npc[i]].slot = -1;
			slot_npc[i] = -1;
		}
	}
	for (j = 0; j < nseen; j++) {
		struct npc *n = &npcs[seen[j]];

		if (n->slot < 0) {
			for (i = 0; slot_npc[i] >= 0; i++)
				;
			slot_npc[i] = seen[j];
			n->slot = i;
			draw_slot(i, n);
		} else if (remask || seen[j] >= count) {
			draw_slot(n->slot, n);
		}
		oamSet(&oamMain, j, n->x - FEET_X - x, n->y - FEET_Y - y, 0,
		       n->slot, SpriteSize_64x64, SpriteColorFormat_16Color,
		       SPRITE_GFX + n->slot * (FRAME / 4), -1, false, false,
		       n->facing >= DRAWN, false, false);
	}
	for (j = nseen; j < SPRITE_COUNT - 1; j++)
		oamSetHidden(&oamMain, j, true);
	players = 0;
}

int npc_cycle_ms(int race, int motion)
{
	const struct cached *c;

	if (race < 1 || race > 8)
		return 0;
	c = sprite_file(sprites + race - 1);
	if (!c || !frames_of(c, motion))
		return 0;
	return c->data[MOTIONS_AT + 4 * motion + 2] |
	       c->data[MOTIONS_AT + 4 * motion + 3] << 8;
}

const char *npc_near(int x, int y, int reach)
{
	const char *best = NULL;
	int i, far = reach * reach + 1;

	for (i = 0; i < count; i++) {
		int dx = npcs[i].x - x, dy = npcs[i].y - y;

		if (dx * dx + dy * dy < far) {
			far = dx * dx + dy * dy;
			best = npcs[i].name;
		}
	}
	return best;
}
