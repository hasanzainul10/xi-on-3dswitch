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

	if (!far_open(&t->table, path, head, sizeof(head)))
		return;
	t->table.row = 8;
	if (memcmp(head, "XI3I0001", 8))
		far_close(&t->table);
}

const char *far_name(struct far_names *t, u16 id)
{
	u8 row[16];
	u32 at, got;
	char *s;

	for (int i = 0; i < FAR_CACHED; ++i)
		if (t->cache[i].used && t->cache[i].id == id)
			return t->cache[i].s;
	/* one not found is kept too, so it is not looked for each frame */
	s = t->cache[t->next].s;
	strcpy(s, "?");
	if (far_row(&t->table, id, row) >= 0) {
		memcpy(&at, row + 4, 4);
		got = far_read(&t->table, 12 + 8 * t->table.n + at, s,
			       FAR_LONGEST - 1);
		if (got)
			s[got] = 0;
		else
			strcpy(s, "?");
	}
	t->cache[t->next].id = id;
	t->cache[t->next].used = 1;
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
