/* SPDX-License-Identifier: MIT */
#include <stdlib.h>
#include <string.h>

#include "datadir.h"
#include "names.h"
#include "page.h"

/* a table this big has its size logged */
#define BIG_TABLE (64 << 10)

struct names g_merit_names, g_jp_names;
struct names g_messages, g_sysmes, g_words, g_statuses;
struct names g_spell_names, g_ability_names, g_key_item_names;

void load_names(struct names *t, const char *path)
{
	FILE *f = fopen(path, "rb");
	long size;

	if (!f)
		return;
	fseek(f, 0, SEEK_END);
	size = ftell(f);
	rewind(f);
	t->bin = size > 12 ? malloc(size) : NULL;
	if (t->bin && (fread(t->bin, 1, size, f) != (size_t)size ||
		       memcmp(t->bin, "XI3I0001", 8))) {
		free(t->bin);
		t->bin = NULL;
	}
	fclose(f);
	if (t->bin)
		memcpy(&t->n, t->bin + 8, 4);
	if (size >= BIG_TABLE)
		log_line("%s: %ld KB of heap\n", path, size >> 10);
}

void open_far_names(struct far_names *t, const char *path)
{
	u8 head[12];

	t->f = fopen(path, "rb");
	if (t->f &&
	    (fread(head, 1, 12, t->f) != 12 || memcmp(head, "XI3I0001", 8))) {
		fclose(t->f);
		t->f = NULL;
	}
	if (t->f)
		memcpy(&t->n, head + 8, 4);
}

/* the index's entry k: its number and where its name starts */
static int far_entry(struct far_names *t, u32 k, u16 *number, u32 *at)
{
	u8 e[8];

	if (fseek(t->f, 12 + 8 * k, SEEK_SET) || fread(e, 1, 8, t->f) != 8)
		return 0;
	memcpy(number, e, 2);
	memcpy(at, e + 4, 4);
	return 1;
}

const char *far_name(struct far_names *t, u16 id)
{
	u32 lo = 0, hi = t->n;
	char *s;

	for (int i = 0; i < FAR_CACHED; ++i)
		if (t->cache[i].used && t->cache[i].id == id)
			return t->cache[i].s;
	/* one not found is kept too, so it is not looked for each frame */
	strcpy(t->cache[t->next].s, "?");
	while (t->f && lo < hi) {
		u32 mid = (lo + hi) / 2, at;
		u16 number;
		size_t got;

		if (!far_entry(t, mid, &number, &at))
			break;
		if (number < id) {
			lo = mid + 1;
			continue;
		}
		if (number > id) {
			hi = mid;
			continue;
		}
		s = t->cache[t->next].s;
		if (fseek(t->f, 12 + 8 * t->n + at, SEEK_SET))
			break;
		got = fread(s, 1, FAR_LONGEST - 1, t->f);
		s[got] = 0;
		break;
	}
	t->cache[t->next].id = id;
	t->cache[t->next].used = 1;
	s = t->cache[t->next].s;
	t->next = (t->next + 1) % FAR_CACHED;
	return s;
}
const char *name_in(const struct names *t, u16 id)
{
	u32 lo = 0, hi = t->n;

	while (t->bin && lo < hi) {
		u32 mid = (lo + hi) / 2, at;
		u16 number;

		memcpy(&number, t->bin + 12 + 8 * mid, 2);
		if (number == id) {
			memcpy(&at, t->bin + 12 + 8 * mid + 4, 4);
			return (const char *)t->bin + 12 + 8 * t->n + at;
		}
		if (number < id)
			lo = mid + 1;
		else
			hi = mid;
	}
	return "?";
}

/*
 * The zone's NPCs' names (tools/events3ds.py's <zone>.npc), for those
 * the server has not named yet: 32 bytes each, the name then the id
 */
#define NPC_RECORD 32
static u8 *npc_names;
static u32 nnpc_names;

void load_npc_names(u16 zone)
{
	char path[64];
	FILE *f;
	long size;

	free(npc_names);
	npc_names = NULL;
	nnpc_names = 0;
	data_path(path, sizeof(path), "zones/%u.npc", zone);
	f = fopen(path, "rb");
	if (!f) {
		return;
	}
	fseek(f, 0, SEEK_END);
	size = ftell(f);
	fseek(f, 0, SEEK_SET);
	npc_names = size > 0 ? malloc(size) : NULL;
	if (npc_names && fread(npc_names, size, 1, f) == 1)
		nnpc_names = size / NPC_RECORD;
	fclose(f);
}

const char *npc_name(u32 id)
{
	/* the list is in the order of the zone's indices, which ids end in */
	u32 at = id & 0xFFF;

	if (at < nnpc_names) {
		u8 *r = npc_names + at * NPC_RECORD;

		if ((r[28] | r[29] << 8 | r[30] << 16 | (u32)r[31] << 24) ==
		    id) {
			r[27] = 0;
			return (const char *)r;
		}
	}
	for (u32 k = 0; k < nnpc_names; ++k) {
		u8 *r = npc_names + k * NPC_RECORD;

		if ((r[28] | r[29] << 8 | r[30] << 16 | (u32)r[31] << 24) ==
		    id) {
			r[27] = 0;
			return (const char *)r;
		}
	}
	return NULL;
}
