/* SPDX-License-Identifier: MIT */
#include <stdio.h>

#include <nds.h>

#include "../../3ds/chatlog.h"
#include "../../3ds/target.h"
#include "../../3ds/xbar.h"
#include "crossbar.h"
#include "data.h"
#include "hud.h"
#include "page.h"

#define BAD_COLOUR 0xE87070FFu

/* the HUD's up, left, right and down: X, Y, A and B (hotbar.c's 4 to 7) */
static const int shown_slot[4] = { 4, 7, 5, 6 };
static struct hotbar bar;
static char path[64];

void crossbar_init(void)
{
	snprintf(path, sizeof(path), "%s/hotbar.cfg", data_dir());
	hb_load(&bar, path);
}

int crossbar_slot(int layer, uint32_t down)
{
	int k = layer ? hb_button_slot(down & (KEY_A | KEY_B | KEY_X | KEY_Y)) :
			-1;

	return k >= 4 ? k : -1;
}

void crossbar_set(int layer, int k, struct hb_slot s)
{
	char line[80];

	*hb_slot(&bar, layer - 1, k) = s;
	if (!hb_save(&bar, path))
		log_line("hotbar: %s not written\n", path);
	snprintf(line, sizeof(line), "%s set to %s+%s.", xbar_name(&bar, &s),
		 layer == 1 ? "L" : "R", hb_button_name(k));
	chat_line(0, line);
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
		hud_log(line, BAD_COLOUR);
		break;
	case XBAR_MACRO:
		snprintf(line, sizeof(line), "%s: macros run on the 3DS only.",
			 xbar_name(&bar, s));
		hist_add(0, line, BAD_COLOUR);
		hud_log(line, BAD_COLOUR);
		break;
	}
}

void crossbar_draw(const struct xi_zone *z, int layer)
{
	const char *names[4];
	bool ready[4] = { false };
	u32 wait;
	int i;

	if (!layer) {
		hud_slots(NULL, ready, false);
		return;
	}
	for (i = 0; i < 4; i++) {
		const struct hb_slot *s =
			hb_slot(&bar, layer - 1, shown_slot[i]);

		names[i] = s->kind ? xbar_name(&bar, s) : NULL;
		ready[i] = z && s->kind && xbar_ready(z, &bar, s, &wait);
	}
	hud_slots(names, ready, layer == 2);
}
