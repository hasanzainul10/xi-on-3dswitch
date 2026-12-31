/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>

#include <nds.h>

#include "describe.h"
#include "../../3ds/battletext.h"
#include "../../3ds/chatlog.h"
#include "../../3ds/items.h"
#include "../../3ds/names.h"
#include "../../3ds/target.h"
#include "ask.h"
#include "auction.h"
#include "dialog.h"
#include "hud.h"
#include "market.h"
#include "page.h"
#include "shop.h"
#include "sound.h"
#include "ui_tabs.h"

#define GOLD 0xFFD870FFu
#define WHITE 0xFFFFFFFFu
#define GREY 0x9090A0FFu

/* how long a server's menu waits for its NPC's lines, and at most */
#define MENU_WAIT_MS 500
#define MENU_TALK_MS 20000

/* the items an NPC takes in one trade */
#define OFFER 8

enum mode {
	SHUT,
	SHOP,
	GUILD,
	MENU,
	TRADE,
	INVITE,
	HOUSE,
	LOGOUT,
	/* market.c's and auction.c's pages */
	MARKET,
	AUCTION,
	/* with another player: asked by them, asking them, the window */
	ASKED,
	WAIT,
	PTRADE,
};

static struct xi_zone *zone;
static enum mode mode;
/* the logout page's yes, till shop_logout_asked() takes it */
static bool logout_yes;
/* the tab a page here was opened over */
static enum tab over;
static int at, top;

/* a shop: selling or buying, how many, and the price asked for */
static bool selling, asked, priced;
static uint32_t many = 1;
/* the inventory slots listed */
static uint8_t slots[XI_BAG_SLOTS];
static int nslots;

/* what is offered in a trade, and to whom */
static uint8_t offer_slot[OFFER];
/* where each one sits in a player's trade window */
static uint8_t offer_at[OFFER];
static uint32_t offer_count[OFFER];
static int noffer;
static uint32_t trade_to;
static int trade_index;
/* a player's trade: who has confirmed, and whose offer is listed */
static bool we_ok, they_ok, theirs;

/*
 * The held items a custom menu's options name. A name takes about 40 ms to
 * find on the card, so the inventory is gone through once a menu, one item
 * a frame: all of it at once stops the music and the network for seconds.
 */
static uint16_t option_item[XI_MENU_OPTIONS];
static int options_looked;

/* the server's counts already seen */
static struct {
	uint32_t shop, appraisal, bought, bags, menus, invites;
	uint32_t guild_opens, guild_lists, guild_trades;
	uint32_t trade_asks, trade_steps, trade_changes;
} seen;

static void bag_list(void)
{
	int i;

	nslots = 0;
	for (i = 1; i < XI_BAG_SLOTS; i++)
		if (zone->bag[0][i].id && zone->bag[0][i].count)
			slots[nslots++] = (uint8_t)i;
}

static bool with_player(enum mode m)
{
	return m >= ASKED;
}

/*
 * A player's trade lists the gil, which is slot 0, and nothing worn:
 * or with theirs set, the window slots of what they offer
 */
static void trade_list(void)
{
	int i;

	nslots = 0;
	if (theirs) {
		for (i = 0; i < XI_TRADE_WINDOW; i++)
			if (zone->trade_item[1][i] && zone->trade_count[1][i])
				slots[nslots++] = (uint8_t)i;
	} else {
		for (i = 0; i < XI_BAG_SLOTS; i++)
			if (zone->bag[0][i].id && zone->bag[0][i].count &&
			    !worn_slot(zone, 0, i) &&
			    zone->bag[0][i].lock != XI_LOCK_LINKSHELL)
				slots[nslots++] = (uint8_t)i;
	}
	if (at >= nslots)
		at = nslots ? nslots - 1 : 0;
}

/* the inventory slot holding item, and how many it holds; 0 for none */
static int held_slot(uint16_t item, uint32_t *count)
{
	int i;

	for (i = 1; i < XI_BAG_SLOTS; i++)
		if (zone->bag[0][i].id == item && zone->bag[0][i].count) {
			*count = zone->bag[0][i].count;
			return i;
		}
	*count = 0;
	return 0;
}

static int rows(void)
{
	switch (mode) {
	case SHOP:
		return selling ? nslots : zone->nshop;
	case GUILD:
		return selling ? zone->nguild_sell : zone->nguild_buy;
	case MENU:
		return zone->nmenu_options;
	case TRADE:
	case PTRADE:
		return nslots;
	default:
		return 0;
	}
}

