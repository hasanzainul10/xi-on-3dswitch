/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nds.h>

#include "../../3ds/battletext.h"
#include "../../3ds/chatlog.h"
#include "../../3ds/event.h"
#include "../../3ds/names.h"
#include "../../3ds/talk.h"
#include "chat.h"
#include "cutscene.h"
#include "data.h"
#include "describe.h"
#include "dialogopt.h"
#include "dialog.h"
#include "hud.h"
#include "keys.h"
#include "page.h"
#include "reserve.h"
#include "sguide.h"
#include "shop.h"
#include "sound.h"

#define WHITE 0xFFFFFFFFu
#define GOLD 0xFFD870FFu

static struct xi_zone *zone;
static struct names zone_names;
static struct far_names item_one, item_many;
static u32 events_seen, talks_seen;
/* the choice at the cursor, and the first shown */
static int at, top;
/* the line's first row shown, for one longer than the talk window */
static int skip;
/* how many, while an event asks for a number */
static long number;
/* the text typed for an event, as long as its answer holds */
static char typed[16];
static int ntyped;
/* what was asked last, so that new choices start at their default */
static char asked[160];
/*
 * The items this event's text has named. A choice that names one, or a
 * line that does, can then show what the item is.
 */
#define NAMED 8
static struct {
	u16 id;
	char name[40];
} named[NAMED];
static int nnamed;

static const char *remember(long item, const char *name)
{
	int k;

	if (!name[0] || item <= 0 || item >= 0xFFFF)
		return name;
	for (k = 0; k < nnamed && k < NAMED; k++)
		if (named[k].id == item && !strcmp(named[k].name, name))
			return name;
	k = nnamed++ % NAMED;
	named[k].id = (u16)item;
	snprintf(named[k].name, sizeof(named[k].name), "%s", name);
	return name;
}

uint16_t dialog_item_in(const char *text)
{
	size_t best = 0;
	u16 id = 0;

	for (int k = 0; text && k < nnamed && k < NAMED; k++) {
		size_t n = strlen(named[k].name);

		if (n > best && strstr(text, named[k].name)) {
			best = n;
			id = named[k].id;
		}
	}
	return id;
}

/* the item to show while a line is read: the event's own, or one named */
static u16 reading_item(void)
{
	u16 id = (u16)ev_item();

	if (!id && ev_state() == EV_TEXT)
		id = dialog_item_in(ev_text());
	return id && describe_item_text(id) ? id : 0;
}

bool dialog_item_shown(void)
{
	return dialog_reading() && reading_item();
}

int ev_actor_busy(uint32_t who)
{
	(void)who;
	return 0;
}

const char *ev_name_of(uint32_t id)
{
	return name_of(id);
}

const char *ev_name_in(int table, long number)
{
	/*
	 * 0x25 names items too, in the lines that count them, and 0x23 in
	 * the lists of 0xD4's
	 */
	if (table >= EV_ITEMS - 1 && table <= EV_ITEMS + 1 && number > 0 &&
	    number < 0x10000)
		return remember(number, item_name((u16)number));
	if (table == EV_KEY_ITEMS && number >= 0 && number < 0x10000)
		return name_in(&g_key_item_names, (u16)number);
	if (table == EV_ZONES && number >= 0 && number < 0x10000)
		return name_in(&zone_names, (u16)number);
	return "";
}

const char *ev_item_counted(long item, long count)
{
	const char *name;

	if (item <= 0 || item >= 0x10000)
		return "";
	name = far_name(count == 1 ? &item_one : &item_many, (u16)item);
	if (!name[0] || !strcmp(name, "?"))
		name = item_name((u16)item);
	return remember(item, name);
}

const char *dialog_zone_name(int zone)
{
	return name_in(&zone_names, (u16)zone);
}

void dialog_init(void)
{
	char path[64];

	reserve_keep(true);

	snprintf(path, sizeof(path), "%s/zones.bin", data_dir());
	load_names(&zone_names, path);
	snprintf(path, sizeof(path), "%s/items_one.bin", data_dir());
	open_far_names(&item_one, path);
	snprintf(path, sizeof(path), "%s/items_many.bin", data_dir());
	open_far_names(&item_many, path);
}

void dialog_zone(int zone_id)
{
	load_npc_names((u16)zone_id);
	log_line("zone %d: %s\n", zone_id,
		 ev_zone(zone_id) ? "events" : "no events");
}

/* ids below this are players' */
#define FIRST_NPC 0x01000000u

/*
 * The lines said outside events. The server sends its notices this way
 * too, as from us: those are only for the log, not the talk window.
 */
