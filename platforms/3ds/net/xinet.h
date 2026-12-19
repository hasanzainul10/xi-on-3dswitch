/*
 * A FINAL FANTASY XI network client for the 3DS viewer, also built on the
 * PC to test it (tools/build_3ds.py net-test). It speaks to a
 * LandSandBoat server as the game does: the sign-in (xinet_lobby.c), then
 * the zone (xinet_zone.c).
 *
 * The protocol follows LandSandBoat's server (src/login, src/map),
 * xiloader and atom0s's XiPackets, as tools/replay/staticserver.py does
 * from the server's side.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

/* --- crypto (xinet_crypto.c) --- */

void xi_md5(const void *data, size_t n, uint8_t out[16]);

/* FFXI's Blowfish, whose round function differs from the standard one */
struct xi_blowfish {
	uint32_t p[18], s[1024];
};

/* The cipher of a zone key: MD5 of its 20 bytes, cut at the first zero */
void xi_zone_cipher(struct xi_blowfish *bf, const uint8_t key[20]);
/* The cipher of a key of n bytes as it is (the search server's) */
void xi_blowfish_key(struct xi_blowfish *bf, const uint8_t *key, size_t n);
/* ECB over the words (an even count) at p, in place */
void xi_blowfish_run(const struct xi_blowfish *bf, uint8_t *p, size_t words,
		     int encipher);

/*
 * The zone protocol's compression: a fixed prefix code a byte, from the
 * 2048-byte table every LandSandBoat install has as res/compress.dat
 */
struct xi_huffman {
	uint32_t code[256];
	uint8_t bits[256];
	/* the decoding trie: children at 2n and 2n + 1, a leaf 0x8000 | b */
	uint16_t node[2 * 512];
	int nodes;
};

int xi_huffman_init(struct xi_huffman *h, const uint8_t table[2048]);
/* The encoded bytes (a 1, then the bits) and their length in bits + 8 */
size_t xi_huffman_encode(const struct xi_huffman *h, const uint8_t *in,
			 size_t n, uint8_t *out, size_t cap, uint32_t *nbits);
/* The decoded length, or -1 */
long xi_huffman_decode(const struct xi_huffman *h, const uint8_t *in, size_t n,
		       uint32_t nbits, uint8_t *out, size_t cap);

/* --- the sign-in (xinet_lobby.c) --- */

struct xi_server {
	uint32_t ip; /* IPv4, host byte order */
	uint16_t auth_port, data_port, view_port; /* 54231, 54230, 54001 */
	/*
	 * the loader version signed in with, changed when the server names
	 * another; 3 and up speak TLS on the data and view ports too
	 */
	int loader[3];
	/* the game's version, as patch.ver carries it ("30251226_0") */
	char client_version[16];
	/*
	 * no TLS on any port: the offline server inside this program
	 * (local.h), whose bytes never leave it
	 */
	int plain;
};

struct xi_character {
	uint32_t id;
	uint16_t world_id;
	char name[16];
	uint8_t race;
	uint16_t zone;
	uint16_t look[9];
};

struct xi_login {
	struct xi_server server;
	uint32_t account;
	uint8_t hash[16]; /* the session hash the auth port gives */
	int ncharacters;
	struct xi_character characters[16];
	/* after xi_select: where the zone is, and its key */
	uint32_t zone_ip;
	uint16_t zone_port;
	uint8_t zone_key[20];
	/* the search server's port: the auction house's lists come from it */
	uint16_t search_port;
	uint32_t character;
	/* the lobby's key counter (xinet_lobby.c), and its connections */
	uint32_t counter;
	/* a character was made in this sign-in (the zone key, data_serve) */
	int made;
	void *data, *view;
};

/* Signs in and lists the characters, if any; 1, or 0 with a message */
/*
 * Makes an account on the server (the lobby's create command): 1, or 0
 * with a message in err ("taken" when the name is in use).
 */
int xi_create_account(const struct xi_server *s, const char *user,
		      const char *password, char *err, size_t errn);
int xi_signin(struct xi_login *l, const char *user, const char *password,
	      char *err, size_t errn);
/* Picks a character; 1, or 0 with a message */
int xi_select(struct xi_login *l, int which, char *err, size_t errn);

/* a character to make: the game's choices at character creation */
struct xi_new_character {
	char name[16];
	uint8_t race; /* 1-8: Hume, Elvaan, Tarutaru (m, f), Mithra, Galka */
	uint8_t face; /* 0-7, the game's faces 1-8 */
	uint8_t hair; /* 0 or 1, the game's A or B */
	uint8_t size; /* 0 small, 1 medium, 2 large */
	uint8_t job; /* 1-6: WAR MNK WHM BLM RDM THF */
	uint8_t nation; /* 0 San d'Oria, 1 Bastok, 2 Windurst */
};

/*
 * After xi_signin: makes a character, or deletes character which, and
 * lists the characters again. 1, or 0 with the lobby's reason in err.
 */
int xi_char_create(struct xi_login *l, const struct xi_new_character *c,
		   char *err, size_t errn);
int xi_char_delete(struct xi_login *l, int which, char *err, size_t errn);

/* --- the zone (xinet_zone.c) --- */

/* every index a 0x00E can name: trusts and pets come as high as 0x9xx */
#define XI_ENTITIES 4096

/* what an entity is (xi_entity's kind) */
enum {
	XI_NONE,
	XI_PLAYER, /* 0x00D */
	XI_DRESSED, /* 0x00E SubKind 1: an NPC in player gear (race, Look) */
	XI_MODEL, /* 0x00E SubKind 0: an NPC or monster of one model */
	XI_OTHER, /* 0x00E's other kinds: doors, ships, and the like */
};

struct xi_entity {
	uint32_t id;
	/*
	 * when it was last asked for again (0x016), in xi_ms(); how often,
	 * and for which id
	 */
	uint64_t asked;
	uint32_t asked_id;
	uint8_t asks;
	uint8_t seen; /* 1 while the server keeps sending it */
	uint8_t race;
	uint8_t is_player;
	uint8_t kind;
	uint8_t hidden; /* Flags1's HideFlag: not to be drawn */
	uint8_t bazaar; /* a player's Flags1 BazaarFlag: they sell */
	uint8_t monster; /* Flags1's MonsterFlag: one to fight */
	uint16_t model; /* XI_MODEL's */
	uint16_t look[9];
	float pos[3]; /* x, height, z */
	float yaw; /* radians */
	/* how fast it moves (units a second, times 10) and its motions play */
	uint8_t speed, speed_base;
	/* its HP in percent, and what it does: 0 nothing, 1 fights, 3 dead */
	uint8_t hpp, status;
	/* the mount it rides while its status is 5 (a chocobo) or 85 */
	uint8_t mount;
	/* who has claimed it (0x00E's ClaimID), 0 no one */
	uint32_t claim;
	char name[16];
	/*
	 * a pet or trust just called: its first 0x00E says so (flags3's
	 * PetNewFlag). The client clears it once it shows the arrival.
	 */
	uint8_t arriving;
	/*
	 * a lift's trip (0x00E's TransportTimestamp and EndTime): when it
	 * set out, in Earth seconds from Vana'diel's epoch, and how many
	 * seconds it takes. Its status says the way: 10 up, 11 down.
	 */
	uint32_t trip_from;
	uint8_t trip_secs;
	/*
	 * a ship (SubKind 4): its number, which 0x00E sends as its name
	 * (tools/ships3ds.py), plus one; 0 for none
	 */
	uint16_t ship;
};

