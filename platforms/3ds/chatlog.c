/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>

#include "chatlog.h"

/* lines back a key's line is looked for, to take its place */
#define KEY_REACH 8

struct hist_line g_hist[HIST_TABS][HIST];
u32 g_nhist[4];
int g_tab_dirty;
struct log_mark g_mark;
int g_later_line;

void hist_add(int which, const char *line, u32 colour)
{
	struct log_mark mark = which ? (struct log_mark){ 0 } : g_mark;
	u32 n, k;

	if (which < 0 || which >= HIST_TABS)
		return;
	n = g_nhist[which];
	if (g_later_line)
		mark.key = 0;
	if (!which)
		memset(&g_mark, 0, sizeof(g_mark));
	g_tab_dirty = 1;
	for (u32 back = 0; mark.key && back < KEY_REACH && back < n; ++back) {
		k = (n - 1 - back) % HIST;
		if (g_hist[which][k].mark.key != mark.key)
			continue;
		snprintf(g_hist[which][k].text, sizeof(g_hist[which][k].text),
			 "%s", line);
		g_hist[which][k].colour = colour;
		g_hist[which][k].mark = mark;
		return;
	}
	k = (n - 1) % HIST;
	if (n && !strcmp(g_hist[which][k].text, line) &&
	    g_hist[which][k].mark.icon == mark.icon) {
		++g_hist[which][k].count;
		return;
	}
	k = g_nhist[which]++ % HIST;
	snprintf(g_hist[which][k].text, sizeof(g_hist[which][k].text), "%s",
		 line);
	g_hist[which][k].colour = colour;
	g_hist[which][k].mark = mark;
	g_hist[which][k].count = 1;
}

/* the Assist Channels, Japanese and English */
static int is_assist(u8 kind)
{
	return kind == 34 || kind == 35;
}

u32 chat_colour(u8 kind)
{
	return kind == 1       ? 0xFFA868FFu :
	       kind == 3       ? 0xFF98D8FFu :
	       kind == 4       ? 0x78E0FFFFu :
	       kind == 5       ? 0x98FF98FFu :
	       kind == 27      ? 0x98FFC8FFu :
	       kind == 26      ? 0xFFD848FFu :
	       kind == 33      ? 0xD0F060FFu :
	       is_assist(kind) ? 0xB0B8FFFFu :
				 0xFFFFFFFFu;
}

int no_speaker(u8 kind)
{
	return (kind >= 13 && kind <= 16) || kind == 28;
}

int script_line(const struct xi_chat *c, const char *self,
		const char **words)
{
	const char *sep = strstr(c->text, " : ");

	if (!self || !sep || sep - c->text >= SAID_BY ||
	    strncmp(c->name, self, sizeof(c->name)))
		return 0;
	if (words)
		*words = sep + 3;
	return 1;
}

void chat_text(const struct xi_chat *c, const char *self, char *line,
	       size_t size)
{
	const char *how = c->kind == 1	     ? "(shout) " :
			  c->kind == 3	     ? "(tell) " :
			  c->kind == 4	     ? "(party) " :
			  c->kind == 5	     ? "(ls) " :
			  c->kind == 27	     ? "(ls2) " :
			  c->kind == 26	     ? "(yell) " :
			  c->kind == 33	     ? "(unity) " :
			  is_assist(c->kind) ? "(assist) " :
					       "";

	/* a script's line, in our name or none shown: its text alone */
	if (no_speaker(c->kind) || !c->name[0] || script_line(c, self, NULL))
		snprintf(line, size, "%s", c->text);
	else
		snprintf(line, size, "%s%s: %s", how, c->name, c->text);
}

const u8 g_chat_modes[CHAT_MODES] = { 0, 1, 26, 4, 5, 27, 3 };
int g_chat_mode;
char g_tell_name[16];
char g_tell_to[16];

int say_kind(void)
{
	int kind = g_chat_modes[g_chat_mode];

	if (g_tell_to[0])
		return 3;
	return kind == 3 && !g_tell_name[0] ? 0 : kind;
}

const char *say_name(int kind)
{
	return kind == 3  ? (g_tell_to[0] ? g_tell_to : g_tell_name) :
	       kind == 1  ? "shout" :
	       kind == 26 ? "yell" :
	       kind == 4  ? "party" :
	       kind == 5  ? "linkshell" :
	       kind == 27 ? "linkshell 2" :
			    "say";
}

void own_line(int kind, const char *me, const char *text, char *line,
	      size_t size)
{
	snprintf(line, size, "%s%s: %s",
		 kind == 1  ? "(shout) " :
		 kind == 26 ? "(yell) " :
		 kind == 4  ? "(party) " :
		 kind == 5  ? "(ls) " :
		 kind == 27 ? "(ls2) " :
			      "",
		 me, text);
}
