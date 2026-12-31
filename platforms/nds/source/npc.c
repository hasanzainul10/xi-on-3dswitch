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
 * Monsters and NPCs of one model share the data folder's m/ sprites
 * (tools/monster_nds.py), which name their motions and say where the
 * feet are. A model too long for 64 x 64 (a dragon) is 128 x 64: two
 * sprites side by side, from the two halves of its slot.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nds.h>

#include "data.h"
#include "gear.h"
#include "pak.h"
#include "lz11.h"
#include "map.h"
#include "map3d.h"
#include "motion.h"
#include "npc.h"

#define SIZE 64
#define FEET_X 32
#define FEET_Y 56
#define DRAWN 5
#define FRAME (SIZE * SIZE)
/* a picture's bytes: 4 bits a pixel */
#define PICTURE (FRAME / 2)
/* the most 64 x 64 sprites a picture is shown with, side by side */
#define WIDEST 2
/* where a sprite file's motions, then its pictures' places, start */
#define MOTIONS_AT 40
/* a motion's entry in an XNS2 file (no name) and an XNS3 one */
#define ENTRY2 4
#define ENTRY3 8
/*
 * Slots of 4 KB, enough for 64 x 64 in 256 colours: SHOWN for the
 * characters (the last HUD_SLOTS of them the HUD's in the flat map, where
 * characters are sprites), FX_SLOTS (six 64 x 64 cells of 16 colours)
 * lent to the effects (fx.c), and the last for the player's ghost: the
 * pixels the map hides, drawn every other one on top.
 */
#define SHOWN 12
#define HUD_SLOTS 3
#define FX_SLOTS 3
/* the OAM entries characters take, the nearest first: up to two each */
#define CHAR_OAM (SHOWN * WIDEST)
#define GHOST_SLOT 15
#define GHOST_OAM (SPRITE_COUNT - 2)
#define SLOT_GFX(k) (SPRITE_GFX + (k) * (FRAME / 2))
/* the sprite files kept: a DSi has 16 MB, a DS 4 */
#define CACHED 96
#define CACHED_DS 24
/*
 * A file longer than this is kept as its head alone (its motions and
 * where each picture is), each picture read from the card when it is
 * drawn: a big monster's file would fill a DS's heap.
 */
#define WHOLE_MOST (512 * 1024)
#define WHOLE_MOST_DS (16 * 1024)
/* the head's bytes read first, and the most a packed picture takes */
#define HEAD_FIRST 1024
#define PACKED_MOST (PICTURE * WIDEST * 9 / 8 + 16)
/*
 * The unpacked pictures a DSi keeps, 4 KB each: a crowd standing about
 * goes round the same few. A picture's hash gives its set, and it is in
 * one of the set's WAYS places.
 */
#define KEPT_SETS 64
#define WAYS 4
/*
 * A motion shorter than this (ms) is one pose, held by a loop of two
 * ticks: many of a town's NPCs stand so. Its frames look the same, and
 * going round them would draw the NPC again every frame.
 */
#define POSE_MS 100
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
 * With a 3D map, each slot's picture is a texture in bank D, texture slot
 * 3, a 128 x 64 one's room each, its palette at its slot in bank F: in 256
 * colours for the dressed, in 16 as it is unpacked for the others. The
 * player's see-through copy is drawn in front of all, this faint, so what
 * hides them lets them show through.
 */
#define TEX_BASE 0x60000
#define TEX_SLOT (SIZE * SIZE * WIDEST)
#define TEX_16 3
#define TEX_256 4
#define GHOST_ALPHA 10
/* frames until a slot whose picture was not there is drawn again */
#define RETRY 16
#define ROW_NEARER NPC_ROW_NEARER
#define FLOOR_NEARER NPC_FLOOR_NEARER
_Static_assert(TEX_BASE + SHOWN * TEX_SLOT <= NPC_FX_TEX,
	       "the characters' textures run into the effects'");
_Static_assert(SHOWN * 256 * 2 <= NPC_FX_PALETTE,
	       "the characters' palettes run into the effects'");

struct npc {
	uint32_t id;
	int32_t pos[3];
	/* cols: how many 64 x 64 sprites wide its picture is */
	uint8_t facing, motion, feet, cols;
	uint16_t phase;
	/* a listed NPC's yaw, the game's, which its facing follows */
	float yaw;
	/* the value of views it was faced at */
	uint32_t faced;
	int sprite;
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
	/* with a 3D map, frames until a picture not yet there is tried again */
	int retry;
};

