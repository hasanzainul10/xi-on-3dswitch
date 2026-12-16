/* SPDX-License-Identifier: MIT */
#include <string.h>

#include "commands.h"
#include "names.h"
#include "page.h"
#include "target.h"

const char *const magic_kind_name[MAGIC_KINDS] = {
	"All",	      "Healing",  "Enhancing", "Enfeebling", "Elemental",
	"Divine",     "Dark",	  "Summoning", "Ninjutsu",   "Songs",
	"Blue Magic", "Geomancy", "Trust",     "Other",
};

const char *const ability_kind_name[ABIL_KINDS] = {
	"Job Abilities", "Weapon Skills", "Pet Commands", "Job Traits"
};
const u16 ability_names_at[ABIL_KINDS] = { 512, 0, 1024, 1536 };

u8 *g_spell_info, *g_ability_info;
size_t g_spell_info_size, g_ability_info_size;

/*
 * When each of our spells can be cast again (osGetTime()): its recast
 * from when it was cast, as the spell's data gives it. The server does
 * not send spells' recasts, and what shortens them is not counted.
 */
#define SPELLS_KNOWN 1024
static u64 spell_ready[SPELLS_KNOWN];

/*
 * Our job abilities' recasts. 0x119 names its timers by the game's
 * recast ids, not by ability: the timer that starts after an ability is
 * used is taken as that ability's (one more than its id; 0 not known).
 */
static u8 ability_timer[1024];
static u16 last_used;
static u64 last_used_at, recasts_at;
static u32 recasts_seen;
static u8 timer_was[256];

/* a record's bytes: 0 when the file is not one of ours */
static size_t spell_row_size(void)
{
	if (!g_spell_info || g_spell_info_size < 12)
		return 0;
	return !memcmp(g_spell_info, "XS3S0002", 8) ? 34 :
	       !memcmp(g_spell_info, "XS3S0001", 8) ? 32 :
						      0;
}