/*
 * What an entity did (0x028): its category (1 an attack, 4 a spell, 6
 * a job ability, 11 a monster's skill...), and one target's result: its
 * message (1 a hit, 15 a miss...) and value (the damage). An action
 * with more targets or results (an area spell, a multi-hit round) comes
 * as one of these each, all but the first marked later.
 */
struct xi_action {
	uint32_t actor, target;
	uint8_t category;
	uint32_t arg; /* the spell, weapon skill or job ability, by number */
	uint16_t message;
	uint16_t anim; /* the first result's animation: the effect it shows */
	uint32_t value;
	uint8_t crit;
	/* its added effect (1-8 elemental damage, 9-23 a status): 0 none */
	uint8_t added;
	uint16_t added_message;
	uint32_t added_value;
	/* the target's reaction (spikes, a counter): 0 none */
	uint8_t react;
	uint16_t react_message;
	uint32_t react_value;
	uint8_t later; /* not the action's first result */
};

#define XI_ACTIONS 64

/* a trade window's slots, gil's among them */
#define XI_TRADE_WINDOW 10
/* a trade's steps (0x022, and what we answer in 0x033) */
enum {
	XI_TRADE_OPEN,
	XI_TRADE_CANCEL,
	XI_TRADE_CONFIRM,
	XI_TRADE_UNCONFIRM,
	XI_TRADE_DONE = 9,
};

/*
 * A basic message (0x029): one line of the game's battle messages, its
 * two numbers filled in (a check's: the level, then what it says of
 * defence and evasion). An action's added effect words its value as a
 * third number. A standard message (0x009, 0x053) is one of the game's
 * system messages instead, with up to four numbers and two strings.
 */
struct xi_basic {
	uint32_t actor, target, number[4];
	uint16_t message;
	uint8_t standard;
	char string[2][25]; /* the message's string2 and string3 */
};

#define XI_BASICS 16
/*
 * A pass on a treasure pool item: the game has no standard message for
 * it, so this one is the viewer's to word (the passer string[1], the
 * item number[0])
 */
#define XI_STD_PASS 0xFFFF

/*
 * An emote (0x05A): who, at whom (0 or the actor for no one), which
 * (LandSandBoat's xi.emote), its parameter (a salute's nation, a job
 * emote's job) and mode (0 the text and the motion, 1 the text only,
 * 2 the motion only)
 */
struct xi_emote {
	uint32_t actor, target;
	uint16_t emote, param;
	uint8_t mode;
};

#define XI_EMOTES 8

/* our bags (0 the inventory, 1 the Mog Safe...), each item a slot */
#define XI_BAGS 13
#define XI_BAG_SLOTS 81
/* a shop's item (0x03C): its price, and its place in the shop's list */
struct xi_shop_item {
	uint32_t price;
	uint16_t item;
	uint8_t index;
};

#define XI_SHOP_ITEMS 128
/*
 * a guild shop's item (0x083, 0x085): its price, its stock (what the
 * guild sells) or how many it has bought (what it buys), and the most
 */
struct xi_guild_item {
	uint16_t item;
	uint8_t count, most;
	int32_t price;
};
#define XI_GUILD_ITEMS 64

#define XI_ITEM_EXT 24
struct xi_item {
	uint16_t id; /* 0 for none; 65535, in the inventory's first, gil */
	uint32_t count;
	uint8_t lock; /* XI_LOCK_LINKSHELL: a linkshell worn */
	uint32_t price; /* in our bazaar (0x020), 0 for none */
	/* its extra data (0x020's +17): a piece of furniture's place */
	uint8_t ext[XI_ITEM_EXT];
};
#define XI_LOCK_LINKSHELL 0x13

/* where each of our 16 equipment slots' item is: a bag and its slot */
struct xi_worn {
	uint8_t slot, bag; /* slot 0: nothing worn */
};

/* our jobs, levels and stats (0x061) */
struct xi_stats {
	int32_t hp_max, mp_max;
	uint8_t job, level, sub_job, sub_level;
	uint16_t base[7]; /* STR, DEX, VIT, AGI, INT, MND, CHR */
	int16_t bonus[7];
	int16_t attack, defence;
	uint16_t exp, exp_next;
	/* fire, ice, wind, earth, lightning, water, light, dark */
	int16_t resist[8];
	/* home: the home point's zone */
	uint16_t title, rank, rank_points, home;
	uint8_t nation; /* 0 San d'Oria, 1 Bastok, 2 Windurst */
};

/* a line of chat (0x017): its kind (0 say, 1 shout, 3 tell, 4 party...) */
struct xi_chat {
	uint8_t kind;
	char name[16];
	char text[152];
};

#define XI_CHATS 64

/* the auction house's slots for one player's goods on sale */
#define XI_SALE_SLOTS 7

/*
 * An event the server began (0x032, or 0x034 with numbers): an NPC's
 * menu or talk, which runs until we end it (xi_zone_event_reply)
 */
struct xi_event {
	uint32_t npc;
	uint16_t index, zone, id;
	int32_t num[8];
	char strings[4][16]; /* 0x033's; empty for the others */
};

/*
 * A line an NPC says (0x036, or 0x02A with numbers): an entry of the
 * zone's dialogue file. Its speaker's name goes first unless named is 0.
 */
struct xi_talk {
	uint32_t npc;
	uint16_t index, message;
	uint8_t named;
	int32_t num[4];
	char name[33]; /* 0x027's: the one the line names; else empty */
};

#define XI_TALKS 8

/* a party member (0x0DD), trusts as well */
struct xi_member {
	uint32_t id;
	uint32_t hp, mp, tp;
	uint16_t index, zone;
	uint8_t hpp, mpp;
	uint8_t leader; /* the party's leader (0x0DD's GAttr bit 2) */
	uint8_t party; /* in an alliance, which party: 0 to 2 (GAttr) */
	uint8_t mog_open; /* their Mog House open to us (0x0DD's +0x1B) */
	/* 0 while the server hasn't said, as for a member in another zone */
	uint8_t job, level, sub_job, sub_level;
	char name[17];
	/* their status effects (0x076), 0x0FF none; ours are xi_zone's */
#define XI_MEMBER_EFFECTS 32
	uint16_t effects[XI_MEMBER_EFFECTS];
};

#define XI_MEMBERS 18

/*
 * The quest and mission logs by their type over 8 (0x056). Quests under
 * way are XI_LOG_QUESTS + area and those done XI_LOG_DONE + area, for
 * areas 0 to 7: San d'Oria, Bastok, Windurst, Jeuno, Other Areas,
 * Outlands, Aht Urhgan and Crystal War. Abyssea's, Adoulin's and
 * Coalition's under way are 28, 30 and 32, and those done one more.
 */
#define XI_LOGS 34
/*
 * CatsEyeXI's Party Finder packets kept (0x1A2): a list of 64 comes in
 * one go. A listing is the longest, 0x6C bytes; a request is 72.
 */
