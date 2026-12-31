/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>

#include <nds.h>

#include "hud.h"
#include "../../3ds/commands.h"
#include "../../3ds/items.h"
#include "../../3ds/names.h"
#include "../../3ds/target.h"
#include "bags.h"
#include "crossbar.h"
#include "group.h"
#include "menu.h"
#include "camera.h"
#include "craft.h"
#include "describe.h"
#include "dialogopt.h"
#include "fishing.h"
#include "gallery.h"
#include "logs.h"
#include "macro.h"
#include "map3d.h"
#include "nametag.h"
#include "page.h"
#include "photo.h"
#include "records.h"
#include "shop.h"
#include "sound.h"
#include "ui_tabs.h"
#include "weather.h"

#define WHITE 0xFFFFFFFFu
#define GREY 0x9090A0FFu
#define WORN 0xA0D8FFFFu
#define GOLD 0xFFD870FFu
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
/* the first page's grid: two squares across, each this many characters */
#define GRID_W (PAGE_COLS / 2)
#define GRID_H 3
/* a page with more squares than fit at that height */
#define GRID_SHORT 2
/* under the title */
#define GRID_Y (TAB_Y + 1)

enum {
	PAGE_TOP,
	PAGE_MAGIC,
	PAGE_ABILITY,
	PAGE_SKILL,
	PAGE_ITEMS,
	PAGE_WORN,
	PAGE_STATUS,
	/* the player's settings (settings.h) */
	PAGE_OPTIONS,
	/* what may be worn in a slot, from Equipment */
	PAGE_PICK,
	/* the second set of squares */
	PAGE_MORE,
	/* the Mog House's job change: main or support, then which */
	PAGE_JOBS,
	PAGE_JOB_LIST,
	/* the actions and emotes: used here, or put on the cross bar */
	PAGE_ACTIONS,
	PAGES
};
/*
 * The squares: the first page's up to More, in the order of the 3DS's
 * Main Menu, then the More page's. The last three are there only in our
 * own Mog House.
 */
enum {
	SQUARE_STATUS,
	SQUARE_WORN,
	SQUARE_ITEMS,
	SQUARE_MAGIC,
	SQUARE_ABILITY,
	SQUARE_SKILL,
	SQUARE_PARTY,
	SQUARE_LINKSHELL,
	SQUARE_MAP,
	SQUARE_QUESTS,
	SQUARE_MISSIONS,
	SQUARE_KEY_ITEMS,
	SQUARE_SYNTH,
	SQUARE_ACTIONS,
	SQUARE_TRADE,
	SQUARE_CONFIG,
	SQUARE_BAZAAR,
	SQUARE_ROE,
	SQUARE_UNITY,
	SQUARE_MORE,
	SQUARE_SEARCH,
	SQUARE_FISH,
	SQUARE_PHOTO,
	SQUARE_GALLERY,
	SQUARE_LOGOUT,
	SQUARE_DBOX,
	SQUARE_JOB,
	SQUARE_VISITORS,
	SQUARES
};
#define MORE_FIRST (SQUARE_MORE + 1)
static const char *const square_name[SQUARES] = {
	"Status",	 "Equipment",  "Items",	     "Magic",	"Abilities",
	"Weapon Skills", "Party",      "Linkshell",  "Map",	"Quests",
	"Missions",	 "Key Items",  "Synthesis",  "Actions", "Trade",
	"Config",	 "Bazaar",     "Records",    "Unity",	"More",
	"Search",	 "Fish",       "Photo Mode", "Gallery", "Log Out",
	"Delivery Box",	 "Change Job", "Visitors",
};

/* the Equipment page: the 16 slots, then the two lockstyle rows */
#define WORN_SLOTS 16
#define WORN_LOCK WORN_SLOTS
#define WORN_ROWS (WORN_SLOTS + 2)
static const char *const page_name[PAGES] = {
	"Menu",	      "Magic",	    "Abilities", "Weapon Skills", "Items",
	"Equipment",  "Status",	    "Config",	 "Equipment",	  "More",
	"Change Job", "Change Job", "Actions",
};
/* the macro lines the Actions page's first rows run */
static const struct {
	const char *name, *line;
} action[] = {
	{ "Attack", "/attack <t>" },	  { "Disengage", "/attackoff" },
	{ "Ranged Attack", "/ra <t>" },	  { "Check", "/check <t>" },
	{ "Fish", "/fish" },		  { "Target Me", "/target <me>" },
	{ "Assist", "/assist <p1>" },	  { "Heal", "/heal" },
	{ "Lock On", "/lockon" },	  { "Mount", "/mount" },
	{ "Dismount", "/dismount" },	  { "Dig", "/dig" },
};
#define ACTIONS ((int)(sizeof(action) / sizeof(action[0])))
/* the emotes the Actions page lists after them: hotbar.c knows each word */
static const char *const emote[] = {
	"point",   "bow",    "salute", "kneel", "laugh",	"cry",	 "no",
	"yes",	   "wave",   "goodbye", "welcome", "joy",	"cheer", "clap",
	"praise",  "smile",  "poke",   "sigh",	"comfort", "surprised",
	"stare",   "blush",  "angry",  "doze",	"panic",	"grin",	 "dance",
	"think",   "hurray", "toss",
};
#define EMOTES ((int)(sizeof(emote) / sizeof(emote[0])))
/* the jobs, from 1 */
#define JOBS 22
static const char *const job_long[JOBS] = {
	"Warrior",   "Monk",	    "White Mage",   "Black Mage",  "Red Mage",
	"Thief",     "Paladin",	    "Dark Knight",  "Beastmaster", "Bard",
	"Ranger",    "Samurai",	    "Ninja",	    "Dragoon",	   "Summoner",
	"Blue Mage", "Corsair",	    "Puppetmaster", "Dancer",	   "Scholar",
	"Geomancer", "Rune Fencer",
};
/* whether the job list is for the main job */
static bool job_main;
/* the Config page: a list of topics, and each topic's own rows */
enum {
	TOPIC_CAMERA,
	TOPIC_NAMES,
	TOPIC_DIALOG,
	TOPICS,
	TOPIC_NONE = -1
};
static const char *const topic_label[TOPICS] = { "Camera", "Names",
						 "Dialogue" };
