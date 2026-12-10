/* SPDX-License-Identifier: MIT */
/*
 * Characters put together from tools/gearpack_nds.py's layers: a file
 * for each race, slot and model, its pieces put down far to near. The
 * files are kept whole, and a missing one is remembered as missing, so
 * a look without its layers costs one look at the card.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "data.h"
#include "gear.h"
#include "lz11.h"
#include "motion.h"

#define SLOTS 6
#define CACHED 48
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
	uint8_t race, slot;
	uint16_t model;
	unsigned int used;
	uint8_t *data; /* NULL for a file that is not there */
	long len;
	bool known;
};

struct piece {
	const uint8_t *head;
	int depth, slot;
};

static struct file cache[CACHED];
static unsigned int ticks;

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

static void load(struct file *f)
{
	char path[96];
	FILE *in;

	snprintf(path, sizeof(path), "%s/g/%d/%d/%d.bin", data_dir(), f->race,
		 f->slot, f->model);
	in = fopen(path, "rb");
	if (!in)
		return;
	fseek(in, 0, SEEK_END);
	f->len = ftell(in);
	fseek(in, 0, SEEK_SET);
	f->data = malloc(f->len);
	if (f->data && (fread(f->data, 1, f->len, in) != (size_t)f->len ||
			!sane(f->data, f->len))) {
		free(f->data);
		f->data = NULL;
	}
	fclose(in);
}

/* A slot's file, loaded if it is not kept; NULL when it is not there. */
static const struct file *file_of(int race, int slot, int model)
{
	struct file *f = &cache[0];
	int i;

	for (i = 0; i < CACHED; i++) {
		struct file *c = &cache[i];

		if (c->known && c->race == race && c->slot == slot &&
		    c->model == model) {
			c->used = ++ticks;
			return c->data ? c : NULL;
		}
		if (c->used < f->used)
			f = c;
	}
	free(f->data);
	f->data = NULL;
	f->race = race;
	f->slot = slot;
	f->model = model;
	f->known = true;
	f->used = ++ticks;
	load(f);
	return f->data ? f : NULL;
}

static int model_of(const struct gear_look *look, int slot)
{
	return slot ? look->armour[slot - 1] & 0xFFF : look->face;
}

bool gear_ready(const struct gear_look *look)
{
	int s;

	for (s = 0; s < SLOTS; s++) {
		if (!file_of(look->race, s, model_of(look, s)))
			return false;
	}
	return true;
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

int gear_frames(const struct gear_look *look, int motion)
{
	const struct file *f = file_of(look->race, 0, look->face);

	return f ? frames_in(f, motion) : 0;
}

int gear_cycle_ms(const struct gear_look *look, int motion)
{
	const struct file *f = file_of(look->race, 0, look->face);
	int e = f ? entry_of(f, motion) : -1;

	if (e < 0 || !frames_at(f, e))
		return 0;
	return u16_at(f->data + MOTIONS_AT + ENTRY * e + 6);
}

/* A view's first byte (how many pieces), or NULL when it is not there. */
static const uint8_t *view(const struct file *f, int motion, int frame,
			   int facing, const uint8_t **end)
{
	const uint8_t *places = f->data + MOTIONS_AT + ENTRY * f->data[4];
	uint32_t at, stop;
	int e = entry_of(f, motion), k = 0, i;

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

/* Puts one piece's pixels down in its slot's colours. */
static void put(const struct piece *p, uint8_t *pix)
{
	static uint8_t rows[SIZE * SIZE / 2];
	const uint8_t *h = p->head;
	int x = h[1], y = h[2], w = h[3], ht = h[4], pw = (w + 1) / 2;
	int len = u16_at(h + 8), i, j;

	if (x + w > SIZE || y + ht > SIZE ||
	    lz11_size(h + PIECE_HEAD, len) != (size_t)(pw * ht) ||
	    lz11_decode(h + PIECE_HEAD, len, rows))
		return;
	for (j = 0; j < ht; j++) {
		for (i = 0; i < w; i++) {
			int c = (rows[j * pw + i / 2] >> ((i & 1) * 4)) & 15;

			if (c)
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
	const struct file *files[SLOTS];
	struct piece pieces[PIECES];
	int hides = 0, n = 0, s, i, j;

	for (s = 0; s < SLOTS; s++) {
		files[s] = file_of(look->race, s, model_of(look, s));
		if (!files[s])
			return false;
		hides |= u16_at(files[s]->data + 6);
	}
	for (s = 0; s < SLOTS; s++) {
		const uint8_t *end, *p;
		int count;

		p = view(files[s], motion, frame, facing, &end);
		if (!p)
			return false;
		count = *p++;
		for (i = 0; i < count && p + PIECE_HEAD <= end; i++) {
			int len = u16_at(p + 8);

			if (!(hides >> p[0] & 1) && n < PIECES) {
				pieces[n].head = p;
				pieces[n].depth = (int16_t)u16_at(p + 6);
				pieces[n].slot = s;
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
		for (i = 1; i < 16; i++) {
			uint16_t c = u16_at(files[s]->data + 8 + 2 * i);

			pal[s * 15 + i] = c;
			pal[GEAR_SHADE + s * 15 + i] = shade(c);
		}
	}
	return true;
}
