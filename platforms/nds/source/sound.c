/* SPDX-License-Identifier: MIT */
/*
 * The sound effects (sound.h). An .xse is a head, then IMA ADPCM as the
 * DS's channels play it: the decoder's state, then 4-bit samples. A file
 * is read whole when first played and kept, its data flushed from the
 * ARM9's cache for the ARM7 to read; the least used of those not playing
 * is let go when the room is full.
 *
 * The monsters' and players' cries are tools/sounds3ds.py's table, as
 * the 3DS client plays them: rows by model, each an action's choices of
 * effect and when it starts.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <maxmod9.h>
#include <nds.h>

#include "data.h"
#include "page.h"
#include "pak.h"
#include "sound.h"

#define XSE_HEAD 16
/* the effects kept, and their bytes at most: a DSi has 16 MB, a DS 4 */
#define KEPT 48
#define ROOM (2 * 1024 * 1024)
#define ROOM_DS (256 * 1024)
/* effects waiting to play */
#define DUE 16
/* the cries' table: a row's bytes and its choices of effect */
#define ROW 40
#define CHOICES 8
/* a player's voice: VOICE, then its race times FACES and its face */
#define VOICE 0x8000
#define FACES 32
/* how near, in yalms, a cry is heard */
#define HEARD 30.0f
/* an entity's status when dead */
#define DEAD 2
#define DEAD_TOO 3

struct kept {
	uint32_t n;
	uint8_t *file;
	size_t size;
	mm_ds_sample sample;
	uint32_t rate;
	unsigned int used;
	uint64_t until;
};

static struct kept kept[KEPT];
static size_t held;
static unsigned int ticks;
static struct {
	uint64_t at;
	uint32_t n;
} due[DUE];

