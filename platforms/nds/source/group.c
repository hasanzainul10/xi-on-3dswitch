/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>

#include <nds.h>

#include "../../3ds/battletext.h"
#include "../../3ds/chatlog.h"
#include "../../3ds/items.h"
#include "../../3ds/names.h"
#include "../../3ds/notice.h"
#include "../../3ds/target.h"
#include "chat.h"
#include "dialog.h"
#include "group.h"
#include "keys.h"
#include "page.h"
#include "shop.h"
#include "sound.h"

#define WHITE 0xFFFFFFFFu
#define GREY 0x9090A0FFu
#define GOLD 0xFFD870FFu
/* the rows of the party page at the most: what may be done, pool, members */
#define ROWS (8 + XI_POOL + XI_MEMBERS)
/* the players a search keeps */
#define FOUND 64

enum view {
	SHUT,
	PARTY,
	MEMBER,
	SEARCH,
	RESULTS,
	LINKSHELL,
	CHECK,
};

enum kind {
	R_CHECK,
	R_INVITE,
	R_TRADE,
	R_BAZAAR,
	R_SEEK,
	R_LEAVE,
	R_POOL,
	R_MEMBER,
	/* the member page's */
	R_TELL,
	R_LOOK,
	R_LEADER,
	R_KICK,
};

static struct {
	u8 kind, at;
} list[ROWS];
static int nlist;
static enum view view;
static struct xi_zone *zone;
static int at, top;
/* the member page's member */
static uint32_t member_id;
static bool seeking;

/* what the keyboard is typing for */
static enum { TYPE_NONE, TYPE_NAME, TYPE_MESSAGE } typing;
static char typed[KEYS_TEXT_MAX + 1];
static int ntyped;

static struct xi_seek found[FOUND];
static int nfound, total;
/* a search to run once "Searching..." has been drawn: frames to wait */
static int pending;
static char sought[16];
static int sought_zone, sought_unity;

/* the server's counts already seen */
static struct {
	uint32_t pool, inspects, ls, denied;
	int members;
} seen;

bool group_shown(void)
{
	return view != SHUT;
}

bool group_typing(void)
{
	return typing != TYPE_NONE;
}

void group_type_end(void)
{
	if (typing == TYPE_NONE)
		return;
	typing = TYPE_NONE;
	page_clear(0, 24);
	g_tab_dirty = 1;
}

void group_close(void)
{
	group_type_end();
	view = SHUT;
	pending = 0;
}

/* the view a check was asked from, to go back to */
static enum view checked_from;

static void go(enum view to)
{
	view = to;
	at = top = 0;
	g_tab_dirty = 1;
}

void group_open(struct xi_zone *z, enum group_page page)
{
	static const enum view first[] = { PARTY, SEARCH, LINKSHELL, CHECK };

	zone = z;
	go(first[page]);
	if (page == GROUP_LINKSHELL && z && z->ls_slot[0])
		xi_zone_lsmes_get(z);
}

static const struct xi_member *member_of(uint32_t id)
{
	int i;

	for (i = 0; i < zone->nmembers; i++)
		if (zone->member[i].id == id)
			return &zone->member[i];
	return NULL;
}

/* a party of one is what a kick or a leave can leave behind */
static bool in_party(void)
{
	return zone->nmembers > 1;
}

/* whether we may invite, kick and pass the lead: no party, or its leader */
static bool we_lead(void)
{
	const struct xi_member *us = member_of(zone->login->character);

	return !in_party() || (us && us->leader);
}

/* the entity we target that is not us, or -1 */
static int target(void)
{
	if (g_target < 0 || g_target >= XI_ENTITIES ||
	    g_target == zone->self_index || !zone->entity[g_target].seen)
		return -1;
	return g_target;
}

static void add(enum kind kind, int n)
{
	if (nlist >= ROWS)
		return;
	list[nlist].kind = (u8)kind;
	list[nlist++].at = (u8)n;
}