#define XI_PF_RING 96
#define XI_PF_SIZE 0x6C
#define XI_PF_ASK 72
#define XI_LOG_QUESTS 10
#define XI_LOG_DONE 18
#define XI_LOG_MISSIONS_DONE 26 /* the nations' and Zilart's */
#define XI_LOG_MISSIONS_DONE2 27 /* Aht Urhgan's and the Goddess's */
#define XI_KEY_TABLES 7
#define XI_REGIONS 19
#define XI_CONQUEST_REGIONS 0x16

struct xi_zone {
	const struct xi_login *login;
	const struct xi_huffman *huffman;
	intptr_t sock;
	uint32_t ip;
	uint16_t port;
	uint8_t key[20];
	struct xi_blowfish cipher;
	uint16_t sent; /* our last packet's number */
	uint16_t got; /* the server's last packet we took */
	int logged_in;
	/*
	 * the server has answered the login: from then on, packets of ours
	 * acknowledge its packets, instead of the login going again
	 */
	int answered;
	/* a packet of the server's taken and not yet acknowledged */
	int owe_ack;
	uint64_t last_send_ms;
	/* a zone change the server asked for (0x00B), and the changes made */
	int changing;
	uint32_t next_ip;
	uint16_t next_port;
	uint32_t changes;
	int logged_out; /* the server's logout (0x00B), to acknowledge */
	/*
	 * The game's clock at zone-in (0x00A): Earth seconds since Vana'diel's
	 * epoch, which runs 25 times as fast, and xi_ms() when it came
	 */
	uint32_t vana_seconds;
	uint64_t vana_ms;
	/*
	 * The zone's music by what goes on (XI_MUSIC_DAY...): from zone-in
	 * (0x00A, the first five from +0x56), changed by 0x05F
	 */
	uint16_t music[8];
	/*
	 * the zone's weather (0x00A at zone-in, 0x057 when it changes): 0
	 * none, 1 sunshine, 2 clouds, 3 fog, then two of each element, the
	 * second stronger: fire, water, earth, wind, ice, thunder, light,
	 * dark
	 */
	uint16_t weather;
	/* in our Mog House: the zone-in's login state (+0x80) is 1 */
	int in_mog_house;
	/*
	 * the room's model there (MyroomMapNumber, +0xAA), by the town and
	 * our nation, or upstairs; not a zone's number
	 */
	uint16_t mog_room;
	/*
	 * its door's choices: upstairs (MyroomSubMapNumber 2, +0xA8), and
	 * the town whose other areas it opens on (MyRoomExitBit, +0xAE: 1
	 * San d'Oria, 2 Bastok, 3 Windurst, 4 Jeuno, 5 Aht Urhgan, 9
	 * Adoulin; 0 none)
	 */
	uint8_t mog_upstairs, mog_exit;
	/* the 2F open to us (0x067's MogExpansionFlag, +0x27) */
	uint8_t mog_2f;
	/* our Mog House open to visitors (0x067's MogHouseFlag, +0x24) */
	uint8_t mog_open;
	/* the host whose Mog House we visit (0x067's +0x20), 0 in ours */
	uint32_t mog_host;
	/* where we are */
	uint16_t zone;
	float pos[3];
	float yaw;
	uint8_t speed, speed_base; /* as xi_entity's */
	uint16_t self_index;
	/* our HP, MP and TP, and our HP in percent (0x0DF) */
	uint32_t hp, mp, tp;
	uint8_t hpp;
	uint8_t status; /* as xi_entity's: 3 when we are dead */
	uint8_t mount; /* as xi_entity's */
	/* our status effects (0x037), in the server's order; 0x00FF: none */
#define XI_EFFECTS 32
	uint16_t effects[XI_EFFECTS];
	/*
	 * our effects' icons and when each ends (0x063 kind 9): an icon by
	 * the effect's number, its end in xi_ms(), 0 for no end
	 */
	uint16_t effect_icon[XI_EFFECTS];
	uint64_t effect_end[XI_EFFECTS];
	/* the last actions, action i (from 0) at i % XI_ACTIONS, of nactions */
	struct xi_action actions[XI_ACTIONS];
	uint32_t nactions;
	/* the last basic messages, as actions */
	struct xi_basic basics[XI_BASICS];
	uint32_t nbasics;
	/*
	 * what we know: a bit a spell (0x0AA), a weapon skill and a job
	 * ability (0x0AC) by number
	 */
	uint8_t spells[128], weapon_skills[64], job_abilities[64];
	uint8_t pet_abilities[64], traits[32];
	/*
	 * the abilities' recasts (0x119): each timer's id and its
	 * seconds left as sent, one more in recasts each time
	 */
	uint8_t recast_id[31];
	uint16_t recast_left[31];
	uint32_t recasts;
	/*
	 * A trade with another player: who asked us (0x021), what each
	 * step of it was (0x022, a XI_TRADE_ value, and by whom), what
	 * each side has put in its window's slots (0x023 theirs, 0x025
	 * ours) and the count the server keeps of its changes, which our
	 * confirming names
	 */
	uint32_t trade_from;
	uint16_t trade_from_index;
	uint32_t trade_asks;
	uint32_t trade_kind, trade_by;
	uint32_t trade_steps;
	uint16_t trade_item[2][XI_TRADE_WINDOW]; /* [0] ours, [1] theirs */
	uint32_t trade_count[2][XI_TRADE_WINDOW];
	uint16_t trade_counter;
	uint32_t trade_changes;
	/* a party invite (0x0DC): from whom, one more each time */
	uint32_t invite_from;
	char invite_name[17];
	uint32_t invites;
	/*
	 * CatsEyeXI's Party Finder (0x1A2, its partyfinder add-on's): each
	 * packet as it came, the viewer reading them in turn
	 */
	uint8_t pf[XI_PF_RING][XI_PF_SIZE];
	uint32_t npf;
	/*
	 * a revival offered while we are dead (0x0F9): 1 a Raise, 2 a
	 * Tractor; one more in res_offers each time
	 */
	uint16_t res_type;
	uint32_t res_offers;
	/*
	 * The quest and mission logs (0x056): a bit a quest or mission, by
	 * the log's type over 8 (XI_LOG_*), and the missions we are on (the
	 * type 0xFFFF one). logs counts those that came.
	 */
	uint8_t log[XI_LOGS][32], missions[32];
	/* The Voracious Resurgence's mission (the type 0xFFFE log) */
	uint8_t voracious[32];
	/* the key item tables come (a bit each), and the bags all (0x01D) */
	uint8_t key_seen, bags_ready;
	/* the event a zone-in plays (0x00A), 0 none, and zone-ins counted */
	uint16_t zonein_event;
	uint32_t zone_ins;
	/*
	 * Records of Eminence: sparks, deeds and the gates' bytes (0x110),
	 * the objectives set, each its id (bits 0-11, 0 none) and count from
	 * bit 12 (0x111: 0-29 ours, 42 and 63 the special and timed ones),
	 * the records done, a bit each by id (0x112, a quarter at a time),
	 * our Unity (0x061); roe_changes moves with any of them
	 */
	uint32_t roe_sparks, roe_slot[64], roe_changes;
	uint16_t roe_deeds;
	uint8_t roe_gate[8], roe_done[512], roe_quarters, unity;
	/*
	 * Unity (0x061 +0x58): our leader's rank (bits 5-9) and our
	 * accolades (bits 10-26); our personal evaluation, last week's and
	 * this week's (+0x5E, +0x5C); Unity chat on (+0x60 bit 0)
	 */
	uint8_t unity_rank, unity_chat;
	/*
	 * Unity chat as we want it, which every zone-in sends (0x118), as
	 * the client sends its setting 0xB2 (on unless turned off)
	 */
	uint8_t unity_chat_on;
	uint32_t unity_accolades;
	uint16_t unity_personal[2];
	/*
	 * The Unities' members (type 1) and points (type 2), last week's
	 * and this week's (0x063 kind 7: the week at +8, the type at +9,
	 * a word a leader from +0xC, leader 0 none); ready once a week's
	 * last type (31) came
	 */
#define XI_UNITIES 12
	uint32_t unity_members[2][XI_UNITIES], unity_points[2][XI_UNITIES];
	uint8_t unity_ready[2];
	uint32_t unity_changes;
	uint32_t logs;
	/* the key items we have, a bit each, 512 a table (0x055) */
	uint8_t key_items[XI_KEY_TABLES][64];
	/*
	 * How the regions stand (0x05E, from +4): XI_REGIONS regions of 4
	 * bytes from XI_CONQUEST_REGIONS (influence with the beastmen and
	 * without, as 0 to 3; the four's influence, 2 bits each from San
	 * d'Oria's; who holds it: 0 none, 1 San d'Oria, 2 Bastok, 3
	 * Windurst, 4 the beastmen), this region's bars (San d'Oria's,
	 * Bastok's and Windurst's from 0x82, the beastmen's at 0x90, out
	 * of 100), the days to the tally (0x88) and our conquest points
	 * (0x8C, 32 bits). conquests counts those that came.
	 */
	uint8_t conquest[0xB0];
	uint32_t conquests;
	/*
	 * What the Status pages show, each message whole from its head (as
	 * XiPackets and Windower number them): our jobs' levels (0x01B,
	 * from 0x49 a byte a job from the first), our skills (0x062: combat
	 * and magic from 0x80, 16 bits a skill by number, 15 of level and a
	 * cap bit; crafts from 0xE0, 5 bits of rank, 10 of level, a cap
	 * bit), merits (0x063 type 2: limit points at 8, merit points in the
	 * low 7 bits at 0xA, the most at 0xC), job points (0x063 type 5:
	 * from 0xC, a job's capacity points, job points and those spent, 16
	 * bits each) and currencies (0x113 and 0x118, which
	 * xi_zone_ask(0x10F) and (0x115) bring)
	 */
	uint8_t job_info[0x80], skills[0x100], merits[0x10], job_points[0xA0];
	uint8_t currency[0x100], currency2[0xA0];
	uint32_t status_changes; /* counts those that came */
	/*
	 * The teleports we have (0x063 type 6, from +8, sent at each zone
	 * in): home points' 128 bits, survival guides' 128, then the
	 * waypoints' 64 and 64 unused. teleports_ready once one came.
	 */
	uint8_t teleports[0x30], teleports_ready;
	/*
	 * Synthesis: who began one and its element (0x030: the effect 0x10
	 * water to 0x17 dark, the outcome 0 normal, 1 broken, 2 high
	 * quality) and our result (0x06F: 0 made, 1 failed, 2 interrupted,
	 * 3 no such recipe, 4 cancelled, 5 the crystal lost, 6 too little
	 * skill, 7 a rare item held; what was made and how many, the items
	 * lost). Each counts those that came.
	 */
	uint32_t synth_actor, synth_starts, synths;
	uint16_t synth_effect;
	uint8_t synth_param, synth_result, synth_count;
	uint16_t synth_item, synth_lost[8];
	struct xi_emote emotes[XI_EMOTES];
	uint32_t nemotes; /* counts those that came */
	/* who last dug from a chocobo (0x02F), and how many digs came */
	uint32_t dig_actor, digs;
	struct xi_item bag[XI_BAGS][XI_BAG_SLOTS];
	/*
	 * A shop: its list (0x03C, in parts), one more each time it opens
	 * (0x03E); the price it offers for what we would sell (0x03D) and
	 * the inventory slot of it; what we last bought (0x03F)
	 */
	struct xi_shop_item shop[XI_SHOP_ITEMS];
	uint16_t nshop;
	uint32_t shop_opens;
	/*
	 * A guild shop: its state when it opens (0x086: 0 open, 1 closed,
	 * 2 a holiday), what it sells (0x083) and buys (0x085), and our
	 * last purchase or sale (0x082, 0x084): the item and how many, or
	 * a refusal (0 or less)
	 */
	struct xi_guild_item guild_buy[XI_GUILD_ITEMS];
	struct xi_guild_item guild_sell[XI_GUILD_ITEMS];
	uint8_t nguild_buy, nguild_sell, guild_state, guild_sold;
	uint16_t guild_item;
	int8_t guild_traded;
	uint32_t guild_opens, guild_lists, guild_trades;
	/*
	 * Our bazaar's last sale (0x10A): who bought, the item and how
	 * many; one more in bazaar_sales each
	 */
	char sold_to[17];
	uint16_t sold_item;
	uint32_t sold_count, bazaar_sales;
	/*
	 * one more each time the Moogle's menu opens (0x02E, empty: the
	 * game's own Mog House menu, of the bags and the room)
	 */
	uint32_t mog_menus;
	uint32_t appraisals, appraise_price;
	uint8_t appraise_slot;
	uint32_t bought, bought_count;
	uint16_t bought_index;
	/* each bag's size (0x01C), the slot gil has in the inventory's too */
	uint8_t bag_size[XI_BAGS];
	/* one more each time a bag's slot or what is worn changes */
	uint32_t bag_changes;
	struct xi_worn worn[16];
	struct xi_stats stats;
	/* the last lines of chat, line i (from 0) at i % XI_CHATS, of nchats */
	struct xi_chat chat[XI_CHATS];
	uint32_t nchats;
	/* the last event, and the events begun in all */
	struct xi_event event;
	uint32_t events;
	/*
	 * the event's new numbers (0x05C), and the times they came; the
	 * times the server took an update of ours (0x052)
	 */
	int32_t event_num[8];
	/* the event's new strings (0x05D, with its numbers), and the times */
	char event_strings[4][16];
	uint32_t event_string_changes;
	uint32_t event_nums, event_answers;
	/* 1 while a 0x05C's numbers wait for the viewer, which clears it */
	int event_nums_held;
	/* the last NPC lines, line i (from 0) at i % XI_TALKS, of ntalks */
	struct xi_talk talk[XI_TALKS];
	uint32_t ntalks;
	/* the party as the server last sent each member, in that order */
	struct xi_member member[XI_MEMBERS];
	int nmembers;
	/* the times the server put us somewhere in the zone (0x065) */
	uint32_t moved;
	/*
	 * Messages no reader here takes, kept so the log can show what a
	 * server sends that the viewer ignores: the last XI_UNHANDLED of
	 * nunhandled, each its type and size
	 */
#define XI_UNHANDLED 64
	struct {
		uint16_t type, size;
	} unhandled[XI_UNHANDLED];
	uint32_t nunhandled;
	/*
	 * How many messages of each type came since the sign-in, and a bit
	 * for each type no reader took
	 */
	uint32_t counts[512];
	uint8_t unread[512 / 8];
	/*
	 * Things to tell the player that need no answer (notice.c says
	 * them): the last XI_NOTICES of nnotices
	 */
#define XI_NOTICES 8
	struct xi_notice {
		uint16_t type; /* 0x070, 0x0D2 or 0x0CA */
		/* 0x070: the result; 0x0D2: the pool's slot */
		uint8_t result, count;
		uint16_t item;
		uint32_t who; /* 0x0D2: the one it was found on */
		char name[16];
		/* 0x0CA: the bazaar message; its flag in result */
		char text[124];
	} notices[XI_NOTICES];
	uint32_t nnotices;
	/*
	 * The treasure pool (0x0D2 fills a slot, 0x0D3 tells of lots and
	 * ends one): each slot's item (0 none), how many, our lot (0 none,
	 * XI_PASSED passed) and the best lot and whose. One more in
	 * pool_changes each time.
	 */
#define XI_POOL 10
#define XI_PASSED 0xFFFF
	struct xi_trophy {
		uint16_t item, my_lot, best_lot;
		uint32_t count;
		char best_name[17];
	} pool[XI_POOL];
	uint32_t pool_changes;
	/*
	 * A player we checked (0x0C9): mode 1 their jobs and linkshell, mode
	 * 3 their gear (item numbers by slot, as worn's). One more in
	 * inspects each time.
	 */
	struct xi_inspect {
		uint32_t id;
		uint8_t job, level, sub_job, sub_level;
		char linkshell[17];
		uint16_t gear[16];
	} inspect;
	uint32_t inspects;
	/*
	 * A player's bazaar we look at (0x105, an item each): its slot, the
	 * item, how many and the price; one more in bazaar_changes each
	 * time. A purchase's answer (0x106): 0 bought, 1 not, 2 sold out.
	 */
#define XI_BAZAAR 80
	struct xi_bazaar_item {
		uint8_t slot;
		uint16_t item;
		uint32_t count, price;
	} bazaar[XI_BAZAAR];
	int nbazaar;
	uint32_t bazaar_changes, bazaar_buys, bazaar_result;
	/*
	 * A battlefield's countdown (0x075): when it ends and when its
	 * warning comes, in xi_ms(); 0 for none
	 */
	uint64_t field_end, field_warn;
	/*
	 * Its progress bars (0x075), each a name and a value, and its fence:
	 * a ring at fence_x, fence_z of fence_r yalms, blue or red, shown
	 * from fence_far away; fence_r 0 for none
	 */
#define XI_FIELD_BARS 6
	struct xi_field_bar {
		uint32_t value;
		char name[17];
	} field_bar[XI_FIELD_BARS];
	uint8_t nfield_bars, fence_blue;
	float fence_x, fence_z, fence_r, fence_far;
	/*
	 * Our pet (0x068): its index (0 for none), HP and MP in percent, TP
	 * and name
	 */
	struct xi_pet {
		uint16_t index, tp;
		uint8_t hpp, mpp;
		char name[17];
	} pet;
#define XI_MERITS 320
	/*
	 * Our merits (0x08C), each its number (its category's 0x40 step and
	 * twice its place there), the points its next upgrade costs (0
	 * outside a Mog House, or at its cap) and the upgrades it has
	 */
	struct xi_merit {
		uint16_t id;
		uint8_t next, count;
	} merit[XI_MERITS];
	uint16_t merit_count;
	/*
	 * Our job points (0x08D), each its number (its job times 32 and its
	 * place), its level and what the next level costs
	 */
#define XI_JOB_POINTS 320
	struct xi_job_point {
		uint16_t id, next;
		uint8_t level;
	} job_point[XI_JOB_POINTS];
	uint16_t njob_points;
	/*
	 * The delivery box (0x04B): which one is open (XI_DBOX_IN to receive
	 * in, XI_DBOX_OUT to send from; 0 none), its 8 slots, each its item,
	 * how many, who sent it or who it goes to, and whether it is on its
	 * way. dbox_changes counts what came. Each thing done ends in
	 * dbox_done (what, XI_DBOX_TAKEN...), its item and its result (1
	 * done, 0xB9 no room, else refused); dbox_dones counts them.
	 */
#define XI_DBOX 8
#define XI_DBOX_IN 1
#define XI_DBOX_OUT 2
	struct xi_dbox_slot {
		uint16_t item;
		uint32_t count;
		char who[17];
		uint8_t sent;
	} dbox[XI_DBOX];
	uint8_t dbox_open, dbox_new, dbox_done, dbox_result;
	uint16_t dbox_item;
	uint32_t dbox_changes, dbox_dones;
	/*
	 * Widescan (0x0F4 to 0x0F6): what the last scan found, each its
	 * index, level (monsters only), kind (0 a player, 1 an NPC, 2 a
	 * monster) and place from us in x and z when we scanned. scans
	 * counts the scans ended; scan_none is set when the server said we
	 * can't scan. track is the index we track (0 for none), at
	 * track_x, track_z; tracks counts its moves and its end.
	 */
	/*
	 * Our linkshell's message (0x0CC): its text, who set it, and one
	 * more in ls_messages each time one comes; ls_denied counts the
	 * server's refusals to set it
	 */
	/*
	 * Our blacklist (0x041, 0x042): each player's id and name; one more
	 * in black_changes each time it changes, and black_failed when the
	 * server would not change it
	 */
#define XI_BLACKLIST 64
	struct xi_black {
		uint32_t id;
		char name[17];
	} black[XI_BLACKLIST];
	uint8_t nblack;
	uint32_t black_changes, black_failed;
	/* the mounts we may call (0x0AE): bit n of the 64 for mount n */
	uint8_t mounts[8];
	char ls_message[129], ls_poster[17];
	uint32_t ls_messages, ls_denied;
	/* the inventory slot each linkshell is worn from (0x0E0), 0 none */
	uint8_t ls_slot[2];
#define XI_SCANS 192
	struct xi_scan {
		uint16_t index;
		uint8_t level, kind;
		int16_t dx, dz;
	} scan[XI_SCANS];
	uint16_t nscan;
	uint8_t scan_none;
	uint32_t scans;
	uint16_t track;
	float track_x, track_z;
	uint32_t tracks;
	/*
	 * A fish hooked (0x115), as fish.h's fish_params takes it: stamina,
	 * arrow delay, regen, how often it moves, an arrow's damage and
	 * regen, the time limit, sense and intuition; one more in bites
	 */
	uint16_t fish[7];
	uint8_t fish_sense;
	uint32_t fish_intuition, bites;
	/*
	 * A server script's own menu (LandSandBoat's customMenu): chat kind
	 * 12 from "_CUSTOM_MENU" with the title and each option in quotes.
	 * menus counts those that came. xi_zone_menu_answer() answers it.
	 */
#define XI_MENU_OPTIONS 32
	char menu_title[64];
	char menu_option[XI_MENU_OPTIONS][64];
	int nmenu_options;
	uint32_t menus;
	/*
	 * The auction house (0x04C): opens counts its counter's openings,
	 * results each other answer, with its command, result (1 done)
	 * and what it was about. sale[] is our goods on sale by slot, as
	 * the server last named them (stat 0 an empty slot); sales counts
	 * those names.
	 */
	struct {
		uint32_t opens, results, sales;
		uint8_t command, result, status;
		int8_t slot;
		uint16_t item;
		uint32_t price, fee, stacks;
		struct xi_sale {
			uint8_t stat, count;
			uint16_t item;
			uint32_t price;
		} sale[XI_SALE_SLOTS];
	} auc;
	struct xi_entity entity[XI_ENTITIES];
	/* packets the server sent, and those our key could not open */
	uint32_t received, unreadable;
	/* the sizes of the last unreadable packet and of the largest read */
	uint32_t unreadable_size, largest_read;
	/* the largest packet, and the reads that failed and their error */
	uint32_t largest, recv_failed;
	int recv_error;
	/* our packets the socket refused, in all and in a row; its error */
	uint32_t not_sent, not_sent_in_a_row;
	int send_error;
	uint64_t reopened_ms; /* when the socket was last opened again */
	char err[160];
};

