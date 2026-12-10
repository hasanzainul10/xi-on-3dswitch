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
#define HP_GREEN 0x68D868FFu
#define HP_RED 0xE85848FFu
#define MP_BLUE 0x4890F8FFu
#define TP_BLUE 0x60C0E8FFu

struct shown {
	const char *name;
	unsigned long hp, mp, tp;
	int hpp, mpp;
	bool targeted;
};

/*
 * One member on a row: "Name     HP [bar]  MP [bar] TP", the name
 * gold when targeted
 */
static void member_row(int row, const struct shown *m)
{
	char text[PAGE_COLS + 1];

	snprintf(text, sizeof(text), "%-8.8s", m->name);
	page_text(row, 0, text, m->targeted ? GOLD : WHITE, false);
	snprintf(text, sizeof(text), "%4lu", m->hp);
	page_text(row, 9, text, WHITE, false);
	page_bar(row, 13, 6, m->hpp, m->hpp > 25 ? HP_GREEN : HP_RED);
	snprintf(text, sizeof(text), "%3lu", m->mp);
	page_text(row, 20, text, WHITE, false);
	page_bar(row, 23, 4, m->mpp, MP_BLUE);
	snprintf(text, sizeof(text), "%4lu", m->tp);
	page_text(row, 28, text, m->tp >= 1000 ? TP_BLUE : GREY, false);
}

static void sample(void)
{
	static const struct shown made_up[] = {
		{ "Testone", 1234, 456, 1500, 80, 50, false },
		{ "Brunhilde", 980, 0, 300, 100, 0, true },
		{ "Cid", 75, 210, 0, 12, 90, false },
	};
	int i;

	for (i = 0; i < 3; i++)
		member_row(PARTY_Y + i, &made_up[i]);
}

void party_draw(const struct xi_zone *z)
{
	struct shown m = { 0 };
	int row = PARTY_Y, i;

	/* and the rows under it and over the hint, which nothing else clears */
	page_clear(PARTY_Y, TAB_Y);
	page_clear(TAB_Y + TAB_ROWS, HINT_Y);
	if (!z) {
		sample();
		return;
	}
	/* us first: our HP, MP and TP are the zone's, our MP% the party's */
	m.name = "";
	for (i = 0; i < z->login->ncharacters; i++)
		if (z->login->characters[i].id == z->login->character)
			m.name = z->login->characters[i].name;
	m.hp = z->hp;
	m.mp = z->mp;
	m.tp = z->tp;
	m.hpp = z->hpp;
	m.mpp = 0;
	for (i = 0; i < z->nmembers; i++)
		if (z->member[i].id == z->login->character)
			m.mpp = z->member[i].mpp;
	m.targeted = g_target >= 0 && g_target == z->self_index;
	member_row(row++, &m);
	for (i = 0; i < z->nmembers && row < PARTY_Y + PARTY_ROWS; i++) {
		const struct xi_member *p = &z->member[i];

		/* the first party alone: the alliance is on the Party tab */
		if (p->id == z->login->character || p->party)
			continue;
		m.name = p->name;
		m.hp = p->hp;
		m.mp = p->mp;
		m.tp = p->tp;
		m.hpp = p->hpp;
		m.mpp = p->mpp;
		m.targeted = g_target >= 0 && p->index == g_target;
		member_row(row++, &m);
	}
}
