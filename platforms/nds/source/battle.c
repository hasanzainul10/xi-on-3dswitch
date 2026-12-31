/* SPDX-License-Identifier: MIT */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nds.h>

#include "camera.h"
#include "../../3ds/battletext.h"
#include "../../3ds/chatlog.h"
#include "../../3ds/commands.h"
#include "../../3ds/items.h"
#include "../../3ds/names.h"
#include "../../3ds/target.h"
#include "battle.h"
#include "command.h"
#include "crossbar.h"
#include "data.h"
#include "emote.h"
#include "entities.h"
#include "fx.h"
#include "gear.h"
#include "house.h"
#include "hud.h"
#include "motion.h"
#include "page.h"
#include "pak.h"
#include "records.h"
#include "shop.h"
#include "sound.h"

/* a tap of L or R, not a hold for the cross bar */
#define TAP_MS 200
/* how long a swing plays */
#define SWING_MS 700
/* a ranged shot's drawing, one cycle of its held aim, and letting go */
#define DRAW_MS 600
#define AIM_MS 1500
#define SHOT_MS 900
/* an aim ends by itself after this, if the server never says */
#define AIM_MOST_MS 20000
/* an emote ends with its motion; this is the most it plays if that is lost */
#define EMOTE_MOST_MS 20000
/* the start of a begun shot's action arg, "ca"; "sp" ends it early */
#define SHOT_BEGUN 0x6163
/*
 * A player's melee swing heard as it lands; the hit's own sounds come
 * with its recorded effect
 */
#define SWING_SOUND 5054
#define SWING_SOUND_MS 200
/* the server takes no talk from further than this, in yalms */
#define TALK_REACH 6.0f
/* ids below this are players' */
#define FIRST_NPC 0x01000000u
/*
 * A player's melee hit's spark, recorded from the PC (fx.h): effect
 * MELEE_FX + its weapon's battle kind times 2, plus 1 for a critical
 */
#define MELEE_FX 20000
/*
 * Effects by category: a spell's (4) is its animation, a weapon skill's
 * (3), an ability's (6), a dance's (14) and a ward's (15) one of these
 * plus it, as tools/fxrecord.py numbers them
 */
#define WS_FX 30000
#define JA_FX 31000
#define DANCE_FX 34000
#define RUNE_FX 35000
/* a main hand whose kind the game files do not say (tools/gear3ds.py) */
#define KIND_UNKNOWN 127
#define SWINGS 16

static struct xi_zone *zone;
/* items are many, so their names are read from the card as needed */
static struct far_names item_names;
static struct {
	uint32_t id;
	uint64_t from;
	int motion;
} swings[SWINGS];

static void table(struct names *t, const char *name)
{
	char path[64];

	snprintf(path, sizeof(path), "%s/%s", data_dir(), name);
	load_names(t, path);
	if (!t->bin)
		log_line("%s: not read\n", path);
}

/* a file of the data folder read whole into the heap, or NULL */
static u8 *whole(const char *name, size_t *size)
{
	char path[64];
	u8 *bin = NULL;
	FILE *f;
	long n;

	snprintf(path, sizeof(path), "%s/%s", data_dir(), name);
	f = fopen(path, "rb");
	if (f && !fseek(f, 0, SEEK_END) && (n = ftell(f)) > 0 &&
	    !fseek(f, 0, SEEK_SET)) {
		bin = malloc(n);
		if (bin && fread(bin, 1, n, f) != (size_t)n) {
			free(bin);
			bin = NULL;
		}
		*size = bin ? (size_t)n : 0;
	}
	if (f)
		fclose(f);
	if (!bin)
		log_line("%s: not read\n", path);
	return bin;
}

void battle_init(void)
{
	char path[64];

	table(&g_messages, "messages.bin");
	table(&g_sysmes, "sysmes.bin");
	table(&g_words, "words.bin");
	table(&g_statuses, "statuses.bin");
	table(&g_spell_names, "spells.bin");
	table(&g_ability_names, "abilities.bin");
	table(&g_key_item_names, "keyitems.bin");
	table(&g_merit_names, "merits.bin");
	table(&g_jp_names, "jobpoints.bin");
	snprintf(path, sizeof(path), "%s/items.bin", data_dir());
	open_far_names(&item_names, path);
	far_marks(&item_names.table);
	g_spell_info = whole("spellinfo.bin", &g_spell_info_size);
	g_ability_info = whole("abilityinfo.bin", &g_ability_info_size);
	snprintf(path, sizeof(path), "%s/equip.bin", data_dir());
	open_gear(path);
	if (!g_gear_row)
		log_line("%s: not read\n", path);
}

