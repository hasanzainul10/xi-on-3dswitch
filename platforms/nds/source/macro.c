/* SPDX-License-Identifier: MIT */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include <nds.h>

#include "../../3ds/battletext.h"
#include "../../3ds/chatlog.h"
#include "../../3ds/commands.h"
#include "../../3ds/hotbar.h"
#include "../../3ds/items.h"
#include "../../3ds/names.h"
#include "../../3ds/target.h"
#include "../../3ds/xbar.h"
#include "battle.h"
#include "camera.h"
#include "fishing.h"
#include "follow.h"
#include "chat.h"
#include "crossbar.h"
#include "dialog.h"
#include "hud.h"
#include "macro.h"
#include "page.h"
#include "ui_tabs.h"

#define BAD_COLOUR 0xE87070FFu
/* the status /heal rests us in */
#define RESTING 33
/* a target that is not there */
#define NO_ONE (-2)

static const struct hotbar *bar;
static int run = -1, line;
static uint64_t at;
static uint16_t run_zone;

static void bad(const char *fmt, const char *what)
{
	char text[96];

	snprintf(text, sizeof(text), fmt, what);
	hist_add(0, text, BAD_COLOUR);
}

void macro_start(const struct hotbar *h, int m)
{
	if (m < 0 || m >= h->nmacros)
		return;
	bar = h;
	run = m;
	line = 0;
	at = 0;
	run_zone = 0;
}

/*
 * A line's target as an entity: "t" and the sub-targets the target, "me"
 * and "p0" us (-1), "bt" what we fight, "p1" to "p5" the party
 */
static int target_of(const struct xi_zone *z, const char *t)
{
	int i, n = 0;

	if (!t[0] || t[0] == 't' || !strncmp(t, "st", 2))
		return g_target >= 0 ? g_target : -1;
	if (!strcmp(t, "me") || !strcmp(t, "p0"))
		return -1;
	if (!strcmp(t, "bt")) {
		for (i = 0; i < XI_ENTITIES; i++)
			if (g_fought && z->entity[i].seen &&
			    z->entity[i].id == g_fought)
				return i;
		return NO_ONE;
	}
	if (t[0] != 'p' || t[1] < '1' || t[1] > '5' || t[2])
		return NO_ONE;
	for (i = 0; i < z->nmembers; i++) {
		const struct xi_member *p = &z->member[i];

		if (p->id == z->login->character || p->index >= XI_ENTITIES ||
		    !z->entity[p->index].seen)
			continue;
		if (++n == t[1] - '0')
			return p->index;
	}
	return NO_ONE;
}

/* chat's <t> and <me> as the names they stand for */
static void names_in(const struct xi_zone *z, const char *s, char *out,
		     size_t size)
{
	size_t n = 0;

	while (*s && n + 1 < size) {
		const char *name = NULL;
		int skip = 0;

		if (!strncasecmp(s, "<t>", 3) && g_target >= 0) {
			name = name_of(z->entity[g_target].id);
			skip = 3;
		} else if (!strncasecmp(s, "<me>", 4)) {
			name = name_of(z->login->character);
			skip = 4;
		}
		if (!name) {
			out[n++] = *s++;
			continue;
		}
		n += snprintf(out + n, size - n, "%s", name);
		if (n >= size)
			n = size - 1;
		s += skip;
	}
	out[n] = 0;
}

/* a spell, ability, weapon skill or item named in the line, on t */
static void act(struct xi_zone *z, const struct hb_cmd *c, int t)
{
	int id = -1;

	switch (c->verb) {
	case HB_USE:
		id = item_named(z, c->what);
		if (id >= 0)
			item_on(z, id, t);
		break;
	case HB_CAST:
		id = known_named(z->spells, 1024, &g_spell_names, 0, c->what);
		if (id >= 0)
			command_use(z, XI_MAGIC, (u16)id, t, t < 0);
		break;
	case HB_JA:
		id = known_named(z->job_abilities, 512, &g_ability_names, 512,
				 c->what);
		if (id >= 0)
			command_use(z, XI_JOB_ABILITY, (u16)id, t, t < 0);
		break;
	case HB_PETV:
		id = known_named(z->pet_abilities, 512, &g_ability_names, 1024,
				 c->what);
		if (id >= 0)
			command_use(z, XI_JOB_ABILITY, (u16)(id + 512), t,
				    t < 0);
		break;
	case HB_WS:
		id = known_named(z->weapon_skills, 512, &g_ability_names, 0,
				 c->what);
		if (id >= 0)
			command_use(z, XI_WEAPON_SKILL, (u16)id, t, t < 0);
		break;
	default:
		bad("Macro: /%s is not on the DS.", c->what);
		return;
	}
	if (id < 0)
		bad("Macro: you have no \"%s\".", c->what);
}