static void talks(struct xi_zone *z)
{
	char by[32], text[400], line[440];

	if (z->ntalks - talks_seen > XI_TALKS)
		talks_seen = z->ntalks - XI_TALKS;
	for (; talks_seen < z->ntalks; talks_seen++) {
		const struct xi_talk *t = &z->talk[talks_seen % XI_TALKS];
		char *c;

		talk_line(t, by, sizeof(by), text, sizeof(text));
		if (t->npc >= FIRST_NPC)
			hud_say(by, text);
		log_line("talk line from %08lx: %.60s\n", (unsigned long)t->npc,
			 text);
		snprintf(line, sizeof(line), "%s%s%s", by, by[0] ? ": " : "",
			 text);
		for (c = line; *c; c++)
			if (*c == '\n' || *c == '\v')
				*c = ' ';
		chat_line(0, line);
	}
}

/* new choices start where the script says, as the game's do */
static void choices_came(void)
{
	const char *list = NULL, *question;
	char now[sizeof(asked)];
	int n, start;

	question = ev_choice(&list, &n, &start);
	snprintf(now, sizeof(now), "%.79s|%.79s", question ? question : "",
		 list ? list : "");
	if (!strcmp(now, asked))
		return;
	snprintf(asked, sizeof(asked), "%s", now);
	at = start >= 0 && start < n ? start : 0;
	top = at >= PAGE_ROWS ? at - PAGE_ROWS + 1 : 0;
	g_tab_dirty = 1;
}

void dialog_poll(struct xi_zone *z)
{
	static int was = EV_OFF;

	zone = z;
	if (z->events != events_seen) {
		events_seen = z->events;
		skip = 0;
		asked[0] = 0;
		nnamed = 0;
		log_line("event %u from %08lx\n", z->event.id,
			 (unsigned long)z->event.npc);
		reserve_keep(false);
		if (sguide_start(z)) {
			g_tab_dirty = 1;
		} else if (!talk_start(z, name_of(z->login->character),
				       z->self_index < XI_ENTITIES ?
					       z->entity[z->self_index].race :
					       0)) {
			log_line("event %u: no script\n", z->event.id);
			xi_zone_event_reply(z, 0, 0);
		}
	} else if (!sguide_shown() && ev_state() != EV_OFF) {
		talk_run(z);
	}
	if (ev_state() == EV_ASK)
		choices_came();
	if (ev_state() != was) {
		was = ev_state();
		reserve_keep(was == EV_OFF);
		if (was == EV_STRING) {
			ntyped = 0;
			typed[0] = 0;
			keys_open();
		}
		/* the keyboard was over the whole screen */
		page_clear(0, TAB_Y);
		skip = 0;
		number = 0;
		g_tab_dirty = 1;
	}
	talks(z);
	hud_subtitle(cutscene_filmed());
	/* a shop's list owns the band, to describe the item under the cursor */
	if (ev_state() == EV_TEXT && !shop_open())
		hud_event(ev_speaker() ? ev_name_of(ev_speaker()) : "",
			  ev_text(), skip);
	else
		hud_event(NULL, NULL, 0);
}

bool dialog_open(void)
{
	int s = ev_state();

	return zone && (sguide_shown() || (s != EV_OFF && s != EV_RUN));
}

bool dialog_reading(void)
{
	return dialog_open() && ev_state() == EV_TEXT;
}

bool dialog_typing(void)
{
	return zone && ev_state() == EV_STRING;
}

/* a key of the keyboard: Send answers with the line, B with nothing */
static void type(uint32_t down, int x, int y)
{
	int key;

	if (down & KEY_B) {
		sound_play(SOUND_CANCEL);
		ev_give_string("");
		return;
	}
	key = keys_input(down, x, y);
	if (key == KEYS_SEND || down & KEY_A) {
		sound_play(SOUND_CONFIRM);
		ev_give_string(typed);
		return;
	}
	if (key == '\b') {
		if (ntyped)
			typed[--ntyped] = 0;
	} else if (key >= ' ' && key < 127 && ntyped < (int)sizeof(typed) - 1) {
		typed[ntyped++] = (char)key;
		typed[ntyped] = 0;
	} else if (key != KEYS_REDRAW) {
		return;
	}
	g_tab_dirty = 1;
}

static void pick(int k)
{
	ev_pick(k);
	asked[0] = 0;
	talk_run(zone);
}

