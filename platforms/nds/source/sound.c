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
#include "entities.h"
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
/* how long past its time an effect still plays, in ms */
#define LATE 2000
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

/*
 * The engine plays an effect by its number in this table: where its
 * header is, less the table's base. Maxmod's ARM7 refuses a number
 * past its sample count, so the table is what lets us play at all.
 */
#define BANK_BASE 0x02000008u
static uint32_t bank[KEPT] __attribute__((aligned(32)));

void sound_init(mm_ds_system *sys)
{
	sys->mod_count = 0;
	sys->samp_count = KEPT;
	sys->mem_bank = bank;
}

static void bank_set(const struct kept *k, uint32_t value)
{
	bank[k - kept] = value;
	DC_FlushRange(&bank[k - kept], sizeof(uint32_t));
}

static void let_go(struct kept *k)
{
	bank_set(k, 0);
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

/* Effect n if it is kept, else NULL. */
static struct kept *find_kept(uint32_t n)
{
	int i;

	for (i = 0; i < KEPT; i++) {
		if (kept[i].file && kept[i].n == n)
			return &kept[i];
	}
	return NULL;
}

/* Keeps file, size bytes, as effect n. It is freed if it cannot be. */
static void install(uint32_t n, uint8_t *file, size_t size)
{
	struct kept *k;
	uint32_t words, loop, hdr;
	uint16_t rate;
	uint8_t mode;

	why_not = "not an effect";
	if (size < XSE_HEAD || memcmp(file, "XSE1", 4)) {
		free(file);
		return;
	}
	words = u32_at(file + 8);
	loop = u32_at(file + 12);
	why_not = "no room for it";
	k = words && XSE_HEAD + 4 * (size_t)words <= size ? room_for(size) :
							    NULL;
	if (!k) {
		free(file);
		return;
	}
	k->n = n;
	k->file = file;
	k->size = size;
	k->rate = file[4] | file[5] << 8;
	held += size;
	/*
	 * The engine's header sits just before the samples, in the file's
	 * own head: its loop, length, format, mode and rate.
	 */
	hdr = file[6] ? loop : 0;
	words = file[6] ? words - loop : words;
	rate = (uint16_t)(k->rate * 1024 / 32768);
	mode = file[6] ? 1 : 2;
	memcpy(file + 4, &hdr, 4);
	memcpy(file + 8, &words, 4);
	file[12] = 2;
	file[13] = mode;
	memcpy(file + 14, &rate, 2);
	/* the ARM7 reads main RAM, not the ARM9's cache */
	DC_FlushRange(file, size);
	bank_set(k, (uint32_t)(file + 4) - BANK_BASE);
}

/*
 * An effect being read from the card, a piece a frame: a big one read
 * at once held the game up for half a second.
 */
#define PIECE (64 * 1024)

static struct {
	uint32_t n;
	uint8_t *buf;
	size_t size, got;
	char path[96];
} load;

static bool load_start(uint32_t n)
{
	long size;

	snprintf(load.path, sizeof(load.path), "%s/se/%lu.xse", data_dir(),
		 (unsigned long)n);
	why_not = "not on the card";
	size = card_size(load.path);
	if (size < XSE_HEAD)
		return false;
	why_not = "no memory to read it into";
	load.buf = malloc(size);
	if (!load.buf)
		return false;
	load.n = n;
	load.size = size;
	load.got = 0;
	return true;
}

/* where sound_frame is, for the watchdog's "stuck" text: see sound_at() */
static volatile int at;

int sound_at(void)
{
	return at;
}

static void load_step(void)
{
	size_t n;

	if (!load.buf)
		return;
	n = load.size - load.got < PIECE ? load.size - load.got : PIECE;
	at = 2;
	if (card_part(load.path, load.got, n, load.buf + load.got)) {
		why_not = "could not be read";
		free(load.buf);
		load.buf = NULL;
		return;
	}
	load.got += n;
	if (load.got == load.size) {
		at = 3;
		install(load.n, load.buf, load.size);
		load.buf = NULL;
	}
}

static void play_kept(struct kept *k)
{
	/* the first few effects played, logged */
	static int logged;
	mm_sound_effect fx = {
		.rate = 1024,
		.volume = 255,
		.panning = 128,
		.id = (mm_hword)(k - kept),
	};
	mm_sfxhand handle;

	k->used = ++ticks;
	/* two samples a byte past the head and the decoder's state */
	if (k->rate)
		k->until = xi_ms() + (uint64_t)(k->size - XSE_HEAD - 4) * 2 *
					     1000 / k->rate;
	at = 4;
	handle = mmEffectEx(&fx);
	at = 5;
	if (logged < 24) {
		logged++;
		log_line("sound %lu: handle %u at %p, %lu bytes, %lu Hz\n",
			 (unsigned long)k->n, (unsigned)handle,
			 (void *)k->file, (unsigned long)k->size,
			 (unsigned long)k->rate);
	}
}

void sound_play(uint32_t n)
{
	struct kept *k = n ? find_kept(n) : NULL;

	if (k)
		play_kept(k);
	else if (n)
		sound_later(n, 0);
}

void sound_silence(void)
{
	int i;

	mmEffectCancelAll();
	for (i = 0; i < DUE; i++)
		due[i].n = 0;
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

/*
 * Bytes of the cries' table. The file stays open: opening it for each
 * of the search's reads held a fight up for most of a second.
 */
static int cries_part(const char *path, uint32_t at, uint32_t n,
		      uint8_t *out)
{
	static FILE *f;

	if (!f)
		f = fopen(path, "rb");
	if (!f)
		return -1;
	return !fseek(f, at, SEEK_SET) && fread(out, 1, n, f) == n ? 0 : -1;
}

/*
 * The rows found for a model's action, kept: finding them reads the
 * card a dozen times, and a fight asks for the same few over and over.
 * An entry without rows says there are none.
 */
#define CRIES 48
#define CRY_ROWS 3

struct cry_set {
	uint32_t key;
	uint8_t rows;
	struct cry_row {
		uint16_t ms;
		uint8_t n;
		uint32_t se[CHOICES];
	} row[CRY_ROWS];
};

static void find_rows(uint16_t model, int action, struct cry_set *k)
{
	const char *path;
	uint32_t rows = cries(&path), lo = 0, hi = rows;
	uint8_t row[ROW];

	k->rows = 0;
	/* the model's first row */
	while (lo < hi) {
		uint32_t mid = (lo + hi) / 2;

		if (cries_part(path, 12 + mid * ROW, 2, row))
			return;
		if ((row[0] | row[1] << 8) < model)
			lo = mid + 1;
		else
			hi = mid;
	}
	for (; lo < rows && !cries_part(path, 12 + lo * ROW, ROW, row) &&
	       k->rows < CRY_ROWS;
	     lo++) {
		struct cry_row *r = &k->row[k->rows];
		int i;

		if ((row[0] | row[1] << 8) != model)
			break;
		if (row[2] != action || !row[3] || row[3] > CHOICES)
			continue;
		r->n = row[3];
		r->ms = row[4] | row[5] << 8;
		for (i = 0; i < r->n; i++)
			r->se[i] = u32_at(row + 8 + 4 * i);
		k->rows++;
	}
}

/* One of a model's choices for an action, each of its rows, in time. */
static void cry(uint16_t model, int action)
{
	static struct cry_set sets[CRIES];
	static int next, cry_logged;
	const char *path;
	uint32_t key = (uint32_t)model << 8 | (uint32_t)action;
	struct cry_set *k = NULL;
	int i;

	for (i = 0; i < CRIES; i++) {
		if (sets[i].key == key + 1) {
			k = &sets[i];
			break;
		}
	}
	if (!k) {
		k = &sets[next];
		next = (next + 1) % CRIES;
		find_rows(model, action, k);
		k->key = key + 1;
		if (cry_logged < 16) {
			cry_logged++;
			log_line("cry model %x action %d: %d rows of %lu\n",
				 model, action, k->rows,
				 (unsigned long)cries(&path));
		}
	}
	for (i = 0; i < k->rows; i++) {
		uint32_t se = k->row[i].se[rand() % k->row[i].n];

		if (se)
			sound_later(se, k->row[i].ms * 1000u / 60u);
	}
}

void sound_heard(const struct xi_zone *z, uint32_t id, int action)
{
	const struct xi_entity *e;
	int i = entity_find(z, id);
	float dx, dz;

	if (i < 0)
		return;
	e = &z->entity[i];
	dx = e->pos[0] - z->pos[0];
	dz = e->pos[2] - z->pos[2];
	if (id != z->login->character && sqrtf(dx * dx + dz * dz) >= HEARD)
		return;
	if (e->kind == XI_MODEL)
		cry(e->model, action);
	else if ((e->kind == XI_PLAYER || e->kind == XI_DRESSED) &&
		 e->race >= 1 && e->race <= 8)
		cry(VOICE | (e->race * FACES + e->look[0] % FACES), action);
}

void sound_frame(const struct xi_zone *z)
{
	/* each entity's status the frame before, plus 1; 0 if not seen */
	static uint8_t status[XI_ENTITIES];
	static unsigned int turn;
	uint64_t now = xi_ms();
	const uint16_t *list;
	int i, k, n;

	at = 1;
	load_step();
	for (i = 0; i < DUE; i++) {
		struct kept *k;

		if (!due[i].n || now < due[i].at)
			continue;
		k = find_kept(due[i].n);
		if (k) {
			play_kept(k);
			due[i].n = 0;
		} else if (now > due[i].at + LATE) {
			due[i].n = 0;
		} else if (!load.buf && (at = 6, !load_start(due[i].n))) {
			static int logged;

			if (logged < 24) {
				logged++;
				log_line("sound %lu: %s\n",
					 (unsigned long)due[i].n, why_not);
			}
			due[i].n = 0;
		}
	}
	at = 7;
	/* a death may be heard a few frames late */
	if (!z || (++turn & 3)) {
		at = 0;
		return;
	}
	n = entities_listed(&list);
	for (k = 0; k < n; k++) {
		const struct xi_entity *e = &z->entity[list[k]];
		bool dead = e->status == DEAD || e->status == DEAD_TOO;
		bool was;

		i = list[k];
		was = status[i] == DEAD + 1 || status[i] == DEAD_TOO + 1;
		if (e->seen && dead && !was && status[i])
			sound_heard(z, e->id, SOUND_DIES);
		status[i] = e->seen ? e->status + 1 : 0;
	}
	at = 0;
}
