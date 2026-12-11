/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>

#include "battletext.h"
#include "chatlog.h"
#include "names.h"
#include "page.h"

#define BT_GREY 0x9090A0FFu

/*
 * A basic message's text, its codes (tools/messages3ds.py) filled in
 * from it: entity 1 the actor, 2 the target; values 1 to 4 its numbers;
 * strings 1 and 2 the actor's and the target's names, 3 and 4 its own.
 * A standard message's text is from sysmes.bin, a battle message's from
 * messages.bin.
 */
void basic_text(const struct xi_basic *b, char *out, size_t size)
{
	const char *t =
		name_in(b->standard ? &g_sysmes : &g_messages, b->message);
	size_t n = 0;

	if (b->standard && b->message == XI_STD_PASS) {
		snprintf(out, size, "%s passes on the %s.", b->string[1],
			 item_name((u16)b->number[0]));
		return;
	}

	if (!strcmp(t, "?")) {
		snprintf(out, size, "(%s %u: %lu, %lu)",
			 b->standard ? "system message" : "message", b->message,
			 (unsigned long)b->number[0],
			 (unsigned long)b->number[1]);
		return;
	}
	while (*t && n + 1 < size) {
		u8 c = (u8)*t++;
		u32 who = 0, value = 0;
		const char *put = NULL;
		char num[12];

		if (((c >= 1 && c <= 9) || (c >= 0x0B && c <= 0x10)) && *t) {
			u8 k = (u8)*t++;

			who = k == 1 ? b->actor : b->target;
			value = k >= 1 && k <= 4 ? b->number[k - 1] : 0;
			if (c == 0x0D && k >= 3 && k <= 4)
				put = b->string[k - 3];
			else if (c == 0x0D)
				put = name_of(who);
		}
		if (c == 1) {
			/* "The " but for a player */
			const char *end = strchr(t, 0x1f);

			if (!end)
				break;
			if (!is_player(who))
				for (; t < end && n + 1 < size; ++t)
					out[n++] = *t;
			t = end + 1;
			continue;
		}
		if (c == 4) {
			/* one of two, as the value is 1 or not */
			const char *mid = strchr(t, 0x1e);
			const char *end = mid ? strchr(mid, 0x1f) : NULL;
			const char *from = value == 1 ? t : mid + 1;
			const char *to = value == 1 ? mid : end;

			if (!end)
				break;
			for (; from < to && n + 1 < size; ++from)
				out[n++] = *from;
			t = end + 1;
			continue;
		}
		if (c == 2) {
			put = name_of(who);
		} else if (c == 3) {
			snprintf(num, sizeof(num), "%lu", (unsigned long)value);
			put = num;
		} else if (c == 5) {
			put = name_in(&g_words, (u16)value);
		} else if (c == 6) {
			put = item_name((u16)value);
		} else if (c == 7) {
			put = name_in(&g_spell_names, (u16)value);
		} else if (c == 8) {
			put = name_in(&g_ability_names, (u16)value);
		} else if (c == 9) {
			put = name_in(&g_statuses, (u16)value);
		} else if (c == 0x0B) {
			put = roe_name(value);
		} else if (c == 0x0C) {
			put = name_in(&g_key_item_names, (u16)value);
		} else if (c == 0x0E) {
			/* a merit, by its number halved (merits.bin's) */
			put = name_in(&g_merit_names, (u16)(2 * value));
		} else if (c == 0x0F) {
			/* a job point, by its number (jobpoints.bin's) */
			put = name_in(&g_jp_names, (u16)(2 * value));
		} else if (c == 0x10) {
			snprintf(num, sizeof(num), "%lu.%lu",
				 (unsigned long)value / 10,
				 (unsigned long)value % 10);
			put = num;
		} else if (c != 0x0D) {
			out[n++] = (char)c;
		}
		for (; put && *put && n + 1 < size; ++put)
			out[n++] = *put;
	}
	out[n] = 0;
}
/*
 * The compact log (Config's Log style): a battle message in few words,
 * us as "You", with an icon (struct log_mark) before it. A spell's start
 * and end share a line. 1 with the line in out, its colour in *colour.
 */
#define HURT_COLOUR 0xFF8C8CFFu
#define HEAL_COLOUR 0x96F096FFu
#define EFFECT_COLOUR 0xA0D2FFFFu
#define CAST_KEY 0x43000000u
#define SKILL_KEY 0x53000000u
int g_log_compact = 1;

const char *who(u32 id)
{
	return id == self_id() ? "You" : name_of(id);
}

void mark_spell(u16 spell, u32 caster)
{
	int element = spell_element(spell);

	g_mark.icon = element >= 0 && element < 8 ? LOG_ELEMENT : LOG_NONE;
	g_mark.id = element >= 0 ? element : 0;
	g_mark.key = CAST_KEY | (caster & 0xFFFFFF);
}