/* the open topic, or TOPIC_NONE for the list */
static int topic = TOPIC_NONE;
/* the camera topic's rows */
enum {
	CAMERA_MODE,
	CAMERA_FOLLOW,
	CAMERA_NEAR,
	CAMERA_DEPTH,
	CAMERA_WEATHER,
	CAMERA_ROWS
};
/* the dialogue topic's rows: each type's box, then its seconds */
#define DIALOG_ROWS (DIALOG_TYPES * 2)
static const char *const camera_label[CAMERAS] = { "Drift", "Stay", "Centred" };
#define PICKS (GEAR_BAGS * XI_BAG_SLOTS + 1)
static struct pick picks[PICKS];
static int pick_slot;
/*
 * Building the list reads the gear table for every item carried. It is
 * rebuilt once a second, not each frame.
 */
#define PICK_REFRESH 60
static int pick_age = PICK_REFRESH, pick_n;

static bool open;
static int page;
/* the Magic or Abilities kind shown, -1 while one is being chosen */
static int kind = -1;
/* each page's cursor, and each kind's, kept for when it opens again */
static int at[PAGES], top[PAGES];
static int kind_at[2][MAGIC_KINDS], kind_top[2][MAGIC_KINDS];
/* the page's rows: spells, abilities, kinds or inventory slots */
static u16 ids[1024];
static int stat_sec;
static int stat_rows(void);
static int n;
static struct xi_zone *zone;

int menu_page(void)
{
	return page;
}

bool menu_open(void)
{
	return open && tab_shown() == TAB_MENU;
}

static bool own_house(void)
{
	return zone && zone->in_mog_house && !zone->mog_host;
}

/* whether the page is squares, and how many; 0 for a list */
static int squares(void)
{
	if (page == PAGE_MORE)
		return (own_house() ? SQUARES : SQUARE_DBOX) - MORE_FIRST;
	return page == PAGE_TOP ? MORE_FIRST : 0;
}

/* the square at place k of the page shown */
static int square_id(int k)
{
	return page == PAGE_MORE ? MORE_FIRST + k : k;
}

static int grid_h(void)
{
	return GRID_Y + (squares() + 1) / 2 * GRID_H > HINT_Y ? GRID_SHORT :
								GRID_H;
}

/* a job's level (0x01B), 0 for one we do not have */
static int job_level(int job)
{
	return zone->job_info[0x49 + job - 1];
}

/* whether the job list's row k may be taken: had, and not held already */
static bool job_open(int k)
{
	const struct xi_stats *st = &zone->stats;

	if (!job_level(k + 1))
		return false;
	/* the server takes no support job that is the main one */
	return k + 1 != st->job && (job_main || k + 1 != st->sub_job);
}

static bool choosing_kind(void)
{
	return (page == PAGE_MAGIC || page == PAGE_ABILITY) && kind < 0;
}

static bool in_kind(void)
{
	return (page == PAGE_MAGIC || page == PAGE_ABILITY) && kind >= 0;
}

static int *cursor(void)
{
	return in_kind() ? &kind_at[page == PAGE_ABILITY][kind] : &at[page];
}

static int *first(void)
{
	return in_kind() ? &kind_top[page == PAGE_ABILITY][kind] : &top[page];
}

/* the page's rows counted again, as what we know changes */
static void count(void)
{
	u8 slots[XI_BAG_SLOTS];
	int i;

	n = 0;
	if (squares()) {
		n = squares();
		return;
	}
	if (page == PAGE_OPTIONS) {
		n = topic == TOPIC_CAMERA ? CAMERA_ROWS :
		    topic == TOPIC_NAMES  ? 1 + NAMETAG_GROUPS :
		    topic == TOPIC_DIALOG ? DIALOG_ROWS :
					    /* one more, last, in our Mog House */
					    TOPICS + (zone && zone->in_mog_house);
		return;
	}
	if (!zone)
		return;
	switch (page) {
	case PAGE_STATUS:
		n = stat_sec ? stat_rows() : 0;
		break;
	case PAGE_MAGIC:
		n = known_magic(zone, kind, ids);
		break;
	case PAGE_ABILITY:
		n = known_abilities(zone, kind, ids);
		break;
	case PAGE_SKILL:
		for (i = 1; i < 512; i++)
			if (bit_of(zone->weapon_skills, 512, i))
				ids[n++] = (u16)i;
		break;
	case PAGE_ITEMS:
		n = inventory(zone, slots);
		for (i = 0; i < n; i++)
			ids[i] = slots[i];
		break;
	case PAGE_WORN:
		n = WORN_ROWS;
		break;
	case PAGE_PICK:
		if (pick_age >= PICK_REFRESH) {
			pick_n = equip_picks(zone, pick_slot, picks, PICKS);
			pick_age = 0;
		}
		pick_age++;
		n = pick_n;
		break;
	case PAGE_JOBS:
		n = 2;
		break;
	case PAGE_JOB_LIST:
		n = JOBS;
		break;
	case PAGE_ACTIONS:
		n = ACTIONS + EMOTES;
		break;
	}
}

static void wait_text(char *out, size_t size, u32 ms)
{
	snprintf(out, size, "%lu:%02lu", (unsigned long)(ms / 60000),
		 (unsigned long)(ms / 1000 % 60));
}

/* a spell: its MP, or how long till it can be cast again */
static void spell_row_of(int k, struct row *r)
{
	const u8 *sr = spell_row(ids[k]);
	u32 wait = spell_wait(ids[k]);
	u16 mp = 0;

	snprintf(r->left, sizeof(r->left), "%s", magic_name(kind, ids[k]));
	if (sr)
		memcpy(&mp, sr + 2, 2);
	if (wait)
		wait_text(r->right, sizeof(r->right), wait);
	else if (mp)
		snprintf(r->right, sizeof(r->right), "%u MP", mp);
	if (wait || mp > zone->mp)
		r->colour = GREY;
}

static void ability_row_of(int k, struct row *r)
{
	u32 wait = kind == ABIL_JOB ? ability_wait(zone, ids[k]) :
		   kind == ABIL_PET ? ability_wait(zone, ids[k] + 512) :
				      0;

	snprintf(r->left, sizeof(r->left), "%s", ability_name(kind, ids[k]));
	if (wait)
		wait_text(r->right, sizeof(r->right), wait);
	if (wait || kind == ABIL_TRAIT ||
	    (kind == ABIL_SKILL && (zone->tp < 1000 || !g_engaged)))
		r->colour = GREY;
}