/* record id of a table sorted by number, each row bytes from +12 */
static const u8 *find_row(const u8 *bin, size_t size, size_t row, u16 id)
{
	u32 n, lo = 0, hi;

	memcpy(&n, bin + 8, 4);
	if (12 + (size_t)n * row > size)
		return NULL;
	hi = n;
	while (lo < hi) {
		u32 mid = (lo + hi) / 2;
		const u8 *r = bin + 12 + row * mid;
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

const u8 *spell_row(u16 id)
{
	size_t row = spell_row_size();

	return row ? find_row(g_spell_info, g_spell_info_size, row, id) : NULL;
}

u16 spell_targets(u16 id)
{
	const u8 *r = spell_row_size() == 34 ? spell_row(id) : NULL;
	u16 t = 0;

	if (r)
		memcpy(&t, r + 32, 2);
	return t;
}

const u8 *ability_row(u16 id)
{
	if (!g_ability_info || g_ability_info_size < 12 ||
	    memcmp(g_ability_info, "XA3I0001", 8))
		return NULL;
	return find_row(g_ability_info, g_ability_info_size, 6, id);
}

u16 ability_targets(u16 id)
{
	const u8 *r = ability_row(id);
	u16 t = 0;

	if (r)
		memcpy(&t, r + 2, 2);
	return t;
}

int bit_of(const u8 *bits, int nbits, int id)
{
	return id > 0 && id < nbits && (bits[id / 8] >> (id % 8)) & 1;
}

const u8 *ability_bits(const struct xi_zone *z, int kind, int *nbits)
{
	*nbits = kind == ABIL_TRAIT ? 256 : 512;
	return kind == ABIL_JOB	  ? z->job_abilities :
	       kind == ABIL_SKILL ? z->weapon_skills :
	       kind == ABIL_PET	  ? z->pet_abilities :
				    z->traits;
}

int magic_kind(u16 id)
{
	const u8 *r;

	if (id >= 896)
		return MAGIC_TRUST;
	if (id >= 768)
		return MAGIC_GEOMANCY;
	if (id >= 512)
		return MAGIC_BLUE;
	r = spell_row(id);
	switch (r ? r[7] : 0) {
	case 32:
		return MAGIC_DIVINE;
	case 33:
		return MAGIC_HEALING;
	case 34:
		return MAGIC_ENHANCING;
	case 35:
		return MAGIC_ENFEEBLING;
	case 36:
		return MAGIC_ELEMENTAL;
	case 37:
		return MAGIC_DARK;
	case 38:
		return MAGIC_SUMMONING;
	case 39:
		return MAGIC_NINJUTSU;
	case 40:
	case 41:
	case 42:
		return MAGIC_SONGS;
	default:
		return MAGIC_OTHER;
	}
}

int known_magic(const struct xi_zone *z, int kind, u16 *ids)
{
	u8 have[MAGIC_KINDS] = { 0 };
	int n = 0;

	for (int i = 1; i < 1024; ++i)
		if (bit_of(z->spells, 1024, i) &&
		    (kind <= MAGIC_ALL || magic_kind((u16)i) == kind))
			ids[n++] = (u16)i;
	if (kind >= 0)
		return n;
	for (int k = 0; k < n; ++k)
		have[magic_kind(ids[k])] = 1;
	have[MAGIC_ALL] = n > 0;
	n = 0;
	for (int k = 0; k < MAGIC_KINDS; ++k)
		if (have[k])
			ids[n++] = (u16)k;
	return n;
}

int known_abilities(const struct xi_zone *z, int kind, u16 *ids)
{
	int n = 0, nbits;

	for (int k = 0; k < ABIL_KINDS; ++k) {
		const u8 *bits = ability_bits(z, k, &nbits);

		if (kind >= 0 && k != kind)
			continue;
		for (int i = 1; i < nbits; ++i) {
			if (!bit_of(bits, nbits, i))
				continue;
			if (kind < 0) {
				ids[n++] = (u16)k;
				break;
			}
			ids[n++] = (u16)i;
		}
	}
	return n;
}

const char *magic_name(int kind, u16 id)
{
	if (kind < 0)
		return id < MAGIC_KINDS ? magic_kind_name[id] : "";
	return name_in(&g_spell_names, id);
}

const char *ability_name(int kind, u16 id)
{
	if (kind < 0)
		return id < ABIL_KINDS ? ability_kind_name[id] : "";
	return name_in(&g_ability_names, ability_names_at[kind] + id);
}

int use_on_us(const struct xi_zone *z, int action, u16 id, int t, int on_us)
{
	u16 can;
	int fits;

	if (on_us || t < 0 ||
	    (action == XI_MAGIC && magic_kind(id) == MAGIC_TRUST))
		return 1;
	if (action == XI_WEAPON_SKILL)
		return 0;
	can = action == XI_MAGIC ? spell_targets(id) : ability_targets(id);
	/* the NPC bit is for our pet; other NPCs take no spells */
	if (target_is_monster(z, t))
		fits = can & TARGETS_ENEMY;
	else if (target_in_party(z, t))
		fits = can & (TARGETS_PARTY | TARGETS_ALLY);
	else if (z->entity[t].is_player)
		fits = can & TARGETS_PLAYER;
	else
		fits = z->pet.index && t == z->pet.index && (can & TARGETS_NPC);
	return can && !fits && (can & TARGETS_US);
}

void command_use(struct xi_zone *z, int action, u16 id, int t, int on_us)
{
	int us = use_on_us(z, action, id, t, on_us);
	u32 who = us ? z->login->character : z->entity[t].id;
	u16 index = us ? z->self_index : (u16)t;

	if (action == XI_JOB_ABILITY)
		ability_used(id);
	xi_zone_use(z, who, index, action, id);
	log_line("use %d %u on %08lx\n", action, id, (unsigned long)who);
}

void ability_used(u16 id)
{
	last_used = id;
	last_used_at = osGetTime();
}

void recasts_came(const struct xi_zone *z)
{
	u8 running[256] = { 0 };

	if (z->recasts == recasts_seen)
		return;
	recasts_seen = z->recasts;
	recasts_at = osGetTime();
	for (int i = 0; i < 31; ++i)
		if (z->recast_left[i])
			running[z->recast_id[i]] = 1;
	if (last_used && last_used < 1024 && recasts_at - last_used_at < 3000)
		for (int t = 0; t < 256; ++t)
			if (running[t] && !timer_was[t]) {
				ability_timer[last_used] = (u8)(t + 1);
				last_used = 0;
				break;
			}
	memcpy(timer_was, running, sizeof(running));
}

void spell_cast(u16 id)
{
	const u8 *r = id < SPELLS_KNOWN ? spell_row(id) : NULL;

	if (r)
		spell_ready[id] = osGetTime() + r[5] * 250u;
}

u32 ability_wait(const struct xi_zone *z, u16 id)
{
	u64 gone = osGetTime() - recasts_at;
	const u8 *row = id < 1024 ? ability_row(id) : NULL;
	int timer = row				   ? row[4] :
		    id < 1024 && ability_timer[id] ? ability_timer[id] - 1 :
						     -1;

	if (timer < 0)
		return 0;
	for (int i = 0; i < 31; ++i)
		if (z->recast_id[i] == timer &&
		    z->recast_left[i] * 1000u > gone)
			return (u32)(z->recast_left[i] * 1000u - gone);
	return 0;
}

u32 spell_wait(u16 id)
{
	u64 now = osGetTime();

	return id < SPELLS_KNOWN && spell_ready[id] > now ?
		       (u32)(spell_ready[id] - now) :
		       0;
}
