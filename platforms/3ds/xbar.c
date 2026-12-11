/* SPDX-License-Identifier: MIT */
#include <string.h>
#include <strings.h>

#include "commands.h"
#include "items.h"
#include "names.h"
#include "page.h"
#include "target.h"
#include "xbar.h"

const char *xbar_name(const struct hotbar *h, const struct hb_slot *s)
{
	switch (s->kind) {
	case HB_MAGIC:
		return name_in(&g_spell_names, s->id);
	case HB_ABILITY:
		return name_in(&g_ability_names, 512 + s->id);
	case HB_PET:
		return name_in(&g_ability_names, 1024 + s->id);
	case HB_SKILL:
		return name_in(&g_ability_names, s->id);
	case HB_ITEM:
		return item_name(s->id);
	case HB_MACRO:
		return s->id < h->nmacros ? h->macro[s->id].name : "?";
	default:
		return "";
	}
}

int xbar_item(const struct xi_zone *z, u16 id)
{
	for (int i = 1; i < XI_BAG_SLOTS; ++i)
		if (z->bag[0][i].id == id && z->bag[0][i].count)
			return i;
	return -1;
}

int xbar_ready(const struct xi_zone *z, const struct hotbar *h,
	       const struct hb_slot *s, u32 *wait)
{
	const u8 *r;
	u16 mp = 0;

	*wait = 0;
	switch (s->kind) {
	case HB_MAGIC:
		*wait = spell_wait(s->id);
		r = spell_row(s->id);
		if (r)
			memcpy(&mp, r + 2, 2);
		return bit_of(z->spells, 1024, s->id) && !*wait && mp <= z->mp;
	case HB_ABILITY:
		*wait = ability_wait(z, s->id);
		return bit_of(z->job_abilities, 512, s->id) && !*wait;
	case HB_PET:
		*wait = ability_wait(z, s->id + 512);
		return bit_of(z->pet_abilities, 512, s->id) && !*wait;
	case HB_SKILL:
		return bit_of(z->weapon_skills, 512, s->id) && z->tp >= 1000 &&
		       g_engaged;
	case HB_ITEM:
		return xbar_item(z, s->id) >= 0;
	case HB_MACRO:
		return s->id < h->nmacros;
	default:
		return 0;
	}
}

int xbar_use(struct xi_zone *z, const struct hb_slot *s, int t, int on_us)
{
	int slot;

	switch (s->kind) {
	case HB_MAGIC:
		command_use(z, XI_MAGIC, s->id, t, on_us);
		return XBAR_USED;
	case HB_ABILITY:
		command_use(z, XI_JOB_ABILITY, s->id, t, on_us);
		return XBAR_USED;
	case HB_PET:
		command_use(z, XI_JOB_ABILITY, s->id + 512, t, on_us);
		return XBAR_USED;
	case HB_SKILL:
		command_use(z, XI_WEAPON_SKILL, s->id, t, on_us);
		return XBAR_USED;
	case HB_ITEM:
		slot = xbar_item(z, s->id);
		if (slot < 0)
			return XBAR_NO_ITEM;
		item_on(z, slot,
			!on_us && t >= 0 && target_in_party(z, t) ? t : -1);
		return XBAR_USED;
	case HB_MACRO:
		return XBAR_MACRO;
	default:
		return XBAR_EMPTY;
	}
}

int known_named(const u8 *bits, int nbits, const struct names *t,
		u16 names_at, const char *name)
{
	for (int i = 1; i < nbits; ++i)
		if (bit_of(bits, nbits, i) &&
		    !strcasecmp(name_in(t, (u16)(names_at + i)), name))
			return i;
	return -1;
}

int item_named(const struct xi_zone *z, const char *name)
{
	for (int i = 1; i < XI_BAG_SLOTS; ++i)
		if (z->bag[0][i].id && z->bag[0][i].count &&
		    !strcasecmp(item_name(z->bag[0][i].id), name))
			return i;
	return -1;
}
