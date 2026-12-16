/* SPDX-License-Identifier: MIT */
/*
 * The command lists: the spells and abilities we know, by kind, what
 * each costs and who it may target (tools/skills3ds.py's spellinfo.bin
 * and abilityinfo.bin), and when each may be used again. The 3DS and DS
 * clients share these.
 */
#pragma once

#include <stddef.h>

#include <3ds.h>

#include "net/xinet.h"

/* who a spell or ability may target, as the game's tables say */
#define TARGETS_US 0x01
#define TARGETS_PLAYER 0x02
#define TARGETS_PARTY 0x04
#define TARGETS_ALLY 0x08
#define TARGETS_NPC 0x10
#define TARGETS_ENEMY 0x20

/*
 * The kinds the Magic list is in, by the spell's skill (spellinfo.bin),
 * or for Blue Magic, Geomancy and Trusts by its number
 */
enum {
	MAGIC_ALL,
	MAGIC_HEALING,
	MAGIC_ENHANCING,
	MAGIC_ENFEEBLING,
	MAGIC_ELEMENTAL,
	MAGIC_DIVINE,
	MAGIC_DARK,
	MAGIC_SUMMONING,
	MAGIC_NINJUTSU,
	MAGIC_SONGS,
	MAGIC_BLUE,
	MAGIC_GEOMANCY,
	MAGIC_TRUST,
	MAGIC_OTHER,
	MAGIC_KINDS
};
extern const char *const magic_kind_name[MAGIC_KINDS];

/*
 * Abilities' kinds, as the game's Abilities: each a bit table of 0x0AC's
 * and its names' place in abilities.bin. A pet command is used as job
 * ability 512 and its number; traits are only read.
 */
enum { ABIL_JOB, ABIL_SKILL, ABIL_PET, ABIL_TRAIT, ABIL_KINDS };
extern const char *const ability_kind_name[ABIL_KINDS];
extern const u16 ability_names_at[ABIL_KINDS];

/* the files as read whole; the client reads them and frees them */
extern u8 *g_spell_info, *g_ability_info;
extern size_t g_spell_info_size, g_ability_info_size;

/*
 * A spell's record: its number and MP (16 bits each), casting time and
 * recast in quarter seconds, element and skill (a byte each), each job's
 * level (0xFF never), then who it may target. NULL when not known.
 */
const u8 *spell_row(u16 id);
/* who spell id may target (TARGETS_ bits), 0 when it is not known */
u16 spell_targets(u16 id);
/* an ability's record: its number, targets (16 bits), its timer */
const u8 *ability_row(u16 id);
u16 ability_targets(u16 id);

int bit_of(const u8 *bits, int nbits, int id);
/* the bit table of one ABIL_ kind, of *nbits bits */
const u8 *ability_bits(const struct xi_zone *z, int kind, int *nbits);
int magic_kind(u16 id);
/*
 * The spells we know of one kind, or with kind -1 the kinds we know any
 * of; ids holds up to 1024
 */
int known_magic(const struct xi_zone *z, int kind, u16 *ids);
/* the abilities of one ABIL_ kind, or with kind -1 the kinds we have */
int known_abilities(const struct xi_zone *z, int kind, u16 *ids);
/* a list's entry's name: kind -1 names the kinds */
const char *magic_name(int kind, u16 id);
const char *ability_name(int kind, u16 id);

/*
 * Whether a spell (XI_MAGIC), weapon skill or job ability meant for
 * entity t goes on us instead: with on_us or no t, and, as the game's,
 * when it may not be used on t but may on us (Enaero on a monster, Cure
 * on a shop's NPC)
 */
int use_on_us(const struct xi_zone *z, int action, u16 id, int t, int on_us);

/*
 * A spell (XI_MAGIC), weapon skill or job ability on entity t, or on us
 * as use_on_us() says. A pet command is job ability 512 and its number.
 */
void command_use(struct xi_zone *z, int action, u16 id, int t, int on_us);

/* a job ability used: the next new recast timer is taken as its */
void ability_used(u16 id);
/* 0x119's timers, each time they come */
void recasts_came(const struct xi_zone *z);
/* our spell id cast: its recast starts */
void spell_cast(u16 id);
/* the milliseconds till a job ability or spell may be used again */
u32 ability_wait(const struct xi_zone *z, u16 id);
u32 spell_wait(u16 id);
