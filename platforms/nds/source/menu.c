/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>

#include <nds.h>

#include "../../3ds/commands.h"
#include "../../3ds/items.h"
#include "../../3ds/names.h"
#include "../../3ds/target.h"
#include "crossbar.h"
#include "menu.h"
#include "page.h"
#include "ui_tabs.h"

#define WHITE 0xFFFFFFFFu
#define GREY 0x9090A0FFu
#define WORN 0xA0D8FFFFu

enum {
	PAGE_TOP,
	PAGE_MAGIC,
	PAGE_ABILITY,
	PAGE_SKILL,
	PAGE_ITEMS,
	PAGE_WORN,
	PAGE_STATUS,
	PAGES
};
static const char *const page_name[PAGES] = {
	"Menu",	 "Magic",     "Abilities", "Weapon Skills",
	"Items", "Equipment", "Status",
};

static bool open;
static int page;
/* the Magic or Abilities kind shown, -1 while one is being chosen */
static int kind = -1;
/* each page's cursor, and each kind's, kept for when it opens again */
static int at[PAGES], top[PAGES];
static int kind_at[2][MAGIC_KINDS], kind_top[2][MAGIC_KINDS];
/* the page's rows: spells, abilities, kinds or inventory slots */
static u16 ids[1024];
static int n;
static struct xi_zone *zone;

bool menu_open(void)
{
	return open && tab_shown() == TAB_MENU;
}

static bool choosing_kind(void)
{
	return (page == PAGE_MAGIC || page == PAGE_ABILITY) && kind < 0;
}

static bool in_kind(void)
{
	return (page == PAGE_MAGIC || page == PAGE_ABILITY) && kind >= 0;
}

static int *cursor(void)
{
	return in_kind() ? &kind_at[page == PAGE_ABILITY][kind] : &at[page];
}

static int *first(void)
{
	return in_kind() ? &kind_top[page == PAGE_ABILITY][kind] : &top[page];
}

/* the page's rows counted again, as what we know changes */
static void count(void)
{
	u8 slots[XI_BAG_SLOTS];
	int i;

	n = 0;
	if (page == PAGE_TOP) {
		n = PAGES - 1;
		return;
	}
	if (!zone)
		return;
	switch (page) {
	case PAGE_MAGIC:
		n = known_magic(zone, kind, ids);
		break;
	case PAGE_ABILITY:
		n = known_abilities(zone, kind, ids);
		break;
	case PAGE_SKILL:
		for (i = 1; i < 512; i++)
			if (bit_of(zone->weapon_skills, 512, i))
				ids[n++] = (u16)i;
		break;
	case PAGE_ITEMS:
		n = inventory(zone, slots);
		for (i = 0; i < n; i++)
			ids[i] = slots[i];
		break;
	case PAGE_WORN:
		n = 16;
		break;
	}
}

static void wait_text(char *out, size_t size, u32 ms)
{
	snprintf(out, size, "%lu:%02lu", (unsigned long)(ms / 60000),
		 (unsigned long)(ms / 1000 % 60));
}

/* a spell: its MP, or how long till it can be cast again */
static void spell_row_of(int k, struct row *r)
{
	const u8 *sr = spell_row(ids[k]);
	u32 wait = spell_wait(ids[k]);
	u16 mp = 0;

	snprintf(r->left, sizeof(r->left), "%s", magic_name(kind, ids[k]));
	if (sr)
		memcpy(&mp, sr + 2, 2);
	if (wait)
		wait_text(r->right, sizeof(r->right), wait);
	else if (mp)
		snprintf(r->right, sizeof(r->right), "%u MP", mp);
	if (wait || mp > zone->mp)
		r->colour = GREY;
}

static void ability_row_of(int k, struct row *r)
{
	u32 wait = kind == ABIL_JOB ? ability_wait(zone, ids[k]) :
		   kind == ABIL_PET ? ability_wait(zone, ids[k] + 512) :
				      0;

	snprintf(r->left, sizeof(r->left), "%s", ability_name(kind, ids[k]));
	if (wait)
		wait_text(r->right, sizeof(r->right), wait);
	if (wait || kind == ABIL_TRAIT ||
	    (kind == ABIL_SKILL && (zone->tp < 1000 || !g_engaged)))
		r->colour = GREY;
}