void mark_badge(int badge)
{
	g_mark.icon = LOG_BADGE;
	g_mark.id = (u16)badge;
}

void mark_status(u32 status)
{
	g_mark.icon = LOG_STATUS;
	g_mark.id = (u16)status;
}

int compact_line(const struct xi_basic *b, char *out, size_t size,
			u32 *colour)
{
	const char *a = who(b->actor), *t = who(b->target);
	long v1 = (long)b->number[0], v2 = (long)b->number[1];
	const char *s1 = name_in(&g_spell_names, (u16)v1);
	const char *s2 = name_in(&g_spell_names, (u16)v2);
	const char *j1 = name_in(&g_ability_names, (u16)v1);
	const char *e1 = name_in(&g_statuses, (u16)v1);
	const char *e2 = name_in(&g_statuses, (u16)v2);
	int hurt = b->target == self_id();
	int ability = v1 >= 512 ? BADGE_JA : BADGE_WS;

	memset(&g_mark, 0, sizeof(g_mark));
	*colour = LOG_COLOUR;
	switch (b->message) {
	case 1:
	case 67:
		snprintf(out, size, "%s > %s  %ld%s", a, t, v2,
			 b->message == 67 ? "!" : "");
		mark_badge(b->message == 67 ? BADGE_CRIT : BADGE_ATTACK);
		*colour = hurt ? HURT_COLOUR : LOG_COLOUR;
		break;
	case 15:
		snprintf(out, size, "%s > %s  miss", a, t);
		mark_badge(BADGE_MISS);
		*colour = BT_GREY;
		break;
	case 32:
		snprintf(out, size, "%s dodges", t);
		mark_badge(BADGE_MISS);
		*colour = BT_GREY;
		break;
	case 352:
	case 353:
		snprintf(out, size, "%s > %s  %ld%s", a, t, v2,
			 b->message == 353 ? "!" : "");
		mark_badge(BADGE_RANGED);
		*colour = hurt ? HURT_COLOUR : LOG_COLOUR;
		break;
	case 354:
		snprintf(out, size, "%s  miss", a);
		mark_badge(BADGE_RANGED);
		*colour = BT_GREY;
		break;
	case 3:
		snprintf(out, size, "%s: %s...", a, s2);
		mark_spell((u16)v2, b->actor);
		*colour = BT_GREY;
		break;
	case 327:
		snprintf(out, size, "%s: %s > %s...", a, s2, t);
		mark_spell((u16)v2, b->actor);
		*colour = BT_GREY;
		break;
	case 2:
	case 252:
		snprintf(out, size, "%s: %s > %s  %ld", a, s1, t, v2);
		mark_spell((u16)v1, b->actor);
		*colour = hurt ? HURT_COLOUR : LOG_COLOUR;
		break;
	case 7:
		snprintf(out, size, "%s: %s > %s  +%ld HP", a, s1, t, v2);
		mark_spell((u16)v1, b->actor);
		*colour = HEAL_COLOUR;
		break;
	case 230:
	case 237:
		snprintf(out, size, "%s: %s > %s  +%s", a, s1, t, e2);
		mark_spell((u16)v1, b->actor);
		*colour = EFFECT_COLOUR;
		break;
	case 236:
		snprintf(out, size, "%s: %s > %s  %s", a, s1, t, e2);
		mark_spell((u16)v1, b->actor);
		*colour = EFFECT_COLOUR;
		break;
	case 309:
		snprintf(out, size, "%s: %s > %s", a, s1, t);
		mark_spell((u16)v1, b->actor);
		break;
	case 100:
	case 101:
		snprintf(out, size, "%s: %s", a, j1);
		mark_badge(ability);
		break;
	case 102:
	case 103:
		snprintf(out, size, "%s: %s > %s  +%ld HP", a, j1, t, v2);
		mark_badge(ability);
		*colour = HEAL_COLOUR;
		break;
	case 185:
	case 187:
		snprintf(out, size, "%s: %s > %s  %ld%s", a, j1, t, v2,
			 b->message == 187 ? " drained" : "");
		mark_badge(ability);
		*colour = hurt ? HURT_COLOUR : LOG_COLOUR;
		break;
	case 194:
	case 242:
		snprintf(out, size, "%s: %s > %s  %s%s", a, j1, t,
			 b->message == 194 ? "+" : "", e2);
		mark_badge(ability);
		*colour = EFFECT_COLOUR;
		break;
	case 6:
		snprintf(out, size, "%s defeated %s", a, t);
		mark_badge(BADGE_KO);
		break;
	case 8:
		snprintf(out, size, "+%ld EXP", v1);
		mark_badge(BADGE_XP);
		*colour = HEAL_COLOUR;
		break;
	case 24:
	case 263:
	case 367:
		snprintf(out, size, "%s  +%ld HP", t, v2);
		*colour = HEAL_COLOUR;
		break;
	case 264:
		snprintf(out, size, "%s  %ld", t, v2);
		*colour = hurt ? HURT_COLOUR : LOG_COLOUR;
		break;
	case 205:
	case 203:
		snprintf(out, size, "%s  %s%s", t, b->message == 205 ? "+" : "",
			 e1);
		mark_status((u32)v1);
		*colour = EFFECT_COLOUR;
		break;
	case 266:
	case 280:
	case 270:
	case 277:
		snprintf(out, size, "%s  %s%s", t,
			 b->message == 266 || b->message == 280 ? "+" : "", e2);
		mark_status((u32)v2);
		*colour = EFFECT_COLOUR;
		break;
	case 206:
		snprintf(out, size, "%s  -%s", t, e1);
		mark_status((u32)v1);
		*colour = BT_GREY;
		break;
	case 38:
	case 53:
		snprintf(out, size,
			 b->message == 38 ? "%s skill +0.%ld" : "%s skill %ld",
			 name_in(&g_words, (u16)v1), v2);
		mark_badge(BADGE_SKILL);
		g_mark.key = SKILL_KEY | (u32)(v1 & 0xFFFF);
		*colour = HEAL_COLOUR;
		break;
	default:
		return 0;
	}
	return 1;
}
/*
 * An action's battle message, as the game words it: value 1 the spell
 * or ability, value 2 the damage. 0 when its message has no text.
 */