/* the party page's and a member's rows, made as things stand */
static void rows(void)
{
	const struct xi_member *p;
	int i, t;

	nlist = 0;
	if (view == MEMBER) {
		p = member_of(member_id);
		if (!p) {
			go(PARTY);
		} else {
			add(R_TELL, 0);
			if (p->index < XI_ENTITIES &&
			    zone->entity[p->index].seen)
				add(R_LOOK, 0);
			if (we_lead()) {
				add(R_LEADER, 0);
				add(R_KICK, 0);
			}
			return;
		}
	}
	t = target();
	if (t >= 0) {
		add(R_CHECK, 0);
		if (zone->entity[t].is_player) {
			if (group_can_invite(zone, t))
				add(R_INVITE, 0);
			add(R_TRADE, 0);
			if (zone->entity[t].bazaar)
				add(R_BAZAAR, 0);
		}
	}
	add(R_SEEK, 0);
	if (in_party())
		add(R_LEAVE, 0);
	for (i = 0; i < XI_POOL; i++)
		if (zone->pool[i].item)
			add(R_POOL, i);
	for (i = 0; i < zone->nmembers; i++)
		if (zone->member[i].id != zone->login->character)
			add(R_MEMBER, i);
}

static void pool_row(const struct xi_trophy *t, struct row *r)
{
	if (t->count > 1)
		snprintf(r->left, sizeof(r->left), "%s x%lu",
			 item_name(t->item), (unsigned long)t->count);
	else
		snprintf(r->left, sizeof(r->left), "%s", item_name(t->item));
	if (t->my_lot == XI_PASSED)
		snprintf(r->right, sizeof(r->right), "passed");
	else if (t->my_lot)
		snprintf(r->right, sizeof(r->right), "lot %u", t->my_lot);
	else if (t->best_lot && t->best_lot != XI_PASSED)
		snprintf(r->right, sizeof(r->right), "%.10s %u", t->best_name,
			 t->best_lot);
	r->colour = t->my_lot ? GREY : GOLD;
}

static void jobs(char *out, size_t size, int job, int level, int sub,
		 int sub_level)
{
	if (level && sub_level)
		snprintf(out, size, "%s%d/%s%d", job_name((u8)job), level,
			 job_name((u8)sub), sub_level);
	else if (level)
		snprintf(out, size, "%s%d", job_name((u8)job), level);
}

static void party_row(int k, struct row *r)
{
	static const char *const word[] = {
		[R_CHECK] = "Check",	    [R_INVITE] = "Invite",
		[R_TRADE] = "Trade with",   [R_TELL] = "Tell",
		[R_BAZAAR] = "Bazaar of",   [R_LOOK] = "Check",
		[R_LEADER] = "Make leader", [R_KICK] = "Kick",
		[R_LEAVE] = "Leave Party",  [R_SEEK] = "Seek Party",
	};
	const struct xi_member *p;
	int kind = list[k].kind;

	if (kind == R_POOL) {
		pool_row(&zone->pool[list[k].at], r);
		return;
	}
	if (kind == R_MEMBER) {
		p = &zone->member[list[k].at];
		snprintf(r->left, sizeof(r->left), "%s", p->name);
		jobs(r->right, sizeof(r->right), p->job, p->level, p->sub_job,
		     p->sub_level);
		if (p->leader)
			r->colour = GOLD;
		return;
	}
	snprintf(r->left, sizeof(r->left), "%s", word[kind]);
	if (kind <= R_BAZAAR && target() >= 0)
		snprintf(r->right, sizeof(r->right), "%.15s",
			 name_of(zone->entity[target()].id));
	else if (kind == R_SEEK)
		snprintf(r->right, sizeof(r->right), "%s",
			 seeking ? "On" : "Off");
}

static void say(const char *fmt, const char *name)
{
	char line[96];

	snprintf(line, sizeof(line), fmt, name);
	chat_line(0, line);
}

