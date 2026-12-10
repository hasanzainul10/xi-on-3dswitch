/* SPDX-License-Identifier: MIT */
/*
 * Characters as 64 x 64 16-colour sprites, from tools/npcpack_nds.py's
 * pictures, with the pixels that the map or a roof covers left out.
 * That mask is what puts one behind a counter or under an arch, since
 * the map is one flat picture. Each sprite on screen takes one of 16
 * OBJ palettes and its own tiles, so at most 16 show at once: the
 * nearest ones. A slot is drawn again only when what it shows changes.
 *
 * A character with its gear's layers there (gear.c) is put together in
 * 256 colours instead, with its own extended palette.
 *
 * Offline, the zone's NPCs come from the pack's list. Online, the
 * client adds every character the server tells of, each frame.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nds.h>

#include "gear.h"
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
/*
 * Slots of 4 KB, enough for 64 x 64 in 256 colours. The last holds the
 * player's ghost: the pixels the map hides, drawn see-through on top.
 */
#define SHOWN 15
#define GHOST_SLOT 15
#define GHOST_OAM (SPRITE_COUNT - 2)
#define SLOT_GFX(k) (SPRITE_GFX + (k) * (FRAME / 2))
#define CACHED 24
/* the most characters added in a frame */
#define ADDED 128
/* a sprite's race and Look in npcs.bin */
#define KIND_BYTES 20
#define NPC_BYTES 40
/* the listed NPCs' ids: their number with this set */
#define LISTED 0x80000000u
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
	uint32_t id;
	int32_t pos[3];
	uint8_t facing, motion;
	uint16_t sprite, phase;
	bool dressed;
	struct gear_look look;
	char name[24];
	int x, y, depth;
};

/* what a sprite slot shows: drawn again when any of it changes */
struct slot {
	uint32_t id;
	bool used;
	int x, y, sprite, facing, motion, frame;
	bool dressed;
	struct gear_look look;
};

/* a sprite's file, as it is: its pictures are unpacked when drawn */
struct cached {
	int sprite;
	unsigned int used;
	uint8_t *data;
	long len;
};

/* each sprite's race and Look: face, then the eight slots */
struct kind {
	uint8_t race;
	uint16_t look[9];
};

static struct npc *listed;
static struct npc added[ADDED];
static struct kind *kinds;
static int nlisted, nadded, nkinds, npc_kinds;
static bool show_listed = true, fresh;
static char folder[64];
static struct cached cache[CACHED];
static unsigned int ticks;
static struct slot slots[SHOWN];
/* the slots' extended palettes, copied to VRAM F when they change */
static uint16_t ext_pal[SHOWN][256];
static bool ext_dirty;
static uint32_t ghost_id;
/* the ghost's tiles, as the player's slot was last drawn */
static uint16_t ghost[FRAME / 2];
static bool ghost_any;

static int u16_at(const uint8_t *p)
{
	return p[0] | p[1] << 8;
}

int npc_open(const char *dir)
{
	char path[96];
	uint8_t head[8], rec[NPC_BYTES];
	FILE *f;
	int i, k;

	snprintf(folder, sizeof(folder), "%s", dir);
	for (i = 0; i < CACHED; i++)
		cache[i].sprite = -1;
	oamInit(&oamMain, SpriteMapping_1D_128, true);
	snprintf(path, sizeof(path), "%s/npcs.bin", dir);
	f = fopen(path, "rb");
	if (!f)
		return -1;
	if (fread(head, 1, 8, f) != 8 || memcmp(head, "XNN2", 4)) {
		fclose(f);
		return -1;
	}
	nlisted = u16_at(head + 4);
	nkinds = u16_at(head + 6);
	npc_kinds = nkinds - 8;
	kinds = calloc(nkinds, sizeof(*kinds));
	listed = calloc(nlisted, sizeof(*listed));
	for (i = 0; i < nkinds && fread(rec, 1, KIND_BYTES, f) == KIND_BYTES;
	     i++) {
		kinds[i].race = rec[0];
		for (k = 0; k < 9; k++)
			kinds[i].look[k] = u16_at(rec + 2 + 2 * k);
	}
	for (i = 0; i < nlisted && fread(rec, 1, NPC_BYTES, f) == NPC_BYTES;
	     i++) {
		struct npc *n = &listed[i];

		n->id = LISTED | i;
		memcpy(n->pos, rec, 12);
		n->facing = rec[12];
		n->sprite = u16_at(rec + 14);
		memcpy(n->name, rec + 16, 24);
		n->name[23] = 0;
		map_project(n->pos, &n->x, &n->y, &n->depth);
	}
	nlisted = i;
	fclose(f);
	return 0;
}

