/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>

#include "event.h"
#include "page.h"
#include "talk.h"

static struct xi_zone *zone;
static u32 nums, answers, strs;
/* the line last said in the log, so that it is said once */
static char logged[1024];

/*
 * The party and alliance members by the places the event scripts number
 * them (0xC2, code 0x19): 0 us, then the others as they came (0x0DD)
 */
static const struct xi_member *member_placed(int place)
{
	int k = 0;

	for (int i = 0; zone && place > 0 && i < zone->nmembers; ++i)
		if (zone->member[i].id != zone->login->character &&
		    ++k == place)
			return &zone->member[i];
	return NULL;
}

uint32_t ev_mog_hosts(void)
{
	uint32_t mask = 0;

	for (int k = 1; k < 20; ++k) {
		const struct xi_member *p = member_placed(k);

		if (p && p->mog_open)
			mask |= 1u << k;
	}
	return mask;
}

uint32_t ev_mog_host(int place)
{
	const struct xi_member *p = member_placed(place);

	return p && p->mog_open ? p->id : 0;
}

const char *ev_member_name(int place)
{
	const struct xi_member *p = member_placed(place);

	return p ? p->name : "";
}

int talk_start(struct xi_zone *z, const char *name, int race)
{
	const struct xi_event *ev = &z->event;

	zone = z;
	ev_player(z->login->character, name, z->stats.job, z->stats.level,
		  race);
	nums = z->event_nums;
	answers = z->event_answers;
	logged[0] = 0;
	strs = z->event_string_changes;
	ev_strings(ev->strings);
	if (!ev_start(ev->npc, ev->index, ev->id, ev->num))
		return 0;
	talk_run(z);
	return 1;
}

/* the server's numbers, strings and answers, as they come */
static void news(struct xi_zone *z)
{
	if (z->event_nums != nums) {
		const s32 *n = z->event_num;

		nums = z->event_nums;
		z->event_nums_held = 0;
		ev_numbers(n);
		log_line("event numbers %ld %ld %ld %ld %ld %ld %ld %ld\n",
			 (long)n[0], (long)n[1], (long)n[2], (long)n[3],
			 (long)n[4], (long)n[5], (long)n[6], (long)n[7]);
	}
	if (z->event_string_changes != strs) {
		strs = z->event_string_changes;
		ev_strings((const char (*)[16])z->event_strings);
	}
	if (z->event_answers != answers) {
		answers = z->event_answers;
		ev_answered();
	}
}

/* A client that wants to act on a line as it is said defines this. */
__attribute__((weak)) void talk_said(const char *line)
{
	(void)line;
}

/* a line the event shows, or ends on without waiting, said in the log */
static void say_shown(void)
{
	char line[600];

	if ((ev_state() != EV_TEXT && ev_state() != EV_OFF) ||
	    !ev_text()[0] || !strcmp(ev_text(), logged))
		return;
	snprintf(logged, sizeof(logged), "%s", ev_text());
	snprintf(line, sizeof(line), "%s%s%s",
		 ev_speaker() ? ev_name_of(ev_speaker()) : "",
		 ev_speaker() ? ": " : "", ev_text());
	for (char *c = line; *c; ++c)
		if (*c == '\n')
			*c = ' ';
	chat_line(0, line);
	log_line("event text: %.300s\n", line);
	talk_said(line);
}

int talk_run(struct xi_zone *z)
{
	static u64 last;
	u64 now = osGetTime();
	float dt = last ? (float)(now - last) / 1000.0f : 0.0f;
	u32 option;
	int update, ended = 0;
	char typed[16];

	zone = z;
	last = now;
	news(z);
	ev_run(dt > 0.1f ? 0.1f : dt);
	say_shown();
	if (ev_string_reply(typed)) {
		xi_zone_event_text(z, typed);
		log_line("event text sent: %.16s\n", typed);
	}
	while (ev_reply(&option, &update)) {
		if (update == 2) {
			float pos[3];
			uint8_t dir;

			ev_reply_place(pos, &dir);
			xi_zone_event_place(z, option, pos, dir);
			log_line("event %u at %.1f %.1f %.1f, option %lu\n",
				 z->event.id, pos[0], pos[1], pos[2],
				 (unsigned long)option);
			continue;
		}
		xi_zone_event_reply(z, option, update);
		log_line("event %u %s, option %lu\n", z->event.id,
			 update ? "update" : "end", (unsigned long)option);
		if (!update)
			ended = 1;
	}
	return ended;
}

void talk_choice(int k, char *out, size_t size)
{
	const char *list, *s, *end;
	int n, at;

	out[0] = 0;
	ev_choice(&list, &n, &at);
	s = list;
	for (int i = 0; i < k && s; ++i) {
		s = strchr(s, '\n');
		if (s)
			++s;
	}
	if (!s)
		return;
	while (*s == ' ')
		++s;
	end = strchr(s, '\n');
	snprintf(out, size, "%.*s", (int)(end ? end - s : (int)strlen(s)), s);
}

void talk_line(const struct xi_talk *t, char *by, size_t by_size,
	       char *text, size_t size)
{
	ev_line_named(t->message, t->num, t->name, text, (int)size);
	if (!text[0])
		snprintf(text, size, "(line %u)", t->message);
	snprintf(by, by_size, "%s", t->named ? ev_name_of(t->npc) : "");
}
