/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nds.h>

#include "../../3ds/battletext.h"
#include "../../3ds/chatlog.h"
#include "../../3ds/items.h"
#include "../../3ds/names.h"
#include "../../3ds/target.h"
#include "ask.h"
#include "market.h"
#include "page.h"
#include "sound.h"
#include "ui_tabs.h"

#define GOLD 0xFFD870FFu
#define GREY 0x9090A0FFu

enum view {
	SHUT,
	/* the delivery box, and what to send from the inventory */
	BOX,
	PICK,
	BAZAAR,
	PRICES,
};

/* what the line being typed is for */
enum typed { COUNT, NAME, PRICE };

static struct xi_zone *zone;
static enum view view;
static int at, top;
static enum typed typed;

/* what is being sent: the box's slot, the inventory's, and how many */
static int box_slot, send_slot;
static uint32_t send_count;
/* a bazaar: whose, how many to buy, and whether that was asked */
static uint32_t seller;
static uint32_t many = 1;
static bool sure;
/* the inventory slot being priced */
static int price_slot;

/* the server's counts already seen */
static struct {
	uint32_t box, dones, list, buys, sales, bags;
} seen;

/* the inventory's slots that may be sent or sold: how many */
static int goods(uint8_t *slots)
{
	int i, n = 0;

	for (i = 1; i < XI_BAG_SLOTS; i++)
		if (zone->bag[0][i].id && zone->bag[0][i].count &&
		    !worn_slot(zone, 0, i) &&
		    zone->bag[0][i].lock != XI_LOCK_LINKSHELL)
			slots[n++] = (uint8_t)i;
	return n;
}

static int rows(void)
{
	uint8_t slots[XI_BAG_SLOTS];

	switch (view) {
	case BOX:
		return XI_DBOX;
	case PICK:
	case PRICES:
		return goods(slots);
	case BAZAAR:
		return zone->nbazaar;
	default:
		return 0;
	}
}

static void go(enum view to)
{
	view = to;
	at = top = 0;
	many = 1;
	sure = false;
	g_tab_dirty = 1;
}

void market_close(void)
{
	uint8_t slots[XI_BAG_SLOTS];
	int i, n;

	if (view == BOX || view == PICK) {
		xi_zone_dbox_open(zone, 0);
	} else if (view == PRICES) {
		xi_zone_bazaar_setting(zone, 0);
		n = goods(slots);
		for (i = 0; i < n; i++)
			if (zone->bag[0][slots[i]].price) {
				chat_line(0, "Your bazaar is open.");
				break;
			}
	}
	ask_close();
	view = SHUT;
}

void market_dbox(struct xi_zone *z)
{
	market_close();
	zone = z;
	xi_zone_dbox_open(z, XI_DBOX_IN);
	go(BOX);
}

void market_bazaar(struct xi_zone *z, int index)
{
	market_close();
	zone = z;
	seller = z->entity[index].id;
	xi_zone_bazaar_view(z, seller, (uint16_t)index);
	go(BAZAAR);
}

void market_prices(struct xi_zone *z)
{
	market_close();
	zone = z;
	xi_zone_bazaar_setting(z, 1);
	go(PRICES);
}

static void send(const char *to)
{
	xi_zone_dbox_send(zone, box_slot, send_slot, send_count, to);
	log_line("delivery box: %lu of slot %d sent\n",
		 (unsigned long)send_count, send_slot);
}

/* the line typed for a count, a name or a price */
static void take_line(void)
{
	const char *text = ask_text();
	uint32_t number = (uint32_t)strtoul(text, NULL, 10);

	switch (typed) {
	case COUNT:
		if (!number)
			break;
		if (number < send_count)
			send_count = number;
		typed = NAME;
		ask_open("Send to", false);
		break;
	case NAME:
		send(text);
		go(BOX);
		break;
	case PRICE:
		/* 0 takes it off, as Y does */
		xi_zone_bazaar_price(zone, price_slot, number);
		log_line("bazaar: slot %d at %lu\n", price_slot,
			 (unsigned long)number);
		break;
	}
}

