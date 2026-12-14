/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>

#include "../../3ds/net/xinet.h"
#include "../../3ds/target.h"
#include "page.h"
#include "party.h"

#define WHITE 0xFFFFFFFFu
#define GREY 0x9090A0FFu
#define GOLD 0xFFD870FFu
/* a member not us nor targeted */
#define OTHER 0x8CBEFFFFu
#define HP_COLOUR 0xE8705AFFu
#define MP_COLOUR 0x70D068FFu
/* a low HP's number */
#define HURT 0xFFE650FFu
#define DYING 0xFF8C3CFFu

/* three cards across and two down, each this many characters */
#define CARDS 6
#define CARD_W 10
#define CARD_H 3
#define CARD_STEP 11

struct card {
	const char *name;
	unsigned long hp;
	int hpp, mpp;
	bool us, targeted, away;
};

/*
 * Card k: the name, then HP's bar and number, then MP's bar. The name is
 * gold when targeted, grey when its owner is not in sight.
 */
static void draw_card(int k, const struct card *m)
{
	int x = k % 3 * CARD_STEP, y = PARTY_Y + k / 3 * CARD_H;
	char text[CARD_W + 1];

	page_card(x, y, CARD_W, CARD_H, m->targeted);
	snprintf(text, sizeof(text), "%.*s", CARD_W - 2, m->name);
	page_text(y, x + 1, text,
		  m->targeted ? GOLD :
		  m->away     ? GREY :
		  m->us	      ? WHITE :
				OTHER);
	page_bar(y + 1, x + 1, 4, m->hpp, HP_COLOUR);
	snprintf(text, sizeof(text), "%4lu", m->hp);
	page_text(y + 1, x + 5, text,
		  m->hpp < 25 ? DYING :
		  m->hpp < 50 ? HURT :
				WHITE);
	page_bar(y + 2, x + 1, 4, m->mpp, MP_COLOUR);
}

static void sample(void)
{
	static const struct card made_up[CARDS] = {
		{ "Testone", 1234, 80, 50, true, false, false },
		{ "Brunhilde", 980, 100, 0, false, true, false },
		{ "Cid", 75, 12, 90, false, false, false },
		{ "Ayame", 640, 45, 70, false, false, false },
		{ "Volker", 1510, 100, 100, false, false, true },
		{ "Naji", 402, 66, 20, false, false, false },
	};
	int i;

	for (i = 0; i < CARDS; i++)
		draw_card(i, &made_up[i]);
}

/* a trust's party line may not give its index: it is found by its id */
static bool in_sight(const struct xi_zone *z, const struct xi_member *p)
{
	int k;

	if (p->index < XI_ENTITIES && z->entity[p->index].seen &&
	    z->entity[p->index].id == p->id)
		return true;
	for (k = 0; k < XI_ENTITIES; k++)
		if (z->entity[k].seen && z->entity[k].id == p->id)
			return true;
	return false;
}

void party_draw(const struct xi_zone *z)
{
	struct card m = { 0 };
	int n = 0, i;

	/* and the rows under it and over the hint, which nothing else clears */
	page_clear(PARTY_Y, TAB_Y);
	page_clear(TAB_Y + TAB_ROWS, HINT_Y);
	if (!z) {
		sample();
		return;
	}
	/* us first: our HP is the zone's, our MP% the party's */
	m.name = "";
	for (i = 0; i < z->login->ncharacters; i++)
		if (z->login->characters[i].id == z->login->character)
			m.name = z->login->characters[i].name;
	m.hp = z->hp;
	m.hpp = z->hpp;
	m.us = true;
	for (i = 0; i < z->nmembers; i++)
		if (z->member[i].id == z->login->character)
			m.mpp = z->member[i].mpp;
	m.targeted = g_target >= 0 && g_target == z->self_index;
	draw_card(n++, &m);
	for (i = 0; i < z->nmembers && n < CARDS; i++) {
		const struct xi_member *p = &z->member[i];

		/* the first party alone: the alliance is on the Party tab */
		if (p->id == z->login->character || p->party)
			continue;
		m.name = p->name;
		m.hp = p->hp;
		m.hpp = p->hpp;
		m.mpp = p->mpp;
		m.us = false;
		m.targeted = g_target >= 0 && p->index == g_target;
		m.away = !in_sight(z, p);
		draw_card(n++, &m);
	}
}