/* Logs in to the zone the lobby gave; 1, or 0 with z->err */
int xi_zone_start(struct xi_zone *z, const struct xi_login *l,
		  const struct xi_huffman *h);
/*
 * Takes what the server sent within wait_ms and answers it, and sends our
 * position now and then. 1 while the zone lasts, 0 with z->err when it
 * ends.
 */
int xi_zone_poll(struct xi_zone *z, int wait_ms);
/*
 * Says a line of chat (0x0B5), with our next packet, to kind: 0 say, 4 the
 * party, 5 the first linkshell, 27 the second (as chat's kinds come)
 */
void xi_zone_say(struct xi_zone *z, int kind, const char *text);
/* Tells a player by name a line of chat (0x0B6) */
void xi_zone_tell(struct xi_zone *z, const char *to, const char *text);
/*
 * Answers the server's custom menu with the option chosen, or cancels it
 * with NULL. The answer is a tell to "_CUSTOM_MENU" worded as the PC
 * client words its answer to a GM's question.
 */
void xi_zone_menu_answer(struct xi_zone *z, const char *option);
/* the auction house's commands (0x04E), as the server numbers them */
enum {
	XI_AUC_ASK_FEE = 0x04, /* the fee for selling an item at a price */
	XI_AUC_SALES = 0x05, /* our goods on sale, as their window opens */
	XI_AUC_OPEN = 0x0A, /* the counter opens: our goods on sale */
	XI_AUC_SELL = 0x0B, /* puts an item up, after the fee is known */
	XI_AUC_CANCEL = 0x0C, /* takes a sale back */
	XI_AUC_CHECK = 0x0D, /* asks how one of our sales stands */
	XI_AUC_BID = 0x0E, /* bids on an item */
};
/*
 * An auction house command: slot is our sale's (-1 none); price, item,
 * the inventory slot it is in, and stack 1 for a whole stack or 0 for
 * one, as the command needs them
 */
