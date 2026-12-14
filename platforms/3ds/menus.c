/*
 * The auction house and the server's custom menus, as list pages.
 *
 * The auction house is the zone's (0x04C, 0x04E: opening it, our sales,
 * the fee, selling, bidding) and the search server's (what is on sale in
 * a category, an item's last sales). Its categories are LandSandBoat's
 * item_basic aH numbers, in the game's tree of them.
 *
 * A custom menu is a chat line the server sends, answered by a tell.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ahcats.h"
#include "menus.h"
#include "page.h"

#define TALK_LOG_MS 5000
#define AH_ITEMS 400
#define AH_SOLD 10
/* the search server's count of stacks for an item that does not stack */
#define NO_STACKS 0xFFFFFFFFu

enum { M_SHUT, M_CUSTOM, M_AUCTION };

/* the auction house's pages */
enum {
	AUC_TOP, /* buy, sell, our sales */
	AUC_GROUPS, /* weapons, armor, ... */
	AUC_CATS, /* a group's categories */
	AUC_ITEMS, /* a category's items */
	AUC_ITEM, /* an item's last sales: bid from here */
	AUC_SELL, /* the inventory: an item to put up */
	AUC_SALES, /* our goods on sale */
};

static const char *const top_rows[] = { "Buy", "Sell", "Sales status" };

static struct xi_zone *g_z;
static const struct xi_login *g_l;
static int g_open;
static int g_page;
/* each page's cursor and top row, kept for going back */
static int g_at[AUC_SALES + 1], g_top[AUC_SALES + 1];
static int g_group, g_cat;
static struct xi_ah_item g_items[AH_ITEMS];
static int g_nitems;
static struct xi_ah_sold g_sold[AH_SOLD];
static int g_nsold;
static int g_stack; /* a stack's sales and bids, not one item's */
static u8 g_sell_slot[XI_BAG_SLOTS];
static int g_nsell;
/* waiting on the server: the command asked, and what it was about */
static int g_waiting;
static u32 g_ask_price;
static u16 g_ask_item;
static u8 g_ask_slot;
static int g_confirm; /* the fee known: A sells */
static char g_note[64]; /* the last answer, on the keys line */

static u32 g_menus, g_opens, g_results, g_sales;
static u32 g_unread;
static u64 g_talk_ms;
static u16 g_logged_zone;
static u8 g_logged[512 / 8];

void menus_talked(void)
{
	g_talk_ms = osGetTime();
}

/* the messages no reader took: each type once a zone, all after a talk */
static void log_unread(const struct xi_zone *z)
{
	int talking = osGetTime() - g_talk_ms < TALK_LOG_MS;

	if (z->zone != g_logged_zone) {
		g_logged_zone = z->zone;
		memset(g_logged, 0, sizeof(g_logged));
	}
	if (z->nunhandled - g_unread > XI_UNHANDLED)
		g_unread = z->nunhandled - XI_UNHANDLED;
	for (; g_unread != z->nunhandled; ++g_unread) {
		u16 type = z->unhandled[g_unread % XI_UNHANDLED].type & 0x1FF;
		u16 size = z->unhandled[g_unread % XI_UNHANDLED].size;
		u8 bit = (u8)(1 << (type & 7));

		if (!talking && g_logged[type >> 3] & bit)
			continue;
		g_logged[type >> 3] |= bit;
		log_line("not read: %03X, %u bytes%s\n", type, size,
			 talking ? ", after a talk" : "");
	}
}

static const struct ah_cat *cat(void)
{
	return &ah_groups[g_group].cat[g_cat];
}

static void sell_list(void)
{
	g_nsell = 0;
	for (int i = 1; i < XI_BAG_SLOTS; ++i)
		if (g_z->bag[0][i].id && g_z->bag[0][i].count)
			g_sell_slot[g_nsell++] = (u8)i;
}

/* 1 when the item whose sales show is sold in stacks too */
static int item_stacks(void)
{
	return g_nitems && g_items[g_at[AUC_ITEMS]].stacks != NO_STACKS;
}

