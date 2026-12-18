/* SPDX-License-Identifier: MIT */
/*
 * A pack: "XNPK", how many files (u32), then each file's entry, sorted
 * by name hash: the hash (FNV-1a of its name, u32), where it starts and
 * how long it is (u32 each, from the pack's start); then the files.
 */
#include <fat.h>
#include <fcntl.h>
#include <nds.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "pak.h"

/*
 * The packs kept open, and the folders known to have none. A dressed
 * character reads six packs of its race, and opening one takes a DSi
 * tens of ms, so a DSi keeps those of all eight races open. They are
 * opened without stdio, whose locks run out at some 30 files.
 */
#define OPEN_DSI 64
#define OPEN_DS 8
#define NONE 32
#define DIR_MOST 96
/* an index of more files than this is looked up on the card */
#define INDEX_MOST 512
/* entries read at a time when it is */
#define ROWS 42
/* the most memory for a pack's place on the card, for quick seeks */
#define LOOKUP_MOST 1024

struct pack {
	char dir[DIR_MOST];
	bool open;
	int f;
	uint32_t n, *index;
	unsigned int used;
};

static struct pack *packs;
static int npacks;
static uint32_t none[NONE];
static int nnone;
static unsigned int ticks;

static uint32_t fnv(const char *s, size_t n)
{
	uint32_t h = 2166136261u;
	size_t i;

	for (i = 0; i < n; i++)
		h = (h ^ (uint8_t)s[i]) * 16777619u;
	return h;
}

static uint32_t u32_at(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

/* n bytes of file f from byte at, into out */
static bool read_at(int f, uint32_t at, void *out, uint32_t n)
{
	return lseek(f, at, SEEK_SET) != -1 && read(f, out, n) == (ssize_t)n;
}

static void shut(struct pack *k)
{
	if (k->open)
		close(k->f);
	free(k->index);
	memset(k, 0, sizeof(*k));
}

/* dir's pack, opened if need be; NULL when dir has none */
static struct pack *pack_of(const char *dir, size_t n)
{
	uint32_t h = fnv(dir, n);
	struct pack *k;
	char path[DIR_MOST + 8];
	uint8_t head[8];
	int i;

	if (n >= DIR_MOST)
		return NULL;
	for (i = 0; i < nnone && i < NONE; i++)
		if (none[i] == h)
			return NULL;
	if (!packs) {
		npacks = isDSiMode() ? OPEN_DSI : OPEN_DS;
		packs = calloc(npacks, sizeof(*packs));
		if (!packs)
			return NULL;
	}
	k = &packs[0];
	for (i = 0; i < npacks; i++) {
		if (packs[i].open && !strncmp(packs[i].dir, dir, n) &&
		    !packs[i].dir[n]) {
			packs[i].used = ++ticks;
			return &packs[i];
		}
		if (packs[i].used < k->used)
			k = &packs[i];
	}
	snprintf(path, sizeof(path), "%.*s.pak", (int)n, dir);
	shut(k);
	k->f = open(path, O_RDONLY);
	if (k->f == -1) {
		/* a pack that could not be opened is not there to look for */
		none[nnone++ % NONE] = h;
		return NULL;
	}
	k->open = true;
	if (!read_at(k->f, 0, head, 8) || memcmp(head, "XNPK", 4)) {
		shut(k);
		none[nnone++ % NONE] = h;
		return NULL;
	}
	k->n = u32_at(head + 4);
	fatInitLookupCache(k->f, LOOKUP_MOST);
	/* without room for a small index it is looked up on the card too */
	if (k->n <= INDEX_MOST)
		k->index = malloc(12 * (size_t)k->n);
	if (k->index && !read_at(k->f, 8, k->index, 12 * k->n)) {
		shut(k);
		return NULL;
	}
	memcpy(k->dir, dir, n);
	k->dir[n] = 0;
	k->used = ++ticks;
	return k;
}

/* the entry of hash h among n rows sorted by hash, or NULL */
static const uint32_t *row_of(const uint32_t *rows, uint32_t n, uint32_t h)
{
	uint32_t lo = 0, hi = n;

	while (lo < hi) {
		uint32_t mid = (lo + hi) / 2;
		const uint32_t *e = rows + 3 * mid;

		if (e[0] == h)
			return e;
		if (e[0] < h)
			lo = mid + 1;
		else
			hi = mid;
	}
	return NULL;
}

/*
 * name's entry in k (its index row), or NULL. The hashes are spread
 * evenly, so on the card the row is close to where its hash falls
 * between the lowest and highest left, and a read or two finds it.
 */
static const uint32_t *entry_of(const struct pack *k, const char *name)
{
	static uint32_t rows[3 * ROWS];
	uint32_t h = fnv(name, strlen(name)), lo = 0, hi = k->n;
	uint64_t least = 0, most = 1ull << 32;

	if (k->index)
		return row_of(k->index, k->n, h);
	while (lo < hi) {
		uint32_t n = hi - lo < ROWS ? hi - lo : ROWS;
		uint32_t at = lo + (uint32_t)((h - least) * (hi - lo) /
					      (most - least));

		at = at > lo + n / 2 ? at - n / 2 : lo;
		if (at > hi - n)
			at = hi - n;
		if (!read_at(k->f, 8 + 12 * at, rows, 12 * n))
			return NULL;
		if (h < rows[0]) {
			hi = at;
			most = rows[0];
		} else if (h > rows[3 * (n - 1)]) {
			lo = at + n;
			least = rows[3 * (n - 1)];
		} else {
			return row_of(rows, n, h);
		}
	}
	return NULL;
}

/*
 * Where the file at path is: an open file to read it from, the byte it
 * starts at there and its length. The file is the pack's, kept open, or
 * the loose file's, which the caller closes (*own). False when there is
 * none.
 */
static bool locate(const char *path, int *f, uint32_t *at, uint32_t *n,
		   bool *own)
{
	const char *slash = strrchr(path, '/');
	struct pack *k = slash ? pack_of(path, slash - path) : NULL;
	/* a file the pack leaves out stays in the folder */
	const uint32_t *e = k ? entry_of(k, slash + 1) : NULL;
	off_t len;

	if (e) {
		*f = k->f;
		*at = e[1];
		*n = e[2];
		*own = false;
		return true;
	}
	*f = open(path, O_RDONLY);
	if (*f == -1)
		return false;
	len = lseek(*f, 0, SEEK_END);
	if (len < 0) {
		close(*f);
		return false;
	}
	*at = 0;
	*n = (uint32_t)len;
	*own = true;
	return true;
}

uint8_t *card_read(const char *path, size_t *len)
{
	uint32_t at, n;
	uint8_t *data;
	bool own;
	int f;

	if (!locate(path, &f, &at, &n, &own))
		return NULL;
	data = malloc(n ? n : 1);
	if (data && !read_at(f, at, data, n)) {
		free(data);
		data = NULL;
	}
	if (own)
		close(f);
	*len = data ? n : 0;
	return data;
}

long card_size(const char *path)
{
	uint32_t at, n;
	bool own;
	int f;

	if (!locate(path, &f, &at, &n, &own))
		return -1;
	if (own)
		close(f);
	return (long)n;
}

int card_part(const char *path, uint32_t at, uint32_t n, uint8_t *out)
{
	uint32_t start, len;
	bool own, ok;
	int f;

	if (!locate(path, &f, &start, &len, &own))
		return -1;
	ok = at <= len && n <= len - at && read_at(f, start + at, out, n);
	if (own)
		close(f);
	return ok ? 0 : -1;
}
