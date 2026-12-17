/* SPDX-License-Identifier: MIT */
/* Whose names show (nametag.h). */
#include <stdio.h>
#include <string.h>

#include "../../3ds/target.h"
#include "page.h"
#include "photo.h"
#include "nametag.h"
#include "settings.h"

static const char *const group_name[NAMETAG_GROUPS] = {
	"Players", "Party", "NPCs", "Monsters", "Our own",
};
static const char *const group_key[NAMETAG_GROUPS] = {
	"players", "party", "npcs", "monsters", "ours",
};
/* a screen this small fills up with every name, so most wait for L/R */
static const enum nametag_show fallback[NAMETAG_GROUPS] = {
	NAMETAG_SHOWN,	NAMETAG_SHOWN,	NAMETAG_TARGET,
	NAMETAG_TARGET, NAMETAG_HIDDEN,
};
static const char *const show_name[NAMETAG_SHOWS] = { "Shown", "Target",
						      "Hidden" };
static const char *const show_key[NAMETAG_SHOWS] = { "shown", "target",
						     "hidden" };
static enum nametag_show shows[NAMETAG_GROUPS];
static bool read;
static enum nametag_size size;

static void load(void)
{
	const char *v;
	char key[24];
	int g, s;

	read = true;
	v = settings_get("names_size", "normal");
	size = !strcmp(v, "tiny")  ? NAMETAG_TINY :
	       !strcmp(v, "small") ? NAMETAG_SMALL :
				     NAMETAG_NORMAL;
	for (g = 0; g < NAMETAG_GROUPS; g++) {
		const char *v;

		snprintf(key, sizeof(key), "names_%s", group_key[g]);
		v = settings_get(key, show_key[fallback[g]]);
		shows[g] = fallback[g];
		for (s = 0; s < NAMETAG_SHOWS; s++)
			if (!strcmp(v, show_key[s]))
				shows[g] = s;
	}
}

enum nametag_show nametag_show(enum nametag_group group)
{
	if (!read)
		load();
	return shows[group];
}

void nametag_set(enum nametag_group group, enum nametag_show show)
{
	char key[24];

	if (!read)
		load();
	shows[group] = show;
	snprintf(key, sizeof(key), "names_%s", group_key[group]);
	settings_set(key, show_key[show]);
	log_line("%s %s\n", key, show_key[show]);
}

static const char *const size_key[NAMETAG_SIZES] = { "normal", "small",
						     "tiny" };
static const char *const size_name[NAMETAG_SIZES] = { "Normal", "Small",
						      "Extra small" };

enum nametag_size nametag_size(void)
{
	if (!read)
		load();
	return size;
}

void nametag_set_size(enum nametag_size to)
{
	if (!read)
		load();
	size = to;
	settings_set("names_size", size_key[to]);
}

const char *nametag_size_name(enum nametag_size to)
{
	return size_name[to];
}

const char *nametag_group_name(enum nametag_group group)
{
	return group_name[group];
}

const char *nametag_show_name(enum nametag_show show)
{
	return show_name[show];
}

bool nametag_shown(const struct xi_zone *z, int i, int target)
{
	if (photo_active())
		return false;
	const struct xi_entity *e = &z->entity[i];
	enum nametag_group g = i == z->self_index    ? NAMETAG_OURS :
			       target_in_party(z, i) ? NAMETAG_PARTY :
			       e->is_player	     ? NAMETAG_PLAYERS :
			       e->monster	     ? NAMETAG_MONSTERS :
						       NAMETAG_NPCS;
	enum nametag_show s = nametag_show(g);

	return s == NAMETAG_SHOWN || (s == NAMETAG_TARGET && i == target);
}