const char *item_name(u16 id)
{
	return far_name(&item_names, id);
}

u32 self_id(void)
{
	return zone ? zone->login->character : 0;
}

const char *name_of(u32 id)
{
	int i;

	if (!zone)
		return "someone";
	for (i = 0; id == self_id() && i < zone->login->ncharacters; i++)
		if (zone->login->characters[i].id == id)
			return zone->login->characters[i].name;
	/* an NPC's as the game names it: the server's have underscores */
	if (npc_name(id) && npc_name(id)[0])
		return npc_name(id);
	i = entity_find(zone, id);
	return i >= 0 && zone->entity[i].name[0] ? zone->entity[i].name :
						   "someone";
}

int is_player(u32 id)
{
	int i;

	if (id == self_id())
		return 1;
	i = zone ? entity_find(zone, id) : -1;
	return i >= 0 && zone->entity[i].is_player;
}

const char *roe_name(u32 id)
{
	return records_name(id);
}

int spell_element(u16 spell)
{
	(void)spell;
	return -1;
}

/* a line of the battle, in the log and the HUD's */
static void say(const char *line, u32 colour)
{
	hist_add(0, line, colour);
}

/* each line of text, as the game's messages can hold more than one */
static void say_lines(char *text)
{
	char *line = text;

	while (line) {
		char *next = strchr(line, '\n');

		if (next)
			*next++ = 0;
		if (*line)
			say(line, LOG_COLOUR);
		line = next;
	}
}

/* message b, in the compact log's words if it has them */
static void say_message(const struct xi_basic *b, char *text)
{
	char line[160];
	u32 colour;

	if (!b->standard && g_log_compact &&
	    compact_line(b, line, sizeof(line), &colour)) {
		say(line, colour);
		return;
	}
	memset(&g_mark, 0, sizeof(g_mark));
	say_lines(text);
}

/* id plays motion from now on; a negative motion stops what it plays */
static void play(uint32_t id, int motion)
{
	static int next;
	int i, k = -1;

	for (i = 0; i < SWINGS; i++)
		if (swings[i].id == id || (k < 0 && !swings[i].id))
			k = i;
	if (k < 0)
		k = next++ % SWINGS;
	if (motion < 0) {
		if (swings[k].id == id)
			swings[k].id = 0;
		return;
	}
	swings[k].id = id;
	swings[k].from = xi_ms();
	swings[k].motion = motion;
}

int battle_motion(uint32_t id, uint16_t *phase)
{
	uint64_t now = xi_ms();
	int i;

	for (i = 0; i < SWINGS; i++) {
		uint64_t t, ms = SWING_MS;

		if (swings[i].id != id)
			continue;
		t = now - swings[i].from;
		/* an emote's end is the caller's, by its motion's length */
		if (swings[i].motion >= MOTION_NAMED) {
			if (t >= EMOTE_MOST_MS) {
				swings[i].id = 0;
				return -1;
			}
			*phase = 0;
			return swings[i].motion;
		}
		if (swings[i].motion == MOTION_DRAW && t >= DRAW_MS) {
			swings[i].motion = MOTION_AIM;
			swings[i].from += DRAW_MS;
			t -= DRAW_MS;
		}
		if (swings[i].motion == MOTION_DRAW)
			ms = DRAW_MS;
		else if (swings[i].motion == MOTION_AIM)
			ms = AIM_MOST_MS;
		else if (swings[i].motion == MOTION_SHOT)
			ms = SHOT_MS;
		if (t >= ms) {
			swings[i].id = 0;
			return -1;
		}
		if (swings[i].motion == MOTION_AIM) {
			t %= AIM_MS;
			ms = AIM_MS;
		}
		*phase = (uint16_t)(t * 65535 / ms);
		return swings[i].motion;
	}
	return -1;
}