void xi_zone_auction(struct xi_zone *z, int command, int slot, uint32_t price,
		     uint16_t item, uint8_t inventory, int stack);
/*
 * Invites the player id at index to our party (0x06E), or a party's
 * leader and their party to our alliance
 */
void xi_zone_invite(struct xi_zone *z, uint32_t id, uint16_t index,
		    int alliance);
/* Joins the party we were invited to, or declines it (0x074) */
void xi_zone_invite_answer(struct xi_zone *z, int join);
/* a Party Finder request: its 72 bytes, the first 4 left for the head */
void xi_zone_pf(struct xi_zone *z, const uint8_t m[XI_PF_ASK]);
/* Leaves our party (0x06F), or takes our party out of the alliance */
void xi_zone_leave_party(struct xi_zone *z, int alliance);
/*
 * Our party's leader: kicks a member by name (0x071), or makes one the
 * leader (0x077)
 */
void xi_zone_kick(struct xi_zone *z, const char *name);
void xi_zone_make_leader(struct xi_zone *z, const char *name);
/* Shows us as seeking a party, or not (0x0DC's party flag) */
void xi_zone_seek_party(struct xi_zone *z, int on);
/* Asks the player id at index to trade (0x032) */
void xi_zone_trade_ask(struct xi_zone *z, uint32_t id, uint16_t index);
/*
 * Answers a trade (0x033): XI_TRADE_OPEN takes up one asked of us,
 * CANCEL ends it, CONFIRM agrees to it as its counter stands
 */