/* what the page shown must undo before another takes its place */
static void leave(void)
{
	if (mode == MARKET)
		market_close();
	else if (mode == AUCTION)
		auction_close();
}

static void open_mode(enum mode to)
{
	if (mode == SHUT)
		over = tab_shown();
	if (mode != to)
		leave();
	/* another page over a player's trade ends it */
	if (with_player(mode) && !with_player(to))
		xi_zone_trade_answer(zone, XI_TRADE_CANCEL);
	mode = to;
	at = top = 0;
	many = 1;
	selling = asked = priced = false;
	noffer = 0;
	bag_list();
	tab_show(TAB_MENU);
	g_tab_dirty = 1;
}

void shop_close(void)
{
	if (mode == SHUT)
		return;
	leave();
	/* what the NPC answers to a menu's choice is on the Log tab */
	if (mode == MENU)
		tab_show(over == TAB_MENU ? TAB_LOG : over);
	else
		tab_show(tab_shown());
	mode = SHUT;
	g_tab_dirty = 1;
}

bool shop_open(void)
{
	return zone && mode != SHUT;
}

void shop_trade(struct xi_zone *z)
{
	const struct xi_entity *e;

	zone = z;
	e = g_target >= 0 && g_target < XI_ENTITIES ? &z->entity[g_target] :
						      NULL;
	if (!e || g_target == z->self_index) {
		chat_line(0, "Target someone to trade with.");
		return;
	}
	trade_to = e->id;
	trade_index = g_target;
	if (!e->is_player) {
		open_mode(TRADE);
		return;
	}
	xi_zone_trade_ask(z, trade_to, (uint16_t)trade_index);
	open_mode(WAIT);
}

void shop_leave_house(struct xi_zone *z)
{
	zone = z;
	open_mode(HOUSE);
}

void shop_logout(struct xi_zone *z)
{
	zone = z;
	open_mode(LOGOUT);
}

bool shop_logout_asked(void)
{
	bool yes = logout_yes;

	logout_yes = false;
	return yes;
}

void shop_dbox(struct xi_zone *z)
{
	zone = z;
	open_mode(MARKET);
	market_dbox(z);
}

void shop_bazaar(struct xi_zone *z, int index)
{
	zone = z;
	open_mode(MARKET);
	market_bazaar(z, index);
}

void shop_prices(struct xi_zone *z)
{
	zone = z;
	open_mode(MARKET);
	market_prices(z);
}

static void guild_came(void)
{
	char line[96];

	if (zone->guild_opens != seen.guild_opens) {
		seen.guild_opens = zone->guild_opens;
		if (zone->guild_state) {
			chat_line(0, zone->guild_state == 2 ?
					     "The guild is closed today." :
					     "The guild is closed now.");
		} else {
			zone->nguild_buy = zone->nguild_sell = 0;
			xi_zone_guild_list(zone, 0);
			open_mode(GUILD);
		}
	}
	if (zone->guild_lists != seen.guild_lists) {
		seen.guild_lists = zone->guild_lists;
		g_tab_dirty = 1;
	}
	if (zone->guild_trades == seen.guild_trades)
		return;
	seen.guild_trades = zone->guild_trades;
	if (zone->guild_traded > 0)
		snprintf(line, sizeof(line), "You %s %d %s.",
			 zone->guild_sold ? "sold" : "bought",
			 zone->guild_traded, item_name(zone->guild_item));
	else
		snprintf(line, sizeof(line), "You could not %s it.",
			 zone->guild_sold ? "sell" : "buy");
	chat_line(0, line);
	g_tab_dirty = 1;
}

static void shop_came(void)
{
	char line[96];
	int k;

	if (zone->shop_opens != seen.shop) {
		seen.shop = zone->shop_opens;
		log_line("shop: %u items\n", zone->nshop);
		open_mode(SHOP);
	}
	if (zone->appraisals != seen.appraisal) {
		seen.appraisal = zone->appraisals;
		if (asked) {
			asked = false;
			priced = true;
			g_tab_dirty = 1;
		}
	}
	if (zone->bought != seen.bought) {
		seen.bought = zone->bought;
		for (k = 0; k < zone->nshop; k++)
			if (zone->shop[k].index == zone->bought_index) {
				snprintf(line, sizeof(line),
					 "You bought %lu %s.",
					 (unsigned long)zone->bought_count,
					 item_name(zone->shop[k].item));
				chat_line(0, line);
			}
	}
}

