/* SPDX-License-Identifier: MIT */
/*
 * The auction house's tree of categories, as the game's: LandSandBoat's
 * item_basic aH numbers. For the file that draws the pages.
 */
#ifndef XI3DS_AHCATS_H
#define XI3DS_AHCATS_H

#include <stdint.h>

struct ah_cat {
	const char *name;
	uint8_t id;
};

struct ah_group {
	const char *name;
	const struct ah_cat *cat;
	int n;
};

#define AH_COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

static const struct ah_cat ah_weapons[] = {
	{ "Hand-to-Hand", 1 },	{ "Daggers", 2 },      { "Swords", 3 },
	{ "Great Swords", 4 },	{ "Axes", 5 },	       { "Great Axes", 6 },
	{ "Scythes", 7 },	{ "Polearms", 8 },     { "Katana", 9 },
	{ "Great Katana", 10 }, { "Clubs", 11 },       { "Staves", 12 },
	{ "Ranged", 13 },	{ "Instruments", 14 }, { "Ammunition", 15 },
	{ "Fishing Gear", 47 }, { "Pet Items", 48 },   { "Grips", 62 },
};

static const struct ah_cat ah_armor[] = {
	{ "Shields", 16 },  { "Head", 17 },  { "Body", 18 }, { "Hands", 19 },
	{ "Legs", 20 },	    { "Feet", 21 },  { "Neck", 22 }, { "Waist", 23 },
	{ "Earrings", 24 }, { "Rings", 25 }, { "Back", 26 },
};

static const struct ah_cat ah_scrolls[] = {
	{ "White Magic", 28 }, { "Black Magic", 29 }, { "Summoning", 30 },
	{ "Ninjutsu", 31 },    { "Songs", 32 },	      { "Geomancy", 45 },
	{ "Dice", 60 },
};

static const struct ah_cat ah_medicines[] = { { "Medicines", 33 } };
static const struct ah_cat ah_furnishings[] = { { "Furnishings", 34 } };
static const struct ah_cat ah_crystals[] = { { "Crystals", 35 } };

static const struct ah_cat ah_materials[] = {
	{ "Smithing", 38 },	{ "Goldsmithing", 39 }, { "Clothcraft", 40 },
	{ "Leathercraft", 41 }, { "Bonecraft", 42 },	{ "Woodworking", 43 },
	{ "Alchemy", 44 },	{ "Alchemy 2", 63 },
};

static const struct ah_cat ah_food[] = {
	{ "Fish", 51 },	      { "Meat & Eggs", 52 }, { "Seafood", 53 },
	{ "Vegetables", 54 }, { "Soups", 55 },	     { "Breads & Rice", 56 },
	{ "Sweets", 57 },     { "Drinks", 58 },	     { "Ingredients", 59 },
};

static const struct ah_cat ah_others[] = {
	{ "Cards", 36 },       { "Cursed Items", 37 }, { "Misc.", 46 },
	{ "Ninja Tools", 49 }, { "Beast-made", 50 },   { "Automaton", 61 },
	{ "Misc. 2", 64 },     { "Misc. 3", 65 },
};

static const struct ah_group ah_groups[] = {
	{ "Weapons", ah_weapons, AH_COUNT(ah_weapons) },
	{ "Armor", ah_armor, AH_COUNT(ah_armor) },
	{ "Scrolls", ah_scrolls, AH_COUNT(ah_scrolls) },
	{ "Medicines", ah_medicines, AH_COUNT(ah_medicines) },
	{ "Furnishings", ah_furnishings, AH_COUNT(ah_furnishings) },
	{ "Materials", ah_materials, AH_COUNT(ah_materials) },
	{ "Food", ah_food, AH_COUNT(ah_food) },
	{ "Crystals", ah_crystals, AH_COUNT(ah_crystals) },
	{ "Others", ah_others, AH_COUNT(ah_others) },
};
#define NGROUPS (AH_COUNT(ah_groups))

#endif
