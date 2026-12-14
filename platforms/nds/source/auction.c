/* SPDX-License-Identifier: MIT */
/*
 * The pages are the 3DS's (3ds/menus.c). The zone server does the
 * buying and selling; what is on sale and the last sales come from the
 * search server, which keeps the whole client waiting while it answers.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <nds.h>

#include "../../3ds/ahcats.h"
#include "../../3ds/battletext.h"
#include "../../3ds/chatlog.h"
#include "../../3ds/items.h"
#include "../../3ds/names.h"
#include "../../3ds/target.h"
#include "ask.h"
#include "auction.h"
#include "page.h"
#include "sound.h"
#include "ui_tabs.h"

#define GREY 0x9090A0FFu

/* a category's items at most, kept only while it is open */
#define ITEMS 400
#define SOLD 10
/* the search server's count of stacks for an item that does not stack */
#define NO_STACKS 0xFFFFFFFFu

enum view { TOP, GROUPS, CATS, ITEMS_LIST, ITEM, SELL, SALES, VIEWS };
enum search { NO_SEARCH, FIND_ITEMS, FIND_SOLD };

static struct xi_zone *zone;
static enum view view;
/* each view's cursor and top row, kept for going back */
static int at[VIEWS], top[VIEWS];
static int group, cat;
static struct xi_ah_item *items;
static int nitems;
static struct xi_ah_sold sold[SOLD];
static int nsold;
/* the search to run, and how many frames until it is */
static enum search search;
static int pending;
/* a stack's sales and bids, not one item's */
static bool stack;
/* the command the server has not answered, and what it was about */
static int waiting;
static uint32_t price;
static uint16_t item;
static int sell_slot;
/* the fee is known: A sells */
static bool sure;
/* the last answer, on the keys line */
static const char *note;

static struct {
	uint32_t opens, results, sales;
} seen;

static int goods(uint8_t *slots)
{
	int i, n = 0;

	for (i = 1; i < XI_BAG_SLOTS; i++)
		if (zone->bag[0][i].id && zone->bag[0][i].count &&
		    !worn_slot(zone, 0, i))
			slots[n++] = (uint8_t)i;
	return n;
}

static int rows(void)
{
	uint8_t slots[XI_BAG_SLOTS];

	switch (view) {
	case TOP:
		return 3;
	case GROUPS:
		return NGROUPS;
	case CATS:
		return ah_groups[group].n;
	case ITEMS_LIST:
		return nitems;
	case ITEM:
		return nsold;
	case SELL:
		return goods(slots);
	default:
		return XI_SALE_SLOTS;
	}
}

static void go(enum view to)
{
	view = to;
	at[to] = top[to] = 0;
	note = NULL;
}

static void find(enum search what)
{
	search = what;
	pending = 2;
}

static void find_items(void)
{
	go(ITEMS_LIST);
	nitems = 0;
	find(FIND_ITEMS);
}

static void find_sold(void)
{
	nsold = 0;
	find(FIND_SOLD);
}

static void run_search(void)
{
	static char err[64];
	int n;

	if (search == FIND_ITEMS) {
		if (!items)
			items = malloc(ITEMS * sizeof(*items));
		n = items ? xi_search_ah_items(zone->login,
					       ah_groups[group].cat[cat].id,
					       items, ITEMS, err, sizeof(err)) :
			    0;
		nitems = n > 0 ? n : 0;
		log_line("auction: category %u, %d items\n",
			 ah_groups[group].cat[cat].id, n);
	} else {
		n = xi_search_ah_sold(zone->login, item, stack, sold, SOLD, err,
				      sizeof(err));
		nsold = n > 0 ? n : 0;
		log_line("auction: item %u, %d sales\n", item, n);
	}
	if (n < 0)
		note = err;
	search = NO_SEARCH;
	g_tab_dirty = 1;
}

static int free_sale(void)
{
	int i;

	for (i = 0; i < XI_SALE_SLOTS; i++)
		if (!zone->auc.sale[i].stat)
			return i;
	return -1;
}

/* what an answer of the auction house's means */
static void answered(void)
{
	char line[96];
	int result = zone->auc.result, command = zone->auc.command;

	log_line("auction: command %02X result %u\n", command, result);
	/* a sale taken back is answered as 0x0C whichever was asked */
	if (command != waiting && command != XI_AUC_CANCEL)
		return;
	waiting = 0;
	switch (command) {
	case XI_AUC_ASK_FEE:
		if (result == 1)
			sure = true;
		else
			note = "That cannot be sold here.";
		break;
	case XI_AUC_SELL:
		note = result == 1 ? "Put up for sale." :
				     "Not put up: fee, stack or 7 up.";
		break;
	case XI_AUC_BID:
		if (result == 1) {
			snprintf(line, sizeof(line),
				 "You bought %s for %lu gil.", item_name(item),
				 (unsigned long)price);
			chat_line(0, line);
			note = "Bought.";
		} else {
			note = result == 0xC5 ?
				       "None that cheap, or no gil." :
			       result == 0xE5 ?
				       "Bags full, or a rare one held." :
				       "You cannot bid now.";
		}
		break;
	case XI_AUC_CANCEL:
		note = result ? "Bags full: it stays on sale." : "Taken back.";
		break;
	case XI_AUC_SALES:
		if (result == 246)
			note = "Try again in a little while.";
		break;
	}
}