static int rows(void)
{
	switch (g_page) {
	case AUC_TOP:
		return 3;
	case AUC_GROUPS:
		return NGROUPS;
	case AUC_CATS:
		return ah_groups[g_group].n;
	case AUC_ITEMS:
		return g_nitems;
	case AUC_ITEM:
		return g_nsold;
	case AUC_SELL:
		return g_nsell;
	default:
		return XI_SALE_SLOTS;
	}
}

static void custom_row(int k, struct row *r)
{
	snprintf(r->left, sizeof(r->left), "%s", g_z->menu_option[k]);
}

static void auction_row(int k, struct row *r)
{
	const struct xi_sale *s;
	struct tm *t;
	time_t when;

	switch (g_page) {
	case AUC_TOP:
		snprintf(r->left, sizeof(r->left), "%s", top_rows[k]);
		return;
	case AUC_GROUPS:
		snprintf(r->left, sizeof(r->left), "%s", ah_groups[k].name);
		return;
	case AUC_CATS:
		snprintf(r->left, sizeof(r->left), "%s",
			 ah_groups[g_group].cat[k].name);
		return;
	case AUC_ITEMS:
		snprintf(r->left, sizeof(r->left), "%s",
			 item_name(g_items[k].item));
		r->icon = g_items[k].item;
		if (g_items[k].stacks == NO_STACKS)
			snprintf(r->right, sizeof(r->right), "%lu",
				 (unsigned long)g_items[k].singles);
		else
			snprintf(r->right, sizeof(r->right), "%lu / %lu",
				 (unsigned long)g_items[k].singles,
				 (unsigned long)g_items[k].stacks);
		if (!g_items[k].singles &&
		    (!g_items[k].stacks || g_items[k].stacks == NO_STACKS))
			r->colour = 0x9090A0FFu;
		return;
	case AUC_ITEM:
		when = (time_t)g_sold[k].date;
		t = gmtime(&when);
		snprintf(r->left, sizeof(r->left), "%02d/%02d %s",
			 t ? t->tm_mon + 1 : 0, t ? t->tm_mday : 0,
			 g_sold[k].buyer);
		snprintf(r->right, sizeof(r->right), "%lu gil",
			 (unsigned long)g_sold[k].price);
		return;
	case AUC_SELL:
		snprintf(r->left, sizeof(r->left), "%s",
			 item_name(g_z->bag[0][g_sell_slot[k]].id));
		r->icon = g_z->bag[0][g_sell_slot[k]].id;
		if (g_z->bag[0][g_sell_slot[k]].count > 1)
			snprintf(r->right, sizeof(r->right), "%lu",
				 (unsigned long)g_z->bag[0][g_sell_slot[k]]
					 .count);
		return;
	default:
		s = &g_z->auc.sale[k];
		if (!s->stat) {
			snprintf(r->left, sizeof(r->left), "(empty)");
			r->colour = 0x9090A0FFu;
			return;
		}
		snprintf(r->left, sizeof(r->left), "%s%s", item_name(s->item),
			 s->count != 1 ? " (stack)" : "");
		r->icon = s->item;
		snprintf(r->right, sizeof(r->right), "%lu gil",
			 (unsigned long)s->price);
	}
}

static const char *title(char *buf, size_t n)
{
	switch (g_page) {
	case AUC_GROUPS:
		return "Buy";
	case AUC_CATS:
		return ah_groups[g_group].name;
	case AUC_ITEMS:
		return cat()->name;
	case AUC_ITEM:
		snprintf(buf, n, "%s",
			 item_name(g_items[g_at[AUC_ITEMS]].item));
		return buf;
	case AUC_SELL:
		return "Sell";
	case AUC_SALES:
		return "Sales status";
	default:
		return "Auction House";
	}
}

static int searching(void);

