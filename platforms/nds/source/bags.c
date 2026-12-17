/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>

#include <nds.h>

#include "craft.h"
#include "describe.h"
#include "../../3ds/items.h"
#include "bags.h"
#include "page.h"
#include "sound.h"
#include "ui_tabs.h"

#define WHITE 0xFFFFFFFFu
#define GREY 0x9090A0FFu
#define WORN 0xA0D8FFFFu
#define INVENTORY 0

enum view {
	SHUT,
	LIST,
	/* what to do with the item chosen: a bag to move it to, or drop */
	ACTIONS,
	DROP,
};

/* the server's containers; 3 is the temporary items, not a bag of ours */
static const char *const bag_name[XI_BAGS] = {
	"Inventory",	  "Mog Safe",	 "Storage",	   "",
	"Mog Locker",	  "Mog Satchel", "Mog Sack",	   "Mog Case",
	"Mog Wardrobe",	  "Mog Safe 2",	 "Mog Wardrobe 2", "Mog Wardrobe 3",
	"Mog Wardrobe 4",
};

static struct xi_zone *zone;
static enum view view;
static int bag, at, top;
/* the slots that hold an item, of the bag shown */
static u8 slots[XI_BAG_SLOTS];
static int nslots;
/* the item chosen: its slot and id, to notice when the server takes it */
static int chosen;
static u16 chosen_id;
/* the bags it may go to; the row after them throws it away */
static u8 dest[XI_BAGS];
static int ndest, act_at, act_top, last_dest = 1;
static u32 count;
/* opened from the Items page: it adds using and sorting, and B leaves */
static bool direct;
static int use_target;

enum act_kind { ACT_USE, ACT_TARGET, ACT_MOVE, ACT_DROP, ACT_SORT };

/* whether bag b is ours and the server lets us into it from here */
static bool reachable(int b)
{
	if (b == INVENTORY)
		return true;
	if (!bag_name[b][0] || zone->bag_size[b] <= 1)
		return false;
	/* the Safes, the Storage and the Locker */
	if (b == 1 || b == 2 || b == 4 || b == 9)
		return zone->in_mog_house && !zone->mog_host;
	return true;
}

static void list(void)
{
	int i;

	if (!reachable(bag))
		bag = INVENTORY;
	nslots = 0;
	/* the inventory's first slot is the gil */
	for (i = bag == INVENTORY; i < XI_BAG_SLOTS; i++)
		if (zone->bag[bag][i].id && zone->bag[bag][i].count)
			slots[nslots++] = (u8)i;
	if (at >= nslots)
		at = nslots ? nslots - 1 : 0;
	list_move(0, nslots, PAGE_ROWS, &at, &top);
}

/* a bag's size counts one more than its slots */
static int room(int b)
{
	return zone->bag_size[b] ? zone->bag_size[b] - 1 : 0;
}

static int bag_free(int b)
{
	int i, n = room(b);

	for (i = 1; i < XI_BAG_SLOTS; i++)
		if (zone->bag[b][i].id && zone->bag[b][i].count)
			n--;
	return n < 0 ? 0 : n;
}

/* the server moves and drops nothing that is worn */
static bool held_fast(int slot)
{
	return worn_slot(zone, bag, slot) ||
	       zone->bag[bag][slot].lock == XI_LOCK_LINKSHELL;
}

/* a full bag takes nothing, and a Wardrobe only gear */
static bool takes(int b)
{
	u16 races, level;
	u32 jobs;

	if (!bag_free(b))
		return false;
	if (b != 8 && b < 10)
		return true;
	return gear_slots(chosen_id, &races, &level, &jobs) != 0;
}

static bool is_gear(u16 id)
{
	u16 races, level;
	u32 jobs;

	/* 513 to 515 are the linkshell and its pearls, worn like gear */
	return (id >= 513 && id <= 515) ||
	       gear_slots(id, &races, &level, &jobs) != 0;
}

/* what row k of the actions does; *to is the bag of a move */
static enum act_kind act_at_row(int k, int *to)
{
	if (direct) {
		if (!k--)
			return ACT_USE;
		if (use_target >= 0 && !is_gear(chosen_id) && !k--)
			return ACT_TARGET;
	}
	if (!held_fast(chosen)) {
		if (k < ndest) {
			*to = dest[k];
			return ACT_MOVE;
		}
		if (k == ndest)
			return ACT_DROP;
	}
	return ACT_SORT;
}