void npc_show_listed(bool show)
{
	show_listed = show;
}

int npc_sprite(int race, const uint16_t look[9])
{
	int i;

	if (race < 1 || race > 8 || nkinds < 8)
		return -1;
	for (i = 0; look && i < npc_kinds; i++) {
		if (kinds[i].race == race &&
		    !memcmp(kinds[i].look, look, sizeof(kinds[i].look)))
			return i;
	}
	return npc_kinds + race - 1;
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

/* Whether the map at a pixel is in front of a sprite's pixel at depth d. */
static bool covered(int32_t d, int x, int y)
{
	int32_t m = map_depth(x, y);

	return m != MAP_FAR && d > m + SLACK;
}

/*
 * Puts the pixels of a picture that the map does not cover into 64 x 64
 * 4-bit tiles: 8 x 8 tiles, two pixels a byte, the left one low. Those
 * it covers go into hid, when there is one.
 */
static void mask(uint16_t *tiles, uint16_t *hid, const struct npc *n,
		 const uint8_t *pix, bool flip)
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

			uint16_t *to = tiles;

			c = (c >> ((x & 1) * 4)) & 15;
			if (!c)
				continue;
			if (covered(d, mx, my)) {
				if (!hid)
					continue;
				to = hid;
				ghost_any = true;
			}
			at = ((y >> 3) * 8 + (x >> 3)) * 32 + (y & 7) * 4 +
			     ((x & 7) >> 1);
			to[at >> 1] |= c << ((at & 1) * 8 + (x & 1) * 4);
		}
	}
}

/* mask() for 64 x 64 8-bit pixels, into 8-bit tiles. */
static void mask8(uint8_t *tiles, uint8_t *hid, const struct npc *n,
		  const uint8_t *pix, bool flip)
{
	int left = n->x - FEET_X, x, y;

	for (y = 0; y < SIZE; y++) {
		int nearer = y < FEET_Y ? ROW_NEARER : -FLOOR_NEARER;
		int32_t d = n->depth - (FEET_Y - y) * nearer / 256;
		int my = n->y - FEET_Y + y;

		for (x = 0; x < SIZE; x++) {
			int c = pix[y * SIZE + x];
			int mx = left + (flip ? SIZE - 1 - x : x);
			uint8_t *to = tiles;

			if (!c)
				continue;
			if (covered(d, mx, my)) {
				if (!hid)
					continue;
				to = hid;
				ghost_any = true;
			}
			to[((y >> 3) * 8 + (x >> 3)) * 64 + (y & 7) * 8 +
			   (x & 7)] = c;
		}
	}
}

/* Puts a dressed character into a slot in 256 colours. */
static bool draw_dressed(int slot, const struct npc *n, int frame, int facing)
{
	static uint8_t pix[FRAME];
	static uint16_t tiles[FRAME / 2];
	uint16_t *vram = SLOT_GFX(slot);
	int i;

	if (!gear_draw(&n->look, n->motion, frame, facing, pix, ext_pal[slot]))
		return false;
	ext_dirty = true;
	memset(tiles, 0, sizeof(tiles));
	mask8((uint8_t *)tiles, n->id == ghost_id ? (uint8_t *)ghost : NULL, n,
	      pix, n->facing >= DRAWN);
	for (i = 0; i < FRAME / 2; i++)
		vram[i] = tiles[i];
	return true;
}

