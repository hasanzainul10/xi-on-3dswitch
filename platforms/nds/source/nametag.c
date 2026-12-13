/* SPDX-License-Identifier: MIT */
/* Whose names show (nametag.h). */
#include <stdio.h>
#include <string.h>

#include "../../3ds/target.h"
#include "page.h"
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

static void load(void)
{
	char key[24];
	int g, s;

	read = true;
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
	const struct xi_entity *e = &z->entity[i];
	enum nametag_group g = i == z->self_index    ? NAMETAG_OURS :
			       target_in_party(z, i) ? NAMETAG_PARTY :
			       e->is_player	     ? NAMETAG_PLAYERS :
			       e->monster	     ? NAMETAG_MONSTERS :
						       NAMETAG_NPCS;
	enum nametag_show s = nametag_show(g);

	return s == NAMETAG_SHOWN || (s == NAMETAG_TARGET && i == target);
}