/*
 * A sprite's file, as it is, or its head alone (part): its pictures are
 * unpacked when drawn. len is the whole file's length, have how much of
 * it data holds.
 */
struct cached {
	int sprite;
	unsigned int used;
	uint8_t *data;
	long len, have;
	bool part;
	char path[96];
	/* its motion entries' size, the feet's row, 64 x 64 sprites wide */
	int entry, feet, cols;
};

/* an unpacked picture kept: the k-th of a sprite's file */
struct kept {
	int sprite, k;
	unsigned int used;
	uint8_t *data;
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
/* the listed NPCs are not yet placed for the camera */
static bool unplaced;
/* counts the camera's places: a listed NPC is faced once for each */
static uint32_t views = 1;
static char folder[64];
static struct cached cache[CACHED];
static struct kept kept[KEPT_SETS][WAYS];
static unsigned int ticks;
static struct slot slots[SHOWN];
/* each slot's first picture row with anything drawn, for a name's place */
static uint8_t head_of[SHOWN];
/* the slots' extended palettes, copied to VRAM F when they change */
static uint16_t ext_pal[SHOWN][256];
/* the slots whose palette VRAM is to take */
static uint16_t pal_dirty;
/* for the log: pictures drawn again, unpacked, not there, and the ticks */
static struct npc_work work;
static uint32_t ghost_id;
/* the ghost's tiles, as the player's slot was last drawn */
static uint16_t ghost[FRAME / 2];
static bool ghost_any;
/* with a 3D map: the slots' textures, and which ones VRAM is to take */
static uint8_t tex3d[SHOWN][TEX_SLOT];
static uint16_t tex_dirty;
/* how much of each slot's texture its picture takes */
static int tex_bytes[SHOWN] = { [0 ... SHOWN - 1] = FRAME };
/* the slots whose texture is in 16 colours */
static uint16_t tex_packed;

static int u16_at(const uint8_t *p)
{
	return p[0] | p[1] << 8;
}

/* Lets go of the zone's NPCs and the sprites kept. */
static void close_npcs(void)
{
	static bool started;
	int i;

	if (!started) {
		oamInit(&oamMain, SpriteMapping_1D_128, true);
		started = true;
	}
	free(kinds);
	free(listed);
	kinds = NULL;
	listed = NULL;
	nkinds = npc_kinds = nlisted = nadded = 0;
	for (i = 0; i < CACHED; i++) {
		free(cache[i].data);
		cache[i].data = NULL;
		cache[i].sprite = -1;
	}
	/* a zone's own sprites have the next one's numbers */
	for (i = 0; i < KEPT_SETS * WAYS; i++) {
		free(kept[i / WAYS][i % WAYS].data);
		memset(&kept[i / WAYS][i % WAYS], 0, sizeof(kept[0][0]));
	}
	for (i = 0; i < SHOWN; i++)
		slots[i].used = false;
}

/*
 * The yaw (the game's: 0 east, radians) of a facing in npcs.bin, which
 * is the screen's from tools/npcpack_nds.py's camera, turned 45 degrees.
 */
static float listed_yaw(int facing)
{
	/* the screen's angle, anticlockwise from its right, as map_facing() */
	float a = (float)((facing + 6) & 7) * (float)(M_PI / 4);
	float t = (float)(M_PI / 4), sx = cosf(a), sy = sinf(a);
	float vx = sx * cosf(t) + sy * sinf(t);
	float vz = -sx * sinf(t) + sy * cosf(t);

	return atan2f(-vz, vx);
}

int npc_open(const char *dir)
{
	char path[96];
	uint8_t head[8], rec[NPC_BYTES];
	FILE *f;
	int i, k;

	close_npcs();
	snprintf(folder, sizeof(folder), "%s", dir);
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
	if (!kinds || !listed) {
		fclose(f);
		close_npcs();
		return -1;
	}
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
		n->yaw = listed_yaw(rec[12]);
		n->facing = map_facing(n->yaw);
		n->sprite = u16_at(rec + 14);
		n->feet = FEET_Y;
		n->cols = 1;
		memcpy(n->name, rec + 16, 24);
		n->name[23] = 0;
		map_project(n->pos, &n->x, &n->y, &n->depth);
	}
	nlisted = i;
	unplaced = true;
	fclose(f);
	return 0;
}

bool npc_listed_place(int i, int32_t pos[3])
{
	if (i < 0 || i >= nlisted)
		return false;
	memcpy(pos, listed[i].pos, sizeof(listed[i].pos));
	return true;
}

