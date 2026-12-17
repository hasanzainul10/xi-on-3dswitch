/* SPDX-License-Identifier: MIT */
/* See describe.h. */
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "../../3ds/commands.h"
#include "../../3ds/items.h"
#include "../../3ds/names.h"
#include "../../3ds/page.h"
#include "data.h"
#include "describe.h"
#include "hud.h"

/*
 * The texts are long and few are asked for: they stay on the card. Their
 * files are opened only to read one, as the DS can hold few open.
 */
static struct far_names item_text, spell_text, ability_text;

static const char *file_of(const struct far_names *t)
{
	return t == &item_text	? "descs.bin" :
	       t == &spell_text ? "spelldescs.bin" :
				  "abilitydescs.bin";
}

/* id's text in t, kept by far_name() for the next asks; NULL for none */
static const char *text_of(struct far_names *t, uint16_t id)
{
	static bool told;
	char path[64];
	const char *text;

	if (!id || id == 0xFFFF)
		return NULL;
	for (int i = 0; i < FAR_CACHED; i++)
		if (t->cache[i].used && t->cache[i].id == id)
			return t->cache[i].s[0] && t->cache[i].s[0] != '?' ?
				       t->cache[i].s :
				       NULL;
	snprintf(path, sizeof(path), "%s/%s", data_dir(), file_of(t));
	open_far_names(t, path);
	if (!t->f && !told) {
		told = true;
		log_line("%s: not opened, errno %d\n", path, errno);
	}
	text = far_name(t, id);
	if (t->f)
		fclose(t->f);
	t->f = NULL;
	return text[0] && text[0] != '?' ? text : NULL;
}

/* what goes before the text is in need; item is whose icon shows, or 0 */
static void show(struct far_names *t, uint16_t id, const char *name,
		 uint16_t item, const char *need)
{
	const char *text = text_of(t, id);
	char all[400];

	if (!text && !need[0])
		return;
	snprintf(all, sizeof(all), "%s%s", need, text ? text : "");
	hud_hint(name, all, item);
}

/* gear's level, jobs and races, and whether it is Rare or Ex */
static void item_need(uint16_t id, char *out, size_t size)
{
	static const char *const race[9] = {
		"",	  "Hume M", "Hume F", "Elvaan M", "Elvaan F",
		"Taru M", "Taru F", "Mithra", "Galka",
	};
	uint16_t races, level, flags;
	uint32_t jobs;
	uint8_t skill;
	size_t at = 0;
	bool all = true;

	out[0] = 0;
	flags = item_flags(id, &skill);
	if (flags & 0xC000)
		at = (size_t)snprintf(out, size, "%s%s\n",
				      flags & 0x8000 ? "Rare " : "",
				      flags & 0x4000 ? "Ex" : "");
	if (!gear_slots(id, &races, &level, &jobs))
		return;
	for (int j = 1; j < JOB_NAMES; j++)
		all &= jobs >> j & 1;
	at += (size_t)snprintf(out + at, size - at, "Lv.%u %s", level,
			       all ? "All Jobs" : "");
	for (int j = 1; j < JOB_NAMES && !all && at + 5 < size; j++)
		if (jobs >> j & 1)
			at += (size_t)snprintf(out + at, size - at, "%s ",
					       job_name((uint8_t)j));
	/* bits 1 to 8 all set, or none, is any race */
	if (races && (races & 0x1FE) != 0x1FE)
		for (int r = 1; r <= 8 && at + 12 < size; r++)
			if (races >> r & 1)
				at += (size_t)snprintf(
					out + at, size - at, "%s%s",
					out[at - 1] == ' ' ? "" : " ", race[r]);
	if (at + 1 < size)
		snprintf(out + at, size - at, "\n");
}

/* a spell's MP and times, then the level each job learns it at */
static void spell_need(uint16_t id, char *out, size_t size)
{
	const uint8_t *r = spell_row(id);
	uint16_t mp;
	size_t at;

	out[0] = 0;
	if (!r)
		return;
	memcpy(&mp, r + 2, 2);
	at = (size_t)snprintf(out, size, "MP %u Cast %.1fs Recast %.1fs\n", mp,
			      r[4] / 4.0f, r[5] / 4.0f);
	for (int j = 1; j < JOB_NAMES && at + 8 < size; j++)
		if (r[8 + j] != 0xFF)
			at += (size_t)snprintf(out + at, size - at, "%s%u ",
					       job_name((uint8_t)j), r[8 + j]);
	if (at + 1 < size)
		snprintf(out + at, size - at, "\n");
}

const char *describe_item_text(uint16_t id)
{
	return text_of(&item_text, id);
}

void describe_item(uint16_t id)
{
	char need[160];

	if (!id || id == 0xFFFF)
		return;
	item_need(id, need, sizeof(need));
	show(&item_text, id, item_name(id), id, need);
}

void describe_spell(uint16_t id)
{
	char need[160];

	spell_need(id, need, sizeof(need));
	show(&spell_text, id, name_in(&g_spell_names, id), 0, need);
}

void describe_ability(int kind, uint16_t id)
{
	uint16_t key = ability_names_at[kind] + id;

	show(&ability_text, key, name_in(&g_ability_names, key), 0, "");
}