/* /blacklist add|delete <name>; bare, the names on it */
static void edit_blacklist(struct xi_zone *z, const char *what)
{
	const char *name = strchr(what, ' ');
	bool add = !strncmp(what, "add ", 4);
	char list[96] = "";
	int k, at = 0;

	if (!what[0]) {
		for (k = 0; k < z->nblack && at < (int)sizeof(list) - 20; k++)
			at += snprintf(list + at, sizeof(list) - at, "%s%s",
				       at ? ", " : "", z->black[k].name);
		chat_line(0, at ? list : "Your blacklist is empty.");
		return;
	}
	if (!name || !(add || !strncmp(what, "delete ", 7))) {
		chat_line(0, "/blacklist add Name, or /blacklist delete Name");
		return;
	}
	while (*name == ' ')
		name++;
	for (k = 0; !add && k < z->nblack; k++)
		if (!strcasecmp(z->black[k].name, name)) {
			xi_zone_blacklist(z, z->black[k].id, name, 0);
			return;
		}
	xi_zone_blacklist(z, 0, name, add);
}

/*
 * /sea: the players in our zone; "all", anywhere; else those whose names
 * start so. The first few go to the log, one a line.
 */
#define SEA_MOST 24
#define SEA_SHOWN 6

static void search(struct xi_zone *z, const char *what)
{
	struct xi_seek found[SEA_MOST];
	char err[96], line[96];
	bool all = !strcmp(what, "all");
	int total = 0, n, k;

	n = xi_search_players(z->login, all || !what[0] ? NULL : what,
			      all || what[0] ? -1 : z->zone, 0, found, SEA_MOST,
			      &total, err, sizeof(err));
	if (n < 0) {
		chat_line(0, err);
		return;
	}
	snprintf(line, sizeof(line), "Found %d.", total);
	chat_line(0, line);
	for (k = 0; k < n && k < SEA_SHOWN; k++) {
		snprintf(line, sizeof(line), "%.16s  %.60s", found[k].name,
			 dialog_zone_name(found[k].zone));
		chat_line(0, line);
	}
}

/* mounts are key items 3072 + n; the name starts at its first letter */
#define MOUNT_KEY_ITEMS 3072