static void say_name_of(const char *fmt)
{
	char line[80];

	snprintf(line, sizeof(line), fmt, name_of(trade_to));
	chat_line(0, line);
}

/* what the other player in a trade did */
static void trade_came(void)
{
	if (zone->trade_asks != seen.trade_asks) {
		seen.trade_asks = zone->trade_asks;
		trade_to = zone->trade_from;
		trade_index = zone->trade_from_index;
		say_name_of("%s wishes to trade with you.");
		open_mode(ASKED);
	}
	if (zone->trade_changes != seen.trade_changes) {
		seen.trade_changes = zone->trade_changes;
		if (mode == PTRADE)
			trade_list();
		g_tab_dirty = 1;
	}
	if (zone->trade_steps == seen.trade_steps)
		return;
	seen.trade_steps = zone->trade_steps;
	g_tab_dirty = 1;
	switch (zone->trade_kind) {
	case XI_TRADE_OPEN:
		open_mode(PTRADE);
		we_ok = they_ok = theirs = false;
		trade_list();
		say_name_of("Trading with %s.");
		break;
	case XI_TRADE_CONFIRM:
		if (zone->trade_by != zone->login->character) {
			they_ok = true;
			say_name_of("%s confirms the trade.");
		}
		break;
	case XI_TRADE_UNCONFIRM:
		they_ok = false;
		break;
	case XI_TRADE_DONE:
		chat_line(0, "Trade complete.");
		shop_close();
		break;
	default:
		if (!with_player(mode))
			break;
		chat_line(0, "Trade cancelled.");
		shop_close();
		break;
	}
}

static void look_for_options(void)
{
	const char *name;
	uint16_t id;

	if (mode != MENU || options_looked >= nslots)
		return;
	id = zone->bag[0][slots[options_looked++]].id;
	for (int i = 1; i < options_looked; i++)
		if (zone->bag[0][slots[i - 1]].id == id)
			return;
	name = id ? item_name(id) : "";
	/* "?" is an item with no name */
	if (!name[0] || !strcmp(name, "?"))
		return;
	for (int k = 0; k < zone->nmenu_options; k++) {
		if (option_item[k] || !strstr(zone->menu_option[k], name))
			continue;
		option_item[k] = id;
		if (k == at)
			g_tab_dirty = 1;
	}
}

/*
 * A menu that came waits for what its NPC says to be read. The lines may
 * come a little after the menu.
 */
static bool menu_waits(const struct xi_zone *z)
{
	static uint32_t menus;
	static uint64_t came;
	uint64_t now = xi_ms();

	if (menus != z->menus) {
		menus = z->menus;
		came = now;
	}
	return dialog_open() || now - came < MENU_WAIT_MS ||
	       (hud_talking() && now - came < MENU_TALK_MS);
}

void shop_poll(struct xi_zone *z)
{
	char line[64];

	zone = z;
	if (z->menus != seen.menus && !menu_waits(z)) {
		const struct xi_entity *e =
			g_target >= 0 && g_target < XI_ENTITIES ?
				&z->entity[g_target] :
				NULL;

		seen.menus = z->menus;
		log_line("custom menu: %s, %d options\n", z->menu_title,
			 z->nmenu_options);
		if (e)
			log_line(
				"from %s: model %u at %d, %d, %d (1/16 yalm)\n",
				e->name, e->model, (int)(e->pos[0] * 16),
				(int)(e->pos[1] * 16), (int)(e->pos[2] * 16));
		open_mode(MENU);
		memset(option_item, 0, sizeof(option_item));
		options_looked = 0;
	}
	look_for_options();
	if (z->invites != seen.invites) {
		seen.invites = z->invites;
		snprintf(line, sizeof(line), "%s asks you to join a party.",
			 z->invite_name);
		chat_line(0, line);
		open_mode(INVITE);
	}
	guild_came();
	shop_came();
	trade_came();
	market_poll(z);
	if (auction_poll(z))
		open_mode(AUCTION);
	if (z->bag_changes != seen.bags) {
		seen.bags = z->bag_changes;
		if (mode == SHOP || mode == GUILD) {
			bag_list();
			if (at >= rows())
				at = rows() ? rows() - 1 : 0;
			g_tab_dirty = 1;
		}
	}
}

