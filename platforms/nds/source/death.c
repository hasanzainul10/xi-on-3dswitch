/* SPDX-License-Identifier: MIT */
#include <nds.h>

#include "../../3ds/chatlog.h"
#include "../../3ds/revive.h"
#include "death.h"
#include "page.h"

#define GOLD 0xFFD870FFu
#define WHITE 0xFFFFFFFFu

static struct xi_zone *zone;

void death_poll(struct xi_zone *z)
{
	int was = g_res_prompt;

	zone = z;
	if (!revive_poll(z))
		return;
	g_tab_dirty = 1;
	/* the server may send an offer twice: it is said once */
	if (g_res_prompt && g_res_prompt != was)
		chat_line(0, g_res_prompt == 1 ? "You are offered a Raise." :
						 "You are offered a Tractor.");
}

bool death_open(void)
{
	return zone && (revive_dead(zone) || g_res_prompt);
}

uint32_t death_input(uint32_t down)
{
	const uint32_t mine = KEY_A | KEY_B | KEY_X | KEY_Y;

	if (!death_open())
		return down;
	if (down & mine)
		g_tab_dirty = 1;
	if (g_res_prompt && down & (KEY_A | KEY_B)) {
		revive_answer(zone, !!(down & KEY_A));
		chat_line(0, down & KEY_A ? "You accept." : "You decline.");
	} else if (!g_res_prompt && down & KEY_A) {
		revive_home(zone);
		chat_line(0, "You return to your home point.");
	}
	return down & ~mine;
}

void death_draw(void)
{
	page_clear(TAB_Y, TAB_Y + TAB_ROWS);
	if (g_res_prompt) {
		page_text(TAB_Y, 0, g_res_prompt == 1 ? "Raise" : "Tractor",
			  GOLD, false);
		page_text(TAB_Y + 2, 0,
			  g_res_prompt == 1 ? "Accept revival?" :
					      "Accept Tractor?",
			  WHITE, false);
		page_keys("A yes  B no");
		return;
	}
	page_text(TAB_Y, 0, "Defeated", GOLD, false);
	page_wrap(TAB_Y + 2, TAB_ROWS - 2, 0,
		  "You were defeated. Return to your home point, or wait "
		  "for someone to raise you.",
		  WHITE);
	page_keys("A return to home point");
}
