/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "items.h"
#include "page.h"

const char *const g_jobs[JOB_NAMES] = {
	"",    "WAR", "MNK", "WHM", "BLM", "RDM", "THF", "PLD",
	"DRK", "BST", "BRD", "RNG", "SAM", "NIN", "DRG", "SMN",
	"BLU", "COR", "PUP", "DNC", "SCH", "GEO", "RUN",
};

const char *const g_slot_name[16] = {
	"Main", "Sub",	"Range", "Ammo", "Head", "Body", "Hands", "Legs",
	"Feet", "Neck", "Waist", "Ear",	 "Ear",	 "Ring", "Ring",  "Back",
};

const char *job_name(u8 job)
{
	return job < JOB_NAMES ? g_jobs[job] : "?";
}

int inventory(const struct xi_zone *z, u8 *slots)
{
	int n = 0;

	for (int i = 1; i < XI_BAG_SLOTS; ++i)
		if (z->bag[0][i].id)
			slots[n++] = (u8)i;
	return n;
}

int worn_in(const struct xi_zone *z, int bag, int slot)
{
	for (int k = 0; k < 16; ++k)
		if (z->worn[k].slot && z->worn[k].bag == bag &&
		    z->worn[k].slot == slot)
			return k;
	return -1;
}

int worn_slot(const struct xi_zone *z, int bag, int slot)
{
	return worn_in(z, bag, slot) >= 0;
}

const struct xi_item *worn_item(const struct xi_zone *z, int k)
{
	const struct xi_worn *w = &z->worn[k];

	if (!w->slot || w->bag >= XI_BAGS || w->slot >= XI_BAG_SLOTS ||
	    !z->bag[w->bag][w->slot].id)
		return NULL;
	return &z->bag[w->bag][w->slot];
}

void item_on(struct xi_zone *z, int slot, int t)
{
	int us = t < 0;
	u32 who = us ? z->login->character : z->entity[t].id;
	u16 index = us ? z->self_index : (u16)t;

	xi_zone_item(z, who, index, 0, slot);
	log_line("item %u on %08lx\n", z->bag[0][slot].id,
		 (unsigned long)who);
}

u8 *g_gear_bin;
u32 g_ngear, g_gear_row;
const u8 g_gear_bags[GEAR_BAGS] = { 0, 8, 10, 11, 12 };

void load_gear(const char *path)
{
	FILE *f = fopen(path, "rb");
	long size;

	if (!f)
		return;
	fseek(f, 0, SEEK_END);
	size = ftell(f);
	rewind(f);
	g_gear_bin = size >= 12 ? malloc(size) : NULL;
	if (g_gear_bin && fread(g_gear_bin, 1, size, f) == (size_t)size)
		g_gear_row = !memcmp(g_gear_bin, "XE3E0002", 8) ? 16 :
			     !memcmp(g_gear_bin, "XE3E0001", 8) ? 12 :
								  0;
	if (g_gear_bin && !g_gear_row) {
		free(g_gear_bin);
		g_gear_bin = NULL;
	}
	fclose(f);
	if (g_gear_bin)
		memcpy(&g_ngear, g_gear_bin + 8, 4);
	if (g_gear_bin && 12 + (long)g_ngear * g_gear_row > size)
		g_ngear = 0;
}

/* open_gear()'s file, and its rows found, by the item's low bits */
#define FAR_ROWS 512
static FILE *gear_file;
static struct far_row {
	u16 id;
	u8 known, found;
	u8 row[16];
} far_rows[FAR_ROWS];

void open_gear(const char *path)
{
	u8 head[12];

	gear_file = fopen(path, "rb");
	if (!gear_file)
		return;
	if (fread(head, 12, 1, gear_file) == 1)
		g_gear_row = !memcmp(head, "XE3E0002", 8) ? 16 :
			     !memcmp(head, "XE3E0001", 8) ? 12 :
							    0;
	if (!g_gear_row) {
		fclose(gear_file);
		gear_file = NULL;
		return;
	}
	memcpy(&g_ngear, head + 8, 4);
}

/* row id read from the card by halves, or NULL */
static const u8 *far_gear_row(u16 id)
{
	u32 lo = 0, hi = g_ngear;
	/*
	 * Two places for each id, so two that share one do not push each
	 * other out each frame.
	 */
	struct far_row *set = &far_rows[id % (FAR_ROWS / 2) * 2];
	struct far_row *c = &set[0];

	for (int i = 0; i < 2; i++)
		if (set[i].known && set[i].id == id)
			return set[i].found ? set[i].row : NULL;
	if (set[0].known && !set[1].known)
		c = &set[1];
	else if (set[0].known)
		c = &set[id >> 9 & 1];
	c->id = id;
	c->known = 1;
	c->found = 0;
	while (lo < hi) {
		u32 mid = (lo + hi) / 2;
		u16 number;

		if (fseek(gear_file, 12 + (long)g_gear_row * mid, SEEK_SET) ||
		    fread(c->row, g_gear_row, 1, gear_file) != 1)
			return NULL;
		memcpy(&number, c->row, 2);
		if (number == id) {
			c->found = 1;
			return c->row;
		}
		if (number < id)
			lo = mid + 1;
		else
			hi = mid;
	}
	return NULL;
}