static void guild_trade(void)
{
	const struct xi_guild_item *it = selling ? &zone->guild_sell[at] :
						   &zone->guild_buy[at];
	uint32_t have;
	int slot = held_slot(it->item, &have);

	if (!selling)
		xi_zone_guild_trade(zone, it->item, 0, (int)many, 0);
	else if (slot)
		xi_zone_guild_trade(zone, it->item, slot,
				    (int)(many < have ? many : have), 1);
	log_line("guild: %s %lu of %u\n", selling ? "sell" : "buy",
		 (unsigned long)many, it->item);
}

static void shop_take(void)
{
	if (mode == GUILD) {
		guild_trade();
	} else if (!selling) {
		xi_zone_shop_buy(zone, zone->shop[at].index, many);
		log_line("shop: buy %lu of %u\n", (unsigned long)many,
			 zone->shop[at].item);
	} else {
		uint8_t slot = slots[at];

		xi_zone_shop_appraise(zone, slot, zone->bag[0][slot].id, many);
		asked = true;
	}
}

/* Left and Right: how many, up to most */
static void count_keys(uint32_t down, uint32_t *count, uint32_t most)
{
	if (down & KEY_RIGHT)
		*count += count_step(*count, 1);
	else if (down & KEY_LEFT && *count > 1)
		*count -= count_step(*count, 0);
	if (*count > most)
		*count = most;
}

static void shop_keys(uint32_t down)
{
	int n = rows(), was = at;

	if (priced || asked) {
		if (priced && down & KEY_A) {
			xi_zone_shop_sell(zone);
			log_line("shop: sold slot %u for %lu\n",
				 zone->appraise_slot,
				 (unsigned long)zone->appraise_price);
		}
		if (down & (KEY_A | KEY_B))
			asked = priced = false;
		return;
	}
	list_move(down & (KEY_UP | KEY_DOWN), n, PAGE_ROWS, &at, &top);
	if (at != was)
		many = 1;
	count_keys(down, &many,
		   mode == SHOP && selling && n ?
			   zone->bag[0][slots[at]].count :
			   99);
	if (down & KEY_A && n)
		shop_take();
	if (down & KEY_Y) {
		selling = !selling;
		at = top = 0;
		many = 1;
		bag_list();
		if (mode == GUILD)
			xi_zone_guild_list(zone, selling);
	}
	if (down & KEY_B)
		shop_close();
}

static int offered(int slot)
{
	int k;

	for (k = 0; k < noffer; k++)
		if (offer_slot[k] == slot)
			return k;
	return -1;
}

static void trade_keys(uint32_t down)
{
	int slot, o;

	list_move(down & (KEY_UP | KEY_DOWN), nslots, PAGE_ROWS, &at, &top);
	slot = at < nslots ? slots[at] : -1;
	o = slot >= 0 ? offered(slot) : -1;
	if (down & KEY_A && slot >= 0) {
		if (o >= 0) {
			noffer--;
			memmove(offer_slot + o, offer_slot + o + 1, noffer - o);
			memmove(offer_count + o, offer_count + o + 1,
				(noffer - o) * sizeof(offer_count[0]));
		} else if (noffer < OFFER) {
			/* all the gil would seldom be meant: one of it */
			offer_slot[noffer] = (uint8_t)slot;
			offer_count[noffer++] = 1;
		}
	} else if (o >= 0) {
		count_keys(down, &offer_count[o], zone->bag[0][slot].count);
	}
	/* gil is the first slot, which the bag's list leaves out */
	if (down & KEY_Y && noffer) {
		xi_zone_trade(zone, trade_to, (uint16_t)trade_index, offer_slot,
			      offer_count, noffer);
		log_line("trade %d items to %08lx\n", noffer,
			 (unsigned long)trade_to);
		shop_close();
	}
	if (down & KEY_B)
		shop_close();
}

/*
 * One offer to the other player, in its slot of the trade window. A count
 * of 0 takes it back: the server wants the same item named for that.
 */
static void trade_put(int o, uint32_t count)
{
	uint8_t slot = offer_slot[o];
	uint16_t item = slot ? zone->bag[0][slot].id : 0xFFFF;

	xi_zone_trade_put(zone, offer_at[o], item, slot, count);
	we_ok = they_ok = false;
}