static void box_keys(uint32_t down)
{
	bool out = zone->dbox_open == XI_DBOX_OUT;

	if (down & KEY_A) {
		if (out && !zone->dbox[at].item) {
			box_slot = at;
			go(PICK);
			return;
		}
		xi_zone_dbox_take(zone, at);
		log_line("delivery box: take slot %d\n", at);
	} else if (down & KEY_X) {
		xi_zone_dbox_return(zone, at);
	} else if (down & KEY_Y) {
		/* the server opens one box at a time */
		xi_zone_dbox_open(zone, out ? XI_DBOX_IN : XI_DBOX_OUT);
		at = top = 0;
	}
}

static void pick_keys(uint32_t down)
{
	uint8_t slots[XI_BAG_SLOTS];

	if (!(down & KEY_A) || at >= goods(slots))
		return;
	send_slot = slots[at];
	send_count = zone->bag[0][send_slot].count;
	typed = send_count > 1 ? COUNT : NAME;
	ask_open(typed == COUNT ? "How many" : "Send to", typed == COUNT);
}

static void bazaar_keys(uint32_t down)
{
	const struct xi_bazaar_item *b;

	if (at >= zone->nbazaar)
		return;
	b = &zone->bazaar[at];
	if (sure) {
		if (down & KEY_A) {
			xi_zone_bazaar_buy(zone, b->slot, many);
			log_line("bazaar: buy %lu of slot %u\n",
				 (unsigned long)many, b->slot);
		}
		if (down & (KEY_A | KEY_B))
			sure = false;
		return;
	}
	if (down & KEY_RIGHT)
		many += count_step(many, 1);
	else if (down & KEY_LEFT && many > 1)
		many -= count_step(many, 0);
	if (many > b->count)
		many = b->count ? b->count : 1;
	if (down & KEY_A && b->count)
		sure = true;
}

static void price_keys(uint32_t down)
{
	uint8_t slots[XI_BAG_SLOTS];

	if (!(down & (KEY_A | KEY_Y)) || at >= goods(slots))
		return;
	price_slot = slots[at];
	if (down & KEY_Y) {
		xi_zone_bazaar_price(zone, price_slot, 0);
		return;
	}
	typed = PRICE;
	ask_open("Price in gil", true);
}

bool market_input(uint32_t down, int touch_x, int touch_y)
{
	int was = at, n, k;

	if (ask_typing()) {
		if (ask_input(down, touch_x, touch_y) == ASK_SENT)
			take_line();
		return true;
	}
	n = rows();
	if (down & KEY_TOUCH) {
		k = page_row_at(touch_y, n, top);
		if (k >= 0 && k == at)
			down |= KEY_A;
		else if (k >= 0)
			at = k;
	}
	if (down & KEY_B && !sure) {
		if (view == PICK) {
			go(BOX);
			at = box_slot;
			return true;
		}
		market_close();
		return false;
	}
	if (!sure)
		list_move(down & (KEY_UP | KEY_DOWN), n, PAGE_ROWS, &at, &top);
	if (at != was)
		many = 1;
	switch (view) {
	case BOX:
		box_keys(down);
		break;
	case PICK:
		pick_keys(down);
		break;
	case BAZAAR:
		bazaar_keys(down);
		break;
	case PRICES:
		price_keys(down);
		break;
	default:
		break;
	}
	return true;
}

static void named(struct row *r, uint16_t item, uint32_t count)
{
	if (count > 1)
		snprintf(r->left, sizeof(r->left), "%s x%lu", item_name(item),
			 (unsigned long)count);
	else
		snprintf(r->left, sizeof(r->left), "%s", item_name(item));
}

static void box_row(int k, struct row *r)
{
	if (!zone->dbox[k].item) {
		snprintf(r->left, sizeof(r->left), "-");
		r->colour = GREY;
		return;
	}
	named(r, zone->dbox[k].item, zone->dbox[k].count);
	snprintf(r->right, sizeof(r->right), "%.11s%s", zone->dbox[k].who,
		 zone->dbox_open == XI_DBOX_OUT && zone->dbox[k].sent ? "*" :
									"");
}