bool auction_poll(struct xi_zone *z)
{
	bool opened = false;

	zone = z;
	if (z->auc.opens != seen.opens) {
		seen.opens = z->auc.opens;
		log_line("auction: open\n");
		memset(z->auc.sale, 0, sizeof(z->auc.sale));
		xi_zone_auction(z, XI_AUC_OPEN, -1, 0, 0, 0, 0);
		waiting = 0;
		sure = false;
		search = NO_SEARCH;
		go(TOP);
		opened = true;
	}
	if (z->auc.results != seen.results) {
		seen.results = z->auc.results;
		answered();
		g_tab_dirty = 1;
	}
	if (z->auc.sales != seen.sales) {
		seen.sales = z->auc.sales;
		g_tab_dirty = 1;
	}
	if (search && !--pending)
		run_search();
	return opened;
}

void auction_close(void)
{
	free(items);
	items = NULL;
	nitems = 0;
	search = NO_SEARCH;
	waiting = 0;
	sure = false;
	ask_close();
}

/* the price typed: a bid, or what our item is to fetch */
static void take_price(void)
{
	price = (uint32_t)strtoul(ask_text(), NULL, 10);
	if (!price)
		return;
	if (view == ITEM) {
		waiting = XI_AUC_BID;
		log_line("auction: bid %lu on %u\n", (unsigned long)price,
			 item);
		xi_zone_auction(zone, XI_AUC_BID, 0, price, item, 0, stack);
	} else {
		waiting = XI_AUC_ASK_FEE;
		xi_zone_auction(zone, XI_AUC_ASK_FEE, -1, price, item,
				(uint8_t)sell_slot, stack);
	}
}

static void pick(void)
{
	uint8_t slots[XI_BAG_SLOTS];
	int k = at[view];

	switch (view) {
	case TOP:
		if (k == 0) {
			go(GROUPS);
		} else if (k == 1) {
			stack = false;
			go(SELL);
		} else {
			go(SALES);
			xi_zone_auction(zone, XI_AUC_SALES, -1, 0, 0, 0, 0);
		}
		break;
	case GROUPS:
		group = k;
		cat = 0;
		if (ah_groups[k].n == 1)
			find_items();
		else
			go(CATS);
		break;
	case CATS:
		cat = k;
		find_items();
		break;
	case ITEMS_LIST:
		if (!nitems)
			break;
		stack = false;
		item = items[k].item;
		go(ITEM);
		find_sold();
		break;
	case ITEM:
		ask_open(stack ? "Bid for a stack" : "Bid for one", true);
		break;
	case SELL:
		if (k >= goods(slots))
			break;
		sell_slot = slots[k];
		item = zone->bag[0][sell_slot].id;
		if (free_sale() < 0)
			note = "All seven sale slots are used.";
		else
			ask_open("Your asking price", true);
		break;
	default:
		if (!zone->auc.sale[k].stat)
			break;
		waiting = XI_AUC_CANCEL;
		log_line("auction: take back slot %d\n", k);
		xi_zone_auction(zone, XI_AUC_CANCEL, k, 0, 0, 0, 0);
		break;
	}
}

/* the view B goes back to */
static enum view behind(void)
{
	switch (view) {
	case CATS:
		return GROUPS;
	case ITEMS_LIST:
		return ah_groups[group].n == 1 ? GROUPS : CATS;
	case ITEM:
		return ITEMS_LIST;
	default:
		return TOP;
	}
}

/* the fee is shown: A puts the item up */
static void confirm(uint32_t down)
{
	int slot = free_sale();

	if (down & KEY_A) {
		log_line("auction: sell %u for %lu\n", item,
			 (unsigned long)price);
		waiting = XI_AUC_SELL;
		xi_zone_auction(zone, XI_AUC_SELL, slot < 0 ? 0 : slot, price,
				item, (uint8_t)sell_slot, stack);
	}
	if (down & (KEY_A | KEY_B))
		sure = false;
}