void npc_turned(void)
{
	bool moved = map_camera_moved();
	int i;

	if (!show_listed || (!moved && !unplaced))
		return;
	unplaced = false;
	views++;
	for (i = 0; i < nlisted; i++) {
		struct npc *n = &listed[i];

		map_project(n->pos, &n->x, &n->y, &n->depth);
	}
}

void npc_show_listed(bool show)
{
	show_listed = show;
}

int npc_sprite(int race, const uint16_t look[9])
{
	int i;

	/* 29 to 31 are the children */
	if (race < 1 || (race > 8 && (race < 29 || race > 31)) || nkinds < 8)
		return -1;
	for (i = 0; look && i < npc_kinds; i++) {
		if (kinds[i].race == race &&
		    !memcmp(kinds[i].look, look, sizeof(kinds[i].look)))
			return i;
	}
	/* the plain sprites are of the grown races only */
	return race > 8 ? -1 : npc_kinds + race - 1;
}

int npc_model_sprite(int model)
{
	return model > 0 ? NPC_MODEL + model : -1;
}

static uint32_t u32_at(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

/* where a file's frames for its entry e are */
static const uint8_t *entry_at(const struct cached *c, int e)
{
	return c->data + MOTIONS_AT + c->entry * e + c->entry - 4;
}

/*
 * Whether a sprite file's head and its pictures' places fit in it: an
 * XNS2 one, its feet at FEET_Y, or an XNS3 one, which says where.
 */
static bool sane(struct cached *c)
{
	const uint8_t *d = c->data;
	int motions, pictures = 0, i;

	if (c->have < MOTIONS_AT)
		return false;
	if (!memcmp(d, "XNS2", 4)) {
		c->entry = ENTRY2;
		c->feet = FEET_Y;
		c->cols = 1;
	} else if (!memcmp(d, "XNS3", 4) && d[6] < SIZE && d[7] < WIDEST) {
		c->entry = ENTRY3;
		c->feet = d[6];
		c->cols = d[7] + 1;
	} else {
		return false;
	}
	motions = d[4];
	if (c->have < MOTIONS_AT + c->entry * motions)
		return false;
	for (i = 0; i < motions; i++)
		pictures += *entry_at(c, i) * DRAWN;
	if (c->have < MOTIONS_AT + c->entry * motions + 4 * (pictures + 1))
		return false;
	return u32_at(d + MOTIONS_AT + c->entry * motions + 4 * pictures) <=
	       (uint32_t)c->len;
}

/* A motion's entry in a sprite file, -1 when the file lacks it. */
static int entry_of(const struct cached *c, int motion)
{
	if (c->entry == ENTRY2)
		return motion <= MOTION_RUN && motion < c->data[4] ? motion :
								     -1;
	return motion_find(c->data + MOTIONS_AT, c->data[4], ENTRY3, motion);
}

/*
 * A sprite's file, loaded if it is not cached. A file that is not there
 * is cached as missing, so the card is not asked again each frame.
 */
/*
 * A race and Look's sprite among every zone's:
 * npc/<race>/<face, 2 hex digits><the eight slots, 4 each>.bin.
 */
static void shared_path(char *path, size_t size, const struct kind *k)
{
	int n = snprintf(path, size, "%s/npc/%d/%02x", data_dir(), k->race,
			 k->look[0] & 0xff);
	int i;

	for (i = 1; i < 9 && n > 0 && (size_t)n < size; i++)
		n += snprintf(path + n, size - n, "%04x", k->look[i]);
	if (n > 0 && (size_t)n < size)
		snprintf(path + n, size - n, ".bin");
}

/*
 * How many bytes of a sprite file its head takes (its motions and its
 * pictures' places), as far as the have bytes at d tell.
 */
static long head_size(const uint8_t *d, long have)
{
	int entry = memcmp(d, "XNS2", 4) ? ENTRY3 : ENTRY2, pictures = 0, i;

	if (have < MOTIONS_AT)
		return MOTIONS_AT;
	if (have < MOTIONS_AT + entry * d[4])
		return MOTIONS_AT + entry * d[4];
	for (i = 0; i < d[4]; i++)
		pictures += d[MOTIONS_AT + entry * i + entry - 4] * DRAWN;
	return MOTIONS_AT + entry * d[4] + 4 * (pictures + 1);
}

/* Reads a file's head alone into c: false when it fails. */
static bool read_head(struct cached *c)
{
	long need = c->len < HEAD_FIRST ? c->len : HEAD_FIRST;
	int tries;

	c->have = 0;
	for (tries = 0; tries < 3 && need > c->have; tries++) {
		uint8_t *more = realloc(c->data, need);

		if (!more || need > c->len ||
		    card_part(c->path, 0, need, more)) {
			free(more);
			c->data = NULL;
			return false;
		}
		c->data = more;
		c->have = need;
		need = head_size(c->data, c->have);
	}
	return need <= c->have;
}

static const struct cached *sprite_file(int sprite)
{
	struct cached *c = &cache[0];
	size_t len = 0;
	int i;

	for (i = 0; i < (isDSiMode() ? CACHED : CACHED_DS); i++) {
		if (cache[i].sprite == sprite) {
			cache[i].used = ++ticks;
			return cache[i].data ? &cache[i] : NULL;
		}
		if (cache[i].used < c->used)
			c = &cache[i];
	}
	if (!gear_may_load())
		return NULL;
	free(c->data);
	c->data = NULL;
	c->sprite = sprite;
	c->used = ++ticks;
	if (sprite >= NPC_MODEL)
		snprintf(c->path, sizeof(c->path), "%s/m/%d.bin", data_dir(),
			 sprite - NPC_MODEL);
	else
		snprintf(c->path, sizeof(c->path), "%s/s%d.bin", folder,
			 sprite);
	c->len = card_size(c->path);
	if (c->len < 0 && sprite < nkinds) {
		shared_path(c->path, sizeof(c->path), &kinds[sprite]);
		c->len = card_size(c->path);
	}
	c->part = c->len > (isDSiMode() ? WHOLE_MOST : WHOLE_MOST_DS);
	if (c->len < 0) {
		c->data = NULL;
	} else if (c->part) {
		read_head(c);
	} else {
		c->data = card_read(c->path, &len);
		c->have = (long)len;
	}
	if (c->data && !sane(c)) {
		free(c->data);
		c->data = NULL;
	}
	return c->data ? c : NULL;
}

/* A motion's frames in a sprite file, 0 when it has none. */
static int frames_of(const struct cached *c, int motion)
{
	int e = entry_of(c, motion);

	return e < 0 ? 0 : *entry_at(c, e);
}

/*
 * The place for picture k of a sprite: its own when it is kept (*have),
 * else the one of its set used longest ago. NULL when there is no memory.
 */
static struct kept *kept_at(int sprite, int k, bool *have)
{
	struct kept *set = kept[(sprite * 37 + k) & (KEPT_SETS - 1)];
	struct kept *old = set;
	int i;

	*have = false;
	for (i = 0; i < WAYS; i++) {
		if (set[i].used && set[i].sprite == sprite && set[i].k == k) {
			set[i].used = ++ticks;
			*have = true;
			return &set[i];
		}
		if (set[i].used < old->used)
			old = &set[i];
	}
	if (!old->data)
		old->data = malloc(PICTURE * WIDEST);
	old->used = 0;
	return old->data ? old : NULL;
}

/* Unpacks one picture of a sprite file into out. False when it fails. */
static bool picture(const struct cached *c, int motion, int frame, int facing,
		    uint8_t *out)
{
	static uint8_t packed[PACKED_MOST];
	const uint8_t *d = c->data, *places = d + MOTIONS_AT + c->entry * d[4];
	const uint8_t *src;
	struct kept *keep = NULL;
	uint32_t at, end;
	int e = entry_of(c, motion), k = 0, i;
	bool have;

	if (e < 0)
		return false;
	for (i = 0; i < e; i++)
		k += *entry_at(c, i) * DRAWN;
	k += frame * DRAWN + facing;
	at = u32_at(places + 4 * k);
	end = u32_at(places + 4 * k + 4);
	if (at >= end || end > (uint32_t)c->len)
		return false;
	if (isDSiMode()) {
		keep = kept_at(c->sprite, k, &have);
		if (have) {
			memcpy(out, keep->data, PICTURE * c->cols);
			return true;
		}
	}
	src = d + at;
	if (c->part) {
		if (end - at > PACKED_MOST ||
		    card_part(c->path, at, end - at, packed))
			return false;
		src = packed;
	}
	work.unpacked++;
	if (lz11_size(src, end - at) != PICTURE * c->cols ||
	    lz11_decode(src, end - at, out))
		return false;
	if (keep) {
		memcpy(keep->data, out, PICTURE * c->cols);
		keep->sprite = c->sprite;
		keep->k = k;
		keep->used = ++ticks;
	}
	return true;
}

/*
 * Notes the first row of a w pixels wide picture with a pixel in it, for
 * slot: a byte a pixel, or two to a byte (the left one low).
 */
static void note_head(int slot, const uint8_t *px, int w, bool packed)
{
	int row = packed ? w / 2 : w, i;

	for (i = 0; i < row * SIZE; i++)
		if (px[i]) {
			head_of[slot] = i / row;
			return;
		}
}

/* Whether the map at a pixel is in front of a sprite's pixel at depth d. */
static bool covered(int32_t d, int x, int y)
{
	int32_t m = map_depth(x, y);

	return m != MAP_FAR && d > m + SLACK;
}

/*
 * Puts the pixels of a picture that the map does not cover into 4-bit
 * tiles, a 64 x 64 sprite's after another's for a wide one: 8 x 8 tiles,
 * two pixels a byte, the left one low. Those it covers go into hid,
 * when there is one.
 */
static void mask(uint16_t *tiles, uint16_t *hid, const struct npc *n,
		 const uint8_t *pix, bool flip)
{
	int w = SIZE * n->cols, left = n->x - w / 2, x, y;

	for (y = 0; y < SIZE; y++) {
		int nearer = y < n->feet ? ROW_NEARER : -FLOOR_NEARER;
		int32_t d = n->depth - (n->feet - y) * nearer / 256;
		int my = n->y - n->feet + y;

		for (x = 0; x < w; x++) {
			int c = pix[(y * w + x) / 2];
			int mx = left + (flip ? w - 1 - x : x);
			int sx = x & (SIZE - 1);
			int at;

			uint16_t *to = tiles;

			c = (c >> ((x & 1) * 4)) & 15;
			if (!c)
				continue;
			if (covered(d, mx, my)) {
				/*
				 * what hides a character lets every other pixel
				 * show, which reads as see-through
				 */
				if ((mx + my) & 1)
					continue;
				if (hid) {
					to = hid;
					ghost_any = true;
				}
			}
			at = x / SIZE * PICTURE +
			     ((y >> 3) * 8 + (sx >> 3)) * 32 + (y & 7) * 4 +
			     ((sx & 7) >> 1);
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
		int nearer = y < n->feet ? ROW_NEARER : -FLOOR_NEARER;
		int32_t d = n->depth - (n->feet - y) * nearer / 256;
		int my = n->y - n->feet + y;

		for (x = 0; x < SIZE; x++) {
			int c = pix[y * SIZE + x];
			int mx = left + (flip ? SIZE - 1 - x : x);
			uint8_t *to = tiles;

			if (!c)
				continue;
			if (covered(d, mx, my)) {
				/*
				 * what hides a character lets every other pixel
				 * show, which reads as see-through
				 */
				if ((mx + my) & 1)
					continue;
				if (hid) {
					to = hid;
					ghost_any = true;
				}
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
	pal_dirty |= 1 << slot;
	note_head(slot, pix, SIZE, false);
	memset(tiles, 0, sizeof(tiles));
	mask8((uint8_t *)tiles, n->id == ghost_id ? (uint8_t *)ghost : NULL, n,
	      pix, n->facing >= DRAWN);
	for (i = 0; i < FRAME / 2; i++)
		vram[i] = tiles[i];
	return true;
}

/*
 * Draws a character into a slot's texture and palette, for a 3D map: as
 * a picture is, row by row. False when its picture is not there yet, and
 * the slot is left clear.
 */
static bool draw_texture(int slot, const struct npc *n, int frame)
{
	static const uint8_t drawn[8] = { 0, 1, 2, 3, 4, 3, 2, 1 };
	uint8_t *tex = tex3d[slot];
	const struct cached *c;
	int i;

	tex_dirty |= 1 << slot;
	pal_dirty |= 1 << slot;
	tex_packed &= ~(1 << slot);
	tex_bytes[slot] = FRAME * n->cols;
	if (n->dressed && frame >= 0 &&
	    gear_draw(&n->look, n->motion, frame, drawn[n->facing & 7], tex,
		      ext_pal[slot])) {
		note_head(slot, tex, SIZE, false);
		return true;
	}
	c = sprite_file(n->sprite);
	if (!c || frame < 0 || c->cols != n->cols ||
	    !picture(c, n->motion, frame, drawn[n->facing & 7], tex)) {
		memset(tex, 0, tex_bytes[slot]);
		return false;
	}
	tex_packed |= 1 << slot;
	tex_bytes[slot] = PICTURE * n->cols;
	for (i = 0; i < 16; i++)
		ext_pal[slot][i] = c->data[8 + 2 * i] | c->data[9 + 2 * i] << 8;
	note_head(slot, tex, SIZE * n->cols, true);
	return true;
}

/* Stands a character in the 3D map, from its slot's texture. */
static void stand(int slot, const struct npc *n, bool ghostly)
{
	int w = SIZE * n->cols;
	struct map3d_sprite s = {
		.x = n->x,
		.y = n->y,
		.dx = -w / 2,
		.dy = -n->feet,
		.w = w,
		.h = SIZE,
		.depth = n->depth,
		.texture = (TEX_BASE + slot * TEX_SLOT) >> 3 |
			   (n->cols == 2 ? 4 : 3) << 20 | 3 << 23 |
			   (tex_packed >> slot & 1 ? TEX_16 : TEX_256) << 26 |
			   1 << 29,
		.palette = slot * 256 * 2 / 16,
		.flip = n->facing >= DRAWN,
		.alpha = ghostly ? GHOST_ALPHA : 31,
		.ghost = ghostly,
	};

	map3d_sprite(&s);
}

/* Draws a character into a sprite slot's tiles and palette. */
static void draw_slot(int slot, const struct npc *n, int frame)
{
	/* nw, w and sw are ne, e and se mirrored */
	static const uint8_t drawn[8] = { 0, 1, 2, 3, 4, 3, 2, 1 };
	static uint8_t pix[PICTURE * WIDEST];
	static uint16_t tiles[FRAME / 4 * WIDEST];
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
	if (c && frame >= 0 && c->cols == n->cols &&
	    picture(c, n->motion, frame, drawn[n->facing & 7], pix)) {
		for (i = 0; i < 16; i++)
			pal[i] = c->data[8 + 2 * i] | c->data[9 + 2 * i] << 8;
		note_head(slot, pix, SIZE * n->cols, true);
		/* the player is never wide: the ghost has one sprite's room */
		mask(tiles, n->id == ghost_id && n->cols == 1 ? ghost : NULL, n,
		     pix, n->facing >= DRAWN);
	}
	for (i = 0; i < FRAME / 4 * n->cols; i++)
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
	/* near a cutscene's camera the picture is many times its size */
	int scale = map_sprite_scale(n->depth);
	int wide = SIZE * n->cols * scale >> 8, high = SIZE * scale >> 8;
	int left = n->x - wide / 2 - x;
	int top = n->y - (n->feet * scale >> 8) - y;

	return left > -wide && left < w && top > -high && top < h;
}

/*
 * Puts part p of a sprite (0, or 1 for a wide one's right half) in OAM
 * entry j from slot k. Mirrored, each half is mirrored and the halves
 * change places. Zoomed, it is scaled by the affine matrices npc_draw
 * sets (0 as it is, 1 mirrored) in a box twice its size, about its
 * middle.
 */
static void place(int j, int k, int gfx, const struct npc *n, int p, int x,
		  int y, int zoom)
{
	SpriteColorFormat format = n->dressed ? SpriteColorFormat_256Color :
						SpriteColorFormat_16Color;
	bool flip = n->facing >= DRAWN;
	int col = flip ? n->cols - 1 - p : p;
	int mx = n->x - SIZE * n->cols / 2 + col * SIZE + SIZE / 2;
	int my = n->y - n->feet + SIZE / 2;
	uint16_t *tiles = SLOT_GFX(gfx) + p * (FRAME / 4);

	if (zoom == 256) {
		oamSet(&oamMain, j, mx - SIZE / 2 - x, my - SIZE / 2 - y, 1, k,
		       SpriteSize_64x64, format, tiles, -1, false, false, flip,
		       false, false);
		return;
	}
	oamSet(&oamMain, j, ((mx - x) * zoom >> 8) - SIZE,
	       ((my - y) * zoom >> 8) - SIZE, 1, k, SpriteSize_64x64, format,
	       tiles, flip, true, false, false, false, false);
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
	if (nadded == ADDED)
		return;
	n = &added[nadded];
	n->dressed = false;
	if (look) {
		n->look = *look;
		n->dressed = gear_ready(&n->look);
		/* on foot, out of the stance, while its layers are read */
		if (!n->dressed && (n->look.kind || n->look.shot ||
				    n->look.ride || n->look.work)) {
			n->look.kind = 0;
			n->look.shot = 0;
			n->look.ride = 0;
			n->look.mount = 0;
			n->look.work = 0;
			n->dressed = gear_ready(&n->look);
		}
	}
	if (sprite < 0 && !n->dressed)
		return;
	nadded++;
	n->id = id;
	memcpy(n->pos, pos, sizeof(n->pos));
	n->facing = map_facing(yaw);
	n->sprite = sprite;
	n->motion = motion;
	n->phase = phase;
	n->feet = FEET_Y;
	n->cols = 1;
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
	int frames, e;

	if (n->dressed) {
		/* some kinds have fewer attacks, and battle layers no idle */
		if (!gear_frames(&n->look, n->motion))
			n->motion = !n->look.kind ? MOTION_IDLE :
				    n->motion > MOTION_ATTACK0 ?
						    MOTION_ATTACK0 :
						    MOTION_BATTLE;
		frames = gear_frames(&n->look, n->motion);
		return frames ? n->phase * frames >> 16 : -1;
	}
	c = sprite_file(n->sprite);
	if (!c)
		return -1;
	n->feet = c->feet;
	n->cols = c->cols;
	if (!frames_of(c, n->motion))
		n->motion = MOTION_IDLE;
	e = entry_of(c, n->motion);
	if (e < 0 || !*entry_at(c, e))
		return -1;
	if (u16_at(entry_at(c, e) + 2) < POSE_MS)
		return 0;
	return n->phase * *entry_at(c, e) >> 16;
}

/* half of the widest name over a head, in pixels */
#define NAME_HALF 64
/* the last npc_draw()'s view, for npc_head() */
static int view_x, view_y, view_zoom = 256;

bool npc_at(const int32_t pos[3], int *sx, int *sy, int *depth)
{
	int x, y;

	map_project(pos, &x, &y, depth);
	*sx = (x - view_x) * view_zoom >> 8;
	*sy = (y - (SIZE / 4 * map_sprite_scale(*depth) >> 8) - view_y) *
		      view_zoom >>
	      8;
	return *sx >= 0 && *sx < SCREEN_WIDTH && *sy >= 0 &&
	       *sy < SCREEN_HEIGHT;
}

bool npc_head(uint32_t id, int *sx, int *sy, int *depth)
{
	int total = (show_listed ? nlisted : 0) + nadded, i;

	for (i = 0; i < total; i++) {
		const struct npc *n = nth(i);
		int top, row = SIZE / 8, k;

		if (n->id != id)
			continue;
		for (k = 0; k < SHOWN; k++)
			if (slots[k].used && slots[k].id == id)
				row = head_of[k];
		/* the sprite's top row with anything drawn */
		top = n->y - ((n->feet - row) * map_sprite_scale(n->depth) >> 8);
		*sx = (n->x - view_x) * view_zoom >> 8;
		*sy = (top - view_y) * view_zoom >> 8;
		*depth = n->depth;
		/* the camera at our head: we are not drawn */
		if (id == ghost_id && map3d_close_up())
			return false;
		return *sx > -NAME_HALF && *sx < SCREEN_WIDTH + NAME_HALF &&
		       *sy >= 0 && *sy < SCREEN_HEIGHT + SIZE;
	}
	return false;
}

void npc_draw(int x, int y, int zoom, bool remask)
{
	int seen[SHOWN], nseen = 0, total, i, j, p, o = 0, ghost_k = -1;
	struct npc *ghost_n = NULL;
	bool three_d = map_is_3d();
	int w = (SCREEN_WIDTH << 8) / zoom, h = (SCREEN_HEIGHT << 8) / zoom;
	int most = three_d ? SHOWN : SHOWN - HUD_SLOTS;

	view_x = x;
	view_y = y;
	view_zoom = zoom;
	if (fresh)
		nadded = 0;
	total = (show_listed ? nlisted : 0) + nadded;
	/* the nearest in view, nearest first */
	for (i = 0; i < total; i++) {
		if (!in_view(nth(i), x, y, w, h))
			continue;
		for (j = nseen; j > 0; j--) {
			if (nth(seen[j - 1])->depth <= nth(i)->depth)
				break;
			if (j < most)
				seen[j] = seen[j - 1];
		}
		if (j < most) {
			seen[j] = i;
			if (nseen < most)
				nseen++;
		}
	}
	/* free the slots of those no longer shown */
	for (i = 0; i < SHOWN; i++) {
		bool keep = false;

		for (j = 0; j < nseen && i < most; j++)
			keep |= slots[i].used &&
				nth(seen[j])->id == slots[i].id;
		slots[i].used = keep;
	}
	for (j = 0; j < nseen; j++) {
		struct npc *n = nth(seen[j]);
		int frame = frame_of(n), k;
		struct slot *s;

		/* a listed NPC's turns with the camera; an added one is set */
		if (three_d && seen[j] < total - nadded && n->faced != views) {
			n->facing = map_facing(n->yaw);
			n->faced = views;
		}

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
			slots[k].retry = 0;
			head_of[k] = SIZE / 8;
		}
		s = &slots[k];
		if ((!three_d && (remask || s->x != n->x || s->y != n->y)) ||
		    (s->retry && !--s->retry) || s->sprite != n->sprite ||
		    s->facing != n->facing || s->motion != n->motion ||
		    s->frame != frame || s->dressed != n->dressed ||
		    (n->dressed &&
		     memcmp(&s->look, &n->look, sizeof(n->look)))) {
			uint64_t began = systemCounterGetTicks();

			s->retry = 0;
			if (three_d && !draw_texture(k, n, frame)) {
				s->retry = RETRY;
				work.missing++;
			} else if (!three_d) {
				draw_slot(k, n, frame);
			}
			work.drawn++;
			work.dressed += n->dressed;
			work.ticks +=
				(uint32_t)(systemCounterGetTicks() - began);
			s->x = n->x;
			s->y = n->y;
			s->sprite = n->sprite;
			s->facing = n->facing;
			s->motion = n->motion;
			s->frame = frame;
			s->dressed = n->dressed;
			s->look = n->look;
		}
		if (three_d) {
			/* the camera at our head: we are not drawn */
			if (n->id == ghost_id && map3d_close_up())
				continue;
			stand(k, n, false);
			if (n->id == ghost_id)
				stand(k, n, true);
			continue;
		}
		for (p = 0; p < n->cols; p++)
			place(o++, k, k, n, p, x, y, zoom);
		if (n->id == ghost_id) {
			ghost_k = k;
			ghost_n = n;
		}
	}
	oamRotateScale(&oamMain, 0, 0, (1 << 16) / zoom, (1 << 16) / zoom);
	oamRotateScale(&oamMain, 1, 0, -(1 << 16) / zoom, (1 << 16) / zoom);
	for (; o < CHAR_OAM; o++)
		oamClearSprite(&oamMain, o);
	if (ghost_n && ghost_any) {
		place(GHOST_OAM, ghost_k, GHOST_SLOT, ghost_n, 0, x, y, zoom);
	} else {
		oamClearSprite(&oamMain, GHOST_OAM);
	}
	fresh = true;
}

struct npc_work npc_worked(void)
{
	struct npc_work w = work;

	memset(&work, 0, sizeof(work));
	return w;
}

void npc_refresh(void)
{
	tex_dirty = (1 << SHOWN) - 1;
}

void npc_vblank(void)
{
	bool three_d = map_is_3d();
	int i;

	if (tex_dirty && three_d) {
		/* in the vertical blank, before the 3D engine reads them */
		vramSetBankD(VRAM_D_LCD);
		for (i = 0; i < SHOWN; i++) {
			if (!(tex_dirty & 1 << i))
				continue;
			DC_FlushRange(tex3d[i], tex_bytes[i]);
			dmaCopyHalfWords(3, tex3d[i], VRAM_D + i * TEX_SLOT / 2,
					 tex_bytes[i]);
		}
		vramSetBankD(VRAM_D_TEXTURE_SLOT3);
	}
	tex_dirty = 0;
	if (!pal_dirty)
		return;
	vramSetBankF(VRAM_F_LCD);
	for (i = 0; i < SHOWN; i++) {
		if (!(pal_dirty & 1 << i))
			continue;
		DC_FlushRange(ext_pal[i], sizeof(ext_pal[i]));
		dmaCopyHalfWords(3, ext_pal[i], VRAM_F + i * 256,
				 sizeof(ext_pal[i]));
	}
	vramSetBankF(three_d ? VRAM_F_TEX_PALETTE : VRAM_F_SPRITE_EXT_PALETTE);
	pal_dirty = 0;
}

int npc_cycle_ms(int sprite, int motion)
{
	const struct cached *c = sprite >= 0 ? sprite_file(sprite) : NULL;
	int e = c ? entry_of(c, motion) : -1;

	if (e < 0 || !*entry_at(c, e))
		return 0;
	return u16_at(entry_at(c, e) + 2);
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

uint16_t *npc_fx_cell(int k)
{
	return k >= 0 && k < 2 * FX_SLOTS ? SLOT_GFX(SHOWN) + k * (FRAME / 4) :
					    NULL;
}

void npc_ghost(uint32_t id)
{
	ghost_id = id;
}