/* A when an event's text has been up as long as Config lets it stay */
static uint32_t auto_advance(uint32_t down)
{
	static char shown[400];
	static int shown_skip;
	static uint64_t since;
	enum dialog_type type = cutscene_filmed() ? DIALOG_CUTSCENE :
						    DIALOG_EVENT;
	int seconds = dialogopt_auto(type);
	uint64_t now = xi_ms();

	if (strncmp(shown, ev_text(), sizeof(shown) - 1) || shown_skip != skip) {
		snprintf(shown, sizeof(shown), "%s", ev_text());
		shown_skip = skip;
		since = now;
	}
	if (seconds && now - since >= (uint64_t)seconds * 1000) {
		since = now;
		down |= KEY_A;
	}
	return down;
}

uint32_t dialog_input(uint32_t down, int touch_x, int touch_y)
{
	const uint32_t mine = KEY_A | KEY_B | KEY_X | KEY_Y | KEY_UP |
			      KEY_DOWN | KEY_LEFT | KEY_RIGHT;
	const char *list;
	int n, start, k;

	if (!dialog_open())
		return down;
	if (sguide_shown()) {
		sguide_input(zone, down, touch_y);
		g_tab_dirty = 1;
		return down & KEY_START;
	}
	/* every frame, so a lit key goes dark when the stylus lifts */
	if (dialog_typing()) {
		type(down, touch_x, touch_y);
		return down & KEY_START;
	}
	if (down)
		g_tab_dirty = 1;
	switch (ev_state()) {
	case EV_TEXT:
		down = auto_advance(down);
		if (down & KEY_A &&
		    page_wrap(0, 0, 0, ev_text(), WHITE) > skip + HUD_TALK_ROWS)
			skip += HUD_TALK_ROWS;
		else if (down & (KEY_A | KEY_B)) {
			/* the next line can arrive with the state unchanged */
			skip = 0;
			ev_next();
		}
		break;
	case EV_ASK:
		ev_choice(&list, &n, &start);
		if (down & KEY_TOUCH) {
			k = page_row_at(touch_y, n, top);
			if (k >= 0)
				sound_play(k == at ? SOUND_CONFIRM :
						     SOUND_MOVE);
			if (k >= 0 && k == at)
				pick(k);
			else if (k >= 0)
				at = k;
			break;
		}
		k = at;
		list_move(down, n, PAGE_ROWS, &at, &top);
		if (at != k)
			sound_play(SOUND_MOVE);
		if (down & KEY_A) {
			sound_play(SOUND_CONFIRM);
			pick(at);
		} else if (down & KEY_B) {
			sound_play(SOUND_CANCEL);
			pick(-1);
		}
		break;
	case EV_NUMBER:
		if (down & KEY_UP)
			number++;
		if (down & KEY_DOWN && number > 0)
			number--;
		if (down & KEY_RIGHT)
			number += 10;
		if (down & KEY_LEFT)
			number = number > 10 ? number - 10 : 0;
		if (down & KEY_A)
			ev_give_number(number);
		else if (down & KEY_B)
			ev_give_number(0);
		break;
	}
	return down & ~mine;
}

static void choice_row(int k, struct row *r)
{
	talk_choice(k, r->left, sizeof(r->left));
}

/* an item named while a line is read, where the 3DS shows its window */
static void item_page(u16 id)
{
	if (!id)
		return;
	page_text(TAB_Y, 1, item_name(id), GOLD);
	page_wrap(TAB_Y + 2, TAB_ROWS - 3, 0, describe_item_text(id), WHITE);
}

void dialog_draw(void)
{
	const char *list, *question;
	char line[PAGE_COLS + 1];
	int n, start;

	if (sguide_shown()) {
		sguide_draw(zone);
		return;
	}
	if (dialog_typing()) {
		keys_draw("answer", typed, "A sends  B answers nothing");
		return;
	}
	page_clear(TAB_Y, TAB_Y + TAB_ROWS);
	switch (ev_state()) {
	case EV_ASK:
		question = ev_choice(&list, &n, &start);
		page_list(question && question[0] ? question : "Choose", NULL,
			  n, at, top, choice_row, NULL, "A choose  B cancel");
		if (at < n) {
			u16 id;

			talk_choice(at, line, sizeof(line));
			id = dialog_item_in(line);
			describe_item(id ? id : (u16)ev_item());
		}
		break;
	case EV_TEXT:
		item_page(reading_item());
		break;
	case EV_NUMBER:
		page_text(TAB_Y, 0, "How many?", GOLD);
		snprintf(line, sizeof(line), "< %ld >", number);
		page_text(TAB_Y + 3, 12, line, WHITE);
		page_keys("Up/Down 1  Left/Right 10  A give  B none");
		break;
	}
}