bool auction_input(uint32_t down, int touch_x, int touch_y)
{
	int k, n;

	if (ask_typing()) {
		if (ask_input(down, touch_x, touch_y) == ASK_SENT)
			take_price();
		return true;
	}
	if (sure) {
		confirm(down);
		return true;
	}
	/* B gives up on an answer that does not come */
	if (waiting && !(down & KEY_B))
		return true;
	if (down)
		note = NULL;
	n = rows();
	if (down & KEY_TOUCH) {
		k = page_row_at(touch_y, n, top[view]);
		if (k >= 0 && k == at[view])
			down |= KEY_A;
		else if (k >= 0)
			at[view] = k;
	}
	list_move(down & (KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT), n,
		  PAGE_ROWS, &at[view], &top[view]);
	if (down & KEY_Y && (view == SELL || (view == ITEM && nitems))) {
		stack = !stack;
		if (view == ITEM)
			find_sold();
	}
	/* an item with no sales listed can still be bid on */
	if (down & KEY_A && (n || view == ITEM))
		pick();
	if (down & KEY_B) {
		waiting = 0;
		search = NO_SEARCH;
		if (view == TOP) {
			auction_close();
			return false;
		}
		view = behind();
		if (view == CATS || view == GROUPS) {
			free(items);
			items = NULL;
			nitems = 0;
		}
	}
	return true;
}

static const char *const top_name[] = { "Buy", "Sell", "Sales status" };

static void auction_row(int k, struct row *r)
{
	uint8_t slots[XI_BAG_SLOTS];
	const struct xi_sale *s;
	const struct xi_item *it;
	struct tm *t;
	time_t when;

	switch (view) {
	case TOP:
		snprintf(r->left, sizeof(r->left), "%s", top_name[k]);
		break;
	case GROUPS:
		snprintf(r->left, sizeof(r->left), "%s", ah_groups[k].name);
		break;
	case CATS:
		snprintf(r->left, sizeof(r->left), "%s",
			 ah_groups[group].cat[k].name);
		break;
	case ITEMS_LIST:
		snprintf(r->left, sizeof(r->left), "%s",
			 item_name(items[k].item));
		if (items[k].stacks == NO_STACKS)
			snprintf(r->right, sizeof(r->right), "%lu",
				 (unsigned long)items[k].singles);
		else
			snprintf(r->right, sizeof(r->right), "%lu/%lu",
				 (unsigned long)items[k].singles,
				 (unsigned long)items[k].stacks);
		if (!items[k].singles &&
		    (!items[k].stacks || items[k].stacks == NO_STACKS))
			r->colour = GREY;
		break;
	case ITEM:
		when = (time_t)sold[k].date;
		t = gmtime(&when);
		snprintf(r->left, sizeof(r->left), "%02d/%02d %s",
			 t ? t->tm_mon + 1 : 0, t ? t->tm_mday : 0,
			 sold[k].buyer);
		snprintf(r->right, sizeof(r->right), "%lu",
			 (unsigned long)sold[k].price);
		break;
	case SELL:
		if (k >= goods(slots))
			break;
		it = &zone->bag[0][slots[k]];
		snprintf(r->left, sizeof(r->left), "%s", item_name(it->id));
		if (it->count > 1)
			snprintf(r->right, sizeof(r->right), "x%lu",
				 (unsigned long)it->count);
		break;
	default:
		s = &zone->auc.sale[k];
		if (!s->stat) {
			snprintf(r->left, sizeof(r->left), "(empty)");
			r->colour = GREY;
			break;
		}
		snprintf(r->left, sizeof(r->left), "%s%s", item_name(s->item),
			 s->count != 1 ? " (stack)" : "");
		snprintf(r->right, sizeof(r->right), "%lu",
			 (unsigned long)s->price);
		break;
	}
}

static const char *title(void)
{
	switch (view) {
	case GROUPS:
		return "Buy";
	case CATS:
		return ah_groups[group].name;
	case ITEMS_LIST:
		return ah_groups[group].cat[cat].name;
	case ITEM:
		return item_name(item);
	case SELL:
		return "Sell";
	case SALES:
		return "Sales status";
	default:
		return "Auction House";
	}
}

static const char *keys(void)
{
	static char line[64];

	if (sure) {
		snprintf(line, sizeof(line), "Fee %lu, sell for %lu? A/B",
			 (unsigned long)zone->auc.fee, (unsigned long)price);
		return line;
	}
	if (waiting)
		return "Waiting...  B back";
	if (note)
		return note;
	switch (view) {
	case ITEMS_LIST:
		return "Singles/stacks. A sales  B back";
	case ITEM:
		return stack ? "A bid on a stack Y one B back" :
			       "A bid on one  Y stack  B back";
	case SELL:
		return stack ? "A sell the stack Y one B back" :
			       "A sell one  Y stack  B back";
	case SALES:
		return "A take back  B back";
	case TOP:
		return "A choose  B leave";
	default:
		return "A choose  B back";
	}
}

void auction_draw(void)
{
	char gil[24];
	const char *empty = "Nothing to sell.";

	snprintf(gil, sizeof(gil), "%lu gil",
		 (unsigned long)zone->bag[0][0].count);
	if (search)
		empty = "Searching...";
	else if (view == ITEMS_LIST)
		empty = "Nothing in this category.";
	else if (view == ITEM)
		empty = "No sales yet.";
	page_list(title(), gil, rows(), at[view], top[view], auction_row, empty,
		  keys());
}
