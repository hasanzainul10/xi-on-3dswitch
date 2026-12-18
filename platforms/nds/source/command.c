/* SPDX-License-Identifier: MIT */
#include <stdio.h>

#include <nds.h>

#include "../../3ds/chatlog.h"
#include "../../3ds/page.h"
#include "../../3ds/target.h"
#include "battle.h"
#include "chat.h"
#include "command.h"
#include "fishing.h"
#include "menu.h"
#include "page.h"
#include "shop.h"

enum cmd {
	CMD_ATTACK,
	CMD_DISENGAGE,
	CMD_RANGED,
	CMD_TALK,
	CMD_CHECK,
	CMD_MAGIC,
	CMD_ABILITY,
	CMD_SKILL,
	CMD_ITEMS,
	CMD_TELL,
	CMD_FISH,
	CMD_TRADE,
};

static const char *const cmd_name[] = {
	"Attack",    "Disengage",     "Ranged Attack", "Talk", "Check", "Magic",
	"Abilities", "Weapon Skills", "Items",	       "Tell", "Fish",	"Trade",
};

#define MAX_CMDS 8

static struct xi_zone *zone;
static bool shown;
/* the target the list was made for */
static int made_for;
static enum cmd list[MAX_CMDS];
static int n, at, top;
/* the row a touch lit, used by a second touch */
static int touched = -1;

static void add(enum cmd c)
{
	if (n < MAX_CMDS)
		list[n++] = c;
}

static bool is_us(void)
{
	return g_target == zone->self_index;
}

bool command_open_for(struct xi_zone *z)
{
	if (g_target < 0 || g_target >= XI_ENTITIES)
		return false;
	zone = z;
	n = at = top = 0;
	touched = -1;
	if (target_is_monster(z, g_target)) {
		add(g_engaged ? CMD_DISENGAGE : CMD_ATTACK);
		add(CMD_RANGED);
		add(CMD_MAGIC);
		add(CMD_ABILITY);
		add(CMD_SKILL);
		add(CMD_ITEMS);
		add(CMD_CHECK);
	} else if (is_us() || z->entity[g_target].is_player) {
		add(CMD_MAGIC);
		add(CMD_ABILITY);
		add(CMD_ITEMS);
		if (is_us()) {
			add(CMD_FISH);
		} else {
			add(CMD_TELL);
			add(CMD_TRADE);
			add(CMD_CHECK);
		}
	} else {
		add(CMD_TALK);
		add(CMD_TRADE);
	}
	made_for = g_target;
	shown = true;
	return true;
}

bool command_open(void)
{
	return shown;
}

void command_close(void)
{
	shown = false;
}

void command_poll(struct xi_zone *z)
{
	if (!shown)
		return;
	zone = z;
	if (g_target != made_for || (!is_us() && !target_ok(z, g_target) &&
			     !target_in_party(z, g_target)))
		shown = false;
}

static void run(enum cmd c)
{
	shown = false;
	switch (c) {
	case CMD_ATTACK:
		battle_attack(zone, 1);
		break;
	case CMD_DISENGAGE:
		battle_attack(zone, 0);
		break;
	case CMD_RANGED:
		battle_shoot(zone);
		break;
	case CMD_TALK:
		battle_talk(zone);
		break;
	case CMD_CHECK:
		xi_zone_check(zone, zone->entity[g_target].id, (u16)g_target);
		break;
	case CMD_MAGIC:
		menu_command(zone, MENU_MAGIC);
		break;
	case CMD_ABILITY:
		menu_command(zone, MENU_ABILITY);
		break;
	case CMD_SKILL:
		menu_command(zone, MENU_SKILL);
		break;
	case CMD_ITEMS:
		menu_command(zone, MENU_ITEMS);
		break;
	case CMD_TELL:
		chat_open_tell(zone->entity[g_target].name);
		break;
	case CMD_FISH:
		fishing_cast(zone);
		break;
	case CMD_TRADE:
		shop_trade(zone);
		break;
	}
}

uint32_t command_input(uint32_t down, int touch_y)
{
	const uint32_t mine = KEY_A | KEY_B | KEY_X | KEY_Y | KEY_UP |
			      KEY_DOWN | KEY_LEFT | KEY_RIGHT;

	if (!shown)
		return down;
	g_tab_dirty = 1;
	list_move(down, n, PAGE_ROWS, &at, &top);
	if (down & KEY_TOUCH) {
		int r = page_row_at(touch_y, n, top);

		if (r >= 0) {
			at = r;
			if (touched == r)
				run(list[r]);
			touched = r;
		}
	}
	if (down & KEY_A)
		run(list[at]);
	else if (down & (KEY_B | KEY_X | KEY_Y))
		shown = false;
	return down & ~(mine | KEY_TOUCH);
}

static void row_of_cmd(int k, struct row *r)
{
	snprintf(r->left, sizeof(r->left), "%s", cmd_name[list[k]]);
	r->colour = 0xFFFFFFFFu;
}

void command_draw(void)
{
	const char *who = zone->entity[g_target].name;

	page_list(who, target_is_monster(zone, g_target) ? "Enemy" :
			       is_us() ? "You" : "", n, at, top, row_of_cmd,
		  "", "A do  B back");
}