/* a piece that may be worn: where it is worn now, grey if not by us */
static void pick_row(int k, struct row *r)
{
	const struct pick *p = &picks[k];
	u16 id;
	int at;

	if (p->bag == PICK_REMOVE) {
		snprintf(r->left, sizeof(r->left), "Remove");
		r->colour = GREY;
		return;
	}
	id = zone->bag[p->bag][p->slot].id;
	at = worn_in(zone, p->bag, p->slot);
	snprintf(r->left, sizeof(r->left), "%s", item_name(id));
	if (at == pick_slot)
		snprintf(r->right, sizeof(r->right), "Now");
	else if (at >= 0)
		snprintf(r->right, sizeof(r->right), "%s", g_slot_name[at]);
	else if (p->bag)
		snprintf(r->right, sizeof(r->right), "Wardrobe");
	if (at != pick_slot && !we_can_wear(zone, id, pick_slot))
		r->colour = GREY;
}

static void jobs_row(int k, struct row *r)
{
	const struct xi_stats *st = &zone->stats;
	int job = k ? st->sub_job : st->job;

	snprintf(r->left, sizeof(r->left), "%s",
		 k ? "Support Job" : "Main Job");
	if (job && job <= JOBS)
		snprintf(r->right, sizeof(r->right), "%s %u", job_long[job - 1],
			 k ? st->sub_level : st->level);
}

static void job_list_row(int k, struct row *r)
{
	const struct xi_stats *st = &zone->stats;

	snprintf(r->left, sizeof(r->left), "%s", job_long[k]);
	if (job_level(k + 1))
		snprintf(r->right, sizeof(r->right), "L.%d", job_level(k + 1));
	if (k + 1 == (job_main ? st->job : st->sub_job))
		r->colour = GOLD;
	else if (!job_open(k))
		r->colour = GREY;
}

/*
 * Status past our profile: the skills, as the game numbers them, and our
 * effects. Left and Right change the section. A skill is a word in the
 * server's skill block (0x080 for combat and magic, 0x0E0 for crafts).
 */
enum {
	STAT_PROFILE,
	STAT_COMBAT,
	STAT_MAGIC,
	STAT_CRAFT,
	STAT_EFFECTS,
	STAT_SECTIONS
};
#define FIRST_MAGIC 32
#define FIRST_CRAFT 48
static const char *const stat_title[STAT_SECTIONS] = {
	"Status", "Combat Skills", "Magic Skills", "Craft Skills", "Effects",
};
static const char *const craft_rank[] = {
	"Amateur",    "Recruit",   "Initiate", "Novice", "Apprentice",
	"Journeyman", "Craftsman", "Artisan",  "Adept",	 "Veteran",
	"Expert",     "Authority", "Luminary", "Master",
};
static const struct {
	uint8_t id;
	const char *name;
} skill[] = {
	{ 1, "Hand-to-Hand" },
	{ 2, "Dagger" },
	{ 3, "Sword" },
	{ 4, "Great Sword" },
	{ 5, "Axe" },
	{ 6, "Great Axe" },
	{ 7, "Scythe" },
	{ 8, "Polearm" },
	{ 9, "Katana" },
	{ 10, "Great Katana" },
	{ 11, "Club" },
	{ 12, "Staff" },
	{ 22, "Automaton Melee" },
	{ 23, "Automaton Archery" },
	{ 24, "Automaton Magic" },
	{ 25, "Archery" },
	{ 26, "Marksmanship" },
	{ 27, "Throwing" },
	{ 28, "Guard" },
	{ 29, "Evasion" },
	{ 30, "Shield" },
	{ 31, "Parrying" },
	{ 32, "Divine Magic" },
	{ 33, "Healing Magic" },
	{ 34, "Enhancing Magic" },
	{ 35, "Enfeebling Magic" },
	{ 36, "Elemental Magic" },
	{ 37, "Dark Magic" },
	{ 38, "Summoning Magic" },
	{ 39, "Ninjutsu" },
	{ 40, "Singing" },
	{ 41, "String Instrument" },
	{ 42, "Wind Instrument" },
	{ 43, "Blue Magic" },
	{ 44, "Geomancy" },
	{ 45, "Handbell" },
	{ 48, "Fishing" },
	{ 49, "Woodworking" },
	{ 50, "Smithing" },
	{ 51, "Goldsmithing" },
	{ 52, "Clothcraft" },
	{ 53, "Leathercraft" },
	{ 54, "Bonecraft" },
	{ 55, "Alchemy" },
	{ 56, "Cooking" },
	{ 57, "Synergy" },
};
#define SKILLS ((int)ARRAY_SIZE(skill))

/* fills ids with the section's rows (a skill's place, or an effect) */
static int stat_rows(void)
{
	int i, m = 0;

	if (stat_sec == STAT_EFFECTS) {
		for (i = 0; i < XI_EFFECTS && m < 1024; i++)
			if (zone->effects[i] && zone->effects[i] != 0xFF)
				ids[m++] = zone->effects[i];
		return m;
	}
	for (i = 0; i < SKILLS; i++) {
		int id = skill[i].id;

		if ((stat_sec == STAT_COMBAT && id < FIRST_MAGIC) ||
		    (stat_sec == STAT_MAGIC && id >= FIRST_MAGIC &&
		     id < FIRST_CRAFT) ||
		    (stat_sec == STAT_CRAFT && id >= FIRST_CRAFT))
			ids[m++] = (u16)i;
	}
	return m;
}

static void stat_row(int k, struct row *r)
{
	unsigned int w;
	int id, at;

	if (stat_sec == STAT_EFFECTS) {
		snprintf(r->left, sizeof(r->left), "%s",
			 name_in(&g_statuses, ids[k]));
		return;
	}
	id = skill[ids[k]].id;
	at = id >= FIRST_CRAFT ? 0xE0 + 2 * (id - FIRST_CRAFT) : 0x80 + 2 * id;
	w = zone->skills[at] | zone->skills[at + 1] << 8;
	snprintf(r->left, sizeof(r->left), "%s", skill[ids[k]].name);
	if (id >= FIRST_CRAFT && (w & 31) < 14)
		snprintf(r->right, sizeof(r->right), "%u %s", w >> 5 & 0x3FF,
			 craft_rank[w & 31]);
	else if (id >= FIRST_CRAFT)
		snprintf(r->right, sizeof(r->right), "%u", w >> 5 & 0x3FF);
	else
		snprintf(r->right, sizeof(r->right), "%u%s", w & 0x7FFF,
			 w & 0x8000 ? " capped" : "");
	if (!w)
		r->colour = GREY;
}

