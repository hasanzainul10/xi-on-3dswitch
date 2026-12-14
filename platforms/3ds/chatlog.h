/* SPDX-License-Identifier: MIT */
/*
 * The log's lines, kept whole for the pages that wrap them to their
 * width, and the lines of chat made from the server's (xi_chat). The
 * 3DS and DS clients share them. Each shows the lines its own way.
 */
#pragma once

#include <stddef.h>

#include <3ds.h>

#include "net/xinet.h"

/* the Main tab's log, then the Chat, Party and LS tabs' */
#define HIST 40
/* the tabs that keep a history: a client with fewer pages sets this */
#ifndef HIST_TABS
#define HIST_TABS 4
#endif
#define LOG_COLOUR 0xE8E8F0FFu
/* a speaker's name over the world, with its end */
#define SAID_BY 24

/*
 * The compact log's marks on a line (compact_line): an icon before it,
 * the line a later one with the same key takes the place of (a spell's
 * start, its end), and how many times the same line came in a row
 */
enum { LOG_NONE, LOG_ELEMENT, LOG_ITEM, LOG_STATUS, LOG_BADGE };
/* LOG_BADGE's: g_badge's letters and colours */
enum {
	BADGE_ATTACK = 1,
	BADGE_MISS,
	BADGE_CRIT,
	BADGE_JA,
	BADGE_WS,
	BADGE_KO,
	BADGE_XP,
	BADGE_SKILL,
	BADGE_RANGED,
};
struct log_mark {
	u8 icon;
	u16 id;
	u32 key;
};
struct hist_line {
	char text[160];
	u32 colour;
	struct log_mark mark;
	u16 count;
};
extern struct hist_line g_hist[HIST_TABS][HIST];
extern u32 g_nhist[4];
/* a tab's page to be made again: set by each line added */
extern int g_tab_dirty;
/* the next Main log line's mark, taken by hist_add */
extern struct log_mark g_mark;
/*
 * an action's second result on: a line of its own, not the one its
 * first result took over (its "casting..." line)
 */
extern int g_later_line;

/*
 * A line added to log which (0 to 3). One with the mark's key takes the
 * place of the line before with that key. One the same as the last is
 * counted instead.
 */
void hist_add(int which, const char *line, u32 colour);
/* the game's colours of chat by its kind: say, shout, tell... */
u32 chat_colour(u8 kind);
/* the game's chat kinds that show no speaker (msg.lua's NS_ ones) */
int no_speaker(u8 kind);
/*
 * A server script's NPC line sent to us alone comes in our own name
 * (self), as "Name : words". 1 for one, with where its words start in
 * *words.
 */
int script_line(const struct xi_chat *c, const char *self,
		const char **words);
/* the log's line for a chat: "(shout) Name: words", or the words alone */
void chat_text(const struct xi_chat *c, const char *self, char *line,
	       size_t size);

/*
 * Where a typed line goes, chosen on the Chat tab: the game's chat
 * kinds, a tell going to g_tell_name
 */
#define CHAT_MODES 7
extern const u8 g_chat_modes[CHAT_MODES];
extern int g_chat_mode;
extern char g_tell_name[16];
/* a tell's player, set by the target menu's Chat till it is sent */
extern char g_tell_to[16];

/* the chat kind a typed line goes to */
int say_kind(void);
/* that kind's name, or the tell's player */
const char *say_name(int kind);
/*
 * the log's line for what we said, as the server does not send it back:
 * "(party) Name: words"
 */
void own_line(int kind, const char *me, const char *text, char *line,
	      size_t size);