/* What each emote the server sent plays, on whoever did it. */
static void emotes(struct xi_zone *z)
{
	static u32 seen;
	int i;

	if (seen > z->nemotes || z->nemotes - seen > XI_EMOTES)
		seen = z->nemotes > XI_EMOTES ? z->nemotes - XI_EMOTES : 0;
	for (; seen < z->nemotes; ++seen) {
		const struct xi_emote *m = &z->emotes[seen % XI_EMOTES];
		int status = -1, motion;

		if (m->actor == z->login->character) {
			status = z->status;
		} else {
			i = entity_find(z, m->actor);
			if (i >= 0)
				status = z->entity[i].status;
		}
		if (status < 0)
			continue;
		motion = emote_motion(m, status);
		log_line("emote %u by %u: motion %d\n", m->emote, m->actor,
			 motion);
		if (motion >= 0)
			play(m->actor, motion);
	}
}

uint32_t battle_elapsed(uint32_t id)
{
	int i;

	for (i = 0; i < SWINGS; i++)
		if (swings[i].id == id)
			return (uint32_t)(xi_ms() - swings[i].from);
	return 0;
}

void battle_stop(uint32_t id)
{
	play(id, -1);
}

static void basics(struct xi_zone *z)
{
	static u32 seen;
	char text[256];

	if (z->nbasics - seen > XI_BASICS)
		seen = z->nbasics - XI_BASICS;
	for (; seen < z->nbasics; ++seen) {
		const struct xi_basic *b = &z->basics[seen % XI_BASICS];

		basic_text(b, text, sizeof(text));
		log_line("basic %u: %s\n", b->message, text);
		say_message(b, text);
		/* the server refused our attack, so we never engaged */
		if (!b->standard && b->message == MSG_CANNOT_ATTACK &&
		    g_engaged) {
			g_engaged = 0;
			g_fought = 0;
		}
	}
}

/* A player's race and main hand, false for anyone else. */
static bool player_weapon(const struct xi_zone *z, uint32_t id, int *race,
			  uint16_t *main)
{
	int i;

	i = entity_find(z, id);
	if (i >= 0 && z->entity[i].is_player && z->entity[i].race) {
		*race = z->entity[i].race;
		*main = z->entity[i].look[6];
		return true;
	}
	/* the server sends no entity of us: the character list says */
	for (i = 0; id == z->login->character && i < z->login->ncharacters;
	     i++) {
		if (z->login->characters[i].id == id) {
			*race = z->login->characters[i].race;
			*main = z->login->characters[i].look[6];
			return true;
		}
	}
	return false;
}

/* A player's melee hit's spark on its target; false when there is none. */
static bool spark(struct xi_zone *z, const struct xi_action *a)
{
	uint16_t main;
	int race, kind;

	if (a->actor >= FIRST_NPC || !player_weapon(z, a->actor, &race, &main))
		return false;
	kind = gear_kind(race, main);
	if (kind < 0 || kind == KIND_UNKNOWN)
		return false;
	fx_play(MELEE_FX + kind * 2 + (a->crit || a->message == 67), a->actor,
		a->target, NULL, NULL);
	return true;
}

/*
 * The way we face, as target.h's "ahead" takes it: the nearest within
 * about 60 degrees of it is the first target picked. target.c looks
 * along (sin, cos) of x and z, and our yaw faces (cos, -sin).
 */
static float facing(const struct xi_zone *z)
{
	return z->yaw + (float)M_PI / 2;
}

/*
 * Our spell in progress, for the casting bar: from its start (category
 * 8, "starts casting" 3 on itself or 327 on another, else stopped) over
 * its casting time in spellinfo.bin, till it is cast (4), as on the 3DS
 */
static uint64_t cast_from;
static uint32_t cast_ms;
static uint16_t cast_spell;

static void cast_begun(const struct xi_action *a)
{
	const u8 *r = spell_row((u16)a->value);

	cast_from = 0;
	if ((a->message == 3 || a->message == 327) && r && r[4]) {
		cast_from = xi_ms();
		cast_ms = r[4] * 250u;
		cast_spell = (u16)a->value;
	}
}

