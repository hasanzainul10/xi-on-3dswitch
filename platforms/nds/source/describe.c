/* SPDX-License-Identifier: MIT */
/* See describe.h. */
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>

#include "../../3ds/commands.h"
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

/* item is the one whose icon shows, or 0 */
static void show(struct far_names *t, uint16_t id, const char *name,
		 uint16_t item)
{
	const char *text = text_of(t, id);

	if (text)
		hud_hint(name, text, item);
}

const char *describe_item_text(uint16_t id)
{
	return text_of(&item_text, id);
}

void describe_item(uint16_t id)
{
	show(&item_text, id, item_name(id), id);
}

void describe_spell(uint16_t id)
{
	show(&spell_text, id, name_in(&g_spell_names, id), 0);
}

void describe_ability(int kind, uint16_t id)
{
	uint16_t key = ability_names_at[kind] + id;

	show(&ability_text, key, name_in(&g_ability_names, key), 0);
}
