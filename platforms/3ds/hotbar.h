/*
 * The cross hotbar: six layers of eight actions, used by holding ZL, ZR
 * or R (a layer each), or by tapping one and holding it again (three
 * more), then pressing a D-pad or face button. This file keeps the
 * slots, the named presets of them, the macros and their file, and
 * parses macro lines. zone_main.c draws the bar, binds slots from its
 * menus and does the actions.
 */
#ifndef HOTBAR_H
#define HOTBAR_H

#include <stdint.h>

/* ZL, ZR, ZL tapped twice, ZR tapped twice, R, R tapped twice */
#define HB_LAYERS 6
/* D-pad up, right, down, left, then X, A, B, Y: each diamond clockwise */
#define HB_SLOTS 8
#define HB_PRESETS 16
#define HB_MACROS 40
#define HB_LINES 6
#define HB_LINE 64
#define HB_NAME 32

enum hb_kind {
	HB_EMPTY,
	HB_MAGIC, /* a spell's number */
	HB_ABILITY, /* a job ability's number */
	HB_PET, /* a pet command's, as the Abilities list numbers it */
	HB_SKILL, /* a weapon skill's */
	HB_ITEM, /* an item's number: the first of them in the inventory */
	HB_MACRO, /* a macro's place in the list */
	HB_KINDS
};

struct hb_slot {
	uint8_t kind;
	uint16_t id;
};

struct hb_preset {
	char name[HB_NAME];
	uint8_t job; /* loaded when this job comes in; 0 for none */
	struct hb_slot slot[HB_LAYERS][HB_SLOTS];
};

struct hb_macro {
	char name[HB_NAME];
	uint8_t icon; /* from the library: its job's icon, plus 1; 0 none */
	char line[HB_LINES][HB_LINE];
};

/* A macro of the library (tools/macros3ds.py's macrolib.txt) */
#define HB_LIB_MOST 320
struct hb_lib {
	uint8_t job; /* the game's job number; 0 for any job */
	char title[40];
	char desc[240];
	char line[HB_LINES][HB_LINE];
};

struct hotbar {
	struct hb_preset preset[HB_PRESETS];
	int npresets, current;
	struct hb_macro macro[HB_MACROS];
	int nmacros;
};

/*
 * Reads path; with no file, one empty preset. 1 when read, 0 when there
 * is no such file, -1 when it is there and could not be opened: do not
 * save over it then.
 */
int hb_load(struct hotbar *h, const char *path);
/* Writes path whole or leaves it as it was: 1 when written. */
int hb_save(const struct hotbar *h, const char *path);
/*
 * Adds from's presets and macros after to's, without those to has or
 * empty presets. Slots follow their macros to their new places. Returns
 * how many had no room.
 */
int hb_merge(struct hotbar *to, const struct hotbar *from);

struct hb_slot *hb_slot(struct hotbar *h, int layer, int slot);

/* A copy of the current preset, made current. -1 when there is no room. */
int hb_preset_copy(struct hotbar *h, const char *name);
/* The preset at k removed, unless it is the only one. */
void hb_preset_delete(struct hotbar *h, int k);
/* An empty macro at the end, or -1. */
int hb_macro_new(struct hotbar *h, const char *name);
/* The macro at k removed, and every slot that held it emptied or moved. */
void hb_macro_delete(struct hotbar *h, int k);

/* Reads up to most of the library's macros from path: how many. */
int hb_lib_load(const char *path, struct hb_lib *out, int most);
/*
 * A library macro among ours: the one already copied (same name and
 * first line), or a new copy. -1 when there is no room.
 */
int hb_macro_from_lib(struct hotbar *h, const struct hb_lib *l);
int hb_macro_has_lib(const struct hotbar *h, const struct hb_lib *l);

/*
 * The layer held (0 to HB_LAYERS - 1), or -1, from the buttons held and
 * pressed this frame and the time in milliseconds. A trigger pressed
 * within HB_TWICE_MS of letting it go is the doubled layer. R counts
 * only with r_ok, as most menus page with it.
 */
#define HB_TWICE_MS 250
int hb_layer(uint32_t held, uint32_t down, uint64_t now, int r_ok);
/* The slot of a D-pad or face button pressed, or -1. */
int hb_button_slot(uint32_t down);
/* The slot's button and the layer's name, for the screen */
const char *hb_button_name(int slot);
const char *hb_layer_name(int layer);

/* A macro line, parsed. */
enum hb_verb {
	HB_NONE, /* an empty line */
	HB_CAST, /* /ma "Name" <t> */
	HB_JA, /* /ja: job abilities */
	HB_PETV, /* /pet: pet commands */
	HB_WS, /* /ws */
	HB_USE, /* /item */
	HB_ATTACK, /* /attack: on, or off while fighting */
	HB_TARGET, /* /target <t> */
	HB_WAIT, /* /wait seconds */
	HB_ECHO, /* /echo text: to our log alone */
	HB_SAY, /* chat: kind as xi_zone_say's, 3 a tell to tell_to */
	HB_EQUIP, /* /equip slot "Item" */
	HB_RECAST, /* /recast "Name": its time left, to our log */
	HB_CHECK, /* /check <t> */
	HB_FOLLOW, /* /follow <t> */
	HB_ASSIST, /* /assist <p1>: what they fight */
	HB_BOOK, /* /macro book N or /macro set N: preset N */
	HB_EMOTE, /* /bow <t> and the rest: number the emote's */
	HB_HEAL, /* /heal [on|off]: number 1 on, 2 off, 0 either */
	HB_LOCKON, /* /lockon: the camera held on the target, or let go */
	HB_ATTACKOFF, /* /attackoff */
	HB_MAP, /* /map */
	HB_NEAREST, /* /targetnpc (number 0), /targetpc (1) */
	HB_RANGED, /* /ra <t>: a ranged attack */
	HB_FISH, /* /fish: cast a line */
	HB_LSMES, /* /lsmes [text]: the linkshell's message, or set it */
	HB_SEARCH, /* /sea [all|name]: players here, anywhere, or by name */
	HB_BLACKLIST, /* /blacklist [add|delete name]: or its list */
	HB_MOUNT, /* /mount ["Name"]: that mount, or the list of them */
	HB_DISMOUNT, /* /dismount */
	HB_DIG, /* /dig: on a chocobo, where the server allows it */
	HB_SITCHAIR, /* /sitchair [N|off]: number N, or -1 to stand */
	HB_BAD
};

struct hb_cmd {
	int verb;
	int chat;
	char what[HB_LINE]; /* the action's name, the chat's text */
	char target[16]; /* "t", "me", "bt", "p1"...; "" for none */
	char tell_to[16]; /* a player name: 15 letters at most */
	char slot[12]; /* /equip's slot word, lowercased */
	int number; /* /macro's book or set */
	uint32_t ms; /* to wait: /wait's, or a line's trailing <wait N> */
};

void hb_parse(const char *line, struct hb_cmd *c);

#endif