static const char *keys(char *buf, size_t n)
{
	if (g_confirm)
		snprintf(buf, n, "Fee %lu gil. Sell for %lu?  A: yes  B: no",
			 (unsigned long)g_z->auc.fee,
			 (unsigned long)g_ask_price);
	else if (g_waiting)
		snprintf(buf, n, "Waiting for the auction house...");
	else if (g_note[0])
		snprintf(buf, n, "%s", g_note);
	else if (searching() && (g_page == AUC_ITEMS || g_page == AUC_ITEM))
		snprintf(buf, n, "Searching...  B: back");
	else if (g_page == AUC_ITEM && !item_stacks())
		snprintf(buf, n, "A: bid  B: back");
	else if (g_page == AUC_ITEM)
		snprintf(buf, n, "A: bid on %s  Y: %s  B: back",
			 g_stack ? "a stack" : "one",
			 g_stack ? "one" : "stack");
	else if (g_page == AUC_SELL)
		snprintf(buf, n, "A: sell %s  Y: %s  B: back",
			 g_stack ? "the stack" : "one",
			 g_stack ? "one" : "stack");
	else if (g_page == AUC_SALES)
		snprintf(buf, n, "A: take back  B: back");
	else if (g_page == AUC_ITEMS)
		snprintf(buf, n, "One / stacks on sale.  A: sales  B: back");
	else
		snprintf(buf, n, "A: choose  B: %s",
			 g_page == AUC_TOP ? "leave" : "back");
	return buf;
}

void menus_draw(void)
{
	char t[64], k[80], gil[24];

	if (g_open == M_CUSTOM) {
		page_list(g_z->menu_title[0] ? g_z->menu_title : "Menu", "",
			  g_z->nmenu_options, g_at[0], g_top[0], custom_row,
			  "Nothing to choose.", "A: choose  B: cancel");
		return;
	}
	if (g_open != M_AUCTION)
		return;
	snprintf(gil, sizeof(gil), "%lu gil",
		 (unsigned long)g_z->bag[0][0].count);
	page_list(title(t, sizeof(t)), gil, rows(), g_at[g_page], g_top[g_page],
		  auction_row,
		  searching() && (g_page == AUC_ITEMS || g_page == AUC_ITEM) ?
			  "Searching..." :
		  g_page == AUC_ITEMS ? "Nothing in this category." :
		  g_page == AUC_ITEM  ? "No sales yet." :
					"Nothing to sell.",
		  keys(k, sizeof(k)));
}

static void go(int page)
{
	g_page = page;
	g_at[page] = g_top[page] = 0;
	g_note[0] = 0;
}

/*
 * The search server answers on a thread of its own, one search at a
 * time, as an answer can take seconds. The thread fills g_found_* and
 * the main thread copies them in when it is done, if the page still
 * wants them. A search asked for meanwhile waits in g_want.
 */
enum { SEARCH_ITEMS, SEARCH_SOLD };
enum { SEARCH_IDLE, SEARCH_BUSY, SEARCH_DONE };
struct search {
	int kind, stack;
	u8 cat;
	u16 item;
};
static struct search g_want, g_doing;
static int g_wanted; /* g_want waits to be started */
static u32 g_search_state; /* __atomic */
static Thread g_searcher;
static struct xi_ah_item g_found_items[AH_ITEMS];
static struct xi_ah_sold g_found_sold[AH_SOLD];
static int g_found;
static char g_search_err[96];

static void search_run(void *arg)
{
	(void)arg;
	if (g_doing.kind == SEARCH_ITEMS)
		g_found = xi_search_ah_items(g_l, g_doing.cat, g_found_items,
					     AH_ITEMS, g_search_err,
					     sizeof(g_search_err));
	else
		g_found = xi_search_ah_sold(g_l, g_doing.item, g_doing.stack,
					    g_found_sold, AH_SOLD, g_search_err,
					    sizeof(g_search_err));
	__atomic_store_n(&g_search_state, SEARCH_DONE, __ATOMIC_RELEASE);
}

static void search_start(void)
{
	s32 prio = 0x30;

	if (!g_wanted ||
	    __atomic_load_n(&g_search_state, __ATOMIC_ACQUIRE) != SEARCH_IDLE)
		return;
	g_doing = g_want;
	g_wanted = 0;
	__atomic_store_n(&g_search_state, SEARCH_BUSY, __ATOMIC_RELEASE);
	svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
	/* below the main thread: it mostly waits on the network */
	g_searcher =
		threadCreate(search_run, NULL, 32 * 1024, prio + 1, -2, false);
	if (!g_searcher)
		search_run(NULL);
}