static int act_rows(void)
{
	int n = held_fast(chosen) ? 0 : ndest + 1;

	if (direct)
		n += 2 + (use_target >= 0 && !is_gear(chosen_id));
	return n;
}

static void act_open(int slot)
{
	int b;

	chosen = slot;
	chosen_id = zone->bag[bag][chosen].id;
	ndest = 0;
	act_at = act_top = 0;
	for (b = 0; b < XI_BAGS; b++)
		if (b != bag && reachable(b)) {
			if (b == last_dest && !direct)
				act_at = ndest;
			dest[ndest++] = (u8)b;
		}
	list_move(0, act_rows(), PAGE_ROWS, &act_at, &act_top);
	view = ACTIONS;
}

/* the next bag we can reach, step 1 or -1 */
static void turn(int step)
{
	do
		bag = (bag + step + XI_BAGS) % XI_BAGS;
	while (!reachable(bag));
	at = top = 0;
	list();
	sound_play(SOUND_MOVE);
}

void bags_open(struct xi_zone *z, int row)
{
	zone = z;
	view = LIST;
	direct = false;
	bag = INVENTORY;
	at = row;
	top = 0;
	list();
}

void bags_act(struct xi_zone *z, int slot, int target)
{
	zone = z;
	direct = true;
	use_target = target;
	bag = INVENTORY;
	at = top = 0;
	list();
	act_open(slot);
}

/* back from an action or its question */
static void leave(void)
{
	view = direct ? SHUT : LIST;
}

/* the item used on us or the target, or worn, as A and Y do on Items */
static void use_item(bool on_target)
{
	view = SHUT;
	if (!on_target && item_wear(zone, chosen))
		return;
	if (!on_target && craft_crystal(chosen_id))
		craft_open(zone, chosen);
	else
		item_on(zone, chosen, on_target ? use_target : -1);
}

bool bags_shown(void)
{
	return view != SHUT;
}

void bags_close(void)
{
	view = SHUT;
}

static void act(int k)
{
	const struct xi_item *it = &zone->bag[bag][chosen];
	int to = 0;

	switch (act_at_row(k, &to)) {
	case ACT_USE:
		use_item(false);
		break;
	case ACT_TARGET:
		use_item(true);
		break;
	case ACT_DROP:
		count = it->count;
		view = DROP;
		break;
	case ACT_SORT:
		xi_zone_sort(zone, bag);
		log_line("sort bag %d\n", bag);
		leave();
		break;
	case ACT_MOVE:
		if (!takes(to))
			break;
		last_dest = to;
		xi_zone_move(zone, it->count, (u8)bag, (u8)chosen, (u8)to,
			     XI_ANY_SLOT);
		log_line("move bag %d slot %d to bag %d\n", bag, chosen, to);
		leave();
		break;
	}
}

static void drop_input(u32 down)
{
	const struct xi_item *it = &zone->bag[bag][chosen];

	if (down & (KEY_RIGHT | KEY_UP) && count < it->count)
		count += count_step(count, 1);
	if (down & (KEY_LEFT | KEY_DOWN) && count > 1)
		count -= count_step(count, 0);
	if (count > it->count)
		count = it->count;
	if (down & KEY_A) {
		xi_zone_drop(zone, (u8)bag, (u8)chosen, count);
		log_line("drop %lu of %u from bag %d slot %d\n",
			 (unsigned long)count, it->id, bag, chosen);
		sound_play(SOUND_CONFIRM);
		leave();
	} else if (down & KEY_B) {
		sound_play(SOUND_CANCEL);
		view = ACTIONS;
	}
}

/* a touch picks a row, and a second on it chooses it */
static bool touched(int touch_y, int n, int *c, int first)
{
	int k = page_row_at(touch_y, n, first);

	if (k < 0)
		return false;
	if (k == *c)
		return true;
	sound_play(SOUND_MOVE);
	*c = k;
	return false;
}