/* gil has the window's first slot, items the eight after it */
static uint8_t free_window_slot(int slot)
{
	uint8_t w = 1;
	int k;

	if (!slot)
		return 0;
	for (k = 0; k < noffer; k++) {
		if (offer_at[k] == w) {
			w++;
			k = -1;
		}
	}
	return w;
}

static void ptrade_keys(uint32_t down)
{
	int slot, o;

	list_move(down & (KEY_UP | KEY_DOWN), nslots, PAGE_ROWS, &at, &top);
	slot = !theirs && at < nslots ? slots[at] : -1;
	o = slot >= 0 ? offered(slot) : -1;
	if (down & KEY_A && slot >= 0) {
		if (o >= 0) {
			trade_put(o, 0);
			noffer--;
			memmove(offer_slot + o, offer_slot + o + 1, noffer - o);
			memmove(offer_at + o, offer_at + o + 1, noffer - o);
			memmove(offer_count + o, offer_count + o + 1,
				(noffer - o) * sizeof(offer_count[0]));
		} else if (noffer < OFFER) {
			offer_at[noffer] = free_window_slot(slot);
			offer_slot[noffer] = (uint8_t)slot;
			offer_count[noffer] = slot ? zone->bag[0][slot].count :
						     1;
			trade_put(noffer, offer_count[noffer]);
			noffer++;
		}
	} else if (o >= 0 && down & (KEY_LEFT | KEY_RIGHT)) {
		/* taken back first, or the server counts it twice */
		trade_put(o, 0);
		count_keys(down, &offer_count[o], zone->bag[0][slot].count);
		trade_put(o, offer_count[o]);
	}
	if (down & KEY_X) {
		theirs = !theirs;
		at = top = 0;
		trade_list();
	}
	if (down & KEY_Y && !we_ok) {
		xi_zone_trade_answer(zone, XI_TRADE_CONFIRM);
		we_ok = true;
		chat_line(0, "You confirm the trade.");
	}
	if (down & KEY_B) {
		chat_line(0, "Trade cancelled.");
		xi_zone_trade_answer(zone, XI_TRADE_CANCEL);
		shop_close();
	}
}

/* asked by another player, or waiting for their answer */
static void asked_keys(uint32_t down)
{
	if (down & KEY_A && mode == ASKED) {
		xi_zone_trade_answer(zone, XI_TRADE_OPEN);
		/* the window opens when the server says so */
		mode = WAIT;
	} else if (down & KEY_B) {
		chat_line(0, "Trade cancelled.");
		xi_zone_trade_answer(zone, XI_TRADE_CANCEL);
		shop_close();
	}
}

static void menu_keys(uint32_t down)
{
	int n = zone->nmenu_options;

	list_move(down & (KEY_UP | KEY_DOWN), n, PAGE_ROWS, &at, &top);
	if (down & KEY_A && n) {
		log_line("custom menu: chose %s\n", zone->menu_option[at]);
		xi_zone_menu_answer(zone, zone->menu_option[at]);
		shop_close();
	} else if (down & KEY_B) {
		xi_zone_menu_answer(zone, NULL);
		shop_close();
	}
}