static void menu_row(int k, struct row *r)
{
	const struct xi_item *it;

	switch (page) {
	case PAGE_STATUS:
		stat_row(k, r);
		return;
	case PAGE_OPTIONS:
		if (topic == TOPIC_NONE) {
			snprintf(r->left, sizeof(r->left), "%s",
				 k < TOPICS ? topic_label[k] :
					      "Leave Mog House");
			return;
		}
		if (topic == TOPIC_NAMES) {
			if (!k) {
				snprintf(r->left, sizeof(r->left), "Size");
				snprintf(r->right, sizeof(r->right), "%s",
					 nametag_size_name(nametag_size()));
				return;
			}
			snprintf(r->left, sizeof(r->left), "%s",
				 nametag_group_name(k - 1));
			snprintf(r->right, sizeof(r->right), "%s",
				 nametag_show_name(nametag_show(k - 1)));
			return;
		}
		if (topic == TOPIC_DIALOG) {
			enum dialog_type t = (enum dialog_type)(k / 2);
			int s = dialogopt_auto(t);

			if (k & 1) {
				snprintf(r->left, sizeof(r->left),
					 "%s: moves on", dialogopt_type_name(t));
				snprintf(r->right, sizeof(r->right),
					 s ? "after %d s" : "on A", s);
				return;
			}
			snprintf(r->left, sizeof(r->left), "%s: box",
				 dialogopt_type_name(t));
			snprintf(r->right, sizeof(r->right), "%s",
				 dialogopt_band(t) ? "Band" : "Window");
			return;
		}
		if (k == CAMERA_NEAR) {
			snprintf(r->left, sizeof(r->left), "Near plane");
			snprintf(r->right, sizeof(r->right), "%d/16 yalm",
				 map3d_near());
			return;
		}
		if (k == CAMERA_WEATHER) {
			snprintf(r->left, sizeof(r->left), "Weather");
			snprintf(r->right, sizeof(r->right), "%s",
				 weather_on() ? "Shown" : "Off");
			return;
		}
		if (k == CAMERA_DEPTH) {
			snprintf(r->left, sizeof(r->left), "Depth buffer");
			snprintf(r->right, sizeof(r->right), "%s",
				 map3d_wbuf() ? "W" : "Z");
			return;
		}
		if (k == CAMERA_FOLLOW) {
			snprintf(r->left, sizeof(r->left), "3D camera");
			snprintf(r->right, sizeof(r->right), "%s",
				 camera_follows() ? "Follow" : "Free");
			return;
		}
		snprintf(r->left, sizeof(r->left), "Camera");
		snprintf(r->right, sizeof(r->right), "%s",
			 camera_label[camera_mode()]);
		return;
	case PAGE_MAGIC:
		if (kind < 0)
			snprintf(r->left, sizeof(r->left), "%s",
				 magic_name(-1, ids[k]));
		else
			spell_row_of(k, r);
		return;
	case PAGE_ABILITY:
		if (kind < 0)
			snprintf(r->left, sizeof(r->left), "%s",
				 ability_name(-1, ids[k]));
		else
			ability_row_of(k, r);
		return;
	case PAGE_SKILL:
		snprintf(r->left, sizeof(r->left), "%s",
			 ability_name(ABIL_SKILL, ids[k]));
		if (zone->tp < 1000 || !g_engaged)
			r->colour = GREY;
		return;
	case PAGE_ITEMS:
		it = &zone->bag[0][ids[k]];
		snprintf(r->left, sizeof(r->left), "%s", item_name(it->id));
		if (it->count > 1)
			snprintf(r->right, sizeof(r->right), "x%lu",
				 (unsigned long)it->count);
		if (worn_slot(zone, 0, ids[k]) ||
		    it->lock == XI_LOCK_LINKSHELL)
			r->colour = WORN;
		return;
	case PAGE_WORN:
		if (k >= WORN_SLOTS) {
			snprintf(r->left, sizeof(r->left), "%s",
				 k == WORN_LOCK ? "Lockstyle: keep this look" :
						  "Lockstyle: off");
			return;
		}
		it = worn_item(zone, k);
		snprintf(r->left, sizeof(r->left), "%-6s%s", g_slot_name[k],
			 it ? item_name(it->id) : "-");
		if (!it)
			r->colour = GREY;
		return;
	case PAGE_PICK:
		pick_row(k, r);
		return;
	case PAGE_JOBS:
		jobs_row(k, r);
		return;
	case PAGE_JOB_LIST:
		job_list_row(k, r);
		return;
	case PAGE_ACTIONS:
		if (k < ACTIONS)
			snprintf(r->left, sizeof(r->left), "%s", action[k].name);
		else
			snprintf(r->left, sizeof(r->left), "/%s",
				 emote[k - ACTIONS]);
		return;
	}
}

/* the Actions page's row k as a macro line, and its name */
static void action_line(int k, char *name, size_t nsize, char *line,
			size_t lsize)
{
	if (k < ACTIONS) {
		snprintf(name, nsize, "%s", action[k].name);
		snprintf(line, lsize, "%s", action[k].line);
	} else {
		snprintf(name, nsize, "%s", emote[k - ACTIONS]);
		snprintf(line, lsize, "/%s", emote[k - ACTIONS]);
	}
}

static void enter(int to)
{
	if (to == PAGE_STATUS)
		stat_sec = 0;
	page = to;
	kind = -1;
	count();
	list_move(0, n, PAGE_ROWS, cursor(), first());
}

static void enter_kind(int k)
{
	kind = k;
	count();
	list_move(0, n, PAGE_ROWS, cursor(), first());
}

/* Equipment's slot k: what may be worn there, the cursor on what is */
static void enter_pick(int k)
{
	const struct xi_worn *w = &zone->worn[k];
	int i;

	pick_slot = k;
	pick_age = PICK_REFRESH;
	enter(PAGE_PICK);
	at[PAGE_PICK] = top[PAGE_PICK] = 0;
	for (i = 1; i < n && w->slot; i++)
		if (picks[i].bag == w->bag && picks[i].slot == w->slot)
			at[PAGE_PICK] = i;
	list_move(0, n, PAGE_ROWS, &at[PAGE_PICK], &top[PAGE_PICK]);
}