/* Draws a character into a sprite slot's tiles and palette. */
static void draw_slot(int slot, const struct npc *n, int frame)
{
	/* nw, w and sw are ne, e and se mirrored */
	static const uint8_t drawn[8] = { 0, 1, 2, 3, 4, 3, 2, 1 };
	static uint8_t pix[PICTURE];
	uint16_t tiles[FRAME / 4];
	uint16_t *vram = SLOT_GFX(slot);
	uint16_t *pal = SPRITE_PALETTE + slot * 16;
	const struct cached *c;
	int i;

	if (n->id == ghost_id) {
		memset(ghost, 0, sizeof(ghost));
		ghost_any = false;
	}
	if (n->dressed && frame >= 0 &&
	    draw_dressed(slot, n, frame, drawn[n->facing & 7]))
		goto done;
	c = sprite_file(n->sprite);
	memset(tiles, 0, sizeof(tiles));
	if (c && frame >= 0 &&
	    picture(c, n->motion, frame, drawn[n->facing & 7], pix)) {
		for (i = 0; i < 16; i++)
			pal[i] = c->data[8 + 2 * i] | c->data[9 + 2 * i] << 8;
		mask(tiles, n->id == ghost_id ? ghost : NULL, n, pix,
		     n->facing >= DRAWN);
	}
	for (i = 0; i < FRAME / 4; i++)
		vram[i] = tiles[i];
done:
	if (n->id == ghost_id && ghost_any) {
		vram = SLOT_GFX(GHOST_SLOT);
		for (i = 0; i < FRAME / 2; i++)
			vram[i] = ghost[i];
	}
}

/* Whether any of a sprite shows on a screen of w x h map pixels at x, y. */
static bool in_view(const struct npc *n, int x, int y, int w, int h)
{
	int left = n->x - FEET_X - x, top = n->y - FEET_Y - y;

	return left > -SIZE && left < w && top > -SIZE && top < h;
}

/*
 * Puts a sprite in OAM entry j from slot k. Zoomed, it is scaled by the
 * affine matrices npc_draw sets (0 as it is, 1 mirrored) in a box twice
 * its size, about its middle.
 */
static void place(int j, int k, int gfx, const struct npc *n, int x, int y,
		  int zoom)
{
	SpriteColorFormat format = n->dressed ? SpriteColorFormat_256Color :
						SpriteColorFormat_16Color;
	bool flip = n->facing >= DRAWN;
	int mx = n->x - FEET_X + SIZE / 2, my = n->y - FEET_Y + SIZE / 2;

	if (zoom == 256) {
		oamSet(&oamMain, j, mx - SIZE / 2 - x, my - SIZE / 2 - y, 0, k,
		       SpriteSize_64x64, format, SLOT_GFX(gfx), -1, false,
		       false, flip, false, false);
		return;
	}
	oamSet(&oamMain, j, ((mx - x) * zoom >> 8) - SIZE,
	       ((my - y) * zoom >> 8) - SIZE, 0, k, SpriteSize_64x64, format,
	       SLOT_GFX(gfx), flip, true, false, false, false, false);
}

void npc_add(uint32_t id, const int32_t pos[3], float yaw, int sprite,
	     const struct gear_look *look, int motion, uint16_t phase,
	     const char *name)
{
	struct npc *n;

	if (fresh) {
		nadded = 0;
		fresh = false;
	}
	if (nadded == ADDED || sprite < 0)
		return;
	n = &added[nadded++];
	n->id = id;
	memcpy(n->pos, pos, sizeof(n->pos));
	n->facing = map_facing(yaw);
	n->sprite = sprite;
	n->motion = motion;
	n->phase = phase;
	n->dressed = look && gear_ready(look);
	if (n->dressed)
		n->look = *look;
	snprintf(n->name, sizeof(n->name), "%s", name ? name : "");
	map_project(n->pos, &n->x, &n->y, &n->depth);
}

/* The i-th of the characters there are to draw. */
static struct npc *nth(int i)
{
	int shown = show_listed ? nlisted : 0;

	return i < shown ? &listed[i] : &added[i - shown];
}

/* The motion a character is drawn in and its frame: -1 for none. */
static int frame_of(struct npc *n)
{
	const struct cached *c;
	int frames;

	if (n->dressed) {
		if (!gear_frames(&n->look, n->motion))
			n->motion = NPC_IDLE;
		frames = gear_frames(&n->look, n->motion);
		return frames ? n->phase * frames >> 16 : -1;
	}
	c = sprite_file(n->sprite);
	if (!c)
		return -1;
	if (!frames_of(c, n->motion))
		n->motion = NPC_IDLE;
	frames = frames_of(c, n->motion);
	return frames ? n->phase * frames >> 16 : -1;
}