uint32_t shop_input(uint32_t down, int touch_x, int touch_y)
{
	const uint32_t mine = KEY_A | KEY_B | KEY_X | KEY_Y | KEY_UP |
			      KEY_DOWN | KEY_LEFT | KEY_RIGHT;
	int k;

	if (!shop_open())
		return down;
	if (down & (mine | KEY_TOUCH))
		g_tab_dirty = 1;
	/* these two read their own touches and make their own sounds */
	if (mode == MARKET || mode == AUCTION) {
		if (down && ask_typing()) {
			if (mode == MARKET)
				market_input(down, touch_x, touch_y);
			else
				auction_input(down, touch_x, touch_y);
		} else if (down) {
			if (down & KEY_A)
				sound_play(SOUND_CONFIRM);
			else if (down & KEY_B)
				sound_play(SOUND_CANCEL);
			else if (down & (KEY_UP | KEY_DOWN))
				sound_play(SOUND_MOVE);
			if (!(mode == MARKET ?
				      market_input(down, touch_x, touch_y) :
				      auction_input(down, touch_x, touch_y)))
				shop_close();
		}
		return down & ~(mine | KEY_TOUCH);
	}
	/* a touch picks a row, and a second on it is A */
	if (down & KEY_TOUCH) {
		k = page_row_at(touch_y, rows(), top);
		if (k >= 0 && k == at)
			down |= KEY_A;
		else if (k >= 0)
			at = k;
	}
	if (down & KEY_A)
		sound_play(SOUND_CONFIRM);
	else if (down & KEY_B)
		sound_play(SOUND_CANCEL);
	else if (down & (KEY_UP | KEY_DOWN))
		sound_play(SOUND_MOVE);
	switch (mode) {
	case SHOP:
	case GUILD:
		shop_keys(down);
		break;
	case TRADE:
		trade_keys(down);
		break;
	case MENU:
		menu_keys(down);
		break;
	case PTRADE:
		ptrade_keys(down);
		break;
	case ASKED:
	case WAIT:
		asked_keys(down);
		break;
	case LOGOUT:
		logout_yes = down & KEY_A;
		if (down & (KEY_A | KEY_B))
			shop_close();
		break;
	case INVITE:
	case HOUSE:
		if (down & KEY_A && mode == INVITE)
			xi_zone_invite_answer(zone, 1);
		else if (down & KEY_B && mode == INVITE)
			xi_zone_invite_answer(zone, 0);
		else if (down & KEY_A)
			xi_zone_mog_exit(zone, 0);
		if (down & (KEY_A | KEY_B))
			shop_close();
		break;
	default:
		break;
	}
	return down & ~mine;
}

static void shop_row(int k, struct row *r)
{
	const struct xi_item *it;

	if (!selling) {
		snprintf(r->left, sizeof(r->left), "%s",
			 item_name(zone->shop[k].item));
		snprintf(r->right, sizeof(r->right), "%lu",
			 (unsigned long)zone->shop[k].price);
		return;
	}
	it = &zone->bag[0][slots[k]];
	snprintf(r->left, sizeof(r->left), "%s", item_name(it->id));
	if (it->count > 1)
		snprintf(r->right, sizeof(r->right), "x%lu",
			 (unsigned long)it->count);
}

static void guild_row(int k, struct row *r)
{
	const struct xi_guild_item *it = selling ? &zone->guild_sell[k] :
						   &zone->guild_buy[k];
	uint32_t have;

	snprintf(r->left, sizeof(r->left), "%s", item_name(it->item));
	if (!selling) {
		snprintf(r->right, sizeof(r->right), "x%u %ld", it->count,
			 (long)it->price);
		if (!it->count)
			r->colour = GREY;
		return;
	}
	snprintf(r->right, sizeof(r->right), "%u/%u %ld", it->count, it->most,
		 (long)it->price);
	if (!held_slot(it->item, &have) || it->count >= it->most)
		r->colour = GREY;
}

static void trade_row(int k, struct row *r)
{
	const struct xi_item *it = &zone->bag[0][slots[k]];
	int o = offered(slots[k]);

	snprintf(r->left, sizeof(r->left), "%s", item_name(it->id));
	if (o >= 0) {
		snprintf(r->right, sizeof(r->right), "give %lu",
			 (unsigned long)offer_count[o]);
		r->colour = GOLD;
	} else if (it->count > 1) {
		snprintf(r->right, sizeof(r->right), "x%lu",
			 (unsigned long)it->count);
	}
}

static void ptrade_row(int k, struct row *r)
{
	const struct xi_item *it;
	int o;

	if (theirs) {
		uint16_t item = zone->trade_item[1][slots[k]];

		snprintf(r->left, sizeof(r->left), "%s",
			 item == 0xFFFF ? "Gil" : item_name(item));
		snprintf(r->right, sizeof(r->right), "%lu",
			 (unsigned long)zone->trade_count[1][slots[k]]);
		return;
	}
	it = &zone->bag[0][slots[k]];
	snprintf(r->left, sizeof(r->left), "%s",
		 slots[k] ? item_name(it->id) : "Gil");
	o = offered(slots[k]);
	if (o >= 0) {
		snprintf(r->right, sizeof(r->right), "give %lu",
			 (unsigned long)offer_count[o]);
		r->colour = GOLD;
	} else if (it->count > 1) {
		snprintf(r->right, sizeof(r->right), "x%lu",
			 (unsigned long)it->count);
	}
}

