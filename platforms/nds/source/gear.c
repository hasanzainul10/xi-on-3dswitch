/* SPDX-License-Identifier: MIT */
/*
 * Characters put together from tools/gearpack_nds.py's layers: a file
 * for each race, slot and model, and in battle or shooting one for each
 * kind or class too, or for riding or working, its pieces put down far to
 * near. The chocobo is one more such file a race, and so is each fishing
 * rod. The files are kept whole,
 * and a missing one is remembered as missing, so
 * a look without its layers costs one look at the card.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nds.h>

#include "../../3ds/net/xinet.h"
#include "data.h"
#include "gear.h"
#include "lz11.h"
#include "pak.h"
#include "motion.h"

/*
 * The face and the five armour slots, then the weapons of the two hands,
 * or shooting the ranged one in the first of their places, or there the
 * chocobo ridden or the rod fished with
 */
#define BODY 6
#define FACE_SLOT 0
#define BODY_SLOT 2
#define SLOTS 8
#define RANGED_SLOT 8
#define PROP_SLOT 9
/* a cached file's kind: a battle kind, or this and a ranged class */
#define SHOT_KEY 240
/* and a riding and a working one's, and a rider's on a mount */
#define RIDE_KEY 255
#define WORK_KEY 254
#define MOUNT_KEY 253
/* an emote's: this plus its number (motion.h) is its files' kind */
#define EMOTE_KEY 160
/* a piece that is no picture: where a rider sits (x, y less this) */
#define SEAT_CLASS 2
#define SEAT_BIAS 128
/* mount.tab's byte for a mount that has no rider layers */
#define NO_VARIANT 255
#define RACES 8
/* the files kept: a DSi has 16 MB, a DS 4 */
#define CACHED_DSI 256
#define CACHED_DS 48
/*
 * How long files are read from the card in a frame, after the first. A
 * zone's crowd needs hundreds, and reading them all at once stops the
 * game; a character whose files wait shows when they come.
 */
#define LOAD_MS 3
#define DRAWN 5
#define SIZE 64
/* where a file's motions, then its views' places, start */
#define MOTIONS_AT 40
/* a motion's entry: its name, frames, a pad byte and its cycle (ms) */
#define ENTRY 8
#define PIECE_HEAD 10
#define PIECES 64
/* an outline's shade: its neighbour's colour times this, over 256 */
#define SHADE 115

struct file {
	uint8_t race, slot, kind;
	uint16_t model;
	unsigned int used;
	int sets; /* the sets that hold it: it is not let go while any do */
	uint8_t *data; /* NULL for a file that is not there */
	long len;
	bool known;
};

struct piece {
	const uint8_t *head;
	int depth, slot;
	/* where the rider sits on a mount, added to the piece's place */
	int dx, dy;
};

/*
 * A look's files, found once when it is first drawn: a character's
 * frames then need no file looked for. Looks worn by many share one.
 */
#define SETS_DSI 32
#define SETS_DS 6
/* the files a set holds stay: the cache keeps room for every set's */
#if SETS_DSI * SLOTS > CACHED_DSI || SETS_DS * SLOTS > CACHED_DS
#error "more sets than the file cache holds"
#endif
struct set {
	struct gear_look look;
	struct file *files[SLOTS];
	/* the rider's pose on a mount other than the chocobo, else -1 */
	int variant;
	unsigned int used;
	bool full;
};

/*
 * A set's frames as gear_draw() last put them together, to copy again
 * while the same frame shows: a DSi keeps DRAWINGS, a DS none
 */
#define DRAWINGS 96
struct drawing {
	const struct set *set;
	uint8_t motion, frame, facing;
	unsigned int used;
	uint8_t pix[SIZE * SIZE];
	uint16_t pal[256];
};

static struct drawing *drawings;
static int ndrawings;
static struct file *cache;
static struct set *sets;
static int ncache, nsets;
static int file_reads, looks_dropped;
static uint64_t load_until;
static unsigned int ticks;
/* ticks when the frame began: a set used since then is in use */
static unsigned int frame_began;

