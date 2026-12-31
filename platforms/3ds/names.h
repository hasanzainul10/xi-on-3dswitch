/* SPDX-License-Identifier: MIT */
/*
 * Names by number, from the converters' tables: the items'
 * (tools/items3ds.py's items.bin), the spells' and the abilities'
 * (tools/skills3ds.py's) and the messages' (tools/messages3ds.py's).
 * Each one's number and where its name starts, by number, then the
 * names. A table is read whole into the heap, or read on the card a
 * name at a time (far_names).
 */
#pragma once

#include <stdio.h>

#include <3ds.h>

#include "fartable.h"

struct names {
	u8 *bin;
	u32 n;
};

/*
 * A table of names read on the card when one is asked for, as few are:
 * the heap keeps none of it, but the last FAR_CACHED found. A list drawn
 * each frame needs room for all its rows, or every row is looked up on the
 * card again each frame.
 */
#ifndef FAR_CACHED
#define FAR_CACHED 4
#endif
#define FAR_LONGEST 384
struct far_names {
	struct far_table table;
	u32 next;
	struct {
		u16 id;
		u8 used;
		char s[FAR_LONGEST];
	} cache[FAR_CACHED];
};

/* merits' and their categories' names (skills3ds.py) */
extern struct names g_merit_names, g_jp_names;
/* the battle messages, their words and status effects (messages3ds.py) */
extern struct names g_messages, g_sysmes, g_words, g_statuses;
extern struct names g_spell_names, g_ability_names, g_key_item_names;

void load_names(struct names *t, const char *path);
void open_far_names(struct far_names *t, const char *path);
/* the name of id, or "?" */
const char *name_in(const struct names *t, u16 id);
/* as name_in(), the name kept until FAR_CACHED more are asked for */
const char *far_name(struct far_names *t, u16 id);

/*
 * The zone's NPCs' names (tools/events3ds.py's <zone>.npc), for those the
 * server has not named: read when the zone is entered
 */
void load_npc_names(u16 zone);
/* an NPC's name by its id, or NULL */
const char *npc_name(u32 id);