/*
 * The server keeps a look of its own while a lockstyle holds, so a change
 * of gear shows nothing. Keeps the look of what we wear now, or lets the
 * lockstyle go.
 */
static void lockstyle(bool keep)
{
	struct xi_set_piece p[WORN_SLOTS];
	int k, n = 0;

	for (k = 0; keep && k < WORN_SLOTS; k++) {
		const struct xi_worn *w = &zone->worn[k];

		if (!w->slot || w->bag >= XI_BAGS)
			continue;
		p[n].slot = w->slot;
		p[n].bag = w->bag;
		p[n].kind = (uint8_t)k;
		p[n++].item = zone->bag[w->bag][w->slot].id;
	}
	xi_zone_lockstyle(zone, keep ? p : NULL, keep ? n : 0);
	chat_line(0, keep ? "Your lockstyle is on." : "Your lockstyle is off.");
}

/* pick k worn, or what is in the slot taken off, and back */
static void wear(int k)
{
	const struct pick *p = &picks[k];

	if (p->bag == PICK_REMOVE)
		xi_zone_equip(zone, 0, 0, pick_slot);
	else
		xi_zone_equip(zone, p->bag, p->slot, pick_slot);
	log_line("equip %d from %u/%u\n", pick_slot, p->bag, p->slot);
	enter(PAGE_WORN);
}

/* Change Job's main (k 0) or support job, the cursor on the one held */
static void enter_jobs(int k)
{
	int job = k ? zone->stats.sub_job : zone->stats.job;

	job_main = !k;
	enter(PAGE_JOB_LIST);
	at[PAGE_JOB_LIST] = job ? job - 1 : 0;
	list_move(0, n, PAGE_ROWS, &at[PAGE_JOB_LIST], &top[PAGE_JOB_LIST]);
}

static void change_job(int k)
{
	u8 job = (u8)(k + 1);

	if (!job_open(k))
		return;
	xi_zone_job(zone, job_main ? job : 0, job_main ? 0 : job);
	log_line("change %s job to %u\n", job_main ? "main" : "support", job);
	enter(PAGE_JOBS);
}

/* a spell, ability or weapon skill on the target, or on us */
static void use(int action, u16 id, bool on_us)
{
	int us = use_on_us(zone, action, id, g_target, on_us);
	u32 who = us ? zone->login->character : zone->entity[g_target].id;
	u16 index = us ? zone->self_index : (u16)g_target;

	if (action == XI_JOB_ABILITY)
		ability_used(id);
	xi_zone_use(zone, who, index, action, id);
	log_line("use %d %u on %08lx\n", action, id, (unsigned long)who);
}

/* the menu shut, for what a square does outside it */
static void shut(void)
{
	open = false;
	page = PAGE_TOP;
}

static void choose_square(int id)
{
	switch (id) {
	case SQUARE_STATUS:
		enter(PAGE_STATUS);
		return;
	case SQUARE_WORN:
		enter(PAGE_WORN);
		return;
	case SQUARE_ITEMS:
		enter(PAGE_ITEMS);
		return;
	case SQUARE_MAGIC:
		enter(PAGE_MAGIC);
		return;
	case SQUARE_ABILITY:
		enter(PAGE_ABILITY);
		return;
	case SQUARE_SKILL:
		enter(PAGE_SKILL);
		return;
	case SQUARE_ACTIONS:
		enter(PAGE_ACTIONS);
		return;
	case SQUARE_CONFIG:
		topic = TOPIC_NONE;
		enter(PAGE_OPTIONS);
		return;
	case SQUARE_MORE:
		enter(PAGE_MORE);
		return;
	case SQUARE_JOB:
		enter(PAGE_JOBS);
		return;
	case SQUARE_MAP:
		shut();
		tab_show(TAB_MAP);
		return;
	case SQUARE_PHOTO:
		shut();
		photo_enter();
		return;
	case SQUARE_GALLERY:
		gallery_open();
		return;
	}
	if (!zone)
		return;
	switch (id) {
	case SQUARE_PARTY:
		group_open(zone, GROUP_PARTY);
		break;
	case SQUARE_SEARCH:
		group_open(zone, GROUP_SEARCH);
		break;
	case SQUARE_LINKSHELL:
		group_open(zone, GROUP_LINKSHELL);
		break;
	case SQUARE_QUESTS:
		logs_open(zone, LOG_QUESTS);
		break;
	case SQUARE_MISSIONS:
		logs_open(zone, LOG_MISSIONS);
		break;
	case SQUARE_KEY_ITEMS:
		logs_open(zone, LOG_KEY_ITEMS);
		break;
	case SQUARE_ROE:
		records_open(zone, RECORDS_ROE);
		break;
	case SQUARE_UNITY:
		records_open(zone, RECORDS_UNITY);
		break;
	case SQUARE_SYNTH:
		craft_open(zone, -1);
		break;
	case SQUARE_TRADE:
		shop_trade(zone);
		break;
	case SQUARE_BAZAAR:
		shop_prices(zone);
		break;
	case SQUARE_DBOX:
		shop_dbox(zone);
		break;
	case SQUARE_VISITORS:
		xi_zone_mog_open(zone, !zone->mog_open);
		break;
	case SQUARE_FISH:
		shut();
		fishing_cast(zone);
		break;
	case SQUARE_LOGOUT:
		shut();
		tab_show(TAB_LOG);
		shop_logout(zone);
		break;
	}
}