void bags_input(struct xi_zone *z, uint32_t down, int touch_y)
{
	int *c, *first, n, was;
	bool choose;

	zone = z;
	if (!zone || view == SHUT) {
		bags_close();
		return;
	}
	list();
	/* the item went, so its page does too */
	if (view != LIST && zone->bag[bag][chosen].id != chosen_id) {
		leave();
		return;
	}
	if (view == DROP) {
		drop_input(down);
		return;
	}
	if (down & KEY_B) {
		sound_play(SOUND_CANCEL);
		view = view == ACTIONS && !direct ? LIST : SHUT;
		return;
	}
	if (view == LIST) {
		if (down & (KEY_LEFT | KEY_RIGHT)) {
			turn(down & KEY_LEFT ? -1 : 1);
			return;
		}
		/* the title touched is the next bag */
		if (down & KEY_TOUCH && touch_y / 8 == TAB_Y) {
			turn(1);
			return;
		}
		if (down & KEY_Y) {
			xi_zone_sort(zone, bag);
			log_line("sort bag %d\n", bag);
			sound_play(SOUND_CONFIRM);
			return;
		}
	}
	c = view == LIST ? &at : &act_at;
	first = view == LIST ? &top : &act_top;
	n = view == LIST ? nslots : act_rows();
	choose = down & KEY_A;
	if (down & KEY_TOUCH)
		choose = touched(touch_y, n, c, *first);
	was = *c;
	list_move(down, n, PAGE_ROWS, c, first);
	if (*c != was)
		sound_play(SOUND_MOVE);
	if (!choose || *c >= n)
		return;
	sound_play(SOUND_CONFIRM);
	if (view == LIST)
		act_open(slots[at]);
	else
		act(*c);
}

static void item_row(int k, struct row *r)
{
	const struct xi_item *it = &zone->bag[bag][slots[k]];

	snprintf(r->left, sizeof(r->left), "%s", item_name(it->id));
	if (it->count > 1)
		snprintf(r->right, sizeof(r->right), "x%lu",
			 (unsigned long)it->count);
	r->colour = held_fast(slots[k]) ? WORN : WHITE;
}

static const char *use_name(void)
{
	if (is_gear(chosen_id))
		return held_fast(chosen) ? "Take off" : "Wear";
	return craft_crystal(chosen_id) ? "Synthesise" : "Use";
}

static void act_row(int k, struct row *r)
{
	int to = 0;

	switch (act_at_row(k, &to)) {
	case ACT_USE:
		snprintf(r->left, sizeof(r->left), "%s", use_name());
		break;
	case ACT_TARGET:
		snprintf(r->left, sizeof(r->left), "Use on target");
		break;
	case ACT_DROP:
		snprintf(r->left, sizeof(r->left), "Throw away");
		break;
	case ACT_SORT:
		snprintf(r->left, sizeof(r->left), "Sort items");
		break;
	case ACT_MOVE:
		snprintf(r->left, sizeof(r->left), "To %s", bag_name[to]);
		snprintf(r->right, sizeof(r->right), "%d free", bag_free(to));
		r->colour = takes(to) ? WHITE : GREY;
		break;
	}
}

static void draw_drop(void)
{
	char ask[64];

	page_window(item_name(chosen_id), bag_name[bag]);
	snprintf(ask, sizeof(ask), "Throw away %lu of %lu?",
		 (unsigned long)count,
		 (unsigned long)zone->bag[bag][chosen].count);
	page_wrap(TAB_Y + 3, 3, 0, ask, WHITE);
	page_keys("Left/Right how many  A yes  B no");
}

void bags_draw(struct xi_zone *z)
{
	char corner[16], title[64];

	zone = z;
	if (!zone || view == SHUT)
		return;
	list();
	if (view != LIST && zone->bag[bag][chosen].id != chosen_id) {
		leave();
		if (view == SHUT)
			return;
	}
	if (view == LIST) {
		snprintf(corner, sizeof(corner), "%d/%d", nslots, room(bag));
		if (nslots)
			describe_item(zone->bag[bag][slots[at]].id);
		page_list(bag_name[bag], corner, nslots, at, top, item_row,
			  "Empty.",
			  "A move or drop  Y sort  Left/Right bag  B back");
	} else if (view == ACTIONS) {
		snprintf(title, sizeof(title), "%s", item_name(chosen_id));
		if (!act_rows())
			page_list(title, "", 0, 0, 0, act_row,
				  "Worn: take it off first.", "B back");
		else
			page_list(title, "", act_rows(), act_at, act_top,
				  act_row, NULL, "A choose  B back");
	} else {
		draw_drop();
	}
}
