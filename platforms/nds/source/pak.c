/* SPDX-License-Identifier: MIT */
/*
 * A pack: "XNPK", how many files (u32), then each file's entry, sorted
 * by name hash: the hash (FNV-1a of its name, u32), where it starts and
 * how long it is (u32 each, from the pack's start); then the files.
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pak.h"

/* the packs kept open, and the folders known to have none */
#define OPEN 8
#define NONE 32
#define DIR_MOST 96

struct pack {
	char dir[DIR_MOST];
	FILE *f;
	uint32_t n, *index;
	unsigned int used;
};

static struct pack packs[OPEN];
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

static void shut(struct pack *k)
{
	if (k->f)
		fclose(k->f);
	free(k->index);
	memset(k, 0, sizeof(*k));
}

/* dir's pack, opened if need be; NULL when dir has none */
static struct pack *pack_of(const char *dir, size_t n)
{
	uint32_t h = fnv(dir, n);
	struct pack *k = &packs[0];
	char path[DIR_MOST + 8];
	uint8_t head[8];
	int i;

	if (n >= DIR_MOST)
		return NULL;
	for (i = 0; i < nnone && i < NONE; i++)
		if (none[i] == h)
			return NULL;
	for (i = 0; i < OPEN; i++) {
		if (packs[i].f && !strncmp(packs[i].dir, dir, n) &&
		    !packs[i].dir[n]) {
			packs[i].used = ++ticks;
			return &packs[i];
		}
		if (packs[i].used < k->used)
			k = &packs[i];
	}
	snprintf(path, sizeof(path), "%.*s.pak", (int)n, dir);
	shut(k);
	k->f = fopen(path, "rb");
	if (!k->f) {
		/* a pack that could not be opened is not there to look for */
		none[nnone++ % NONE] = h;
		return NULL;
	}
	if (fread(head, 8, 1, k->f) != 1 || memcmp(head, "XNPK", 4)) {
		shut(k);
		none[nnone++ % NONE] = h;
		return NULL;
	}
	k->n = u32_at(head + 4);
	/*
	 * the index in memory, or, when the heap has no room for it (a DS
	 * online), looked up on the card
	 */
	k->index = malloc(12 * (size_t)k->n);
	if (k->index && fread(k->index, 12, k->n, k->f) != k->n) {
		shut(k);
		return NULL;
	}
	memcpy(k->dir, dir, n);
	k->dir[n] = 0;
	k->used = ++ticks;
	return k;
}

/* name's entry in k (its index row), or NULL */
static const uint32_t *entry_of(const struct pack *k, const char *name)
{
	static uint32_t read[3];
	uint32_t h = fnv(name, strlen(name)), lo = 0, hi = k->n;

	while (lo < hi) {
		uint32_t mid = (lo + hi) / 2;
		const uint32_t *e = read;

		if (k->index)
			e = k->index + 3 * mid;
		else if (fseek(k->f, 8 + 12 * (long)mid, SEEK_SET) ||
			 fread(read, 12, 1, k->f) != 1)
			return NULL;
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
 * Where the file at path is: an open file to read it from, the byte it
 * starts at there and its length. The file is the pack's, kept open, or
 * the loose file's, which the caller closes (*own). False when there is
 * none.
 */
static bool locate(const char *path, FILE **f, uint32_t *at, uint32_t *n,
		   bool *own)
{
	const char *slash = strrchr(path, '/');
	struct pack *k = slash ? pack_of(path, slash - path) : NULL;
	/* a file the pack leaves out stays in the folder */
	const uint32_t *e = k ? entry_of(k, slash + 1) : NULL;
	long len;

	if (e) {
		*f = k->f;
		*at = e[1];
		*n = e[2];
		*own = false;
		return true;
	}
	*f = fopen(path, "rb");
	if (!*f)
		return false;
	len = fseek(*f, 0, SEEK_END) ? -1 : ftell(*f);
	if (len < 0) {
		fclose(*f);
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
	FILE *f;

	if (!locate(path, &f, &at, &n, &own))
		return NULL;
	data = malloc(n ? n : 1);
	if (data && (fseek(f, at, SEEK_SET) || fread(data, 1, n, f) != n)) {
		free(data);
		data = NULL;
	}
	if (own)
		fclose(f);
	*len = data ? n : 0;
	return data;
}

long card_size(const char *path)
{
	uint32_t at, n;
	bool own;
	FILE *f;

	if (!locate(path, &f, &at, &n, &own))
		return -1;
	if (own)
		fclose(f);
	return (long)n;
}

int card_part(const char *path, uint32_t at, uint32_t n, uint8_t *out)
{
	uint32_t start, len;
	bool own, ok;
	FILE *f;

	if (!locate(path, &f, &start, &len, &own))
		return -1;
	ok = at <= len && n <= len - at && !fseek(f, start + at, SEEK_SET) &&
	     fread(out, 1, n, f) == n;
	if (own)
		fclose(f);
	return ok ? 0 : -1;
}