static void goods_row(int k, struct row *r)
{
	uint8_t slots[XI_BAG_SLOTS];
	const struct xi_item *it;

	if (k >= goods(slots))
		return;
	it = &zone->bag[0][slots[k]];
	named(r, it->id, it->count);
	if (view != PRICES)
		return;
	if (it->price) {
		snprintf(r->right, sizeof(r->right), "%lu gil",
			 (unsigned long)it->price);
		r->colour = GOLD;
	}
}

static void bazaar_row(int k, struct row *r)
{
	const struct xi_bazaar_item *b = &zone->bazaar[k];

	named(r, b->item, b->count);
	snprintf(r->right, sizeof(r->right), "%lu gil",
		 (unsigned long)b->price);
	if (!b->count)
		r->colour = GREY;
}

void market_draw(void)
{
	char gil[24], keys[64];
	bool out;

	snprintf(gil, sizeof(gil), "%lu gil",
		 (unsigned long)zone->bag[0][0].count);
	switch (view) {
	case BOX:
		out = zone->dbox_open == XI_DBOX_OUT;
		page_list(out ? "Delivery: Send" : "Delivery Box",
			  zone->dbox_open ? "" : "Opening", XI_DBOX, at, top,
			  box_row, "",
			  out ? "A send/take back Y received" :
				"A take X return Y send B close");
		break;
	case PICK:
		page_list("Send what?", "", rows(), at, top, goods_row,
			  "Nothing to send.", "A send  B back");
		break;
	case BAZAAR:
		if (sure && at < zone->nbazaar)
			snprintf(
				keys, sizeof(keys),
				"Buy %lu for %lu gil? A yes B no",
				(unsigned long)many,
				(unsigned long)(many * zone->bazaar[at].price));
		else
			snprintf(keys, sizeof(keys),
				 "A buy %lu  L/R pad count  B end",
				 (unsigned long)many);
		page_list(name_of(seller), gil, rows(), at, top, bazaar_row,
			  "Nothing for sale.", keys);
		break;
	case PRICES:
		page_list("Our bazaar", gil, rows(), at, top, goods_row,
			  "Nothing to sell.", "A price  Y take off  B open it");
		break;
	default:
		break;
	}
}

/* what was done in the delivery box, in the log */
static void box_done(void)
{
	static const char *const done[] = {
		[XI_DBOX_TAKEN] = "Obtained: %s.",
		[XI_DBOX_RETURNED] = "You return the %s.",
		[XI_DBOX_SENT] = "You send the %s.",
		[XI_DBOX_CANCELLED] = "You call back the %s.",
	};
	char line[96];
	int what = zone->dbox_done, result = zone->dbox_result;

	if (what < XI_DBOX_TAKEN || what > XI_DBOX_CANCELLED)
		return;
	if (result == 1)
		snprintf(line, sizeof(line), done[what],
			 item_name(zone->dbox_item));
	else
		snprintf(line, sizeof(line), "%s",
			 result == 0xB9 ? "Your inventory is full." :
			 result == 0xFE ? "Their delivery box is full." :
					  "The delivery box refused that.");
	chat_line(0, line);
}

void market_poll(struct xi_zone *z)
{
	char line[96];

	zone = z;
	if (z->dbox_changes != seen.box) {
		seen.box = z->dbox_changes;
		g_tab_dirty = 1;
	}
	if (z->dbox_dones != seen.dones) {
		seen.dones = z->dbox_dones;
		box_done();
		g_tab_dirty = 1;
	}
	if (z->bazaar_changes != seen.list) {
		seen.list = z->bazaar_changes;
		g_tab_dirty = 1;
	}
	if (z->bazaar_buys != seen.buys) {
		seen.buys = z->bazaar_buys;
		chat_line(0, z->bazaar_result == 0 ? "You buy it." :
			     z->bazaar_result == 2 ? "It is sold out." :
						     "You could not buy it.");
	}
	if (z->bazaar_sales != seen.sales) {
		seen.sales = z->bazaar_sales;
		snprintf(line, sizeof(line), "%s bought %s x%lu.", z->sold_to,
			 item_name(z->sold_item), (unsigned long)z->sold_count);
		chat_line(0, line);
	}
	if (z->bag_changes != seen.bags) {
		seen.bags = z->bag_changes;
		if (view != SHUT)
			g_tab_dirty = 1;
	}
}