static const char *mount_name(int k)
{
	const char *s = name_in(&g_key_item_names, (u16)(MOUNT_KEY_ITEMS + k));

	while (*s && !((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z')))
		s++;
	return s;
}

/* /mount <name>: the first of ours that starts so; bare, lists them */
static void mount_named(struct xi_zone *z, const char *name)
{
	char list[96] = "";
	int k, at = 0;

	for (k = 0; k < 64; k++) {
		if (!(z->mounts[k / 8] >> (k % 8) & 1))
			continue;
		if (*name && !strncasecmp(mount_name(k), name, strlen(name))) {
			xi_zone_use(z, z->login->character, z->self_index,
				    XI_MOUNT, (u16)k);
			return;
		}
		if (!*name && at < (int)sizeof(list) - 20)
			at += snprintf(list + at, sizeof(list) - at, "%s%s",
				       at ? ", " : "", mount_name(k));
	}
	if (*name)
		bad("Macro: you have no mount \"%s\".", name);
	else
		chat_line(0, at ? list : "You have no mounts.");
}

/* /equip: the named gear from the inventory or a wardrobe */
static void equip(struct xi_zone *z, const struct hb_cmd *c)
{
	int to = equip_word(c->slot), b, i;

	if (to < 0) {
		bad("Macro: no slot \"%s\".", c->slot);
		return;
	}
	for (b = 0; b < GEAR_BAGS; b++)
		for (i = 1; i < XI_BAG_SLOTS; i++) {
			u16 id = z->bag[g_gear_bags[b]][i].id;

			if (id && !strcasecmp(item_name(id), c->what)) {
				xi_zone_equip(z, g_gear_bags[b], i, to);
				return;
			}
		}
	bad("You have no %s.", c->what);
}

/* /recast: how long till a spell or ability may be used, to the log */
static void recast(const struct xi_zone *z, const char *name)
{
	int id = known_named(z->spells, 1024, &g_spell_names, 0, name);
	char text[96];
	u32 wait = 0;

	if (id >= 0) {
		wait = spell_wait((u16)id);
	} else {
		id = known_named(z->job_abilities, 512, &g_ability_names, 512,
				 name);
		if (id >= 0)
			wait = ability_wait(z, (u16)id);
	}
	if (id < 0) {
		bad("Macro: you have no \"%s\".", name);
		return;
	}
	if (wait)
		snprintf(text, sizeof(text), "%s: %lu:%02lu", name,
			 (unsigned long)(wait / 60000),
			 (unsigned long)(wait / 1000 % 60));
	else
		snprintf(text, sizeof(text), "%s: ready", name);
	chat_line(0, text);
}

/* /assist: the monster that one (t, -1 us) has claimed, as our target */
static void assist(const struct xi_zone *z, int t)
{
	u32 id = t < 0 ? z->login->character : z->entity[t].id;
	int i;

	for (i = 0; i < XI_ENTITIES; i++)
		if (target_is_monster(z, i) && z->entity[i].claim == id) {
			g_target = i;
			return;
		}
	bad("%s", "Nothing to assist.");
}

/* /targetnpc (players 0) or /targetpc (1): the nearest one */
static void nearest(const struct xi_zone *z, int players)
{
	float d = 1e30f;
	int i, best = -1;

	for (i = 0; i < XI_ENTITIES; i++)
		if (target_ok(z, i) && !z->entity[i].is_player == !players &&
		    target_distance(z, z->pos, i) < d) {
			d = target_distance(z, z->pos, i);
			best = i;
		}
	if (best < 0)
		bad("%s", "Nothing near to target.");
	else
		g_target = best;
}

/* a line done: the milliseconds to wait before the next */
static u32 do_line(struct xi_zone *z, const char *text)
{
	struct hb_cmd c;
	const struct xi_entity *self = z->self_index < XI_ENTITIES ?
					       &z->entity[z->self_index] :
					       NULL;
	char said[160];
	int t;

	hb_parse(text, &c);
	t = target_of(z, c.target);
	switch (c.verb) {
	case HB_NONE:
	case HB_WAIT:
		break;
	case HB_BAD:
		bad("Macro: no command /%s.", c.what);
		break;
	case HB_ECHO:
		chat_line(0, c.what);
		break;
	case HB_SAY:
		names_in(z, c.what, said, sizeof(said));
		if (said[0])
			chat_say(z,
				 c.chat < 0 || (c.chat == 3 && !c.tell_to[0]) ?
					 0 :
					 c.chat,
				 c.tell_to, said);
		break;
	case HB_TARGET:
		if (t >= 0)
			g_target = t;
		break;
	case HB_ATTACK:
		if (t >= 0)
			g_target = t;
		target_fight(z, z->pos, NAN, !g_engaged);
		break;
	case HB_RANGED:
		if (t >= 0)
			g_target = t;
		battle_shoot(z);
		break;
	case HB_FISH:
		fishing_cast(z);
		break;
	case HB_ATTACKOFF:
		if (g_engaged)
			target_fight(z, z->pos, NAN, 0);
		break;
	case HB_EQUIP:
		equip(z, &c);
		break;
	case HB_RECAST:
		recast(z, c.what);
		break;
	case HB_CHECK:
		if (t >= 0)
			xi_zone_check(z, z->entity[t].id, (u16)t);
		break;
	case HB_ASSIST:
		if (t >= -1)
			assist(z, t);
		break;
	case HB_EMOTE:
		if (t >= 0)
			xi_zone_emote(z, z->entity[t].id, (u16)t,
				      (u8)c.number, 0);
		else
			xi_zone_emote(z, z->login->character, z->self_index,
				      (u8)c.number, 0);
		break;
	case HB_HEAL:
		if (c.number == 1 ||
		    (!c.number && !(self && self->status == RESTING)))
			xi_zone_rest(z);
		else
			xi_zone_stand(z);
		break;
	case HB_NEAREST:
		nearest(z, c.number);
		break;
	case HB_LOCKON:
		/* with no target there is nothing to hold the camera on */
		camera_set_locked(
			g_target >= 0 &&
			(c.number ? c.number == 1 : !camera_locked()));
		break;
	case HB_FOLLOW:
		follow_start(z, t);
		break;
	case HB_MOUNT:
		mount_named(z, c.what);
		break;
	case HB_BLACKLIST:
		edit_blacklist(z, c.what);
		break;
	case HB_SEARCH:
		search(z, c.what);
		break;
	case HB_BOOK:
		crossbar_book(c.number);
		break;
	case HB_MAP:
		tab_show(TAB_MAP);
		break;
	case HB_DIG:
	case HB_DISMOUNT:
		xi_zone_act(z, z->login->character, z->self_index,
			    c.verb == HB_DIG ? XI_DIG : XI_DISMOUNT);
		break;
	case HB_LSMES:
		if (c.what[0])
			xi_zone_lsmes_set(z, c.what);
		else
			xi_zone_lsmes_get(z);
		break;
	case HB_CAST:
	case HB_JA:
	case HB_PETV:
	case HB_WS:
	case HB_USE:
		if (t == NO_ONE)
			bad("Macro: no <%s> to target.", c.target);
		else
			act(z, &c, t);
		break;
	default:
		bad("Macro: \"%s\" is not on the DS.", text);
		break;
	}
	return c.ms;
}

void macro_line_now(struct xi_zone *z, const char *text)
{
	do_line(z, text);
}

void macro_tick(struct xi_zone *z)
{
	uint64_t now = xi_ms();

	if (run >= 0 && !run_zone)
		run_zone = z->zone;
	while (run >= 0 && now >= at) {
		if (run >= bar->nmacros || line >= HB_LINES ||
		    z->zone != run_zone) {
			run = -1;
			return;
		}
		at = now + do_line(z, bar->macro[run].line[line++]);
	}
}
