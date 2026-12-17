#include <stdio.h>
#include <string.h>
#include <nds.h>
#include "../../3ds/homepoint.h"
#include "../../3ds/net/xinet.h"
#include "data.h"
#include "dialog.h"
#include "page.h"
#include "sguide.h"
#include "sound.h"

#define GUIDES 128
#define TAB_FARE 0x100u

enum view { ALL, FAVORITES, REGIONS, VIEWS };

static struct xi_zone *zone;
static bool shown;
static enum view view;
static uint8_t list[GUIDES];
static int n, at, top;
/* the list's row whose fare is being chosen, or -1; the fare lit */
static int paying = -1, pay_at;
/*
 * A home point crystal's menu shares the page. Its numbers: 1 when
 * travel is on, four words of bits for the points we have been to, our
 * gil, then the crystal's own index in bits 0-15 and 0x20000 when we
 * hold Rhapsody in White.
 */
static bool home;
static int hp_page;
static const char *const hp_first[] = { "Set as home point", "Travel",
					"Leave" };

static uint32_t gil_fare(void)
{
	uint32_t p = (uint32_t)zone->event.num[1];

	return p & 0x0400 ? 0 : p & 0x2000 ? 200 : 1000;
}

static uint32_t tab_fare(void)
{
	uint32_t p = (uint32_t)zone->event.num[1];

	return p & 0x0400 ? 0 : p & 0x2000 ? 10 : 50;
}

static uint32_t tabs_held(void)
{
	return (uint32_t)zone->event.num[1] >> 16;
}

static bool gil_ok(void)
{
	return (uint32_t)zone->event.num[2] >= gil_fare();
}

/* the guides we have been to, but this zone's, in the view's order */
static void make_list(void)
{
	int i, k;

	n = 0;
	for (i = 0; i < sg_count() && n < GUIDES; i++)
		if (sg_known(i, zone->event.num + 3) &&
		    sg_zone(i) != zone->zone &&
		    (view != FAVORITES || sg_favorite(i)))
			list[n++] = (uint8_t)i;
	for (i = 1; view == REGIONS && i < n; i++)
		for (k = i;
		     k > 0 && sg_region(list[k - 1]) > sg_region(list[k]);
		     k--) {
			uint8_t t = list[k];

			list[k] = list[k - 1];
			list[k - 1] = t;
		}
	if (at >= n)
		at = n ? n - 1 : 0;
	if (top > at)
		top = at;
}

static void hp_make_list(void)
{
	n = 0;
	for (int i = 0; zone->event.num[0] && i < hp_count() && i < GUIDES; i++)
		if ((zone->event.num[1 + i / 32] >> (i % 32)) & 1)
			list[n++] = (uint8_t)i;
}

bool sguide_start(struct xi_zone *z)
{
	char path[96];

	if (z->event.id >= HP_EVENT && z->event.id < HP_EVENT + HP_EVENTS) {
		zone = z;
		home = true;
		hp_page = 1;
		at = top = 0;
		shown = true;
		return true;
	}
	if (z->event.id != SG_EVENT)
		return false;
	zone = z;
	home = false;
	snprintf(path, sizeof(path), "%s/%lu.sg", data_dir(),
		 (unsigned long)z->login->character);
	sg_favorites_load(path);
	at = top = 0;
	paying = -1;
	make_list();
	shown = true;
	return true;
}

bool sguide_shown(void)
{
	return shown;
}

void sguide_close(void)
{
	shown = false;
}

/*
 * The answer survival_guide.lua takes: 1 to travel, TAB_FARE to pay in
 * tabs, the guide in bits 16 and up. 0x40000000 leaves.
 */
static void reply(uint32_t option)
{
	xi_zone_event_reply(zone, option, 0);
	shown = false;
	paying = -1;
}

/* the crystal's answer: 1 sets home, 2 and the point travels, 0 leaves */
static void hp_reply(uint32_t option)
{
	if (option >> 16)
		xi_zone_event_reply(zone, option, 1);
	xi_zone_event_reply(zone, option, 0);
	shown = false;
	home = false;
}

static void hp_input(uint32_t down)
{
	list_move(down, hp_page == 1 ? 3 : n, PAGE_ROWS, &at, &top);
	if (down & KEY_A && hp_page == 1) {
		if (at == 0) {
			hp_reply(1);
		} else if (at == 2) {
			hp_reply(0);
		} else {
			hp_make_list();
			hp_page = 2;
			at = top = 0;
		}
	} else if (down & KEY_A && n) {
		hp_reply(2u | (uint32_t)list[at] << 16);
	} else if (down & KEY_B && hp_page == 2) {
		hp_page = 1;
		at = 1;
		top = 0;
	} else if (down & KEY_B) {
		hp_reply(0);
	}
}