/* the row k chosen: with A on_us is false, with Y true */
static void choose(int k, bool on_us)
{
	if (page == PAGE_STATUS)
		return;
	if (squares()) {
		choose_square(square_id(k));
		return;
	}
	if (page == PAGE_ACTIONS) {
		char name[HB_NAME], line[HB_LINE];

		action_line(k, name, sizeof(name), line, sizeof(line));
		shut();
		macro_line_now(zone, line);
		return;
	}
	if (page == PAGE_OPTIONS) {
		if (topic == TOPIC_NONE) {
			if (k == TOPICS) {
				shop_leave_house(zone);
				return;
			}
			topic = k;
			at[PAGE_OPTIONS] = top[PAGE_OPTIONS] = 0;
			count();
		} else if (topic == TOPIC_CAMERA && k == CAMERA_MODE) {
			camera_set_mode((camera_mode() + 1) % CAMERAS);
		} else if (topic == TOPIC_CAMERA && k == CAMERA_NEAR) {
			map3d_set_near(map3d_near() >= 32 ? 4 :
						       map3d_near() * 2);
		} else if (topic == TOPIC_CAMERA && k == CAMERA_WEATHER) {
			weather_set_on(!weather_on());
		} else if (topic == TOPIC_CAMERA && k == CAMERA_DEPTH) {
			map3d_set_wbuf(!map3d_wbuf());
		} else if (topic == TOPIC_CAMERA) {
			camera_set_follows(!camera_follows());
		} else if (topic == TOPIC_NAMES && !k) {
			nametag_set_size((nametag_size() + 1) % NAMETAG_SIZES);
		} else if (topic == TOPIC_NAMES) {
			nametag_set(k - 1, (nametag_show(k - 1) + 1) %
						   NAMETAG_SHOWS);
		} else if (k & 1) {
			dialogopt_next_auto((enum dialog_type)(k / 2));
		} else {
			dialogopt_set_band((enum dialog_type)(k / 2),
					   !dialogopt_band(
						   (enum dialog_type)(k / 2)));
		}
		return;
	}
	if (page == PAGE_JOBS) {
		enter_jobs(k);
		return;
	}
	if (page == PAGE_JOB_LIST) {
		change_job(k);
		return;
	}
	if (choosing_kind()) {
		enter_kind(ids[k]);
		return;
	}
	if (page == PAGE_MAGIC)
		use(XI_MAGIC, ids[k], on_us);
	else if (page == PAGE_SKILL ||
		 (page == PAGE_ABILITY && kind == ABIL_SKILL))
		use(XI_WEAPON_SKILL, ids[k], on_us);
	else if (page == PAGE_ABILITY && kind == ABIL_JOB)
		use(XI_JOB_ABILITY, ids[k], on_us);
	else if (page == PAGE_ABILITY && kind == ABIL_PET)
		use(XI_JOB_ABILITY, ids[k] + 512, on_us);
	else if (page == PAGE_WORN && k >= WORN_SLOTS)
		lockstyle(k == WORN_LOCK);
	else if (page == PAGE_WORN)
		enter_pick(k);
	else if (page == PAGE_PICK)
		wear(k);
	/* gear with A is worn or taken off, as the game's Items does */
	else if (page == PAGE_ITEMS && !on_us && item_wear(zone, ids[k]))
		return;
	else if (page == PAGE_ITEMS && !on_us &&
		 craft_crystal(zone->bag[0][ids[k]].id))
		craft_open(zone, ids[k]);
	/* an item goes on us, or with Y on the target if one of our party */
	else if (page == PAGE_ITEMS)
		item_on(zone, ids[k],
			on_us && g_target >= 0 &&
					target_in_party(zone, g_target) ?
				g_target :
				-1);
}

static void back(void)
{
	if (page == PAGE_TOP) {
		open = false;
		tab_show(TAB_LOG);
	} else if (page == PAGE_PICK)
		enter(PAGE_WORN);
	else if (page == PAGE_OPTIONS && topic != TOPIC_NONE) {
		topic = TOPIC_NONE;
		enter(PAGE_OPTIONS);
	} else if (page == PAGE_JOBS)
		enter(PAGE_MORE);
	else if (page == PAGE_JOB_LIST)
		enter(PAGE_JOBS);
	else if (in_kind())
		enter_kind(-1);
	else
		enter(PAGE_TOP);
}

/* the entry at the cursor as a cross bar slot; HB_EMPTY for none */
static struct hb_slot menu_slot(int k)
{
	struct hb_slot s = { HB_EMPTY, 0 };

	if (k >= n || choosing_kind() || !zone)
		return s;
	s.id = ids[k];
	if (page == PAGE_MAGIC)
		s.kind = HB_MAGIC;
	else if (page == PAGE_SKILL)
		s.kind = HB_SKILL;
	else if (page == PAGE_ABILITY)
		s.kind = kind == ABIL_JOB   ? HB_ABILITY :
			 kind == ABIL_SKILL ? HB_SKILL :
			 kind == ABIL_PET   ? HB_PET :
					      HB_EMPTY;
	else if (page == PAGE_ITEMS) {
		s.kind = HB_ITEM;
		s.id = zone->bag[0][ids[k]].id;
	} else if (page == PAGE_ACTIONS) {
		char name[HB_NAME], line[HB_LINE];
		int m;

		action_line(k, name, sizeof(name), line, sizeof(line));
		m = crossbar_macro(name, line);
		if (m >= 0) {
			s.kind = HB_MACRO;
			s.id = (u16)m;
		}
	}
	return s;
}

/* the pages other files draw, shut */
static void close_pages(void)
{
	logs_close();
	records_close();
	bags_close();
	group_close();
	craft_close();
	gallery_close();
}

void menu_command(struct xi_zone *z, enum menu_list to)
{
	static const int pages[] = { PAGE_MAGIC, PAGE_ABILITY, PAGE_SKILL,
				     PAGE_ITEMS, PAGE_MAGIC };

	zone = z;
	open = true;
	tab_show(TAB_MENU);
	close_pages();
	enter(pages[to]);
	if (to == MENU_TRUST)
		enter_kind(MAGIC_TRUST);
}

void menu_moogle(struct xi_zone *z)
{
	static uint32_t seen;

	zone = z;
	if (z->mog_menus == seen)
		return;
	seen = z->mog_menus;
	if (!own_house())
		return;
	open = true;
	tab_show(TAB_MENU);
	close_pages();
	enter(PAGE_MORE);
	at[PAGE_MORE] = SQUARE_DBOX - MORE_FIRST;
}

void menu_group(struct xi_zone *z, enum group_page to)
{
	zone = z;
	open = true;
	tab_show(TAB_MENU);
	close_pages();
	enter(PAGE_TOP);
	group_open(z, to);
}

/* the square under a touch, or -1 */
static int square_at(int px, int py)
{
	int k;

	if (py < GRID_Y * 8 || py >= HINT_Y * 8)
		return -1;
	k = (py - GRID_Y * 8) / (grid_h() * 8) * 2 + px / (GRID_W * 8);
	return k < squares() ? k : -1;
}

/* the D-pad over the squares, round at each edge */
static void square_move(uint32_t down, int *c)
{
	int column = *c % 2, rows = (squares() - column + 1) / 2;

	if (down & KEY_UP)
		*c = (*c / 2 + rows - 1) % rows * 2 + column;
	if (down & KEY_DOWN)
		*c = (*c / 2 + 1) % rows * 2 + column;
	if (down & (KEY_LEFT | KEY_RIGHT) && (*c ^ 1) < squares())
		*c ^= 1;
}