int action_text(const struct xi_action *a, char *out, size_t size)
{
	struct xi_basic b = {
		a->actor, a->target, { a->arg, a->value }, a->message
	};

	/* job abilities' names follow the weapon skills' */
	if (a->category == 6)
		b.number[0] += 512;
	if (!a->message || !strcmp(name_in(&g_messages, a->message), "?"))
		return 0;
	basic_text(&b, out, size);
	return 1;
}

/*
 * Whether a battle message says its target takes damage: a spell's, a
 * weapon skill's, a skillchain's or a melee or ranged hit's
 */
int deals_damage(u16 message)
{
	const char *t = name_in(&g_messages, message);

	return strstr(t, "of damage") &&
	       (strstr(t, "takes") || strstr(t, "hits"));
}

int action_message(const struct xi_action *a, struct xi_basic *b, char *line,
		   size_t size)
{
	*b = (struct xi_basic){ a->actor, a->target, { a->arg, a->value },
				a->message };
	/* job abilities' names follow the weapon skills' */
	if (a->category == 6)
		b->number[0] += 512;
	return action_text(a, line, size);
}

void action_words(const struct xi_action *a, char *line, size_t size)
{
	/* a spell of no number, as a GM's Raise: nothing to say */
	if (a->category == 4 && !a->arg)
		line[0] = 0;
	else if (a->category == 1 && (a->message == 1 || a->message == 67))
		snprintf(line, size, "%s %s %s: %lu", name_of(a->actor),
			 a->message == 67 ? "crits" : "hits",
			 name_of(a->target), (unsigned long)a->value);
	else if (a->category == 1)
		snprintf(line, size, "%s misses %s", name_of(a->actor),
			 name_of(a->target));
	/*
	 * a spell finished (4: its number the argument; 8 began it, its
	 * number the value), a weapon skill (3), a job ability (6)
	 */
	else if (a->category == 4)
		snprintf(line, size, "%s: %s on %s: %lu", name_of(a->actor),
			 name_in(&g_spell_names, (u16)a->arg),
			 name_of(a->target), (unsigned long)a->value);
	else if (a->category == 8)
		snprintf(line, size, "%s casts %s", name_of(a->actor),
			 name_in(&g_spell_names, (u16)a->value));
	else if (a->category == 3)
		snprintf(line, size, "%s: %s on %s: %lu", name_of(a->actor),
			 name_in(&g_ability_names, (u16)a->arg),
			 name_of(a->target), (unsigned long)a->value);
	else if (a->category == 6)
		snprintf(line, size, "%s: %s on %s", name_of(a->actor),
			 name_in(&g_ability_names, (u16)(512 + a->arg)),
			 name_of(a->target));
	else
		snprintf(line, size, "%s: %u/%u on %s: %lu", name_of(a->actor),
			 a->category, a->message, name_of(a->target),
			 (unsigned long)a->value);
}

/* a message's line, when its table has words for it */
static int known(const struct xi_basic *b, char *line, size_t size)
{
	if (!b->message || !strcmp(name_in(&g_messages, b->message), "?"))
		return 0;
	basic_text(b, line, size);
	return 1;
}

int added_message(const struct xi_action *a, struct xi_basic *b, char *line,
		  size_t size)
{
	*b = (struct xi_basic){ a->actor, a->target, { 0, 0, a->added_value },
				a->added_message };
	return known(b, line, size);
}

int react_message(const struct xi_action *a, struct xi_basic *b, char *line,
		  size_t size)
{
	*b = (struct xi_basic){ a->actor, a->target,
				{ 0, 0, 0, a->react_value },
				a->react_message };
	return known(b, line, size);
}