void npc_draw(int x, int y, int zoom, bool remask)
{
	int seen[SHOWN], nseen = 0, total, i, j, ghost_k = -1;
	struct npc *ghost_n = NULL;
	int w = (SCREEN_WIDTH << 8) / zoom, h = (SCREEN_HEIGHT << 8) / zoom;

	if (fresh)
		nadded = 0;
	total = (show_listed ? nlisted : 0) + nadded;
	/* the nearest SHOWN in view, nearest first */
	for (i = 0; i < total; i++) {
		if (!in_view(nth(i), x, y, w, h))
			continue;
		for (j = nseen; j > 0; j--) {
			if (nth(seen[j - 1])->depth <= nth(i)->depth)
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
	/* free the slots of those no longer shown */
	for (i = 0; i < SHOWN; i++) {
		bool keep = false;

		for (j = 0; j < nseen; j++)
			keep |= slots[i].used &&
				nth(seen[j])->id == slots[i].id;
		slots[i].used = keep;
	}
	for (j = 0; j < nseen; j++) {
		struct npc *n = nth(seen[j]);
		int frame = frame_of(n), k;
		struct slot *s;

		for (k = 0; k < SHOWN; k++) {
			if (slots[k].used && slots[k].id == n->id)
				break;
		}
		if (k == SHOWN) {
			for (k = 0; slots[k].used; k++)
				;
			slots[k].used = true;
			slots[k].id = n->id;
			slots[k].sprite = -1;
		}
		s = &slots[k];
		if (remask || s->x != n->x || s->y != n->y ||
		    s->sprite != n->sprite || s->facing != n->facing ||
		    s->motion != n->motion || s->frame != frame ||
		    s->dressed != n->dressed ||
		    (n->dressed &&
		     memcmp(&s->look, &n->look, sizeof(n->look)))) {
			draw_slot(k, n, frame);
			s->x = n->x;
			s->y = n->y;
			s->sprite = n->sprite;
			s->facing = n->facing;
			s->motion = n->motion;
			s->frame = frame;
			s->dressed = n->dressed;
			s->look = n->look;
		}
		place(j, k, k, n, x, y, zoom);
		if (n->id == ghost_id) {
			ghost_k = k;
			ghost_n = n;
		}
	}
	oamRotateScale(&oamMain, 0, 0, (1 << 16) / zoom, (1 << 16) / zoom);
	oamRotateScale(&oamMain, 1, 0, -(1 << 16) / zoom, (1 << 16) / zoom);
	for (j = nseen; j < GHOST_OAM; j++)
		oamClearSprite(&oamMain, j);
	if (ghost_n && ghost_any) {
		place(GHOST_OAM, ghost_k, GHOST_SLOT, ghost_n, x, y, zoom);
		oamSetBlendMode(&oamMain, GHOST_OAM, SpriteMode_Blended);
	} else {
		oamClearSprite(&oamMain, GHOST_OAM);
	}
	fresh = true;
}

void npc_vblank(void)
{
	const uint16_t *from = &ext_pal[0][0];
	int i;

	if (!ext_dirty)
		return;
	/* VRAM takes no single bytes, so not memcpy() */
	vramSetBankF(VRAM_F_LCD);
	for (i = 0; i < SHOWN * 256; i++)
		VRAM_F[i] = from[i];
	vramSetBankF(VRAM_F_SPRITE_EXT_PALETTE);
	ext_dirty = false;
}

int npc_cycle_ms(int sprite, int motion)
{
	const struct cached *c = sprite >= 0 ? sprite_file(sprite) : NULL;

	if (!c || !frames_of(c, motion))
		return 0;
	return u16_at(c->data + MOTIONS_AT + 4 * motion + 2);
}

const char *npc_near(int x, int y, int reach)
{
	const char *best = NULL;
	int i, far = reach * reach + 1;
	int total = (show_listed ? nlisted : 0) + nadded;

	for (i = 0; i < total; i++) {
		struct npc *n = nth(i);
		int dx = n->x - x, dy = n->y - y;

		if (n->name[0] && dx * dx + dy * dy < far) {
			far = dx * dx + dy * dy;
			best = n->name;
		}
	}
	return best;
}

void npc_ghost(uint32_t id)
{
	ghost_id = id;
}