static void check(int i)
{
	xi_zone_check(zone, zone->entity[i].id, (u16)i);
}

bool group_can_invite(struct xi_zone *z, int t)
{
	zone = z;
	return z->entity[t].is_player && we_lead() && !target_in_party(z, t);
}

void group_invite(struct xi_zone *z, int t)
{
	zone = z;
	xi_zone_invite(z, z->entity[t].id, (u16)t, 0);
	say("You invite %s to your party.", name_of(z->entity[t].id));
}

/* row k chosen: with A pass is false, with Y true */
static void choose(int k, bool pass)
{
	const struct xi_member *p = member_of(member_id);
	int kind = list[k].kind, n = list[k].at, t = target();

	switch (kind) {
	case R_CHECK:
		if (t >= 0)
			check(t);
		break;
	case R_INVITE:
		if (t < 0)
			break;
		group_invite(zone, t);
		break;
	case R_TRADE:
		group_close();
		shop_trade(zone);
		break;
	case R_BAZAAR:
		if (t < 0)
			break;
		group_close();
		shop_bazaar(zone, t);
		break;
	case R_SEEK:
		seeking = !seeking;
		xi_zone_seek_party(zone, seeking);
		chat_line(0, seeking ? "You are seeking a party." :
				       "You are no longer seeking a party.");
		break;
	case R_LEAVE:
		xi_zone_leave_party(zone, 0);
		chat_line(0, "You leave the party.");
		break;
	case R_POOL:
		if (zone->pool[n].my_lot)
			break;
		if (pass)
			xi_zone_pass(zone, (u8)n);
		else
			xi_zone_lot(zone, (u8)n);
		log_line("%s pool slot %d\n", pass ? "pass" : "lot", n);
		break;
	case R_MEMBER:
		member_id = zone->member[n].id;
		go(MEMBER);
		break;
	case R_TELL:
		if (p)
			chat_open_tell(p->name);
		break;
	case R_LOOK:
		if (p)
			check(p->index);
		break;
	case R_LEADER:
		if (!p)
			break;
		xi_zone_make_leader(zone, p->name);
		say("You make %s the party leader.", p->name);
		go(PARTY);
		break;
	case R_KICK:
		if (!p)
			break;
		xi_zone_kick(zone, p->name);
		say("You remove %s from the party.", p->name);
		go(PARTY);
		break;
	}
}

static const char *const search_name[] = { "This zone", "All zones",
					   "By name..." };

static void search_row(int k, struct row *r)
{
	snprintf(r->left, sizeof(r->left), "%s", search_name[k]);
}

static void seek(const char *name, int in)
{
	snprintf(sought, sizeof(sought), "%s", name);
	sought_zone = in;
	sought_unity = 0;
	nfound = total = 0;
	pending = 2;
	go(RESULTS);
}

void group_unity(struct xi_zone *z, int leader)
{
	zone = z;
	seek("", -1);
	sought_unity = leader;
}

static void run_search(void)
{
	char err[96];

	nfound = xi_search_players(zone->login, sought[0] ? sought : NULL,
				   sought_zone, sought_unity, found, FOUND,
				   &total, err, sizeof(err));
	log_line("sea '%s' zone %d: %d of %d\n", sought, sought_zone, nfound,
		 total);
	if (nfound < 0) {
		nfound = 0;
		chat_line(0, err);
		go(SEARCH);
	}
	g_tab_dirty = 1;
}

static void result_row(int k, struct row *r)
{
	const struct xi_seek *s = &found[k];

	snprintf(r->left, sizeof(r->left), "%s", s->name);
	snprintf(r->right, sizeof(r->right), "%.14s",
		 dialog_zone_name(s->zone));
}