static uint32_t u32_at(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static void let_go(struct kept *k)
{
	held -= k->size;
	free(k->file);
	memset(k, 0, sizeof(*k));
}

/* A slot for one more effect of size bytes, room made; NULL if none. */
static struct kept *room_for(size_t size)
{
	size_t most = isDSiMode() ? ROOM : ROOM_DS;
	uint64_t now = xi_ms();

	for (;;) {
		struct kept *free_one = NULL, *old = NULL;
		int i;

		for (i = 0; i < KEPT; i++) {
			struct kept *k = &kept[i];

			if (!k->file) {
				free_one = k;
				continue;
			}
			if (k->until <= now && (!old || k->used < old->used))
				old = k;
		}
		if (free_one && held + size <= most)
			return free_one;
		if (!old)
			return NULL;
		let_go(old);
	}
}

/* why the last effect asked for did not play, for the log */
static const char *why_not;

/* Effect n, read if it is not kept; NULL when it cannot be. */
static struct kept *effect(uint32_t n)
{
	char path[96];
	struct kept *k;
	uint8_t *file;
	size_t size = 0;
	uint32_t words, loop;
	int i;

	for (i = 0; i < KEPT; i++) {
		if (kept[i].file && kept[i].n == n)
			return &kept[i];
	}
	snprintf(path, sizeof(path), "%s/se/%lu.xse", data_dir(),
		 (unsigned long)n);
	why_not = "not on the card";
	if (card_size(path) < 0)
		return NULL;
	why_not = "no memory to read it into";
	file = card_read(path, &size);
	if (!file || size < XSE_HEAD || memcmp(file, "XSE1", 4)) {
		free(file);
		return NULL;
	}
	words = u32_at(file + 8);
	loop = u32_at(file + 12);
	k = words && XSE_HEAD + 4 * (size_t)words <= size ? room_for(size) :
							    NULL;
	if (!k) {
		free(file);
		return NULL;
	}
	k->n = n;
	k->file = file;
	k->size = size;
	k->rate = file[4] | file[5] << 8;
	held += size;
	k->sample = (mm_ds_sample){
		.loop_start = file[6] ? loop : 0,
		.length = file[6] ? words - loop : words,
		.format = 2,
		.repeat_mode = file[6] ? 1 : 2,
		.base_rate = (mm_hword)(k->rate * 1024 / 32768),
		.data = file + XSE_HEAD,
	};
	/* the ARM7 reads main RAM, not the ARM9's cache */
	DC_FlushRange(file, size);
	return k;
}

void sound_play(uint32_t n)
{
	/* the first few effects asked for, logged */
	static int logged;
	struct kept *k = n ? effect(n) : NULL;
	mm_sound_effect fx = {
		.rate = 1024,
		.volume = 255,
		.panning = 128,
	};

	if (logged < 8 && n) {
		logged++;
		log_line("sound %lu: %s\n", (unsigned long)n,
			 k ? "played" : why_not);
	}
	if (!k)
		return;
	fx.sample = &k->sample;
	k->used = ++ticks;
	/* two samples a byte past the head and the decoder's state */
	if (k->rate)
		k->until = xi_ms() + (uint64_t)(k->size - XSE_HEAD - 4) * 2 *
					     1000 / k->rate;
	mmEffectEx(&fx);
}

void sound_later(uint32_t n, uint32_t ms)
{
	int i;

	for (i = 0; i < DUE; i++) {
		if (!due[i].n) {
			due[i].at = xi_ms() + ms;
			due[i].n = n;
			return;
		}
	}
}

/*
 * The cries' table's rows (as many as its head says), read from the
 * card row by row: it is 250 KB, too much for a DS's heap. 0 without
 * one.
 */
static uint32_t cries(const char **path)
{
	static char where[96];
	static uint32_t rows;
	static bool read;
	uint8_t head[12];
	long size;

	*path = where;
	if (read)
		return rows;
	read = true;
	snprintf(where, sizeof(where), "%s/monster_sounds.bin", data_dir());
	size = card_size(where);
	if (size >= 12 && !card_part(where, 0, 12, head) &&
	    !memcmp(head, "XM3S0001", 8) &&
	    12 + (long)u32_at(head + 8) * ROW <= size)
		rows = u32_at(head + 8);
	return rows;
}

/* One of a model's choices for an action, each of its rows, in time. */
static void cry(uint16_t model, int action)
{
	const char *path;
	uint32_t rows = cries(&path), lo = 0, hi = rows;
	uint8_t row[ROW];

	/* the model's first row */
	while (lo < hi) {
		uint32_t mid = (lo + hi) / 2;

		if (card_part(path, 12 + mid * ROW, 2, row))
			return;
		if ((row[0] | row[1] << 8) < model)
			lo = mid + 1;
		else
			hi = mid;
	}
	for (; lo < rows && !card_part(path, 12 + lo * ROW, ROW, row); lo++) {
		uint32_t se;

		if ((row[0] | row[1] << 8) != model)
			break;
		if (row[2] != action || !row[3] || row[3] > CHOICES)
			continue;
		se = u32_at(row + 8 + 4 * (rand() % row[3]));
		if (se)
			sound_later(se, (row[4] | row[5] << 8) * 1000u / 60u);
	}
}

void sound_heard(const struct xi_zone *z, uint32_t id, int action)
{
	int i;

	for (i = 0; i < XI_ENTITIES; i++) {
		const struct xi_entity *e = &z->entity[i];
		float dx = e->pos[0] - z->pos[0], dz = e->pos[2] - z->pos[2];

		if (!e->seen || e->id != id)
			continue;
		if (id != z->login->character &&
		    sqrtf(dx * dx + dz * dz) >= HEARD)
			return;
		if (e->kind == XI_MODEL)
			cry(e->model, action);
		else if ((e->kind == XI_PLAYER || e->kind == XI_DRESSED) &&
			 e->race >= 1 && e->race <= 8)
			cry(VOICE | (e->race * FACES + e->look[0] % FACES),
			    action);
		return;
	}
}

void sound_frame(const struct xi_zone *z)
{
	/* each entity's status the frame before, plus 1; 0 if not seen */
	static uint8_t status[XI_ENTITIES];
	uint64_t now = xi_ms();
	int i;

	for (i = 0; i < DUE; i++) {
		if (due[i].n && now >= due[i].at) {
			sound_play(due[i].n);
			due[i].n = 0;
		}
	}
	for (i = 0; z && i < XI_ENTITIES; i++) {
		const struct xi_entity *e = &z->entity[i];
		bool dead = e->status == DEAD || e->status == DEAD_TOO;
		bool was = status[i] == DEAD + 1 || status[i] == DEAD_TOO + 1;

		if (e->seen && dead && !was && status[i])
			sound_heard(z, e->id, SOUND_DIES);
		status[i] = e->seen ? e->status + 1 : 0;
	}
}
