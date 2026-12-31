/* SPDX-License-Identifier: MIT */
/*
 * Synthesis as the 3DS client does it (its zone_main.c): the crystal and
 * ingredients go as 0x096, our animation (0x030) is ended with 0x059
 * once it has played, and the result comes as 0x06F.
 */
#include <stdio.h>
#include <string.h>

#include <nds.h>

#include "../../3ds/chatlog.h"
#include "../../3ds/items.h"
#include "chat.h"
#include "craft.h"
#include "data.h"
#include "hud.h"
#include "net.h"
#include "page.h"
#include "sound.h"
#include "ui_tabs.h"

#define WHITE 0xFFFFFFFFu
#define GREY 0x9090A0FFu
#define MOST 8
/* rows before the items: Synthesize and the crystal */
#define HEAD 2
/* the animation's length, about */
#define END_MS 4000
#define STATUS_SYNTH 44

static struct xi_zone *zone;
static bool shown;
static int at, top;
/* the inventory slots chosen: the crystal's, -1 for none, and the rest */
static int crystal = -1;
static u8 chosen[MOST];
static int nchosen;
/* the slots listed */
static u8 slots[XI_BAG_SLOTS];
static int nslots;
/* when to end our synthesis, 0 for none */
static uint64_t end_at;
/* the server's counts already seen */
static uint32_t starts, results;

bool craft_crystal(uint16_t id)
{
	return (id >= 4096 && id <= 4103) || (id >= 4238 && id <= 4245);
}

bool craft_busy(const struct xi_zone *z)
{
	return end_at || z->status == STATUS_SYNTH;
}

/* the inventory slot's item, if it is still one of ours to use */
static bool usable(int slot)
{
	const struct xi_item *it = &zone->bag[0][slot];

	return slot && it->id && it->count && !worn_slot(zone, 0, slot) &&
	       it->lock != XI_LOCK_LINKSHELL;
}

static int used(int slot)
{
	int i, n = 0;

	for (i = 0; i < nchosen; i++)
		n += chosen[i] == slot;
	return n;
}

static void take_out(int i)
{
	memmove(chosen + i, chosen + i + 1, (size_t)(nchosen - i - 1));
	nchosen--;
}

/* the ingredients listed, and the choices the server has since taken */
static void list(void)
{
	u8 all[XI_BAG_SLOTS];
	int i, n = inventory(zone, all);

	nslots = 0;
	for (i = 0; i < n; i++)
		if (usable(all[i]) && !craft_crystal(zone->bag[0][all[i]].id))
			slots[nslots++] = all[i];
	if (crystal >= 0 &&
	    !(usable(crystal) && craft_crystal(zone->bag[0][crystal].id)))
		crystal = -1;
	for (i = nchosen - 1; i >= 0; i--)
		if (!usable(chosen[i]) ||
		    (u32)used(chosen[i]) > zone->bag[0][chosen[i]].count)
			take_out(i);
	list_move(0, HEAD + nslots, PAGE_ROWS, &at, &top);
}

/* the next crystal in the inventory after the one chosen */
static void next_crystal(void)
{
	u8 all[XI_BAG_SLOTS];
	int i, n = inventory(zone, all), first = -1, pick = -1;

	for (i = 0; i < n; i++) {
		if (!craft_crystal(zone->bag[0][all[i]].id))
			continue;
		if (first < 0)
			first = all[i];
		if (pick < 0 && all[i] > crystal)
			pick = all[i];
	}
	crystal = pick >= 0 ? pick : first;
}

void craft_open(struct xi_zone *z, int slot)
{
	zone = z;
	shown = true;
	at = top = 0;
	if (slot >= 0) {
		crystal = slot;
		at = HEAD;
		nchosen = 0;
	}
	list();
}

bool craft_shown(void)
{
	return shown;
}

void craft_close(void)
{
	shown = false;
}

static void send(void)
{
	u16 ids[MOST];
	int i;

	if (craft_busy(zone) || crystal < 0 || !nchosen) {
		sound_play(SOUND_CANCEL);
		return;
	}
	for (i = 0; i < nchosen; i++)
		ids[i] = zone->bag[0][chosen[i]].id;
	xi_zone_synth(zone, zone->bag[0][crystal].id, crystal, nchosen, ids,
		      chosen);
	chat_line(0, "Synthesizing...");
	sound_play(SOUND_CONFIRM);
	log_line("synth: crystal %d, %d items\n", crystal, nchosen);
}