static void check_row(int k, struct row *r)
{
	const struct xi_inspect *t = &zone->inspect;
	u16 item;

	if (!k) {
		snprintf(r->left, sizeof(r->left), "Jobs");
		jobs(r->right, sizeof(r->right), t->job, t->level, t->sub_job,
		     t->sub_level);
		return;
	}
	item = t->gear[k - 1];
	snprintf(r->left, sizeof(r->left), "%s", item ? item_name(item) : "-");
	snprintf(r->right, sizeof(r->right), "%s", g_slot_name[k - 1]);
	if (!item)
		r->colour = GREY;
}

/* how many rows the view's list has */
static int count(void)
{
	switch (view) {
	case PARTY:
	case MEMBER:
		rows();
		return nlist;
	case SEARCH:
		return 3;
	case RESULTS:
		return nfound;
	case CHECK:
		return 17;
	default:
		return 0;
	}
}

static void type_start(int what)
{
	typing = what;
	ntyped = 0;
	typed[0] = 0;
	keys_open();
	g_tab_dirty = 1;
}

static void type_send(void)
{
	int what = typing;

	group_type_end();
	if (!ntyped)
		return;
	if (what == TYPE_NAME) {
		seek(typed, -1);
	} else {
		xi_zone_lsmes_set(zone, typed);
		xi_zone_lsmes_get(zone);
	}
}

static void type(uint32_t down, int x, int y)
{
	int key;

	if (down & KEY_B) {
		sound_play(SOUND_CANCEL);
		group_type_end();
		return;
	}
	key = keys_input(down, x, y);
	if (key == KEYS_SEND || down & KEY_A) {
		sound_play(SOUND_CONFIRM);
		type_send();
		return;
	}
	if (key == '\b') {
		if (ntyped)
			typed[--ntyped] = 0;
	} else if (key >= ' ' && key < 127 && ntyped < KEYS_TEXT_MAX) {
		typed[ntyped++] = (char)key;
		typed[ntyped] = 0;
	} else if (key != KEYS_REDRAW) {
		return;
	}
	g_tab_dirty = 1;
}

static void back(void)
{
	sound_play(SOUND_CANCEL);
	if (view == MEMBER)
		go(PARTY);
	else if (view == RESULTS)
		go(SEARCH);
	else if (view == CHECK &&
		 (checked_from == PARTY || checked_from == MEMBER))
		go(checked_from);
	else
		group_close();
	g_tab_dirty = 1;
}

/* A, or with Y what the page does besides */
static void act(uint32_t down, int n)
{
	bool y = down & KEY_Y;

	if (view == LINKSHELL) {
		if (!zone->ls_slot[0])
			return;
		sound_play(SOUND_CONFIRM);
		if (y)
			type_start(TYPE_MESSAGE);
		else
			xi_zone_lsmes_get(zone);
		return;
	}
	if (at >= n)
		return;
	if ((view == PARTY || view == MEMBER) &&
	    (!y || list[at].kind == R_POOL)) {
		sound_play(SOUND_CONFIRM);
		choose(at, y);
	} else if (view == SEARCH && !y) {
		sound_play(SOUND_CONFIRM);
		if (at == 2)
			type_start(TYPE_NAME);
		else
			seek("", at ? -1 : zone->zone);
	} else if (view == RESULTS && !y) {
		sound_play(SOUND_CONFIRM);
		chat_open_tell(found[at].name);
	}
}

void group_input(struct xi_zone *z, uint32_t down, int touch_x, int touch_y)
{
	int n, k, was;

	zone = z;
	if (!z) {
		group_close();
		return;
	}
	if (typing) {
		type(down, touch_x, touch_y);
		return;
	}
	if (!down)
		return;
	g_tab_dirty = 1;
	n = count();
	if (at >= n)
		at = n ? n - 1 : 0;
	if (down & KEY_TOUCH) {
		k = page_row_at(touch_y, n, top);
		if (k >= 0 && k == at) {
			down |= KEY_A;
		} else if (k >= 0) {
			sound_play(SOUND_MOVE);
			at = k;
		}
	}
	was = at;
	list_move(down & (KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT), n,
		  PAGE_ROWS, &at, &top);
	if (at != was)
		sound_play(SOUND_MOVE);
	if (down & KEY_B)
		back();
	else if (down & (KEY_A | KEY_Y))
		act(down, n);
}