static int searching(void)
{
	return g_wanted || __atomic_load_n(&g_search_state, __ATOMIC_ACQUIRE) !=
				   SEARCH_IDLE;
}

/* a finished search's answer, onto its page if that still shows */
static void search_take(void)
{
	const struct search *d = &g_doing;
	int n = g_found;

	if (d->kind == SEARCH_ITEMS) {
		log_line("auction: category %u, %d items%s%s\n", d->cat, n,
			 n < 0 ? ": " : "", n < 0 ? g_search_err : "");
		if (g_page != AUC_ITEMS || cat()->id != d->cat)
			return;
		g_nitems = n < 0 ? 0 : n;
		memcpy(g_items, g_found_items, g_nitems * sizeof(g_items[0]));
	} else {
		log_line("auction: item %u %s, %d sales%s%s\n", d->item,
			 d->stack ? "stack" : "single", n, n < 0 ? ": " : "",
			 n < 0 ? g_search_err : "");
		if (g_page != AUC_ITEM || g_stack != d->stack ||
		    g_items[g_at[AUC_ITEMS]].item != d->item)
			return;
		g_nsold = n < 0 ? 0 : n;
		memcpy(g_sold, g_found_sold, g_nsold * sizeof(g_sold[0]));
	}
	if (n < 0)
		snprintf(g_note, sizeof(g_note), "%.60s", g_search_err);
}

/* 1 when a search finished this frame */
static int search_poll(void)
{
	if (__atomic_load_n(&g_search_state, __ATOMIC_ACQUIRE) != SEARCH_DONE)
		return 0;
	if (g_searcher) {
		threadJoin(g_searcher, U64_MAX);
		threadFree(g_searcher);
		g_searcher = NULL;
	}
	search_take();
	__atomic_store_n(&g_search_state, SEARCH_IDLE, __ATOMIC_RELEASE);
	search_start();
	return 1;
}

static void ask_items(void)
{
	go(AUC_ITEMS);
	g_nitems = 0;
	g_want = (struct search){ .kind = SEARCH_ITEMS, .cat = cat()->id };
	g_wanted = 1;
	search_start();
}

static void ask_sold(void)
{
	g_nsold = 0;
	g_want = (struct search){ .kind = SEARCH_SOLD,
				  .stack = g_stack,
				  .item = g_items[g_at[AUC_ITEMS]].item };
	g_wanted = 1;
	search_start();
}

/* a price from the system's number pad, 0 when none was given */
static u32 ask_price(const char *hint)
{
	SwkbdState kb;
	char text[16] = "";

	swkbdInit(&kb, SWKBD_TYPE_NUMPAD, 2, 9);
	swkbdSetHintText(&kb, hint);
	if (swkbdInputText(&kb, text, sizeof(text)) != SWKBD_BUTTON_CONFIRM)
		return 0;
	return (u32)strtoul(text, NULL, 10);
}

static int free_sale_slot(void)
{
	for (int i = 0; i < XI_SALE_SLOTS; ++i)
		if (!g_z->auc.sale[i].stat)
			return i;
	return -1;
}

