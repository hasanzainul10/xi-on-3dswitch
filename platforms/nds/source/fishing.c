/* SPDX-License-Identifier: MIT */
/*
 * Fishing as the 3DS client does it (its zone_main.c): /fish, then 0x110
 * to ask for a bite, the fight of fish.c, and 0x110 again to end it and
 * to let go once the last motion has played. LandSandBoat's answers come
 * as our status and as a hooked fish (0x115).
 */
#include <math.h>

#include <nds.h>

#include "../../3ds/chatlog.h"
#include "../../3ds/collide.h"
#include "../../3ds/fish.h"
#include "../../3ds/items.h"
#include "chat.h"
#include "data.h"
#include "fishing.h"
#include "hud.h"
#include "menu.h"
#include "net.h"
#include "page.h"
#include "shop.h"

/* LandSandBoat's longest wait for a bite */
#define HOOK_MS 13000
#define RELEASE_MS 4000
/* a rod's skill (equip.bin's +14) */
#define SKILL_FISHING 48
/* the ranged slot */
#define SLOT_RANGED 2
/*
 * where the client allows a cast (FFXiMain 0x10180090): a point this far
 * ahead of us and over our feet, over water no more than this far below
 */
#define AHEAD 4.0f
#define OVER 1.0f
#define BELOW 100.0f
/* FFXI's up is -y */
#define UP (-1.0f)

static bool cast_status(int status)
{
	return status == 6 || status == 50 || status == 56;
}

static bool outcome(int status)
{
	return (status >= 39 && status <= 43) || (status >= 58 && status <= 62);
}

static bool fishing_status(int status)
{
	return status == 6 || (status >= 38 && status <= 43) ||
	       (status >= 50 && status <= 53) || (status >= 56 && status <= 62);
}

static struct {
	int status;
	/* bites already seen */
	uint32_t bites;
	/* when the line was cast, and when the fight's outcome came */
	uint64_t cast_at, done_at;
	/* the last frame the fight was stepped to */
	uint64_t at;
	bool asked, release;
} line;

static bool fighting(void)
{
	struct fish_view v;

	fish_state(&v);
	return v.on;
}

bool fishing_busy(const struct xi_zone *z)
{
	return fishing_status(z->status);
}

static void say(const char *text)
{
	chat_line(0, text);
	hud_note("Fishing", text);
}

static bool rod_worn(const struct xi_zone *z)
{
	const struct xi_item *it = worn_item(z, SLOT_RANGED);
	const u8 *row = it ? gear_row(it->id) : NULL;

	return row && g_gear_row >= 16 && row[14] == SKILL_FISHING;
}

/* water where the line would fall; old collision lets any cast go */
static bool water_ahead(const struct xi_zone *z)
{
	float from[3] = { z->pos[0], z->pos[1] + OVER * UP, z->pos[2] };
	float at[3] = { z->pos[0] + AHEAD * cosf(z->yaw), from[1],
			z->pos[2] - AHEAD * sinf(z->yaw) };
	float below[3] = { at[0], at[1] - BELOW * UP, at[2] };
	int kind = col_surface(at[0], at[1], at[2]);

	if (kind == -2)
		return true;
	return kind == COL_WATER && col_ray(from, at, 0) >= 1.0f &&
	       col_ray(at, below, 0) < 1.0f;
}

void fishing_cast(struct xi_zone *z)
{
	if (fishing_status(z->status))
		return;
	if (!rod_worn(z)) {
		say("You need a fishing rod.");
		return;
	}
	if (!water_ahead(z)) {
		say("You cannot fish here.");
		log_line("fishing: no water ahead\n");
		return;
	}
	xi_zone_act(z, z->login->character, z->self_index, XI_FISH);
	log_line("fishing: cast\n");
}

void fishing_reset(void)
{
	fish_stop();
	hud_fish(NULL);
	line.status = 0;
	line.release = false;
}

static void hooked(const struct xi_zone *z, uint64_t now)
{
	struct fish_params p = {
		z->fish[0], z->fish[1],	   z->fish[2],
		z->fish[3], z->fish[4],	   z->fish[5],
		z->fish[6], z->fish_sense, z->fish_intuition,
	};

	line.bites = z->bites;
	line.at = now;
	fish_start(&p, (uint32_t)now);
	log_line("fishing: a fish, stamina %u, %u s\n", p.stamina, p.time);
}

/*
 * The fight goes by the clock at 60 frames a second, as the client's: a
 * slow frame of ours steps it more than once, the buttons on the first
 */
static void fight(struct xi_zone *z, uint32_t down, uint64_t now)
{
	int32_t para, para2;

	do {
		int ask = fish_step(!!(down & KEY_LEFT), !!(down & KEY_RIGHT),
				    !!(down & KEY_A), !!(down & KEY_B), &para,
				    &para2);

		if (ask == FISH_END) {
			xi_zone_fishing(z, 3, para, para2);
			log_line("fishing: the end, %ld\n", (long)para);
			return;
		}
		if (ask == FISH_WARN)
			xi_zone_fishing(z, 5, para, 0);
		down = 0;
		line.at += 1000 / 60;
	} while (line.at + 1000 / 60 <= now);
}

uint32_t fishing_poll(struct xi_zone *z, uint32_t down)
{
	const uint32_t mine = KEY_A | KEY_B | KEY_LEFT | KEY_RIGHT;
	int status = z->status, was = line.status;
	uint64_t now = xi_ms();
	struct fish_view v;

	line.status = status;
	if (cast_status(status) && !cast_status(was)) {
		line.cast_at = now;
		line.asked = false;
		line.bites = z->bites;
	}
	if (cast_status(status) && !line.asked &&
	    now - line.cast_at >= HOOK_MS) {
		xi_zone_fishing(z, 2, 0, 0);
		line.asked = true;
		log_line("fishing: anything biting?\n");
	}
	if (z->bites != line.bites)
		hooked(z, now);
	if (fighting()) {
		/* what is typed is not the fight's */
		fight(z, chat_typing() ? 0 : down, now);
		if (!chat_typing())
			down &= ~mine;
	} else if (cast_status(status) && down & KEY_B && !chat_typing() &&
		   !menu_open() && !shop_open()) {
		/* B while we wait brings the line in */
		xi_zone_fishing(z, 4, 0, 0);
		log_line("fishing: reeled in\n");
		down &= ~KEY_B;
	}
	if ((outcome(status) && !outcome(was)) ||
	    (fishing_status(was) && !fishing_status(status)))
		fish_stop();
	if (outcome(status) && !outcome(was)) {
		line.done_at = now;
		line.release = true;
	}
	if (line.release && now - line.done_at >= RELEASE_MS) {
		xi_zone_fishing(z, 4, 0, 0);
		line.release = false;
		log_line("fishing: let go\n");
	}
	fish_state(&v);
	hud_fish(v.on ? &v : NULL);
	return down;
}