const u8 *gear_row(u16 id)
{
	u32 lo = 0, hi = g_ngear;

	if (gear_file)
		return far_gear_row(id);

	while (g_gear_bin && lo < hi) {
		u32 mid = (lo + hi) / 2;
		const u8 *r = g_gear_bin + 12 + g_gear_row * mid;
		u16 number;

		memcpy(&number, r, 2);
		if (number == id)
			return r;
		if (number < id)
			lo = mid + 1;
		else
			hi = mid;
	}
	return NULL;
}

u16 gear_slots(u16 id, u16 *races, u16 *level, u32 *jobs)
{
	const u8 *r = gear_row(id);
	u16 slots;

	if (!r)
		return 0;
	memcpy(&slots, r + 2, 2);
	memcpy(races, r + 4, 2);
	memcpy(level, r + 6, 2);
	memcpy(jobs, r + 8, 4);
	return slots;
}

u16 item_flags(u16 id, u8 *skill)
{
	const u8 *r = g_gear_row == 16 ? gear_row(id) : NULL;
	u16 flags = 0;

	*skill = 0;
	if (r) {
		memcpy(&flags, r + 12, 2);
		*skill = r[14];
	}
	return flags;
}

int fits_slot(u16 id, int slot)
{
	u16 races, level;
	u32 jobs;

	return gear_slots(id, &races, &level, &jobs) >> slot & 1;
}

int we_can_wear(const struct xi_zone *z, u16 id, int slot)
{
	const struct xi_stats *s = &z->stats;
	u8 race = z->self_index < XI_ENTITIES ? z->entity[z->self_index].race :
						0;
	u16 races, level;
	u32 jobs;
	u16 slots = gear_slots(id, &races, &level, &jobs);

	return (slots >> slot & 1) && (jobs >> s->job & 1) &&
	       level <= s->level && (!races || (races >> race & 1));
}

int equip_picks(const struct xi_zone *z, int slot, struct pick *p, int most)
{
	int n = 0;

	if (most < 1)
		return 0;
	p[n].bag = PICK_REMOVE;
	p[n++].slot = 0;
	for (int b = 0; b < GEAR_BAGS; ++b)
		for (int i = 1; i < XI_BAG_SLOTS && n < most; ++i) {
			u8 bag = g_gear_bags[b];

			if (!z->bag[bag][i].id ||
			    !fits_slot(z->bag[bag][i].id, slot))
				continue;
			p[n].bag = bag;
			p[n++].slot = (u8)i;
		}
	return n;
}

/* a linkshell, its pearlsack or a pearl, which A wears or takes off */
static int is_linkshell(u16 id)
{
	return id >= 513 && id <= 515;
}

int item_wear(struct xi_zone *z, int slot)
{
	u16 id = z->bag[0][slot].id;
	int at = worn_in(z, 0, slot), to = -1;

	if (is_linkshell(id)) {
		int worn = z->bag[0][slot].lock == XI_LOCK_LINKSHELL;
		/*
		 * worn: off from the one it is in; else on as the first,
		 * or the second when the first is taken
		 */
		int which = z->ls_slot[0] && z->ls_slot[0] != slot;

		if (worn)
			which = z->ls_slot[1] == slot;
		xi_zone_linkshell(z, slot, !worn, which + 1);
		log_line("linkshell %d slot %d %s\n", which + 1, slot,
			 worn ? "off" : "on");
		return 1;
	}
	if (at >= 0) {
		xi_zone_equip(z, 0, 0, at);
		return 1;
	}
	/* ears are slots 11 and 12, rings 13 and 14 */
	for (int k = 0; k < 16; ++k)
		if (we_can_wear(z, id, k) &&
		    (to < 0 || ((k == 12 || k == 14) && k == to + 1 &&
				z->worn[to].slot && !z->worn[k].slot)))
			to = k;
	if (to < 0)
		return 0;
	xi_zone_equip(z, 0, slot, to);
	log_line("equip %d from 0/%d\n", to, slot);
	return 1;
}

/* the game's words, to the equipment slots 0x050 numbers */
static const struct {
	const char *word;
	u8 slot;
} equip_words[] = {
	{ "main", 0 },	 { "sub", 1 },	  { "range", 2 },
	{ "ranged", 2 }, { "ammo", 3 },	  { "head", 4 },
	{ "body", 5 },	 { "hands", 6 },  { "legs", 7 },
	{ "feet", 8 },	 { "neck", 9 },	  { "waist", 10 },
	{ "ear1", 11 },	 { "lear", 11 },  { "left_ear", 11 },
	{ "ear2", 12 },	 { "rear", 12 },  { "right_ear", 12 },
	{ "ring1", 13 }, { "lring", 13 }, { "left_ring", 13 },
	{ "ring2", 14 }, { "rring", 14 }, { "right_ring", 14 },
	{ "back", 15 },
};

int equip_word(const char *word)
{
	for (size_t k = 0; k < sizeof(equip_words) / sizeof(*equip_words);
	     ++k)
		if (!strcmp(word, equip_words[k].word))
			return equip_words[k].slot;
	return -1;
}
