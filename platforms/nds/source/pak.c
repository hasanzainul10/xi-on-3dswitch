/* SPDX-License-Identifier: MIT */
/*
 * A pack: "XNPK", how many files (u32), then each file's entry, sorted
 * by name hash: the hash (FNV-1a of its name, u32), where it starts and
 * how long it is (u32 each, from the pack's start); then the files.
 */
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
	if (k->f && fread(head, 8, 1, k->f) == 1 &&
	    !memcmp(head, "XNPK", 4)) {
		k->n = u32_at(head + 4);
		k->index = malloc(12 * (size_t)k->n);
		if (k->index &&
		    fread(k->index, 12, k->n, k->f) == k->n) {
			memcpy(k->dir, dir, n);
			k->dir[n] = 0;
			k->used = ++ticks;
			return k;
		}
	}
	shut(k);
	none[nnone++ % NONE] = h;
	return NULL;
}

/* name's entry in k (its index row), or NULL */
static const uint32_t *entry_of(const struct pack *k, const char *name)
{
	uint32_t h = fnv(name, strlen(name)), lo = 0, hi = k->n;

	while (lo < hi) {
		uint32_t mid = (lo + hi) / 2;
		const uint32_t *e = k->index + 3 * mid;

		if (e[0] == h)
			return e;
		if (e[0] < h)
			lo = mid + 1;
		else
			hi = mid;
	}
	return NULL;
}

static uint8_t *loose(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	uint8_t *data = NULL;
	long n;

	if (!f)
		return NULL;
	if (!fseek(f, 0, SEEK_END) && (n = ftell(f)) > 0 &&
	    !fseek(f, 0, SEEK_SET)) {
		data = malloc(n);
		if (data && fread(data, 1, n, f) != (size_t)n) {
			free(data);
			data = NULL;
		}
		*len = data ? (size_t)n : 0;
	}
	fclose(f);
	return data;
}

uint8_t *card_read(const char *path, size_t *len)
{
	const char *slash = strrchr(path, '/');
	struct pack *k = slash ? pack_of(path, slash - path) : NULL;
	const uint32_t *e;
	uint8_t *data;

	if (!k)
		return loose(path, len);
	/* a file the pack leaves out stays in the folder */
	e = entry_of(k, slash + 1);
	if (!e)
		return loose(path, len);
	if (fseek(k->f, e[1], SEEK_SET))
		return NULL;
	data = malloc(e[2] ? e[2] : 1);
	if (data && fread(data, 1, e[2], k->f) != e[2]) {
		free(data);
		return NULL;
	}
	*len = e[2];
	return data;
}