uint32_t menu_input(struct xi_zone *z, uint32_t down, uint32_t held,
		    int touch_x, int touch_y)
{
	const uint32_t mine = KEY_A | KEY_B | KEY_X | KEY_Y | KEY_START |
			      KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT;
	int k, *c;

	zone = z;
	if (down & KEY_START && !menu_open()) {
		open = true;
		tab_show(TAB_MENU);
		close_pages();
		enter(PAGE_TOP);
		sound_play(SOUND_CONFIRM);
		return down & ~mine;
	}
	if (tab_shown() != TAB_MENU)
		return down;
	/*
	 * A log, bag, group, synthesis or gallery page has the buttons, but
	 * for START which closes the menu
	 */
	if (logs_shown() || records_shown() || bags_shown() || group_shown() ||
	    craft_shown() || gallery_shown()) {
		if (down & KEY_START && !group_typing()) {
			close_pages();
			open = false;
			page = PAGE_TOP;
			tab_show(TAB_LOG);
			sound_play(SOUND_CANCEL);
		} else if (logs_shown()) {
			logs_input(z, down, touch_y);
		} else if (records_shown()) {
			k = records_input(z, down, touch_y);
			if (k) {
				records_close();
				group_unity(z, k);
			}
		} else if (group_shown()) {
			group_input(z, down, touch_x, touch_y);
		} else if (craft_shown()) {
			craft_input(z, down, touch_y);
		} else if (gallery_shown()) {
			gallery_input(down, touch_y);
		} else {
			bags_input(z, down, touch_y);
		}
		return down & ~mine;
	}
	if ((page == PAGE_JOBS || page == PAGE_JOB_LIST) && !own_house())
		enter(PAGE_TOP);
	count();
	c = cursor();
	if (squares() && *c >= squares())
		*c = 0;
	/* Right: the item's actions. Left or the title: the bags. */
	if (open && page == PAGE_ITEMS && z && down & KEY_RIGHT && *c < n) {
		bags_act(z, ids[*c],
			 g_target >= 0 && target_in_party(z, g_target) ?
				 g_target :
				 -1);
		sound_play(SOUND_CONFIRM);
		return down & ~mine;
	}
	if (open && page == PAGE_ITEMS && z &&
	    (down & KEY_LEFT || (down & KEY_TOUCH && touch_y / 8 == TAB_Y))) {
		bags_open(z, *c);
		sound_play(SOUND_CONFIRM);
		return down & ~mine;
	}
	if (down & KEY_TOUCH) {
		k = squares() ? square_at(touch_x, touch_y) :
				page_row_at(touch_y, n, *first());
		/* a touch picks a row, and a second on it chooses it */
		if (k >= 0 && open && k == *c &&
		    (z || squares() || page == PAGE_OPTIONS)) {
			sound_play(SOUND_CONFIRM);
			choose(k, false);
		} else if (k >= 0) {
			sound_play(SOUND_MOVE);
			*c = k;
		}
		if (k >= 0)
			open = true;
		return down;
	}
	if (!open)
		return down;
	if (held & (KEY_L | KEY_R)) {
		int layer = crossbar_held(held);
		int slot = crossbar_slot(layer, down);
		struct hb_slot s;

		if (slot < 0)
			return down;
		s = menu_slot(*c);
		if (!s.kind)
			return down;
		crossbar_set(layer, slot, s);
		return down & ~mine;
	}
	if (down & KEY_START) {
		open = false;
		page = PAGE_TOP;
		tab_show(TAB_LOG);
		sound_play(SOUND_CANCEL);
		return down & ~mine;
	}
	k = *c;
	if (page == PAGE_STATUS && down & (KEY_LEFT | KEY_RIGHT)) {
		stat_sec = (stat_sec + STAT_SECTIONS +
			    (down & KEY_RIGHT ? 1 : -1)) %
			   STAT_SECTIONS;
		at[PAGE_STATUS] = top[PAGE_STATUS] = 0;
		count();
		sound_play(SOUND_MOVE);
		return down & ~mine;
	}
	if (squares())
		square_move(down, c);
	else
		list_move(down, n, PAGE_ROWS, c, first());
	if (*c != k)
		sound_play(SOUND_MOVE);
	if (down & KEY_B) {
		sound_play(SOUND_CANCEL);
		back();
	} else if (down & (KEY_A | KEY_Y) && *c < n &&
		   (z || squares() || page == PAGE_OPTIONS)) {
		sound_play(SOUND_CONFIRM);
		choose(*c, down & KEY_Y);
	}
	return down & ~mine;
}

static void stat_line(int row, int col, const char *label, const char *v)
{
	page_text(row, col, label, GREY);
	page_text(row, col + 14 - (int)strlen(v), v, WHITE);
}

/* our jobs and levels ("WAR75/NIN37"), or "" before the server says */
static void jobs_text(char *out, size_t size)
{
	const struct xi_stats *s = zone ? &zone->stats : NULL;

	out[0] = 0;
	if (!s || !s->level)
		return;
	if (s->sub_level)
		snprintf(out, size, "%s%u/%s%u", job_name(s->job), s->level,
			 job_name(s->sub_job), s->sub_level);
	else
		snprintf(out, size, "%s%u", job_name(s->job), s->level);
}