static int u16_at(const uint8_t *p)
{
	return p[0] | p[1] << 8;
}

static uint32_t u32_at(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Whether a file's head and its views' places fit in it. */
static bool sane(const uint8_t *d, long len)
{
	int motions, views = 0, i;

	if (len < MOTIONS_AT || memcmp(d, "XNG2", 4))
		return false;
	motions = d[4];
	if (len < MOTIONS_AT + ENTRY * motions)
		return false;
	for (i = 0; i < motions; i++)
		views += d[MOTIONS_AT + ENTRY * i + 4] * DRAWN;
	if (len < MOTIONS_AT + ENTRY * motions + 4 * (views + 1))
		return false;
	return u32_at(d + MOTIONS_AT + ENTRY * motions + 4 * views) <=
	       (uint32_t)len;
}

/* A byte a model, one table a race, read when first asked for. */
struct table {
	uint8_t *data[RACES + 1];
	size_t size[RACES + 1];
	bool read[RACES + 1];
};

/* The model's byte of the race's table at format, or -1. */
static int table_byte(struct table *t, const char *format, int race,
		      uint16_t model)
{
	char path[96];

	if (race < 1 || race > RACES)
		return -1;
	if (!t->read[race]) {
		t->read[race] = true;
		snprintf(path, sizeof(path), format, data_dir(), race);
		t->data[race] = card_read(path, &t->size[race]);
	}
	model &= 0xfff;
	if (!t->data[race] || model >= t->size[race])
		return -1;
	return t->data[race][model];
}

int gear_kind(int race, uint16_t main)
{
	static struct table kinds;

	return table_byte(&kinds, "%s/battle/%d.xk", race, main);
}

/*
 * The pose of the rider on a mount (g/<race>/mount.tab, a byte a mount),
 * or -1 for the chocobo's layers: the chocobo, or a mount that has none.
 */
static int variant_of(const struct gear_look *look)
{
	static struct table poses;
	int v;

	if (!look->ride || !look->mount)
		return -1;
	v = table_byte(&poses, "%s/g/%d/mount.tab", look->race, look->mount);
	return v == NO_VARIANT ? -1 : v;
}

int gear_shot(int race, uint16_t ranged)
{
	static struct table classes;
	int c = table_byte(&classes, "%s/g/%d/shot.tab", race, ranged);

	return c < 0 ? 0 : c;
}

static void load(struct file *f)
{
	char path[96], kind[8] = "", folder = 'g';
	size_t len = 0;

	if (f->kind == RIDE_KEY)
		snprintf(kind, sizeof(kind), ".r");
	else if (f->kind == MOUNT_KEY)
		snprintf(kind, sizeof(kind), ".m");
	else if (f->kind >= EMOTE_KEY && f->kind < SHOT_KEY) {
		/* so many files that they have packs of their own */
		folder = 'e';
		snprintf(kind, sizeof(kind), ".e%u", f->kind - EMOTE_KEY);
	} else if (f->kind == WORK_KEY)
		snprintf(kind, sizeof(kind), ".w");
	else if (f->kind > SHOT_KEY)
		snprintf(kind, sizeof(kind), ".s%u", f->kind - SHOT_KEY);
	else if (f->kind)
		snprintf(kind, sizeof(kind), ".k%u", f->kind);
	snprintf(path, sizeof(path), "%s/%c/%d/%d/%d%s.bin", data_dir(), folder,
		 f->race, f->slot, f->model, kind);
	f->data = card_read(path, &len);
	f->len = (long)len;
	if (f->data && !sane(f->data, f->len)) {
		free(f->data);
		f->data = NULL;
	}
}

/*
 * A slot's file, loaded if it is not kept; its data is NULL when it is
 * not there. NULL when this frame cannot read it.
 */
static struct file *file_of(int race, int slot, int model, int kind)
{
	struct file *f = NULL;
	int i;

	for (i = 0; i < ncache; i++) {
		struct file *c = &cache[i];

		if (c->known && c->race == race && c->slot == slot &&
		    c->model == model && c->kind == kind) {
			c->used = ++ticks;
			return c;
		}
		if (!c->sets && (!f || c->used < f->used))
			f = c;
	}
	if (!f || !gear_may_load())
		return NULL;
	free(f->data);
	f->data = NULL;
	f->race = race;
	f->slot = slot;
	f->model = model;
	f->kind = kind;
	f->known = true;
	f->used = ++ticks;
	file_reads++;
	load(f);
	return f;
}

static int model_of(const struct gear_look *look, int slot)
{
	/* the mount, or the rod, which is the ranged weapon */
	if (slot == PROP_SLOT) {
		if (!look->ride)
			return look->weapon[2] & 0xFFF;
		return variant_of(look) >= 0 ? look->mount : 0;
	}
	if (slot >= BODY)
		return look->weapon[slot - BODY] & 0xFFF;
	return slot ? look->armour[slot - 1] & 0xFFF : look->face;
}

/* The slot whose file a set's place s holds, -1 for none. */
static int slot_at(const struct gear_look *look, int s)
{
	if ((!look->shot && !look->ride && !look->work) || s < BODY)
		return s;
	if (s != BODY || look->work == GEAR_CRAFT ||
	    look->work == GEAR_EMOTE)
		return -1;
	return look->shot ? RANGED_SLOT : PROP_SLOT;
}

void gear_counts(int *reads, int *dropped)
{
	*reads = file_reads;
	*dropped = looks_dropped;
	file_reads = 0;
	looks_dropped = 0;
}

void gear_frame(void)
{
	frame_began = ticks;
	load_until = 0;
}

bool gear_may_load(void)
{
	uint64_t now = xi_ms();

	if (!load_until)
		load_until = now + LOAD_MS;
	return now < load_until;
}

/*
 * Whether a look's weapons show: fighting, shooting and fishing, and on a
 * DSi out of battle too, sheathed. A DS has too few files kept for a
 * crowd's weapons as well.
 */
static bool armed(const struct gear_look *look)
{
	return look->kind || look->shot || look->work == GEAR_FISH ||
	       (!look->work && isDSiMode());
}

static bool same_look(const struct gear_look *a, const struct gear_look *b)
{
	return a->race == b->race && a->face == b->face && a->kind == b->kind &&
	       a->shot == b->shot && a->ride == b->ride && a->work == b->work &&
	       a->emote == b->emote && a->mount == b->mount &&
	       !memcmp(a->armour, b->armour, sizeof(a->armour)) &&
	       (!armed(a) || !memcmp(a->weapon, b->weapon, sizeof(a->weapon)));
}

static void let_go(struct set *t)
{
	int s;

	for (s = 0; s < ndrawings; s++)
		if (drawings[s].set == t)
			drawings[s].set = NULL;
	for (s = 0; s < SLOTS; s++)
		if (t->files[s]) {
			t->files[s]->sets--;
			t->files[s] = NULL;
		}
	t->full = false;
}

/*
 * The set of a look, its files found as the frame's reads allow; NULL
 * till it has them all, or when the frame's looks have taken every set
 */
static struct set *set_of(const struct gear_look *look)
{
	struct set *t = NULL;
	int i, s;

	if (!cache) {
		bool dsi = isDSiMode();

		ncache = dsi ? CACHED_DSI : CACHED_DS;
		nsets = dsi ? SETS_DSI : SETS_DS;
		cache = calloc(ncache, sizeof(*cache));
		sets = calloc(nsets, sizeof(*sets));
		ndrawings = dsi ? DRAWINGS : 0;
		drawings = ndrawings ? calloc(ndrawings, sizeof(*drawings)) :
				       NULL;
		if (!drawings)
			ndrawings = 0;
		if (!cache || !sets)
			return NULL;
	}
	for (i = 0; i < nsets && !t; i++)
		if (sets[i].used && same_look(&sets[i].look, look))
			t = &sets[i];
	if (!t) {
		t = &sets[0];
		for (i = 1; i < nsets; i++)
			if (sets[i].used < t->used)
				t = &sets[i];
		/*
		 * With more looks about than sets, those asked for first
		 * keep theirs. Else each would push out the next one's, and
		 * all would be read again every frame.
		 */
		if (t->used > frame_began)
			return NULL;
		if (t->used)
			looks_dropped++;
		let_go(t);
		t->look = *look;
	}
	t->variant = variant_of(look);
	t->used = ++ticks;
	for (s = 0; s < SLOTS && !t->full; s++) {
		int slot = slot_at(look, s);
		/* a weapon or a rod, which may be left out */
		bool weapon = s >= BODY && !(look->ride && s == BODY);
		struct file *f;
		int key;

		/* a hand may be empty */
		if (t->files[s] || slot < 0 ||
		    (weapon && (!armed(look) || !model_of(look, slot))))
			continue;
		if (look->ride && s == BODY)
			key = RIDE_KEY;
		else if (look->ride)
			key = t->variant >= 0 ? MOUNT_KEY : RIDE_KEY;
		else if (look->work == GEAR_EMOTE)
			key = EMOTE_KEY + look->emote;
		else if (look->work)
			key = WORK_KEY;
		else
			key = look->shot ? SHOT_KEY + look->shot : look->kind;
		f = file_of(look->race, slot, model_of(look, slot), key);
		/*
		 * Battle layers are drawn for bare armour slots only. Worn
		 * armour shows bare in a fight, so the swing still plays.
		 */
		if (f && !f->data && !weapon && s && key > 0 && key < SHOT_KEY)
			f = file_of(look->race, slot, 0, key);
		/*
		 * A suit sends its own model for the parts it covers. The
		 * game's file for such a part is empty, so it draws nothing.
		 */
		if (f && !f->data && !weapon && s != FACE_SLOT &&
		    s != BODY_SLOT && model_of(look, slot) &&
		    model_of(look, slot) == model_of(look, BODY_SLOT))
			continue;
		/*
		 * An emote has layers for the face, the body and the bare
		 * parts. A slot without one stays bare. A file the frame could not
		 * read yet is not a missing one.
		 */
		if (look->work == GEAR_EMOTE && s != FACE_SLOT &&
		    s != BODY_SLOT && f && !f->data)
			continue;
		/* no one rides thin air */
		if (!f || (!f->data && !weapon))
			return NULL;
		if (!f->data)
			continue;
		t->files[s] = f;
		f->sets++;
	}
	t->full = true;
	return t;
}

bool gear_ready(const struct gear_look *look)
{
	return set_of(look) != NULL;
}

/* A motion's place in a file's table, -1 when the file lacks it. */
static int entry_of(const struct file *f, int motion)
{
	return motion_find(f->data + MOTIONS_AT, f->data[4], ENTRY, motion);
}

static int frames_at(const struct file *f, int entry)
{
	return f->data[MOTIONS_AT + ENTRY * entry + 4];
}

static int frames_in(const struct file *f, int motion)
{
	int e = entry_of(f, motion);

	return e < 0 ? 0 : frames_at(f, e);
}

/*
 * The file whose motions say how the look moves: the first layer, or
 * the mount, whose layers are one pose each.
 */
static const struct file *mover(const struct set *t)
{
	return t->variant >= 0 ? t->files[BODY] : t->files[0];
}

int gear_frames(const struct gear_look *look, int motion)
{
	const struct set *t = set_of(look);

	return t ? frames_in(mover(t), motion) : 0;
}

int gear_cycle_ms(const struct gear_look *look, int motion)
{
	const struct set *t = set_of(look);
	const struct file *f = t ? mover(t) : NULL;
	int e = f ? entry_of(f, motion) : -1;

	if (e < 0 || !frames_at(f, e))
		return 0;
	return u16_at(f->data + MOTIONS_AT + ENTRY * e + 6);
}

/* A view's first byte (how many pieces), or NULL when it is not there. */
static const uint8_t *view_at(const struct file *f, int e, int frame,
			      int facing, const uint8_t **end)
{
	const uint8_t *places = f->data + MOTIONS_AT + ENTRY * f->data[4];
	uint32_t at, stop;
	int k = 0, i;

	if (e < 0 || frame >= frames_at(f, e))
		return NULL;
	for (i = 0; i < e; i++)
		k += frames_at(f, i) * DRAWN;
	k += frame * DRAWN + facing;
	at = u32_at(places + 4 * k);
	stop = u32_at(places + 4 * k + 4);
	if (at >= stop || stop > (uint32_t)f->len)
		return NULL;
	*end = f->data + stop;
	return f->data + at;
}

static const uint8_t *view(const struct file *f, int motion, int frame,
			   int facing, const uint8_t **end)
{
	return view_at(f, entry_of(f, motion), frame, facing, end);
}

/* A rider's pose view: the file's motion named v<variant>, frame 0. */
static const uint8_t *pose(const struct file *f, int variant, int facing,
			   const uint8_t **end)
{
	char name[4] = {'v', (char)('0' + variant / 10 % 10),
			(char)('0' + variant % 10), 0};
	int i;

	for (i = 0; i < f->data[4]; i++)
		if (!memcmp(f->data + MOTIONS_AT + ENTRY * i, name, 4))
			return view_at(f, i, 0, facing, end);
	return NULL;
}

/* Where the mount's view says its rider sits; false when it does not. */
static bool seat_in(const uint8_t *p, const uint8_t *end, int *dx, int *dy)
{
	int count = *p++, i;

	for (i = 0; i < count && p + PIECE_HEAD <= end; i++) {
		if (p[0] == SEAT_CLASS) {
			*dx = p[1] - SEAT_BIAS;
			*dy = p[2] - SEAT_BIAS;
			return true;
		}
		p += PIECE_HEAD + u16_at(p + 8);
	}
	return false;
}

/* Puts one piece's pixels down in its slot's colours. */
static void put(const struct piece *p, uint8_t *pix)
{
	static uint8_t rows[SIZE * SIZE / 2];
	const uint8_t *h = p->head;
	int x = h[1] + p->dx, y = h[2] + p->dy, w = h[3], ht = h[4];
	int pw = (w + 1) / 2, len = u16_at(h + 8), i, j;

	if (h[0] == SEAT_CLASS || h[1] + w > SIZE || h[2] + ht > SIZE ||
	    lz11_size(h + PIECE_HEAD, len) != (size_t)(pw * ht) ||
	    lz11_decode(h + PIECE_HEAD, len, rows))
		return;
	for (j = 0; j < ht; j++) {
		for (i = 0; i < w; i++) {
			int c = (rows[j * pw + i / 2] >> ((i & 1) * 4)) & 15;

			if (c && x + i >= 0 && x + i < SIZE && y + j >= 0 &&
			    y + j < SIZE)
				pix[(y + j) * SIZE + x + i] = p->slot * 15 + c;
		}
	}
}

/* Each empty pixel beside the character takes its neighbour's shade. */
static void outline(uint8_t *pix)
{
	static uint8_t was[SIZE * SIZE];
	int x, y;

	memcpy(was, pix, sizeof(was));
	for (y = 0; y < SIZE; y++) {
		for (x = 0; x < SIZE; x++) {
			const uint8_t *at = &was[y * SIZE + x];
			int c = 0;

			if (*at)
				continue;
			if (x > 0 && at[-1])
				c = at[-1];
			else if (x < SIZE - 1 && at[1])
				c = at[1];
			else if (y > 0 && at[-SIZE])
				c = at[-SIZE];
			else if (y < SIZE - 1 && at[SIZE])
				c = at[SIZE];
			if (c)
				pix[y * SIZE + x] = c + GEAR_SHADE;
		}
	}
}

static uint16_t shade(uint16_t c)
{
	int r = (c & 31) * SHADE >> 8, g = (c >> 5 & 31) * SHADE >> 8;
	int b = (c >> 10 & 31) * SHADE >> 8;

	return r | g << 5 | b << 10;
}

bool gear_draw(const struct gear_look *look, int motion, int frame, int facing,
	       uint8_t *pix, uint16_t *pal)
{
	const struct set *t = set_of(look);
	struct file *const *files = t ? t->files : NULL;
	struct piece pieces[PIECES];
	struct drawing *d = NULL;
	int hides = 0, n = 0, s, i, j, dx = 0, dy = 0;

	if (!t)
		return false;
	for (i = 0; i < ndrawings; i++) {
		struct drawing *k = &drawings[i];

		if (k->set == t && k->motion == motion && k->frame == frame &&
		    k->facing == facing) {
			k->used = ++ticks;
			memcpy(pix, k->pix, sizeof(k->pix));
			memcpy(pal, k->pal, sizeof(k->pal));
			return true;
		}
		if (!d || k->used < d->used)
			d = k;
	}
	for (s = 0; s < SLOTS; s++)
		if (files[s])
			hides |= u16_at(files[s]->data + 6);
	if (t->variant >= 0) {
		const uint8_t *end, *p = view(files[BODY], motion, frame,
					      facing, &end);

		if (!p || !seat_in(p, end, &dx, &dy))
			return false;
	}
	for (s = 0; s < SLOTS; s++) {
		const uint8_t *end, *p;
		int count;
		bool prop;

		if (!files[s])
			continue;
		if (t->variant >= 0 && s < BODY)
			p = pose(files[s], t->variant, facing, &end);
		else
			p = view(files[s], motion, frame, facing, &end);
		if (!p && s >= BODY)
			continue;
		if (!p)
			return false;
		/* a prop's two classes are not the character's to hide */
		prop = files[s]->slot == PROP_SLOT;
		count = *p++;
		for (i = 0; i < count && p + PIECE_HEAD <= end; i++) {
			int len = u16_at(p + 8);

			if ((prop || !(hides >> p[0] & 1)) && n < PIECES) {
				pieces[n].head = p;
				pieces[n].depth = (int16_t)u16_at(p + 6);
				pieces[n].slot = s;
				pieces[n].dx = t->variant >= 0 && s < BODY ?
						       dx :
						       0;
				pieces[n].dy = t->variant >= 0 && s < BODY ?
						       dy :
						       0;
				n++;
			}
			p += PIECE_HEAD + len;
		}
	}
	/* far to near: the larger depth first */
	for (i = 1; i < n; i++) {
		struct piece p = pieces[i];

		for (j = i; j > 0 && pieces[j - 1].depth < p.depth; j--)
			pieces[j] = pieces[j - 1];
		pieces[j] = p;
	}
	memset(pix, 0, SIZE * SIZE);
	for (i = 0; i < n; i++)
		put(&pieces[i], pix);
	outline(pix);
	memset(pal, 0, 256 * sizeof(*pal));
	for (s = 0; s < SLOTS; s++) {
		for (i = 1; i < 16 && files[s]; i++) {
			uint16_t c = u16_at(files[s]->data + 8 + 2 * i);

			pal[s * 15 + i] = c;
			pal[GEAR_SHADE + s * 15 + i] = shade(c);
		}
	}
	if (d) {
		d->set = t;
		d->motion = (uint8_t)motion;
		d->frame = (uint8_t)frame;
		d->facing = (uint8_t)facing;
		d->used = ++ticks;
		memcpy(d->pix, pix, sizeof(d->pix));
		memcpy(d->pal, pal, sizeof(d->pal));
	}
	return true;
}