static void add(int slot)
{
	if (nchosen >= MOST || (u32)used(slot) >= zone->bag[0][slot].count) {
		sound_play(SOUND_CANCEL);
		return;
	}
	chosen[nchosen++] = (u8)slot;
	sound_play(SOUND_CONFIRM);
}

void craft_input(struct xi_zone *z, uint32_t down, int touch_y)
{
	int k, i, was;
	bool pick = down & KEY_A;

	if (!down)
		return;
	zone = z;
	list();
	if (down & KEY_TOUCH) {
		k = page_row_at(touch_y, HEAD + nslots, top);
		if (k < 0)
			return;
		/* a touch picks a row, and a second on it chooses it */
		pick = k == at;
		at = k;
		if (!pick)
			sound_play(SOUND_MOVE);
	}
	was = at;
	list_move(down, HEAD + nslots, PAGE_ROWS, &at, &top);
	if (at != was)
		sound_play(SOUND_MOVE);
	k = at - HEAD;
	if (down & KEY_B) {
		sound_play(SOUND_CANCEL);
		craft_close();
	} else if (pick && at == 0) {
		send();
	} else if (pick && at == 1) {
		next_crystal();
		sound_play(SOUND_CONFIRM);
	} else if (pick && k >= 0 && k < nslots) {
		add(slots[k]);
	} else if (down & KEY_Y && k >= 0 && k < nslots) {
		for (i = nchosen - 1; i >= 0; i--)
			if (chosen[i] == slots[k]) {
				take_out(i);
				sound_play(SOUND_CANCEL);
				break;
			}
	}
	g_tab_dirty = 1;
}

static void row(int k, struct row *r)
{
	const struct xi_item *it;
	int n;

	if (k == 0) {
		snprintf(r->left, sizeof(r->left), "Synthesize");
		snprintf(r->right, sizeof(r->right), "%d of %d", nchosen, MOST);
		if (crystal < 0 || !nchosen || craft_busy(zone))
			r->colour = GREY;
		return;
	}
	if (k == 1) {
		snprintf(r->left, sizeof(r->left), "%s",
			 crystal >= 0 ? item_name(zone->bag[0][crystal].id) :
					"Choose a crystal");
		snprintf(r->right, sizeof(r->right), "crystal");
		return;
	}
	it = &zone->bag[0][slots[k - HEAD]];
	n = used(slots[k - HEAD]);
	snprintf(r->left, sizeof(r->left), "%s", item_name(it->id));
	if (n)
		snprintf(r->right, sizeof(r->right), "%d of %lu", n,
			 (unsigned long)it->count);
	else
		snprintf(r->right, sizeof(r->right), "x%lu",
			 (unsigned long)it->count);
	r->colour = n ? 0xFFD870FFu : WHITE;
}

void craft_draw(struct xi_zone *z)
{
	zone = z;
	list();
	page_list("Synthesis", "", HEAD + nslots, at, top, row, "",
		  "A add or choose  Y out  B back");
}

void craft_poll(struct xi_zone *z)
{
	static const char *const why[] = {
		"",
		"The synthesis failed.",
		"The synthesis was interrupted.",
		"There is no such recipe.",
		"The synthesis was cancelled.",
		"The synthesis failed, and the crystal was lost.",
		"Your skill is too low for this synthesis.",
		"You cannot hold another of that rare item.",
	};
	char line[96];

	if (z->synth_starts != starts) {
		starts = z->synth_starts;
		if (z->synth_actor == z->login->character)
			end_at = xi_ms() + END_MS;
	}
	if (end_at && xi_ms() >= end_at) {
		end_at = 0;
		xi_zone_ask(z, 0x059);
	}
	if (z->synths == results)
		return;
	results = z->synths;
	if (!z->synth_result && z->synth_item)
		snprintf(line, sizeof(line), "You synthesized %s x%u.",
			 item_name(z->synth_item), z->synth_count);
	else
		snprintf(line, sizeof(line), "%s",
			 z->synth_result < 8 ? why[z->synth_result] :
					       "The synthesis failed.");
	chat_line(0, line);
	hud_note("Synthesis", line);
	log_line("synth: result %u, item %u x%u\n", z->synth_result,
		 z->synth_item, z->synth_count);
	nchosen = 0;
	crystal = -1;
	g_tab_dirty = 1;
}
