/* SPDX-License-Identifier: MIT */
#include <nds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../3ds/net/xinet.h"
#include "../../3ds/page.h"
#include "data.h"
#include "house.h"
#include "map3d.h"

/* furniture.bin's header, wall place and item (tools/furniture_nds.py) */
#define HEAD 36
#define WALL 16
#define ENTRY 16
/* a piece's extra data: its floor and whether it stands, and its rotation */
#define UPSTAIRS 1
#define INSTALLED 0x40
#define TURNS 3
/* a floor piece's column and row step, and its level's, in yalms */
#define CELL 0.6f
#define LEVEL 0.1f
/* the entry's flag for a piece hung on a wall */
#define ON_WALL 1
/* the room whose downstairs wall places are its own */
#define OWN_WALLS 289
#define SAFE 1
#define SAFE2 9
/* the models held, their lists' memory, and the pieces drawn */
#define MODELS 48
#define MODEL_BYTES (192 * 1024)
#define PIECES 64
#define LISTS 4
/* a texture's most bytes: 32 by 32 direct colour */
#define TEXELS 2048
/* the distance of a model none of whose pieces stands */
#define GONE INT64_MAX

enum { DOWN, DOWN_OWN, UP, FLOORS };

struct model {
	/* where it starts in the file: items that look alike share it */
	uint32_t at;
	uint8_t nlist, ntex;
	/* 1/16 yalm from the origin */
	uint16_t reach;
	uint32_t bytes;
	/* its nearest piece's distance, squared */
	int64_t away;
	uint32_t texture[LISTS];
	uint32_t *data;
	struct map3d_list list[LISTS];
};

struct piece {
	const uint8_t *entry;
	/* 1/256 yalm */
	int32_t pos[3];
	int turn;
	int64_t away;
};

static int room;
static FILE *file;
/* the header, the wall places and the items */
static uint8_t *head;
static int nitems;
static const uint8_t *walls[FLOORS], *items;
static int nwalls[FLOORS];
static float middle[2][2];
static struct model models[MODELS];
static int nmodels;
static uint32_t model_bytes;
/*
 * Texture memory cannot be given back, so a model dropped leaves its
 * textures' places, TEXELS bytes each, for the next.
 */
static uint32_t spare[MODELS * LISTS];
static int nspare;
/* the pieces drawn and the models read at the last log line */
static int told_pieces, told_models;

