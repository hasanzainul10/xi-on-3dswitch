/* SPDX-License-Identifier: MIT */
/*
 * What we carry and wear: the inventory's items, the 16 equipment
 * slots, and using an item. The 3DS and DS clients share these.
 */
#pragma once

#include <3ds.h>

#include "net/xinet.h"

#define JOB_NAMES 23
extern const char *const g_jobs[JOB_NAMES];
extern const char *const g_slot_name[16];

/* a job's three letters ("WAR"), or "?" */
const char *job_name(u8 job);
/* the inventory's slots that hold an item, the first (gil) left out */
int inventory(const struct xi_zone *z, u8 *slots);
/* whether the item in a bag's slot is worn */
int worn_slot(const struct xi_zone *z, int bag, int slot);
/* what is worn in equipment slot k (as g_slot_name), or NULL */
const struct xi_item *worn_item(const struct xi_zone *z, int k);
/* the inventory's item at slot used on entity t, or on us when t is -1 */
void item_on(struct xi_zone *z, int slot, int t);

/*
 * What each item is (tools/items3ds.py's equip.bin, by number): the
 * slots it fits (bit n slot n, 0 for an item that is not gear), races
 * (bit n race n, 0 any), level and jobs (bit n job n); in "XE3E0002"
 * every item, with its flags (Rare, Ex) and a weapon's skill after them.
 * g_gear_row is a record's bytes, 0 with no table.
 */
extern u8 *g_gear_bin;
extern u32 g_ngear, g_gear_row;
/* the bags gear is worn from: the inventory and the wardrobes */
#define GEAR_BAGS 5
extern const u8 g_gear_bags[GEAR_BAGS];

void load_gear(const char *path);
/*
 * The table kept on the card instead, read a row at a time, the rows
 * found last kept: for the DS's 4 MB
 */
void open_gear(const char *path);
const u8 *gear_row(u16 id);
/* the slots an item fits, 0 for one that is not gear */
u16 gear_slots(u16 id, u16 *races, u16 *level, u32 *jobs);
/* an item's flags (0x8000 Rare, 0x4000 Ex) and a weapon's skill; 0 none */
u16 item_flags(u16 id, u8 *skill);
/*
 * whether the item fits the equipment slot: the game lists what fits,
 * whatever our job, level or race, and the server refuses the rest
 */
int fits_slot(u16 id, int slot);
/* whether we can wear the item in the equipment slot, as we are */
int we_can_wear(const struct xi_zone *z, u16 id, int slot);
/* the equipment slot an item in a bag is worn in, or -1 */
int worn_in(const struct xi_zone *z, int bag, int slot);

/*
 * The pieces we could wear in an equipment slot: first taking off what
 * is there (bag PICK_REMOVE), then the gear in the inventory and the
 * wardrobes that fits the slot. Returns how many, at most most.
 */
#define PICK_REMOVE 0xff
struct pick {
	u8 bag, slot;
};
int equip_picks(const struct xi_zone *z, int slot, struct pick *p,
		int most);
/*
 * Gear from the inventory's slot: taken off if worn, else worn in the
 * first slot it fits, the empty one of a pair of ears or rings first; a
 * linkshell put on or taken off. 0 when it is not gear we can wear.
 */
int item_wear(struct xi_zone *z, int slot);

/* /equip's slot word ("main", "lring"...) as an equipment slot, or -1 */
int equip_word(const char *word);