static void cast_bar(void)
{
	uint32_t gone = (uint32_t)(xi_ms() - cast_from);

	if (cast_from && gone > cast_ms + 500)
		cast_from = 0;
	if (!cast_from) {
		hud_cast(NULL, 0);
		return;
	}
	hud_cast(name_in(&g_spell_names, cast_spell),
		 gone >= cast_ms ? 100 : (int)(gone * 100 / cast_ms));
}

/* an action's recorded effect, or 0 for none */
static int effect_of(const struct xi_action *a)
{
	switch (a->category) {
	case 4:
		return a->anim;
	case 3:
		return WS_FX + a->anim;
	case 6:
		return JA_FX + a->anim;
	case 14:
		return DANCE_FX + a->anim;
	case 15:
		return RUNE_FX + a->anim;
	default:
		return 0;
	}
}

static void actions(struct xi_zone *z)
{
	static u32 seen;
	struct xi_basic b;
	char line[200];

	if (z->nactions - seen > XI_ACTIONS)
		seen = z->nactions - XI_ACTIONS;
	for (; seen < z->nactions; ++seen) {
		const struct xi_action *a = &z->actions[seen % XI_ACTIONS];
		bool hit = a->message == 1 || a->message == 67, sparked;

		if (a->category == 1 && !a->later)
			play(a->actor, MOTION_ATTACK0 + (int)(xi_ms() / 7 % 3));
		if (a->category == 12 && !a->later)
			play(a->actor, (a->arg & 0xffff) == SHOT_BEGUN ?
					       MOTION_DRAW :
					       -1);
		if (a->category == 2 && !a->later)
			play(a->actor, MOTION_SHOT);
		/*
		 * a player's hit: its weapon's spark, with its recorded
		 * sounds, else the swing heard; a cry; the target's hurt
		 */
		sparked = a->category == 1 && hit && a->target && spark(z, a);
		if (!sparked && a->category == 1 && !a->later &&
		    a->actor < FIRST_NPC)
			sound_later(SWING_SOUND, SWING_SOUND_MS);
		if ((a->category == 1 || a->category == 11) && !a->later)
			sound_heard(z, a->actor, SOUND_ATTACKS);
		if (a->target && (hit || deals_damage(a->message)))
			sound_heard(z, a->target, SOUND_IS_HIT);
		/* a spell, weapon skill or ability done: its effect */
		if (a->anim && !a->later && a->target && effect_of(a))
			fx_play(effect_of(a), a->actor, a->target, NULL, NULL);
		if (a->category == 8 && a->actor == self_id() && !a->later)
			cast_begun(a);
		else if (a->category == 4 && a->actor == self_id())
			cast_from = 0;
		if (a->category == 4 && a->actor == self_id() &&
		    a->arg < 0x10000)
			spell_cast((u16)a->arg);
		log_line("action %u/%u arg %lu value %lu\n", a->category,
			 a->message, (unsigned long)a->arg,
			 (unsigned long)a->value);
		if (a->category == 12 && !a->message) {
			/* a shot begun says nothing: its result (2) does */
		} else if (action_message(a, &b, line, sizeof(line))) {
			g_later_line = a->later;
			say_message(&b, line);
			g_later_line = 0;
		} else {
			action_words(a, line, sizeof(line));
			if (line[0])
				say(line, LOG_COLOUR);
		}
		if (a->added && added_message(a, &b, line, sizeof(line)))
			say_message(&b, line);
		if (a->react && react_message(a, &b, line, sizeof(line)))
			say_message(&b, line);
	}
}

/* neither a monster nor a player, a trust or us: one to talk to */
static bool is_npc(const struct xi_zone *z, int i)
{
	return !z->entity[i].monster && !z->entity[i].is_player &&
	       !target_in_party(z, i);
}

/* The entity we fight, when we have cycled off it; -1 otherwise. */
static int fought_elsewhere(const struct xi_zone *z)
{
	int i = g_engaged ? entity_find(z, g_fought) : -1;

	return i >= 0 && i != g_target && target_ok(z, i) ? i : -1;
}

