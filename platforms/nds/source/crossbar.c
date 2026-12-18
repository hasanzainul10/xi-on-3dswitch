/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>

#include <nds.h>
#include <3ds.h>

#include "../../3ds/chatlog.h"
#include "../../3ds/commands.h"
#include "../../3ds/items.h"
#include "../../3ds/target.h"
#include "../../3ds/xbar.h"
#include "crossbar.h"
#include "chat.h"
#include "data.h"
#include "hud.h"
#include "macro.h"
#include "page.h"
#include "settings.h"

#define BAD_COLOUR 0xE87070FFu

/*
 * hotbar.c's slots in the HUD's order: the D-pad's up, left, right and
 * down, then X, Y, A and B, which sit the same way
 */
static const int shown_slot[HB_SLOTS] = { 0, 3, 1, 2, 4, 7, 5, 6 };
static struct hotbar bar;
static char path[64];

static bool always = true;

void crossbar_init(void)
{
	snprintf(path, sizeof(path), "%s/hotbar.cfg", data_dir());
	hb_load(&bar, path);
	always = strcmp(settings_get("crossbar", "on"), "off") != 0;
}

void crossbar_book(int n)
{
	char line[64];

	if (n < 1 || n > bar.npresets) {
		snprintf(line, sizeof(line), "Macro: no preset %d.", n);
		chat_line(0, line);
		return;
	}
	bar.current = n - 1;
	hb_save(&bar, path);
	snprintf(line, sizeof(line), "Hotbar: %s.", bar.preset[n - 1].name);
	chat_line(0, line);
}

bool crossbar_shown(void)
{
	return always;
}

void crossbar_toggle(void)
{
	always = !always;
	settings_set("crossbar", always ? "on" : "off");
}

/* L and R as the 3DS's ZL and ZR, for hotbar.c's hb_layer() */
static uint32_t as_3ds(uint32_t keys)
{
	return (keys & XBAR_KEYS) | (keys & KEY_L ? KEY_ZL : 0) |
	       (keys & KEY_R ? KEY_ZR : 0);
}

static int layer_now;

int crossbar_layer(uint32_t held, uint32_t down)
{
	layer_now = hb_layer(as_3ds(held), as_3ds(down), xi_ms(), 0) + 1;
	return layer_now;
}

int crossbar_held(uint32_t held)
{
	if (layer_now && held & (layer_now % 2 ? KEY_L : KEY_R))
		return layer_now;
	return held & KEY_L ? 1 : held & KEY_R ? 2 : 0;
}

int crossbar_slot(int layer, uint32_t down)
{
	return layer ? hb_button_slot(down & XBAR_KEYS) : -1;
}

void crossbar_set(int layer, int k, struct hb_slot s)
{
	static const char *const name[] = { "L", "R", "Lx2", "Rx2" };
	char line[80];

	*hb_slot(&bar, layer - 1, k) = s;
	if (!hb_save(&bar, path))
		log_line("hotbar: %s not written\n", path);
	snprintf(line, sizeof(line), "%s set to %s+%s.", xbar_name(&bar, &s),
		 name[(layer - 1) & 3], hb_button_name(k));
	chat_line(0, line);
}

int crossbar_macro(const char *name, const char *line)
{
	int k;

	for (k = 0; k < bar.nmacros; k++)
		if (!strcmp(bar.macro[k].name, name) &&
		    !strcmp(bar.macro[k].line[0], line))
			return k;
	k = hb_macro_new(&bar, name);
	if (k >= 0)
		snprintf(bar.macro[k].line[0], HB_LINE, "%s", line);
	return k;
}

void crossbar_use(struct xi_zone *z, int layer, int k)
{
	const struct hb_slot *s = hb_slot(&bar, layer - 1, k);
	char line[80];

	switch (xbar_use(z, s, g_target, 0)) {
	case XBAR_NO_ITEM:
		snprintf(line, sizeof(line), "You have no %s.",
			 item_name(s->id));
		hist_add(0, line, BAD_COLOUR);
		break;
	case XBAR_MACRO:
		macro_start(&bar, s->id);
		break;
	}
}

/*
 * What xbar_ready() leaves out: whether our job and level, or our support
 * job's, can cast a spell or wear a piece of gear.
 */
static bool high_enough(const struct xi_zone *z, const struct hb_slot *s)
{
	const struct xi_stats *st = &z->stats;
	uint16_t races, level;
	uint32_t jobs;
	const uint8_t *r;

	/* nothing to judge by before the server has told our job */
	if (!st->level)
		return true;
	if (s->kind == HB_MAGIC) {
		/* a level for each of the record's 24 jobs, 0xFF never */
		r = spell_row(s->id);
		return !r || (st->job < 24 && r[8 + st->job] <= st->level) ||
		       (st->sub_job < 24 &&
			r[8 + st->sub_job] <= st->sub_level);
	}
	if (s->kind == HB_ITEM && gear_slots(s->id, &races, &level, &jobs))
		return (jobs >> st->job & 1) && level <= st->level;
	return true;
}

void crossbar_draw(const struct xi_zone *z, int held)
{
	static struct hud_slot slot[2][HB_SLOTS];
	static unsigned int calls;
	static int was_held = -1;
	int side, k, lit = held ? (held - 1) % 2 + 1 : 0;

	if (!always && !held) {
		hud_bar_hide();
		return;
	}
	/* what is ready is asked a few times a second */
	if (held == was_held && calls++ % 8) {
		hud_bar((const struct hud_slot(*)[HB_SLOTS])slot, lit);
		return;
	}
	was_held = held;
	for (side = 0; side < 2; side++)
		for (k = 0; k < HB_SLOTS; k++) {
			/* a side shows its second set while it is held twice */
			int layer = held > 2 && (held - 1) % 2 == side ?
					    held - 1 :
					    side;
			const struct hb_slot *s =
				hb_slot(&bar, layer, shown_slot[k]);
			u32 wait;

			wait = 0;
			slot[side][k] = (struct hud_slot){
				s->kind ? xbar_name(&bar, s) : NULL, s->kind,
				z && s->kind && xbar_ready(z, &bar, s, &wait) &&
					high_enough(z, s)
			};
			slot[side][k].wait = (uint16_t)((wait + 999) / 1000);
		}
	hud_bar((const struct hud_slot(*)[HB_SLOTS])slot, lit);
}
