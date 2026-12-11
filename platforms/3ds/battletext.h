/* SPDX-License-Identifier: MIT */
/*
 * The game's words for what happens in battle (0x028's actions, 0x029's
 * and 0x02D's messages), from tools/messages3ds.py's tables. The 3DS and
 * DS clients share them, and each says the lines its own way.
 */
#pragma once

#include <stddef.h>

#include <3ds.h>

#include "net/xinet.h"

#define HURT_COLOUR 0xFF8C8CFFu
#define HEAL_COLOUR 0x96F096FFu
#define EFFECT_COLOUR 0xA0D2FFFFu
/* the compact log's marks' keys: a spell's start and end share a line */
#define CAST_KEY 0x43000000u
#define SKILL_KEY 0x53000000u
/* "You cannot attack that target." */
#define MSG_CANNOT_ATTACK 446

/* the compact log (Config's Log style) is on */
extern int g_log_compact;

/* a basic message's text, the codes in its table's text filled in */
void basic_text(const struct xi_basic *b, char *out, size_t size);
/*
 * A battle message in few words, us as "You", with a mark (chatlog.h's
 * g_mark) for its icon. 1 with the line in out and its colour in
 * *colour, 0 for one the compact log has no words for.
 */
int compact_line(const struct xi_basic *b, char *out, size_t size,
		 u32 *colour);
/* an action's battle message: 0 when its message has no text */
int action_text(const struct xi_action *a, char *out, size_t size);
/*
 * An action's message as basic message b, its line in line: 0 when its
 * message has no text
 */
int action_message(const struct xi_action *a, struct xi_basic *b, char *line,
		   size_t size);
/*
 * an action's line in our own words, for one without the game's; "" for
 * one with nothing to say
 */
void action_words(const struct xi_action *a, char *line, size_t size);
/* an added effect's line: its value the message's third number */
int added_message(const struct xi_action *a, struct xi_basic *b, char *line,
		  size_t size);
/*
 * The target's reaction (spikes, a counter): the attacker the actor, the
 * damage the message's fourth value
 */
int react_message(const struct xi_action *a, struct xi_basic *b, char *line,
		  size_t size);
/* whether a battle message says its target takes damage */
int deals_damage(u16 message);
/* "You" for us, else the name */
const char *who(u32 id);
/* the next line's mark: a spell's element, a badge or a status */
void mark_spell(u16 spell, u32 caster);
void mark_badge(int badge);
void mark_status(u32 status);

/* each client's own */
const char *name_of(u32 id);
/* whether id is a player's, ours too */
int is_player(u32 id);
/* a Records of Eminence objective's name */
const char *roe_name(u32 id);
/* our character's id */
u32 self_id(void);
/* a spell's element (0 to 7), -1 for none or not known */
int spell_element(u16 spell);
/* item_name() is page.h's */