/* what an answer of the auction house's means, for the keys line */
static void answered(void)
{
	char line[96];
	u8 result = g_z->auc.result;

	log_line("auction: command %02X slot %d result %u, item %u, %lu gil\n",
		 g_z->auc.command, g_z->auc.slot, result, g_z->auc.item,
		 (unsigned long)(g_z->auc.command == XI_AUC_ASK_FEE ?
					 g_z->auc.fee :
					 g_z->auc.price));
	if (g_z->auc.command != g_waiting && g_z->auc.command != 0x0C)
		return;
	g_waiting = 0;
	switch (g_z->auc.command) {
	case XI_AUC_ASK_FEE:
		if (result == 1) {
			g_confirm = 1;
			return;
		}
		snprintf(g_note, sizeof(g_note), "That cannot be sold here.");
		return;
	case XI_AUC_SELL:
		snprintf(g_note, sizeof(g_note), "%s",
			 result == 1 ? "Put up for sale." :
				       "Not put up: fee, part stack or 7 up.");
		if (result == 1)
			sell_list();
		return;
	case XI_AUC_BID:
		if (result == 1) {
			snprintf(line, sizeof(line),
				 "You bought %s for %lu gil.",
				 item_name(g_ask_item),
				 (unsigned long)g_ask_price);
			chat_line(0, line);
			snprintf(g_note, sizeof(g_note), "Bought.");
		} else {
			snprintf(g_note, sizeof(g_note), "%s",
				 result == 0xC5 ?
					 "None that cheap, or too little gil." :
				 result == 0xE5 ?
					 "Bags full, or a rare one held." :
					 "You cannot bid now.");
		}
		return;
	case 0x0C:
		snprintf(g_note, sizeof(g_note), "%s",
			 result ? "Bags full: it stays on sale." :
				  "Taken back.");
		return;
	case XI_AUC_SALES:
		if (result == 246)
			snprintf(g_note, sizeof(g_note),
				 "Try again in a little while.");
		return;
	}
}

int menus_poll(struct xi_zone *z, const struct xi_login *l)
{
	int opened = 0;

	g_z = z;
	g_l = l;
	log_unread(z);
	if (z->menus != g_menus) {
		g_menus = z->menus;
		log_line("custom menu: %s, %d options\n", z->menu_title,
			 z->nmenu_options);
		g_open = M_CUSTOM;
		g_at[0] = g_top[0] = 0;
		opened = 1;
	}
	if (z->auc.opens != g_opens) {
		g_opens = z->auc.opens;
		log_line("auction: open\n");
		memset(z->auc.sale, 0, sizeof(z->auc.sale));
		xi_zone_auction(z, XI_AUC_OPEN, -1, 0, 0, 0, 0);
		g_open = M_AUCTION;
		g_waiting = g_confirm = 0;
		go(AUC_TOP);
		opened = 1;
	}
	if (z->auc.results != g_results) {
		g_results = z->auc.results;
		answered();
		if (g_open == M_AUCTION && !opened)
			menus_draw();
	}
	if (z->auc.sales != g_sales) {
		g_sales = z->auc.sales;
		if (g_open == M_AUCTION && g_page == AUC_SALES && !opened)
			menus_draw();
	}
	if (search_poll() && g_open == M_AUCTION && !opened)
		menus_draw();
	return opened;
}

void menus_close(void)
{
	if (g_open == M_CUSTOM) {
		xi_zone_menu_answer(g_z, NULL);
		log_line("custom menu: cancelled\n");
	}
	g_open = M_SHUT;
	g_waiting = g_confirm = 0;
}

static int custom_pad(u32 down)
{
	int n = g_z->nmenu_options;

	if (down & (KEY_DUP | KEY_DDOWN | KEY_L | KEY_R))
		list_move(down, n, PAGE_ROWS, &g_at[0], &g_top[0]);
	if (down & KEY_A && n) {
		xi_zone_menu_answer(g_z, g_z->menu_option[g_at[0]]);
		log_line("custom menu: chose %s\n", g_z->menu_option[g_at[0]]);
		g_open = M_SHUT;
		return 0;
	}
	if (down & KEY_B) {
		menus_close();
		return 0;
	}
	menus_draw();
	return 1;
}