static void menu_row(int k, struct row *r)
{
	const struct xi_item *it;

	switch (page) {
	case PAGE_TOP:
		snprintf(r->left, sizeof(r->left), "%s", page_name[k + 1]);
		return;
	case PAGE_MAGIC:
		if (kind < 0)
			snprintf(r->left, sizeof(r->left), "%s",
				 magic_name(-1, ids[k]));
		else
			spell_row_of(k, r);
		return;
	case PAGE_ABILITY:
		if (kind < 0)
			snprintf(r->left, sizeof(r->left), "%s",
				 ability_name(-1, ids[k]));
		else
			ability_row_of(k, r);
		return;
	case PAGE_SKILL:
		snprintf(r->left, sizeof(r->left), "%s",
			 ability_name(ABIL_SKILL, ids[k]));
		if (zone->tp < 1000 || !g_engaged)
			r->colour = GREY;
		return;
	case PAGE_ITEMS:
		it = &zone->bag[0][ids[k]];
		snprintf(r->left, sizeof(r->left), "%s", item_name(it->id));
		if (it->count > 1)
			snprintf(r->right, sizeof(r->right), "x%lu",
				 (unsigned long)it->count);
		if (worn_slot(zone, 0, ids[k]) ||
		    it->lock == XI_LOCK_LINKSHELL)
			r->colour = WORN;
		return;
	case PAGE_WORN:
		it = worn_item(zone, k);
		snprintf(r->left, sizeof(r->left), "%-6s%s", g_slot_name[k],
			 it ? item_name(it->id) : "-");
		if (!it)
			r->colour = GREY;
		return;
	}
}

static void enter(int to)
{
	page = to;
	kind = -1;
	count();
	list_move(0, n, PAGE_ROWS, cursor(), first());
}

static void enter_kind(int k)
{
	kind = k;
	count();
	list_move(0, n, PAGE_ROWS, cursor(), first());
}

/* a spell, ability or weapon skill on the target, or on us */
static void use(int action, u16 id, bool on_us)
{
	int us = use_on_us(zone, action, id, g_target, on_us);
	u32 who = us ? zone->login->character : zone->entity[g_target].id;
	u16 index = us ? zone->self_index : (u16)g_target;

	if (action == XI_JOB_ABILITY)
		ability_used(id);
	xi_zone_use(zone, who, index, action, id);
	log_line("use %d %u on %08lx\n", action, id, (unsigned long)who);
}

/* the row k chosen: with A on_us is false, with Y true */
static void choose(int k, bool on_us)
{
	if (page == PAGE_TOP) {
		enter(k + 1);
		return;
	}
	if (choosing_kind()) {
		enter_kind(ids[k]);
		return;
	}
	if (page == PAGE_MAGIC)
		use(XI_MAGIC, ids[k], on_us);
	else if (page == PAGE_SKILL ||
		 (page == PAGE_ABILITY && kind == ABIL_SKILL))
		use(XI_WEAPON_SKILL, ids[k], on_us);
	else if (page == PAGE_ABILITY && kind == ABIL_JOB)
		use(XI_JOB_ABILITY, ids[k], on_us);
	else if (page == PAGE_ABILITY && kind == ABIL_PET)
		use(XI_JOB_ABILITY, ids[k] + 512, on_us);
	/* an item goes on us, or with Y on the target if one of our party */
	else if (page == PAGE_ITEMS)
		item_on(zone, ids[k],
			on_us && g_target >= 0 &&
					target_in_party(zone, g_target) ?
				g_target :
				-1);
}

static void back(void)
{
	if (page == PAGE_TOP)
		open = false;
	else if (in_kind())
		enter_kind(-1);
	else
		enter(PAGE_TOP);
}

/* the entry at the cursor as a cross bar slot; HB_EMPTY for none */
static struct hb_slot menu_slot(int k)
{
	struct hb_slot s = { HB_EMPTY, 0 };

	if (k >= n || choosing_kind() || !zone)
		return s;
	s.id = ids[k];
	if (page == PAGE_MAGIC)
		s.kind = HB_MAGIC;
	else if (page == PAGE_SKILL)
		s.kind = HB_SKILL;
	else if (page == PAGE_ABILITY)
		s.kind = kind == ABIL_JOB   ? HB_ABILITY :
			 kind == ABIL_SKILL ? HB_SKILL :
			 kind == ABIL_PET   ? HB_PET :
					      HB_EMPTY;
	else if (page == PAGE_ITEMS) {
		s.kind = HB_ITEM;
		s.id = zone->bag[0][ids[k]].id;
	}
	return s;
}