void xi_zone_trade_answer(struct xi_zone *z, int step);
/* Puts count of the item in inventory slot in the trade's slot (0x034) */
void xi_zone_trade_put(struct xi_zone *z, int slot, uint16_t item,
		       uint8_t inventory, uint32_t count);
/*
 * Asks to go through a zone line (0x05E), by its name (4 characters,
 * tools/lines3ds.py), from where we are: the server answers with a zone
 * change, or turns us back
 */
void xi_zone_line(struct xi_zone *z, const char name[4]);
/*
 * Leaves the Mog House by its door (0x05E "zmrq"): mode 0 to the area we
 * came from, 1 to 4 to the town's other areas, 125 upstairs, 126
 * downstairs, 127 to the Mog Garden
 */
void xi_zone_mog_exit(struct xi_zone *z, uint8_t mode);
/*
 * Looks at a player's bazaar (0x105): its items come one by one. Buys
 * count of bazaar slot (0x106).
 */
void xi_zone_bazaar_view(struct xi_zone *z, uint32_t id, uint16_t index);
void xi_zone_bazaar_buy(struct xi_zone *z, uint8_t slot, uint32_t count);
/*
 * The fishing game's word to the server (0x110): mode 2 asks whether
 * anything bit, 3 ends the fight (para the stamina left in percent, or
 * 200 let go, 300 failed; para2 the fish's intuition), 4 lets us go
 * after the last motion, 5 says the time is nearly out (para seconds)
 */
void xi_zone_fishing(struct xi_zone *z, int mode, int32_t para, int32_t para2);
/* Lots on the treasure pool's slot (0x041), or passes on it (0x042) */
void xi_zone_lot(struct xi_zone *z, uint8_t slot);
void xi_zone_pass(struct xi_zone *z, uint8_t slot);
/*
 * Asks for the Unities' rankings (0x116: 0 last week's, 1 this week's),
 * and turns Unity chat on or off (0x118)
 */
void xi_zone_unity_ask(struct xi_zone *z, int week);
void xi_zone_unity_chat(struct xi_zone *z, int on);
/* Cancels a status effect of ours, by its icon (0x0F1) */
void xi_zone_cancel_buff(struct xi_zone *z, uint16_t buff);
/* Throws away count of the item in bag's slot (0x028) */
void xi_zone_drop(struct xi_zone *z, uint8_t bag, uint8_t slot, uint32_t count);
/* Changes jobs at the Moogle (0x100): main or support, 0 to keep it */
void xi_zone_job(struct xi_zone *z, uint8_t main, uint8_t sub);
/*
 * Places a piece of furniture from a Mog Safe (0x0FA): its item, bag and
 * slot, the floor (1 upstairs), its column (or wall place), level, row
 * and rotation. Item 0 says the layout is done.
 */