static void auction_pick(void)
{
	int at = g_at[g_page];
	u32 price;
	int slot;

	switch (g_page) {
	case AUC_TOP:
		if (at == 0) {
			go(AUC_GROUPS);
		} else if (at == 1) {
			g_stack = 0;
			sell_list();
			go(AUC_SELL);
		} else {
			go(AUC_SALES);
			xi_zone_auction(g_z, XI_AUC_SALES, -1, 0, 0, 0, 0);
		}
		return;
	case AUC_GROUPS:
		g_group = at;
		if (ah_groups[at].n == 1) {
			g_cat = 0;
			ask_items();
		} else {
			go(AUC_CATS);
		}
		return;
	case AUC_CATS:
		g_cat = at;
		ask_items();
		return;
	case AUC_ITEMS:
		if (!g_nitems)
			return;
		g_stack = 0;
		go(AUC_ITEM);
		ask_sold();
		return;
	case AUC_ITEM:
		g_ask_item = g_items[g_at[AUC_ITEMS]].item;
		price = ask_price(g_stack ? "your bid for a stack" :
					    "your bid for one");
		if (!price)
			return;
		g_ask_price = price;
		g_waiting = XI_AUC_BID;
		log_line("auction: bid %lu on %u%s\n", (unsigned long)price,
			 g_ask_item, g_stack ? " (stack)" : "");
		xi_zone_auction(g_z, XI_AUC_BID, 0, price, g_ask_item, 0,
				g_stack);
		return;
	case AUC_SELL:
		if (!g_nsell)
			return;
		g_ask_slot = g_sell_slot[at];
		g_ask_item = g_z->bag[0][g_ask_slot].id;
		if (free_sale_slot() < 0) {
			snprintf(g_note, sizeof(g_note),
				 "All seven sale slots are in use.");
			return;
		}
		price = ask_price("your asking price");
		if (!price)
			return;
		g_ask_price = price;
		g_waiting = XI_AUC_ASK_FEE;
		xi_zone_auction(g_z, XI_AUC_ASK_FEE, -1, price, g_ask_item,
				g_ask_slot, g_stack);
		return;
	default:
		slot = at;
		if (!g_z->auc.sale[slot].stat)
			return;
		g_waiting = 0x0C;
		log_line("auction: take back slot %d\n", slot);
		xi_zone_auction(g_z, XI_AUC_CANCEL, slot, 0, 0, 0, 0);
	}
}

static void auction_back(void)
{
	switch (g_page) {
	case AUC_TOP:
		g_open = M_SHUT;
		return;
	case AUC_CATS:
		g_page = AUC_GROUPS;
		return;
	case AUC_ITEMS:
		g_page = ah_groups[g_group].n == 1 ? AUC_GROUPS : AUC_CATS;
		return;
	case AUC_ITEM:
		g_page = AUC_ITEMS;
		return;
	default:
		g_page = AUC_TOP;
	}
}

static int auction_pad(u32 down)
{
	if (g_confirm) {
		if (down & KEY_A) {
			int slot = free_sale_slot();

			log_line("auction: sell %u from slot %u for %lu%s\n",
				 g_ask_item, g_ask_slot,
				 (unsigned long)g_ask_price,
				 g_stack ? " (stack)" : "");
			g_waiting = XI_AUC_SELL;
			xi_zone_auction(g_z, XI_AUC_SELL, slot < 0 ? 0 : slot,
					g_ask_price, g_ask_item, g_ask_slot,
					g_stack);
		}
		if (down & (KEY_A | KEY_B))
			g_confirm = 0;
		menus_draw();
		return 1;
	}
	if (g_waiting && !(down & KEY_B))
		return 1;
	if (down)
		g_note[0] = 0;
	if (down & (KEY_DUP | KEY_DDOWN | KEY_L | KEY_R))
		list_move(down, rows(), PAGE_ROWS, &g_at[g_page],
			  &g_top[g_page]);
	if (down & KEY_Y &&
	    ((g_page == AUC_ITEM && item_stacks()) || g_page == AUC_SELL)) {
		g_stack = !g_stack;
		if (g_page == AUC_ITEM)
			ask_sold();
	}
	/* an item's page bids with no sales shown too */
	if (down & KEY_A && (rows() || g_page == AUC_ITEM))
		auction_pick();
	if (down & KEY_B) {
		g_waiting = 0;
		auction_back();
		if (g_open == M_SHUT)
			return 0;
	}
	menus_draw();
	return 1;
}

int menus_pad(u32 down)
{
	if (!down)
		return g_open != M_SHUT;
	if (g_open == M_CUSTOM)
		return custom_pad(down);
	if (g_open == M_AUCTION)
		return auction_pad(down);
	return 0;
}
