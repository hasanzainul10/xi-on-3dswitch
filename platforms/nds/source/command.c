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
#include "group.h"
#include "macro.h"
#include "menu.h"
#include "page.h"
#include "shop.h"

enum cmd {
	CMD_SWITCH,
	CMD_ATTACK,
	CMD_DISENGAGE,
	CMD_MAGIC,
	CMD_ABILITY,
	CMD_SKILL,
	CMD_RANGED,
	CMD_ITEMS,
	CMD_TRUST,
	CMD_HEAL,
	CMD_FISH,
	CMD_MOUNT,
	CMD_DISMOUNT,
	CMD_DIG,
	CMD_TRADE,
	CMD_CHECK,
	CMD_TELL,
	CMD_INVITE,
	CMD_BAZAAR,
};

static const char *const cmd_name[] = {
	[CMD_SWITCH] = "Switch Target",
	[CMD_ATTACK] = "Attack",
	[CMD_DISENGAGE] = "Disengage",
	[CMD_MAGIC] = "Magic",
	[CMD_ABILITY] = "Abilities",
	[CMD_SKILL] = "Weapon Skills",
	[CMD_RANGED] = "Ranged Attack",
	[CMD_ITEMS] = "Items",
	[CMD_TRUST] = "Trust",
	[CMD_HEAL] = "Heal",
	[CMD_FISH] = "Fish",
	[CMD_MOUNT] = "Mount",
	[CMD_DISMOUNT] = "Dismount",
	[CMD_DIG] = "Dig",
	[CMD_TRADE] = "Trade",
	[CMD_CHECK] = "Check",
	[CMD_TELL] = "Tell",
	[CMD_INVITE] = "Invite",
	[CMD_BAZAAR] = "Bazaar",
};

/* the 64 mounts are the longest list */
#define MOST 64
#define SLOT_RANGED 2
#define SLOT_AMMO 3
#define EFFECT_MOUNTED 252
#define STATUS_CHOCOBO 5

static struct xi_zone *zone;
static bool shown;
/* the list is our mounts, opened by Mount */
static bool mounts;
/* the target the list was made for */
static int made_for;
/* commands, or mounts' numbers */
static uint8_t list[MOST];
static int n, at, top;
/* the row a touch lit, used by a second touch */
static int touched = -1;

static void add(int c)
{
	if (n < MOST)
		list[n++] = (uint8_t)c;
}

static bool is_us(void)
{
	return g_target == zone->self_index;
}

static bool have_key_item(int k)
{
	return zone->key_items[k / 512][k % 512 / 8] >> (k % 8) & 1;
}

/* the key items that let us call trusts, one from each nation */
static bool have_trusts(void)
{
	return have_key_item(2497) || have_key_item(2499) ||
	       have_key_item(2501);
}

static bool mounted(void)
{
	int i;

	for (i = 0; i < XI_EFFECTS; i++)
		if (zone->effects[i] == EFFECT_MOUNTED)
			return true;
	return false;
}

/* starts a new list, which our mounts fill or the commands do */
static void begin(bool of_mounts)
{
	int k;

	mounts = of_mounts;
	n = at = top = 0;
	touched = -1;
	for (k = 0; mounts && k < 64; k++)
		if (zone->mounts[k / 8] >> (k % 8) & 1)
			add(k);
}

static void enemy_commands(void)
{
	if (g_engaged && zone->entity[g_target].id != g_fought)
		add(CMD_SWITCH);
	add(g_engaged ? CMD_DISENGAGE : CMD_ATTACK);
	add(CMD_MAGIC);
	add(CMD_ABILITY);
	add(CMD_SKILL);
	if (zone->worn[SLOT_RANGED].slot || zone->worn[SLOT_AMMO].slot)
		add(CMD_RANGED);
	add(CMD_ITEMS);
	add(CMD_CHECK);
}

static void our_commands(void)
{
	bool any = false;
	int i;

	if (have_trusts())
		add(CMD_TRUST);
	add(CMD_HEAL);
	add(CMD_FISH);
	if (mounted()) {
		if (zone->status == STATUS_CHOCOBO)
			add(CMD_DIG);
		add(CMD_DISMOUNT);
		return;
	}
	for (i = 0; i < 8; i++)
		any |= zone->mounts[i] != 0;
	if (any)
		add(CMD_MOUNT);
}

static void player_commands(void)
{
	add(CMD_TRADE);
	add(CMD_CHECK);
	add(CMD_TELL);
	if (group_can_invite(zone, g_target))
		add(CMD_INVITE);
	if (zone->entity[g_target].bazaar)
		add(CMD_BAZAAR);
}

bool command_open_for(struct xi_zone *z)
{
	if (g_target < 0 || g_target >= XI_ENTITIES)
		return false;
	zone = z;
	begin(false);
	if (target_is_monster(z, g_target)) {
		enemy_commands();
	} else {
		add(CMD_MAGIC);
		add(CMD_ABILITY);
		add(CMD_ITEMS);
		if (is_us())
			our_commands();
		else if (z->entity[g_target].is_player)
			player_commands();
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

static void run(int c)
{
	const struct xi_entity *e = &zone->entity[g_target];

	shown = false;
	if (mounts) {
		xi_zone_use(zone, zone->login->character, zone->self_index,
			    XI_MOUNT, (u16)c);
		return;
	}
	switch (c) {
	case CMD_SWITCH:
		battle_switch(zone);
		break;
	case CMD_ATTACK:
		battle_attack(zone, 1);
		break;
	case CMD_DISENGAGE:
		battle_attack(zone, 0);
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
	case CMD_RANGED:
		battle_shoot(zone);
		break;
	case CMD_ITEMS:
		menu_command(zone, MENU_ITEMS);
		break;
	case CMD_TRUST:
		menu_command(zone, MENU_TRUST);
		break;
	case CMD_HEAL:
		macro_line_now(zone, "/heal");
		break;
	case CMD_FISH:
		fishing_cast(zone);
		break;
	case CMD_MOUNT:
		begin(true);
		shown = true;
		break;
	case CMD_DISMOUNT:
		macro_line_now(zone, "/dismount");
		break;
	case CMD_DIG:
		macro_line_now(zone, "/dig");
		break;
	case CMD_TRADE:
		shop_trade(zone);
		break;
	case CMD_CHECK:
		xi_zone_check(zone, e->id, (u16)g_target);
		break;
	case CMD_TELL:
		chat_open_tell(e->name);
		break;
	case CMD_INVITE:
		group_invite(zone, g_target);
		break;
	case CMD_BAZAAR:
		shop_bazaar(zone, g_target);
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
			if (touched != r) {
				touched = r;
			} else {
				touched = -1;
				run(list[r]);
			}
		}
	}
	if (down & KEY_A)
		run(list[at]);
	else if (down & KEY_B && mounts)
		command_open_for(zone);
	else if (down & (KEY_B | KEY_X | KEY_Y))
		shown = false;
	return down & ~(mine | KEY_TOUCH);
}

static void row_of_cmd(int k, struct row *r)
{
	snprintf(r->left, sizeof(r->left), "%s",
		 mounts ? mount_name(list[k]) : cmd_name[list[k]]);
	r->colour = 0xFFFFFFFFu;
}

void command_draw(void)
{
	const char *who = zone->entity[g_target].name;

	page_list(mounts ? "Mount" : who,
		  target_is_monster(zone, g_target) ? "Enemy" :
		  is_us()			    ? "You" :
						      "",
		  n, at, top, row_of_cmd, "", "A do  B back");
}
