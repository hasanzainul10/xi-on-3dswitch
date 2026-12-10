/* SPDX-License-Identifier: MIT */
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

int worn_slot(const struct xi_zone *z, int bag, int slot)
{
	for (int k = 0; k < 16; ++k)
		if (z->worn[k].slot && z->worn[k].bag == bag &&
		    z->worn[k].slot == slot)
			return 1;
	return 0;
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