uint32_t menu_input(struct xi_zone *z, uint32_t down, uint32_t held,
		    int touch_y)
{
	const uint32_t mine = KEY_A | KEY_B | KEY_X | KEY_Y | KEY_UP |
			      KEY_DOWN | KEY_LEFT | KEY_RIGHT;
	int k, *c;

	zone = z;
	if (down & KEY_X && !menu_open()) {
		open = true;
		tab_show(TAB_MENU);
		enter(PAGE_TOP);
		return down & ~mine;
	}
	if (tab_shown() != TAB_MENU)
		return down;
	count();
	c = cursor();
	if (down & KEY_TOUCH) {
		k = page_row_at(touch_y, n, *first());
		/* a touch picks a row, and a second on it chooses it */
		if (k >= 0 && open && k == *c && (z || page == PAGE_TOP))
			choose(k, false);
		else if (k >= 0)
			*c = k;
		if (k >= 0)
			open = true;
		return down;
	}
	if (!open)
		return down;
	if (held & (KEY_L | KEY_R)) {
		int layer = held & KEY_L ? 1 : 2;
		int slot = crossbar_slot(layer, down);
		struct hb_slot s = menu_slot(*c);

		if (slot < 0 || !s.kind)
			return down;
		crossbar_set(layer, slot, s);
		return down & ~mine;
	}
	if (down & KEY_X) {
		open = false;
		page = PAGE_TOP;
		return down & ~mine;
	}
	list_move(down, n, PAGE_ROWS, c, first());
	if (down & KEY_B)
		back();
	else if (down & (KEY_A | KEY_Y) && *c < n && (z || page == PAGE_TOP))
		choose(*c, down & KEY_Y);
	return down & ~mine;
}

static void stat_line(int row, int col, const char *label, const char *v)
{
	page_text(row, col, label, GREY, false);
	page_text(row, col + 14 - (int)strlen(v), v, WHITE, false);
}

/* Status: our jobs, HP, MP and TP, attack and defence, the 7 stats */
static void draw_status(void)
{
	static const char *const stat[7] = { "STR", "DEX", "VIT", "AGI",
					     "INT", "MND", "CHR" };
	const struct xi_stats *s = &zone->stats;
	char v[24];
	int i;

	snprintf(v, sizeof(v), "%s%u/%s%u", job_name(s->job), s->level,
		 job_name(s->sub_job), s->sub_level);
	page_list("Status", s->level ? v : "", 0, 0, 0, menu_row, NULL,
		  "B back");
	snprintf(v, sizeof(v), "%lu/%ld", (unsigned long)zone->hp,
		 (long)s->hp_max);
	stat_line(TAB_Y + 2, 0, "HP", v);
	snprintf(v, sizeof(v), "%lu/%ld", (unsigned long)zone->mp,
		 (long)s->mp_max);
	stat_line(TAB_Y + 3, 0, "MP", v);
	snprintf(v, sizeof(v), "%lu", (unsigned long)zone->tp);
	stat_line(TAB_Y + 4, 0, "TP", v);
	snprintf(v, sizeof(v), "%d", s->attack);
	stat_line(TAB_Y + 6, 0, "Attack", v);
	snprintf(v, sizeof(v), "%d", s->defence);
	stat_line(TAB_Y + 7, 0, "Defence", v);
	snprintf(v, sizeof(v), "%lu", (unsigned long)zone->bag[0][0].count);
	stat_line(TAB_Y + 9, 0, "Gil", v);
	for (i = 0; i < 7; i++) {
		snprintf(v, sizeof(v), s->bonus[i] ? "%u%+d" : "%u", s->base[i],
			 s->bonus[i]);
		stat_line(TAB_Y + 2 + i, 17, stat[i], v);
	}
}

static const char *keys_of(void)
{
	if (page == PAGE_TOP)
		return "A choose  B close";
	if (page == PAGE_ITEMS)
		return "A use  Y on target  B back";
	if (page == PAGE_WORN || (page == PAGE_ABILITY && kind == ABIL_TRAIT))
		return "B back";
	if (choosing_kind())
		return "A choose  B back";
	return "A on target  Y on you  B back";
}

void menu_draw(void)
{
	char title[32], corner[24] = "";

	if (!open) {
		page_list("Menu", NULL, PAGES - 1, -1, 0, menu_row, NULL,
			  "X or a touch opens");
		return;
	}
	if (page != PAGE_TOP && !zone) {
		page_list(page_name[page], NULL, 0, 0, 0, menu_row,
			  "Not signed in.", "B back");
		return;
	}
	if (page == PAGE_STATUS) {
		draw_status();
		return;
	}
	count();
	snprintf(title, sizeof(title), "%s",
		 page == PAGE_MAGIC && kind >= 0   ? magic_kind_name[kind] :
		 page == PAGE_ABILITY && kind >= 0 ? ability_kind_name[kind] :
						     page_name[page]);
	if (page == PAGE_ITEMS)
		snprintf(corner, sizeof(corner), "%d/%d", n,
			 zone->bag_size[0] ? zone->bag_size[0] - 1 : 80);
	else if (page != PAGE_TOP && page != PAGE_WORN)
		snprintf(corner, sizeof(corner), "MP %lu TP %lu",
			 (unsigned long)zone->mp, (unsigned long)zone->tp);
	page_list(title, corner, n, *cursor(), *first(), menu_row, "None known.",
		  keys_of());
}