void xi_zone_furn_place(struct xi_zone *z, uint16_t item, uint8_t bag,
			uint8_t slot, uint8_t floor, const uint8_t at[4]);
/* Puts a piece back in its safe (0x0FB) */
void xi_zone_furn_remove(struct xi_zone *z, uint16_t item, uint8_t bag,
			 uint8_t slot);
/*
 * A gardening pot (item, bag, slot): planted with a seed or fed a
 * crystal from a safe (0x0FC), examined (0x0FD), harvested or, with
 * uproot, cleared (0x0FE), or dried (0x0FF)
 */
void xi_zone_pot_add(struct xi_zone *z, uint16_t pot, uint8_t bag, uint8_t slot,
		     uint16_t item, uint8_t item_bag, uint8_t item_slot);
void xi_zone_pot_examine(struct xi_zone *z, uint16_t pot, uint8_t bag,
			 uint8_t slot);
void xi_zone_pot_crop(struct xi_zone *z, uint16_t pot, uint8_t bag,
		      uint8_t slot, int uproot);
void xi_zone_pot_dry(struct xi_zone *z, uint16_t pot, uint8_t bag,
		     uint8_t slot);
/* Opens our Mog House to visitors, or shuts it (0x0CB kind 1 or 2) */
void xi_zone_mog_open(struct xi_zone *z, int open);
/*
 * Answers the event (0x05B): its update (an option chosen, the event
 * going on) when update is 1, else its end
 */
void xi_zone_event_reply(struct xi_zone *z, uint32_t option, int update);
/*
 * Updates the event with a place too (0x05C): x, height and z, and the
 * turn (256 a circle). A battlefield's menu asks for its areas so; the
 * server puts us at the place when it lets us in.
 */
void xi_zone_event_place(struct xi_zone *z, uint32_t option, const float pos[3],
			 uint8_t dir);
/* Answers the event with text the player typed (0x060): 15 at most */
void xi_zone_event_text(struct xi_zone *z, const char text[16]);
/* actions on an entity (0x01A) */
enum {
	XI_TALK = 0,
	XI_ATTACK = 2,
	XI_MAGIC = 3,
	XI_DISENGAGE = 4,
	XI_WEAPON_SKILL = 7,
	XI_JOB_ABILITY = 9,
	XI_RANGED = 0x10, /* a ranged attack: shoot or throw */
	XI_FISH = 0x0E, /* cast a line: /fish */
	XI_HOME_POINT = 11,
	/* a Raise or a Tractor offered (0x0F9) answered: 0 yes, 1 no */
	XI_RAISE = 0x0D,
	XI_TRACTOR = 0x13,
	/*
	 * ready for what the zone holds for us (SendResRdy): in the Mog
	 * House, the server answers with its Moogle (LandSandBoat's
	 * SpawnConditionalNPCs)
	 */
	XI_RES_READY = 0x14,
	XI_DISMOUNT = 0x12,
	XI_DIG = 0x11, /* riding a chocobo: dig for an item */
	XI_MOUNT = 0x1A, /* what: the mount's number */
};
/* Acts on the entity id at index: to disengage, on our own */
void xi_zone_act(struct xi_zone *z, uint32_t id, uint16_t index, int action);
/* As xi_zone_act, with what to use: a spell, a skill or an ability */
void xi_zone_use(struct xi_zone *z, uint32_t id, uint16_t index, int action,
		 uint32_t what);
/*
 * Hands the NPC id at index (0x036) how many of what is in each of n
 * inventory slots, XI_TRADE_SLOTS at the most; slot 0 is gil. The NPC
 * answers as it does when talked to, with an event or a line.
 */
enum {
	XI_MUSIC_DAY,
	XI_MUSIC_NIGHT,
	XI_MUSIC_SOLO_BATTLE,
	XI_MUSIC_PARTY_BATTLE,
	XI_MUSIC_MOUNT,
	XI_MUSIC_DEATH,
	XI_MUSIC_MOG_HOUSE,
	XI_MUSIC_FISHING
};
#define XI_TRADE_SLOTS 8
void xi_zone_trade(struct xi_zone *z, uint32_t id, uint16_t index,
		   const uint8_t *slot, const uint32_t *count, int n);
/*
 * Moves count of what is in a bag's slot to another bag (0x029), into
 * the slot to_slot, or wherever there is room with XI_ANY_SLOT. The
 * bags: 0 the inventory, 1 the Mog Safe, 2 the Storage, 4 the Locker,
 * 5 the Satchel, 6 the Sack, 7 the Case.
 */
#define XI_ANY_SLOT 82
void xi_zone_move(struct xi_zone *z, uint32_t count, uint8_t from_bag,
		  uint8_t from_slot, uint8_t to_bag, uint8_t to_slot);
/* Stops resting (/heal, status 33): 0x0E8, its mode at +4 2 for off. */
void xi_zone_stand(struct xi_zone *z);
/* Starts resting (/heal): 0x0E8 with mode 1. */
void xi_zone_rest(struct xi_zone *z);
/*
 * Sits in chair or stands up (/sitchair): 0x113, mode 0 either, 1 sit,
 * 2 stand. Chair 0 is everyone's; the rest need their key item, and the
 * server gives chair 0 without it.
 */
void xi_zone_sitchair(struct xi_zone *z, uint8_t mode, uint8_t chair);
/*
 * An emote (0x05D): at the entity id and index (ours for none), the
 * emote's number (LandSandBoat's xi.emote) and parameter (a job emote's
 * job), its text and motion both. The server sends it back to us and to
 * those near (0x05A).
 */
void xi_zone_emote(struct xi_zone *z, uint32_t id, uint16_t index,
		   uint8_t emote, uint16_t param);
/* Buys count of the shop's item at index in its list (0x083). */
void xi_zone_shop_buy(struct xi_zone *z, uint16_t index, uint32_t count);
/*
 * Asks what the shop gives for count of item in an inventory slot
 * (0x084); the price comes in z->appraise_price. xi_zone_shop_sell then
 * sells it (0x085).
 */
void xi_zone_shop_appraise(struct xi_zone *z, uint8_t slot, uint16_t item,
			   uint32_t count);
void xi_zone_shop_sell(struct xi_zone *z);
/*
 * Uses the item in a bag's slot (0x037) on the entity id at index. The
 * server takes items only from the inventory (bag 0), the temporary
 * items and the wardrobes.
 */
void xi_zone_item(struct xi_zone *z, uint32_t id, uint16_t index, int bag,
		  int slot);
/*
 * A synthesis (0x096): the crystal and its inventory slot, then n (up to
 * 8) ingredients and their slots, one entry for each one used. When our
 * animation (0x030) has played, xi_zone_ask(0x059) ends it and the
 * result (0x06F) comes.
 */
void xi_zone_synth(struct xi_zone *z, uint16_t crystal, int crystal_slot, int n,
		   const uint16_t *items, const uint8_t *slots);