bool group_poll(struct xi_zone *z)
{
	char line[200];

	zone = z;
	notices_poll(z, name_of);
	if (z->pool_changes != seen.pool || z->nmembers != seen.members) {
		seen.pool = z->pool_changes;
		seen.members = z->nmembers;
		g_tab_dirty = 1;
	}
	if (z->ls_denied != seen.denied) {
		seen.denied = z->ls_denied;
		chat_line(0, "You cannot change the linkshell message.");
	}
	if (z->ls_messages != seen.ls) {
		seen.ls = z->ls_messages;
		if (z->ls_message[0]) {
			snprintf(line, sizeof(line), "[Linkshell] %s",
				 z->ls_message);
			chat_line(5, line);
		}
		g_tab_dirty = 1;
	}
	if (pending && !--pending)
		run_search();
	if (z->inspects == seen.inspects)
		return false;
	seen.inspects = z->inspects;
	g_tab_dirty = 1;
	/* gear and jobs come apart: the page opens with the first */
	if (z->inspect.id == z->login->character || view == CHECK)
		return false;
	checked_from = view;
	return true;
}

static void linkshell_draw(void)
{
	char by[32] = "";

	if (zone->ls_poster[0] && zone->ls_slot[0])
		snprintf(by, sizeof(by), "by %s", zone->ls_poster);
	page_window("Linkshell", by);
	if (!zone->ls_slot[0]) {
		page_wrap(TAB_Y + 2, 4, 0,
			  "Wear a linkshell first: A on it in Items.", WHITE);
		page_keys("B back");
		return;
	}
	page_wrap(TAB_Y + 2, TAB_ROWS - 3, 0,
		  zone->ls_message[0] ? zone->ls_message : "No message.",
		  WHITE);
	page_keys("A read  Y set message  B back");
}

void group_draw(struct xi_zone *z)
{
	char title[32];
	int n;

	zone = z;
	if (typing) {
		keys_draw(typing == TYPE_NAME ? "search" : "ls message", typed,
			  "A sends  B closes");
		return;
	}
	n = count();
	if (at >= n)
		at = n ? n - 1 : 0;
	list_move(0, n, PAGE_ROWS, &at, &top);
	switch (view) {
	case PARTY:
		page_list("Party", NULL, n, at, top, party_row, "Alone.",
			  n && list[at].kind == R_POOL ?
				  "A lot  Y pass  B back" :
				  "A choose  B back");
		break;
	case MEMBER:
		page_list(member_of(member_id)->name, NULL, n, at, top,
			  party_row, "", "A choose  B back");
		break;
	case SEARCH:
		page_list("Search", NULL, n, at, top, search_row, "",
			  "A search  B back");
		break;
	case RESULTS:
		snprintf(title, sizeof(title), "Found %d",
			 total > nfound ? total : nfound);
		page_list(title,
			  n && found[at].level ? job_name(found[at].job) : NULL,
			  n, at, top, result_row,
			  pending ? "Searching..." : "No one.",
			  "A tell  B back");
		break;
	case LINKSHELL:
		linkshell_draw();
		break;
	case CHECK:
		page_list(name_of(z->inspect.id), z->inspect.linkshell, n, at,
			  top, check_row, "", "B back");
		break;
	default:
		break;
	}
}

void group_tab_draw(struct xi_zone *z)
{
	enum view was = view;

	if (!z) {
		page_list("Party", NULL, 0, 0, 0, party_row, "Not signed in.",
			  NULL);
		return;
	}
	zone = z;
	view = PARTY;
	rows();
	page_list("Party", NULL, nlist, -1, 0, party_row, "Alone.", NULL);
	view = was;
}