static void pay_input(uint32_t down)
{
	uint32_t guide = (uint32_t)list[paying] << 16;
	int none = 0;

	list_move(down, 2, PAGE_ROWS, &pay_at, &none);
	if (down & KEY_A && !pay_at && gil_ok())
		reply(1u | guide);
	else if (down & KEY_A && pay_at && tabs_held() >= tab_fare())
		reply(1u | TAB_FARE | guide);
	else if (down & KEY_B)
		paying = -1;
}

void sguide_input(struct xi_zone *z, uint32_t down, int touch_y)
{
	int was = at;

	zone = z;
	if (!shown || !down)
		return;
	if (home) {
		hp_input(down);
		return;
	}
	if (paying >= 0) {
		pay_input(down);
		return;
	}
	list_move(down, n, PAGE_ROWS, &at, &top);
	if (down & KEY_TOUCH) {
		int k = page_row_at(touch_y, n, top);

		if (k >= 0 && k == at)
			down |= KEY_A;
		else if (k >= 0)
			at = k;
	}
	if (at != was)
		sound_play(SOUND_MOVE);
	if (down & KEY_A && n && gil_ok() && !gil_fare()) {
		reply(1u | (uint32_t)list[at] << 16);
	} else if (down & KEY_A && n) {
		paying = at;
		pay_at = !gil_ok() && tabs_held() >= tab_fare();
		sound_play(SOUND_CONFIRM);
	} else if (down & KEY_Y && n && tabs_held() >= tab_fare()) {
		reply(1u | TAB_FARE | (uint32_t)list[at] << 16);
	} else if (down & KEY_B) {
		sound_play(SOUND_CANCEL);
		reply(0x40000000u);
	} else if (down & KEY_X && n) {
		sg_set_favorite(list[at], !sg_favorite(list[at]));
		make_list();
	} else if (down & KEY_SELECT) {
		view = (view + 1) % VIEWS;
		at = top = 0;
		make_list();
	}
}

static void pay_row(int k, struct row *r)
{
	snprintf(r->left, sizeof(r->left), "%s",
		 k ? "Pay in tabs" : "Pay in gil");
	snprintf(r->right, sizeof(r->right), "%lu %s",
		 (unsigned long)(k ? tab_fare() : gil_fare()),
		 k ? "tabs" : "gil");
	if (k ? tabs_held() < tab_fare() : !gil_ok())
		r->colour = 0x9090A0FFu;
}

static void hp_row(int k, struct row *r)
{
	int from = zone->event.num[7] & 0xffff;
	int rhapsody = !!(zone->event.num[7] & 0x20000);

	if (hp_page == 1) {
		snprintf(r->left, sizeof(r->left), "%s", hp_first[k]);
		return;
	}
	snprintf(r->left, sizeof(r->left), "%s", hp_name(list[k]));
	snprintf(r->right, sizeof(r->right), "%u gil",
		 hp_cost(from, list[k], rhapsody));
}

static void guide_row(int k, struct row *r)
{
	const char *name = dialog_zone_name(sg_zone(list[k]));

	snprintf(r->left, sizeof(r->left), "%s%s",
		 sg_favorite(list[k]) ? "* " : "", name ? name : "?");
	if (view == REGIONS)
		snprintf(r->right, sizeof(r->right), "%s",
			 sg_region_name(sg_region(list[k])));
	else
		snprintf(r->right, sizeof(r->right), "%lu gil",
			 (unsigned long)gil_fare());
}

void sguide_draw(struct xi_zone *z)
{
	static const char *const title[VIEWS] = { "Survival Guide",
						  "Favorite Guides",
						  "Guides by Region" };
	char corner[32];

	zone = z;
	if (home) {
		snprintf(corner, sizeof(corner), "%ld gil",
			 (long)z->event.num[5]);
		page_list(hp_page == 1 ? "Home Point" : "Travel",
			  hp_page == 2 ? corner : "", hp_page == 1 ? 3 : n, at,
			  top, hp_row, "Nowhere else yet.",
			  hp_page == 1 ? "A choose  B leave" : "A go  B back");
		return;
	}
	snprintf(corner, sizeof(corner), "%ld gil, %lu tabs",
		 (long)z->event.num[2], (unsigned long)tabs_held());
	if (paying >= 0) {
		const char *name = dialog_zone_name(sg_zone(list[paying]));

		page_list(name ? name : "?", corner, 2, pay_at, 0, pay_row, "",
			  "A go  B back");
		return;
	}
	page_list(title[view], corner, n, at, top, guide_row,
		  view == FAVORITES ? "X marks a favorite." :
				      "No other guides yet.",
		  "A go  Y tabs  X fav  SELECT view");
}