/* Status: our jobs, HP, MP and TP, attack and defence, the 7 stats */
static void draw_status(void)
{
	static const char *const stat[7] = { "STR", "DEX", "VIT", "AGI",
					     "INT", "MND", "CHR" };
	const struct xi_stats *s = &zone->stats;
	char v[24];
	int i;

	jobs_text(v, sizeof(v));
	if (stat_sec) {
		count();
		page_list(stat_title[stat_sec], v, n, at[PAGE_STATUS],
			  top[PAGE_STATUS], menu_row, "None.",
			  "Left/Right section  B back");
		return;
	}
	page_list("Status", v, 0, 0, 0, menu_row, NULL,
		  "Right skills and effects  B back");
	snprintf(v, sizeof(v), "%lu/%ld", (unsigned long)zone->hp,
		 (long)s->hp_max);
	stat_line(TAB_Y + 2, 1, "HP", v);
	snprintf(v, sizeof(v), "%lu/%ld", (unsigned long)zone->mp,
		 (long)s->mp_max);
	stat_line(TAB_Y + 3, 1, "MP", v);
	snprintf(v, sizeof(v), "%lu", (unsigned long)zone->tp);
	stat_line(TAB_Y + 4, 1, "TP", v);
	snprintf(v, sizeof(v), "%d", s->attack);
	stat_line(TAB_Y + 6, 1, "Attack", v);
	snprintf(v, sizeof(v), "%d", s->defence);
	stat_line(TAB_Y + 7, 1, "Defence", v);
	snprintf(v, sizeof(v), "%lu", (unsigned long)zone->bag[0][0].count);
	stat_line(TAB_Y + 9, 1, "Gil", v);
	for (i = 0; i < 7; i++) {
		snprintf(v, sizeof(v), s->bonus[i] ? "%u%+d" : "%u", s->base[i],
			 s->bonus[i]);
		stat_line(TAB_Y + 2 + i, 17, stat[i], v);
	}
}

static const char *keys_of(void)
{
	if (page == PAGE_TOP)
		return "A choose  B close";
	if (page == PAGE_MORE || page == PAGE_JOBS || page == PAGE_JOB_LIST)
		return "A choose  B back";
	if (page == PAGE_ITEMS)
		return "A use or wear  Y on target  Right actions  Left bags";
	if (page == PAGE_ACTIONS)
		return "A do  L/R+key bind  B back";
	if (page == PAGE_WORN || page == PAGE_OPTIONS)
		return "A change  B back";
	if (page == PAGE_PICK)
		return "A wear  B back";
	if (page == PAGE_ABILITY && kind == ABIL_TRAIT)
		return "B back";
	if (choosing_kind())
		return "A choose  B back";
	return "A on target  Y on you  B back";
}

/* a page of squares, the one at lit highlighted, our jobs in the title */
static void draw_squares(int lit)
{
	char jobs[24];
	int k;

	jobs_text(jobs, sizeof(jobs));
	page_clear(TAB_Y, TAB_Y + TAB_ROWS);
	page_frame(0, TAB_Y, PAGE_COLS, 1, false);
	page_text(TAB_Y, 1, page == PAGE_MORE ? "More" : "Main Menu", GOLD);
	page_text(TAB_Y, PAGE_COLS - 1 - (int)strlen(jobs), jobs, WHITE);
	for (k = 0; k < squares(); k++) {
		int id = square_id(k);
		int x = k % 2 * GRID_W, y = GRID_Y + k / 2 * grid_h();
		const char *name = id != SQUARE_VISITORS ? square_name[id] :
				   zone->mog_open	 ? "Shut House" :
							   "Open House";

		/* a short square has room for its name in a thin frame only */
		if (grid_h() == GRID_SHORT)
			page_card(x, y, GRID_W, GRID_SHORT, k == lit);
		else
			page_frame(x, y, GRID_W, GRID_H, k == lit);
		page_text(y + grid_h() - 2,
			  x + (GRID_W - (int)strlen(name)) / 2, name,
			  k == lit ? GOLD : WHITE);
	}
}

/* the band's help for the row under the cursor, where it has one */
static void describe_row(int k)
{
	const struct pick *p;

	if (k < 0 || k >= n)
		return;
	switch (page) {
	case PAGE_MAGIC:
		if (kind >= 0)
			describe_spell(ids[k]);
		break;
	case PAGE_ABILITY:
		if (kind >= 0)
			describe_ability(kind, ids[k]);
		break;
	case PAGE_SKILL:
		describe_ability(ABIL_SKILL, ids[k]);
		break;
	case PAGE_ITEMS:
		describe_item(zone->bag[0][ids[k]].id);
		break;
	case PAGE_WORN:
		if (k < WORN_SLOTS && worn_item(zone, k))
			describe_item(worn_item(zone, k)->id);
		break;
	case PAGE_PICK:
		p = &picks[k];
		if (p->bag != PICK_REMOVE)
			describe_item(zone->bag[p->bag][p->slot].id);
		break;
	}
}

void menu_draw(void)
{
	char title[32], corner[24] = "";

	if (!open) {
		draw_squares(-1);
		page_keys("START or a touch opens");
		return;
	}
	if (logs_shown()) {
		logs_draw(zone);
		return;
	}
	if (records_shown()) {
		records_draw(zone);
		return;
	}
	if (bags_shown()) {
		bags_draw(zone);
		return;
	}
	if (group_shown()) {
		group_draw(zone);
		return;
	}
	if (craft_shown()) {
		craft_draw(zone);
		return;
	}
	if (gallery_shown()) {
		gallery_draw();
		return;
	}
	if (squares()) {
		draw_squares(*cursor());
		page_keys(keys_of());
		return;
	}
	if (page != PAGE_OPTIONS && !zone) {
		page_list(page_name[page], NULL, 0, 0, 0, menu_row,
			  "Not signed in.", "B back");
		return;
	}
	if (page == PAGE_STATUS) {
		draw_status();
		return;
	}
	if ((page == PAGE_JOBS || page == PAGE_JOB_LIST) && !own_house())
		enter(PAGE_TOP);
	if (squares()) {
		draw_squares(*cursor());
		page_keys(keys_of());
		return;
	}
	count();
	snprintf(title, sizeof(title), "%s",
		 page == PAGE_MAGIC && kind >= 0   ? magic_kind_name[kind] :
		 page == PAGE_ABILITY && kind >= 0 ? ability_kind_name[kind] :
		 page == PAGE_PICK		   ? g_slot_name[pick_slot] :
		 page == PAGE_JOB_LIST ?
				     (job_main ? "Main Job" : "Support Job") :
				     page_name[page]);
	if (page == PAGE_ITEMS)
		snprintf(corner, sizeof(corner), "%d/%d", n,
			 zone->bag_size[0] ? zone->bag_size[0] - 1 : 80);
	else if (page != PAGE_WORN && page != PAGE_PICK &&
		 page != PAGE_OPTIONS && page != PAGE_JOBS &&
		 page != PAGE_JOB_LIST && page != PAGE_ACTIONS)
		snprintf(corner, sizeof(corner), "MP %lu TP %lu",
			 (unsigned long)zone->mp, (unsigned long)zone->tp);
	describe_row(*cursor());
	page_list(title, corner, n, *cursor(), *first(), menu_row, "None known.",
		  keys_of());
}