static void ptrade_page(void)
{
	char title[32];
	const char *ok;

	snprintf(title, sizeof(title), theirs ? "%s offers" : "You and %s",
		 name_of(trade_to));
	if (theirs)
		ok = they_ok ? "confirmed" : NULL;
	else
		ok = we_ok ? "confirmed" : they_ok ? "they're ready" : NULL;
	page_list(title, ok, rows(), at, top, ptrade_row,
		  theirs ? "Nothing yet." : "Nothing to give.",
		  theirs ? "X yours  Y confirm  B cancel" :
			   "A offer Y confirm X theirs B end");
}

/* an item a custom menu's option names: one the event named, or one held */
static uint16_t menu_item(int k)
{
	uint16_t id = dialog_item_in(zone->menu_option[k]);

	return id ? id : option_item[k];
}

static void menu_row(int k, struct row *r)
{
	snprintf(r->left, sizeof(r->left), "%s", zone->menu_option[k]);
}

static void shop_page(void)
{
	char gil[24], keys[64], title[24];

	snprintf(gil, sizeof(gil), "%lu gil",
		 (unsigned long)zone->bag[0][0].count);
	snprintf(title, sizeof(title), "%s%s", mode == GUILD ? "Guild: " : "",
		 selling ? "Sell" : "Buy");
	if (priced)
		snprintf(keys, sizeof(keys), "Sell for %lu gil? A yes B no",
			 (unsigned long)zone->appraise_price);
	else if (asked)
		snprintf(keys, sizeof(keys), "Asking the price...");
	else
		snprintf(keys, sizeof(keys), "A %s %lu  L/R pad count  Y %s",
			 selling ? "sell" : "buy", (unsigned long)many,
			 selling ? "buy" : "sell");
	if (rows() > 0)
		describe_item(mode == GUILD ?
				      (selling ? zone->guild_sell[at].item :
						 zone->guild_buy[at].item) :
			      selling ? zone->bag[0][slots[at]].id :
					zone->shop[at].item);
	page_list(title, gil, rows(), at, top,
		  mode == GUILD ? guild_row : shop_row,
		  selling ? "Nothing to sell." : "Nothing for sale.", keys);
}

void shop_draw(void)
{
	switch (mode) {
	case MARKET:
		market_draw();
		break;
	case AUCTION:
		auction_draw();
		break;
	case SHOP:
	case GUILD:
		shop_page();
		break;
	case MENU:
		page_list(zone->menu_title[0] ? zone->menu_title : "Menu", NULL,
			  rows(), at, top, menu_row, "Nothing to choose.",
			  "A choose  B cancel");
		if (at < rows())
			describe_item(menu_item(at));
		break;
	case TRADE:
		if (rows() > 0)
			describe_item(zone->bag[0][slots[at]].id);
		page_list("Trade", NULL, rows(), at, top, trade_row,
			  "Nothing to give.", "A offer  Y give  B close");
		break;
	case INVITE:
		page_window("Party", NULL);
		page_text(TAB_Y + 2, 1, zone->invite_name, WHITE);
		page_text(TAB_Y + 3, 1, "asks you to join a party.", WHITE);
		page_keys("A join  B decline");
		break;
	case PTRADE:
		ptrade_page();
		break;
	case ASKED:
	case WAIT:
		page_window("Trade", NULL);
		page_text(TAB_Y + 2, 1,
			  mode == ASKED ? "Trade asked by" : "Waiting for",
			  WHITE);
		page_text(TAB_Y + 3, 1, name_of(trade_to), GOLD);
		page_keys(mode == ASKED ? "A trade  B decline" : "B cancel");
		break;
	case HOUSE:
		page_window("Mog House", NULL);
		page_text(TAB_Y + 2, 1, "Leave your Mog House?", WHITE);
		page_keys("A leave  B stay");
		break;
	case LOGOUT:
		page_window("Log Out", NULL);
		page_text(TAB_Y + 2, 1, "Log out of the game?", WHITE);
		page_text(TAB_Y + 4, 1, "It takes 30 seconds, and", GREY);
		page_text(TAB_Y + 5, 1, "walking stops it. Choose it", GREY);
		page_text(TAB_Y + 6, 1, "again to leave at once.", GREY);
		page_keys("A log out  B stay");
		break;
	default:
		break;
	}
}