static uint16_t u16_at(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t u32_at(const uint8_t *p)
{
	return u16_at(p) | (uint32_t)u16_at(p + 2) << 16;
}

static float float_at(const uint8_t *p)
{
	float f;

	memcpy(&f, p, 4);
	return f;
}

bool house_has(int r)
{
	/* asked each frame inside one with no map: the card is read once */
	static int last = -1;
	static bool had;
	char path[64];
	FILE *f;

	if (r == last)
		return had;
	snprintf(path, sizeof(path), "%s/maps/mh%d/mesh.bin", data_dir(), r);
	f = fopen(path, "rb");
	if (f)
		fclose(f);
	last = r;
	had = f != NULL;
	return had;
}

static void read_index(void)
{
	uint8_t top[HEAD];
	char path[64];
	uint32_t size;
	int i;

	snprintf(path, sizeof(path), "%s/furniture.bin", data_dir());
	file = fopen(path, "rb");
	if (!file || fread(top, 1, HEAD, file) != HEAD ||
	    memcmp(top, "XNF1", 4)) {
		log_line("%s: not read\n", path);
		return;
	}
	nitems = (int)u32_at(top + 4);
	for (i = 0; i < FLOORS; i++)
		nwalls[i] = (int)u32_at(top + 8 + 4 * i);
	for (i = 0; i < 4; i++)
		middle[i / 2][i % 2] = float_at(top + 20 + 4 * i);
	size = (uint32_t)(nwalls[DOWN] + nwalls[DOWN_OWN] + nwalls[UP]) * WALL +
	       (uint32_t)nitems * ENTRY;
	head = malloc(size);
	if (!head || fread(head, 1, size, file) != size) {
		log_line("%s: no room for its %d items\n", path, nitems);
		free(head);
		head = NULL;
		return;
	}
	walls[DOWN] = head;
	walls[DOWN_OWN] = walls[DOWN] + nwalls[DOWN] * WALL;
	walls[UP] = walls[DOWN_OWN] + nwalls[DOWN_OWN] * WALL;
	items = walls[UP] + nwalls[UP] * WALL;
}

void house_open(int r)
{
	house_close();
	room = r;
	read_index();
}

void house_close(void)
{
	int i;

	for (i = 0; i < nmodels; i++)
		free(models[i].data);
	memset(models, 0, sizeof(models));
	nmodels = 0;
	model_bytes = 0;
	nspare = 0;
	free(head);
	head = NULL;
	if (file)
		fclose(file);
	file = NULL;
	room = 0;
	told_pieces = 0;
	told_models = 0;
}

/* The room's door from zones/mhdoors.bin, as an entity A opens. */
static void add_door(struct xi_zone *z)
{
	struct xi_entity *e = &z->entity[HOUSE_DOOR];
	uint8_t top[12], d[20];
	char path[64];
	uint32_t n = 0;
	FILE *f;

	snprintf(path, sizeof(path), "%s/zones/mhdoors.bin", data_dir());
	f = fopen(path, "rb");
	if (!f)
		return;
	if (fread(top, sizeof(top), 1, f) == 1 && !memcmp(top, "XD3M0001", 8))
		n = u32_at(top + 8);
	while (n-- && fread(d, sizeof(d), 1, f) == 1) {
		if (u16_at(d) != room)
			continue;
		memset(e, 0, sizeof(*e));
		e->seen = 1;
		e->kind = XI_OTHER;
		memcpy(e->pos, d + 4, sizeof(e->pos));
		e->yaw = float_at(d + 16);
		snprintf(e->name, sizeof(e->name), "Back to Town");
		break;
	}
	fclose(f);
}

static const uint8_t *entry_of(uint16_t item)
{
	int lo = 0, hi = nitems;

	while (lo < hi) {
		int mid = (lo + hi) / 2;
		const uint8_t *e = items + mid * ENTRY;

		if (u16_at(e) == item)
			return e;
		if (u16_at(e) < item)
			lo = mid + 1;
		else
			hi = mid;
	}
	return NULL;
}

/* Whether there are places for as many textures as a model can have. */
static bool spare_textures(void)
{
	static const uint16_t blank[TEXELS / 2] __attribute__((aligned(32)));

	while (nspare < LISTS) {
		uint32_t address = map3d_texture(blank, TEXELS);

		if (!address)
			return false;
		spare[nspare++] = address;
	}
	return true;
}

/*
 * Puts a model's textures in texture memory and reads its lists, giving
 * each textured one its texture's address.
 */
static bool read_model(struct model *m, uint32_t at, uint32_t size)
{
	static uint16_t texels[TEXELS / 2] __attribute__((aligned(32)));
	uint32_t n[2], param[LISTS], pos = 8, left, i;
	uint8_t *p, *end;

	if (fseek(file, (long)at, SEEK_SET) || fread(n, 4, 2, file) != 2 ||
	    n[0] > LISTS || !n[1] || n[1] > LISTS)
		return false;
	for (i = 0; i < n[0]; i++) {
		uint32_t t[2];

		if (fread(t, 4, 2, file) != 2 || t[1] > TEXELS || t[1] & 3 ||
		    fread(texels, 1, t[1], file) != t[1])
			return false;
		m->texture[i] = spare[--nspare];
		m->ntex = (uint8_t)(i + 1);
		map3d_texture_over(m->texture[i], texels, t[1]);
		param[i] = t[0] | m->texture[i];
		pos += 8 + t[1];
	}
	left = size - pos;
	m->data = malloc(left);
	if (!m->data || fread(m->data, 1, left, file) != left)
		return false;
	p = (uint8_t *)m->data;
	end = p + left;
	for (i = 0; i < n[1]; i++) {
		uint32_t tex, bytes;

		if (p + 12 > end)
			return false;
		tex = u32_at(p);
		bytes = u32_at(p + 8);
		m->list[i].cost = (int)u32_at(p + 4);
		m->list[i].list = (uint32_t *)(p + 12);
		/* the fourth word is the list's TEXIMAGE_PARAM */
		if (tex < n[0] && bytes >= 16 && p + 28 <= end)
			((uint32_t *)(p + 12))[3] = param[tex];
		p += 12 + bytes;
		if (p > end)
			return false;
	}
	DC_FlushRange(m->data, left);
	m->nlist = (uint8_t)n[1];
	m->bytes = left;
	model_bytes += left;
	return true;
}

static struct model *model_of(const uint8_t *e)
{
	int i;

	for (i = 0; i < nmodels; i++)
		if (models[i].at == u32_at(e + 8))
			return &models[i];
	return NULL;
}

static void drop(struct model *m)
{
	int i;

	for (i = 0; i < m->ntex; i++)
		spare[nspare++] = m->texture[i];
	model_bytes -= m->bytes;
	free(m->data);
	*m = models[--nmodels];
}

/*
 * Reads the model of the entry e, whose piece is away off. When there is no
 * room it first drops the model farthest away, one a frame, if that one is
 * clearly farther: two near the same distance would else take turns.
 */
static void load(const uint8_t *e, int64_t away)
{
	uint32_t size = u32_at(e + 12);
	struct model *m, *far = NULL;
	int i;

	if (nmodels == MODELS || model_bytes + size > MODEL_BYTES ||
	    !spare_textures()) {
		for (i = 0; i < nmodels; i++)
			if (!far || models[i].away > far->away)
				far = &models[i];
		if (far && far->away / 2 > away)
			drop(far);
		return;
	}
	/* one not read stays, with no lists, and is not tried again */
	m = &models[nmodels++];
	memset(m, 0, sizeof(*m));
	m->at = u32_at(e + 8);
	m->reach = u16_at(e + 6);
	m->away = away;
	if (!read_model(m, m->at, size)) {
		log_line("house: item %u not drawn\n", u16_at(e));
		free(m->data);
		m->data = NULL;
		m->nlist = 0;
	}
}

/* Where an installed piece stands. False when it is on the other floor. */
static bool place(const struct xi_zone *z, const uint8_t *ext, struct piece *p)
{
	int up = ext[1] & UPSTAIRS, flags = p->entry[2];
	float at[3];
	int i;

	if (up != !!z->mog_upstairs)
		return false;
	p->turn = ext[9] & TURNS;
	if (flags & ON_WALL) {
		int floor = up			     ? UP :
			    z->mog_room == OWN_WALLS ? DOWN_OWN :
						       DOWN;

		if (ext[6] >= nwalls[floor])
			return false;
		for (i = 0; i < 3; i++)
			at[i] = float_at(walls[floor] + ext[6] * WALL + 4 * i);
	} else {
		int w = p->entry[p->turn & 1 ? 4 : 3];
		int d = p->entry[p->turn & 1 ? 3 : 4];

		at[0] = ((float)ext[6] - middle[up][0] + w * 0.5f) * CELL;
		at[1] = -(float)ext[7] * LEVEL;
		at[2] = ((float)ext[8] - middle[up][1] + d * 0.5f) * CELL;
	}
	for (i = 0; i < 3; i++)
		p->pos[i] = (int32_t)(at[i] * 256);
	return true;
}

/* The placed pieces, nearest first. */
static int gather(const struct xi_zone *z, struct piece *out)
{
	static const uint8_t safes[] = { SAFE, SAFE2 };
	int n = 0, s, k, i;

	for (s = 0; s < 2; s++) {
		for (k = 1; k < XI_BAG_SLOTS && n < PIECES; k++) {
			const struct xi_item *it = &z->bag[safes[s]][k];
			struct piece p;

			if (!it->id || !(it->ext[1] & INSTALLED))
				continue;
			p.entry = entry_of(it->id);
			if (!p.entry || !place(z, it->ext, &p))
				continue;
			p.away = 0;
			for (i = 0; i < 3; i++) {
				int64_t d =
					p.pos[i] - (int32_t)(z->pos[i] * 256);

				p.away += d * d;
			}
			for (i = n++; i && out[i - 1].away > p.away; i--)
				out[i] = out[i - 1];
			out[i] = p;
		}
	}
	return n;
}

void house_draw(struct xi_zone *z)
{
	static struct piece pieces[PIECES];
	const struct piece *next = NULL;
	int n, i;

	if (!room || !z || !z->in_mog_house)
		return;
	if (!z->entity[HOUSE_DOOR].seen)
		add_door(z);
	if (!head)
		return;
	n = gather(z, pieces);
	for (i = 0; i < nmodels; i++)
		models[i].away = GONE;
	for (i = 0; i < n; i++) {
		const struct piece *p = &pieces[i];
		struct model *m = model_of(p->entry);

		if (m && m->away == GONE)
			m->away = p->away;
		else if (!m && !next && u32_at(p->entry + 12))
			next = p;
	}
	/*
	 * One a frame, as each is read from the card, and before any is queued:
	 * a model dropped must not be in the frame's list.
	 */
	if (next)
		load(next->entry, next->away);
	for (i = 0; i < n; i++) {
		const struct piece *p = &pieces[i];
		struct model *m = model_of(p->entry);

		if (m && m->nlist)
			map3d_piece(m->list, m->nlist, p->pos, m->reach,
				    p->turn * DEGREES_IN_CIRCLE / 4);
	}
	if (n != told_pieces || nmodels != told_models) {
		told_pieces = n;
		told_models = nmodels;
		log_line("house: %d pieces, %d drawn, %d models in %lu KB\n", n,
			 map3d_pieces_drawn(), nmodels,
			 (unsigned long)(model_bytes >> 10));
	}
}