/*
 * Asks for the NPC id (0x016) when the zone has not sent it: the server
 * sends no cutscene-only NPC by itself.
 */
void xi_zone_entity(struct xi_zone *z, uint32_t id);
/* A message that asks the server for something and says no more */
void xi_zone_ask(struct xi_zone *z, uint16_t type);
/* A Records of Eminence objective set (0x10C) or taken off (0x10D) */
void xi_zone_roe(struct xi_zone *z, uint16_t id, int set);
/* Claims a record's reward, its count at its goal (0x10E) */
void xi_zone_roe_claim(struct xi_zone *z, uint16_t id);
/* Raises a merit by one upgrade, or lowers it (0x0BE), in a Mog House */
void xi_zone_merit(struct xi_zone *z, uint16_t id, int raise);
/* what was done in the delivery box, for dbox_done */
enum {
	XI_DBOX_TAKEN = 1, /* received, or an unsent one taken back */
	XI_DBOX_RETURNED, /* sent back to who sent it */
	XI_DBOX_SENT,
	XI_DBOX_CANCELLED, /* a sent one called back */
};
/*
 * Opens a delivery box (XI_DBOX_IN or XI_DBOX_OUT), after which the
 * server lists its slots, brings new items in and clears delivered ones
 * out; 0 closes it.
 */
void xi_zone_dbox_open(struct xi_zone *z, int box);
/*
 * A slot of the open box: takes its item into our inventory, or calls
 * a sent one back
 */
void xi_zone_dbox_take(struct xi_zone *z, int slot);
/* Sends a received item back to who sent it */
void xi_zone_dbox_return(struct xi_zone *z, int slot);
/* Sends count of an inventory slot's item to a player, from a slot */
void xi_zone_dbox_send(struct xi_zone *z, int slot, int inventory,
		       uint32_t count, const char *to);
/*
 * Our bazaar: setting its prices begins (0x10B, it shuts to buyers) and
 * ends (0x109, it opens to them); one item's price, 0 to take it off
 * (0x10A)
 */
void xi_zone_bazaar_setting(struct xi_zone *z, int setting);
void xi_zone_bazaar_price(struct xi_zone *z, int slot, uint32_t price);
/* a piece of an equipment set: where it is, its equipment slot, item */
struct xi_set_piece {
	uint8_t slot, bag, kind;
	uint16_t item;
};
/* Wears a set's pieces at once (0x051) */
void xi_zone_equip_set(struct xi_zone *z, const struct xi_set_piece *p, int n);
/*
 * Locks how we look to a set's pieces (0x053, mode 3), or with none
 * lets it go (mode 0)
 */
void xi_zone_lockstyle(struct xi_zone *z, const struct xi_set_piece *p, int n);
/* Asks what the guild shop sells (0x0AB), or buys (0x0AD) */
void xi_zone_guild_list(struct xi_zone *z, int selling);
/*
 * Buys count of item from the guild shop (0x0AA), or sells it from an
 * inventory slot (0x0AC)
 */
void xi_zone_guild_trade(struct xi_zone *z, uint16_t item, int slot, int count,
			 int sell);
/* Asks for the first linkshell's message (0x0E1) */
void xi_zone_lsmes_get(struct xi_zone *z);
/* Sets the first linkshell's message (0x0E2) */
void xi_zone_lsmes_set(struct xi_zone *z, const char *text);
/*
 * Wears the linkshell or pearl in an inventory slot as our linkshell
 * which (1 or 2), or takes it off from there (0x0C4)
 */
void xi_zone_linkshell(struct xi_zone *z, int slot, int wear, int which);
/*
 * Says which part of the zone we are in (0x0F2): its sub-map number, 0
 * for none. A transport takes those in its own.
 */
void xi_zone_submap(struct xi_zone *z, uint16_t number);
/* Asks for a widescan (0x0F4) */
void xi_zone_widescan(struct xi_zone *z);
/* Tracks the entity of a widescan's index (0x0F5), or stops (0: 0x0F6) */
void xi_zone_track(struct xi_zone *z, uint16_t index);
/* Puts a player on our blacklist, or takes one off (0x03D) */
void xi_zone_blacklist(struct xi_zone *z, uint32_t id, const char *name,
		       int add);
/* Raises a job point a level (0x0BF), in a Mog House */
void xi_zone_job_point(struct xi_zone *z, uint16_t id);
/* Earns limit points (1) or experience (0) from now on (0x0BE) */
void xi_zone_merit_mode(struct xi_zone *z, int limit);
/* The server sorts a bag (0x03A) and sends its items again */
void xi_zone_sort(struct xi_zone *z, int bag);
/* Checks an entity (0x0DD): a monster's answer is a basic message */
void xi_zone_check(struct xi_zone *z, uint32_t id, uint16_t index);

/*
 * Wears the item in a bag's slot (0x050) in an equipment slot (0 main
 * to 15 back, as struct xi_zone's worn), or with slot 0 takes off what
 * is there. The server takes gear from the inventory (bag 0) and the
 * wardrobes (8, 10 and up).
 */
void xi_zone_equip(struct xi_zone *z, int bag, int slot, int equip_slot);
/*
 * Asks to log out (0x0E7, as /shutdown). The server answers with its
 * logout, at once or after a countdown that moving cancels, and then
 * xi_zone_poll returns 0 with "logged out".
 */
void xi_zone_logout(struct xi_zone *z);
void xi_zone_stop(struct xi_zone *z);

/* --- the search server (xinet_search.c) --- */

/* an item of an auction house category, and how many are on sale */
struct xi_ah_item {
	uint16_t item;
	uint32_t singles, stacks;
};

/* one of an item's last sales */
struct xi_ah_sold {
	uint32_t price, date; /* date in Unix seconds */
	char seller[16], buyer[16];
};

/*
 * The items of an auction house category (LandSandBoat's item_basic aH
 * numbers), at most max into out: how many, or -1 with err. These wait
 * for the server, a few seconds at the most.
 */
int xi_search_ah_items(const struct xi_login *l, int category,
		       struct xi_ah_item *out, int max, char *err, size_t errn);
/* An item's last sales, of one or of a stack: as xi_search_ah_items */
int xi_search_ah_sold(const struct xi_login *l, uint16_t item, int stack,
		      struct xi_ah_sold *out, int max, char *err, size_t errn);

/* a player /sea found: anonymous ones have no jobs, levels or nation */
struct xi_seek {
	char name[16];
	uint16_t zone;
	uint8_t job, sub_job, level, sub_level, race, nation, rank;
	uint16_t flags; /* 0x4000 anonymous */
	uint32_t id;
};

/*
 * The players /sea finds: by a name's start (NULL for any), in a zone
 * (-1 for any), of a Unity (its leader, 0 for any: Unity Lists), at most
 * max into out; how many, or -1 with err. *total is how many the server
 * found, which may be more.
 */
int xi_search_players(const struct xi_login *l, const char *name, int zone,
		      int unity, struct xi_seek *out, int max, int *total,
		      char *err, size_t errn);

/* --- the platform (xinet_sock.c) --- */

uint64_t xi_ms(void);
int xi_resolve(const char *name, uint32_t *ip);