/* us turned to entity i, as the server takes no attack we do not face */
static void face(struct xi_zone *z, int i)
{
	const float *at;

	if (i < 0)
		return;
	at = z->entity[i].pos;
	z->yaw = atan2f(-(at[2] - z->pos[2]), at[0] - z->pos[0]);
}

void battle_shoot(struct xi_zone *z)
{
	if (g_target < 0 || !target_is_monster(z, g_target)) {
		say("Ranged attack: no monster targeted.", LOG_COLOUR);
		return;
	}
	face(z, g_target);
	xi_zone_act(z, z->entity[g_target].id, (u16)g_target, XI_RANGED);
}

void battle_attack(struct xi_zone *z, int on)
{
	if (on && g_target < 0)
		target_step(z, z->pos, facing(z), 1);
	/* the server drops an attack on an NPC without a word */
	if (on && g_target >= 0 &&
	    (is_npc(z, g_target) || target_in_party(z, g_target))) {
		hud_note("", "You cannot attack that target.");
		return;
	}
	if (on)
		face(z, g_target);
	else
		camera_set_locked(false);
	target_fight(z, z->pos, facing(z), on);
}

void battle_switch(struct xi_zone *z)
{
	if (g_target < 0 || !target_is_monster(z, g_target))
		return;
	face(z, g_target);
	xi_zone_act(z, z->entity[g_target].id, (u16)g_target, XI_SWITCH_TARGET);
	g_fought = z->entity[g_target].id;
	log_line("switch to %d\n", g_target);
}

void battle_talk(struct xi_zone *z)
{
	if (g_target < 0)
		return;
	if (target_distance(z, z->pos, g_target) > TALK_REACH) {
		hud_note("", "Too far away to talk.");
		return;
	}
	face(z, g_target);
	xi_zone_act(z, z->entity[g_target].id, (u16)g_target, XI_TALK);
	log_line("talk to %d\n", g_target);
}

void battle_poll(struct xi_zone *z)
{
	static int was_dead;
	int dead = z->status == 2 || z->status == 3;

	zone = z;
	if (dead)
		g_engaged = 0;
	if (dead != was_dead) {
		was_dead = dead;
		say(dead ? "You were defeated." : "You are back on your feet.",
		    LOG_COLOUR);
	}
	if (g_target >= 0 && !target_ok(z, g_target) &&
	    !target_in_party(z, g_target)) {
		g_target = fought_elsewhere(z);
		if (g_target < 0)
			g_engaged = 0;
	}
	if (g_engaged) {
		int foe = entity_find(z, g_fought);

		/* what looked like a monster as it came in, and is none */
		if (foe >= 0 && is_npc(z, foe))
			g_engaged = 0;
	}
	if (g_engaged) {
		int foe = fought_elsewhere(z);

		face(z, foe >= 0 ? foe : g_target);
	}
	basics(z);
	emotes(z);
	actions(z);
	cast_bar();
	recasts_came(z);
}

int battle_input(struct xi_zone *z, uint32_t down, uint32_t held)
{
	static uint64_t since;
	static bool layer_used;
	uint32_t lr = KEY_L | KEY_R;
	int layer = crossbar_layer(held, down);

	if (down & lr) {
		since = xi_ms();
		layer_used = false;
	}
	/* the D-pad and face buttons with L or R held are the cross bar's */
	if (held & lr && down & XBAR_KEYS) {
		int k = crossbar_slot(layer, down);

		layer_used = true;
		if (z && k >= 0)
			crossbar_use(z, layer, k);
	}
	if (held & lr && (layer_used || xi_ms() - since >= TAP_MS))
		return layer;
	if (!z || held & lr)
		return 0;
	if (down & KEY_B && g_target >= 0) {
		int foe = fought_elsewhere(z);

		/* the one we fight stays: only Disengage ends a fight */
		if (foe >= 0)
			g_target = foe;
		else if (!g_engaged)
			g_target = -1;
	}
	if (down & KEY_A) {
		if (g_target < 0)
			target_step(z, z->pos, facing(z), 1);
		else if (g_target == HOUSE_DOOR && z->in_mog_house)
			shop_leave_house(z);
		else if (is_npc(z, g_target))
			battle_talk(z);
		else
			command_open_for(z);
	}
	return 0;
}
