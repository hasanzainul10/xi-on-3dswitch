/*
 * The game's event scripts (event.h), run as the PC client's own
 * interpreter runs them, as far as talk and choices need.
 *
 * A zone's event file is a count of blocks and their sizes, then the
 * blocks. A block is one NPC's (by its id; 0x7FFFFFF0 the zone's own,
 * run on us): its id, the count of its events, where each starts in
 * its code, each one's number, a table of 32-bit constants, and the
 * code's size and the code. An event is found by its number, or the
 * number 0xFFFE that takes any.
 *
 * The code is bytes: an opcode, then its operands, little-endian. Most
 * operands are 16-bit addresses of values (word below): constants from
 * the table, the event's own 80 words, the zone's words (the server's
 * eight numbers are words 2 to 9, the choice made is word 0), or facts
 * about us or the NPC. Jumps are to an offset in the block's code.
 *
 * Done here: the arithmetic, the jumps, the lines and choices, waiting
 * on the player and telling the server, the waits (0x1C, 0x6F), and the
 * scripts an event starts on other actors (0x27 to 0x2A). The client
 * gives each actor its own interpreter, with 16 entries each at a
 * priority; every tick it runs the most urgent until it yields. Here
 * the event's own script runs as before, and each other actor's (a
 * side) has its entries, run after it. Sound, effects and the rest are
 * stepped over by their lengths. These are as atom0s's notes on the
 * client describe them (github.com/atom0s/XiEvents).
 *
 * A zone's dialogue file is a size (or'd with 0x10000000), then every
 * byte xor 0x80: offsets of its entries (the first, over 4, the count)
 * from just after the size, then the entries, each running to the next.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "datadir.h"
#include "event.h"

uint64_t xi_ms(void);
void log_line(const char *fmt, ...);

#define ZONE_ACTOR 0x7FFFFFF0u
#define FIRST_NPC_ID 0x01000000u /* a player's id is under it */
#define CAST 64 /* NPCs one event uses */
#define ANY_EVENT 0xFFFE
#define LOCALS 80
#define ZONE_WORDS 96
#define CALLS 8
#define TEXT 1024
#define ROWS 32 /* rows of a list of 0xD4's */
#define LOOKS 16 /* turns, waiting for the viewer */
#define MARKS 16 /* places given actors, waiting for the viewer */
/* actors given a walking speed (0x32), and changes waiting for the viewer */
#define SPEEDS 8
#define CHANGES 8
/* units a second for one the viewer knows no speed of */
#define WALK_SPEED 4.0f
/* a walk longer than this is a jump */
#define WALK_FAR 200.0f
/* ticks at most a script waits on an actor's motion (0x99), or for one */
#define BUSY_TICKS (10.0f * TICKS)
#define LOAD_TICKS (3.0f * TICKS)
#define MILLI 0.001f /* a place's numbers are thousandths of a unit */
#define TURN (6.283f / 4096.0f) /* a heading's, 4096 a turn */
#define CHOICES 32
#define REPLIES 4
#define CANCELLED 0x40000000u
/* ops a frame: a script that loops waiting on something not done here */
#define OPS_A_FRAME 4000
/* frames to wait on the server before going on without it */
#define SERVER_FRAMES 300
/* the client's ticks a second, which waits count */
#define TICKS 60.0f
/* other actors running the event's scripts, and entries each */
#define SIDES 16
#define PARTS 8 /* sides an event starts with, of SIDES */
#define SLOTS 16
#define IDLE_SLOT 255 /* an entry's priority when it is free */
#define START_PRIORITY 16 /* of the entries an event starts with */
/* ticks the part that ends the event may show nothing before it is left */
#define ENDER_TICKS (20.0f * TICKS)
/* cutscenes started and not yet taken, and those playing */
#define CUTS 16
/* cut<n>.bin's numbers for each opcode's files (cutscenes3ds.py) */
#define CUT_SET 1000
/* actions played on actors (0x66, 0x2C), waiting for the viewer */
#define ACTIONS 8
/* the actors whose action files an event loaded (0x66) */
#define LOADED 8
/* actors hidden or shown (0x22, 0x4E, 0x6C), waiting for the viewer */
#define HIDES 8
#define NO_ACTION 0x78787878u /* "xxxx": load the files, play nothing */

/* the set of an event file and its dialogue in use */
static FILE *g_evt, *g_msg;
/*
 * g_block_actor: the actor each block is for, read once at load. After
 * the actors it holds each block's mask of event numbers (block_mask).
 */
static uint32_t g_blocks, *g_block_at, *g_block_size, *g_block_actor;
/* the blocks in order of actor, then place: a search by actor is a bisection */
static uint32_t *g_block_order;
static uint32_t g_lines, *g_line_at, g_msg_size;

/*
 * A zone's sets: most have one; Aht Urhgan Whitegate's events are in two
 * files, each with its own dialogue (<zone>_2.evt and .msg)
 */
#define SETS 2
static struct ev_set {
	FILE *evt, *msg;
	uint32_t blocks, *block_at, *block_size;
	uint32_t lines, *line_at, msg_size;
	uint32_t *block_actor, *block_order;
} g_set[SETS];
static int g_nsets, g_now;

/*
 * The block find_longest chose for a scene, kept for the zone: finding it
 * reads every block of the file.
 */
#define LONGEST 16
static struct longest {
	int known;
	uint16_t id;
	uint32_t best;
} g_longest[SETS][LONGEST];

/*
 * The name of each block's actor, 16 bytes each, made the first time a
 * search by name needs them: finding a name is slow for an id the zone
 * does not list, and a search asks for every block.
 */
static char (*g_block_name[SETS])[16];

static struct {
	uint32_t id, level, job, race;
	char name[20];
} g_me;

/* the event's strings (0x033, 0x05D): ev_strings() */
static char g_strings[4][16];
/* the name a line gives in place of ours (0x027): ev_line_named() */
static const char *g_line_name;

/* the zone's words, kept from event to event in the zone */
static int32_t g_zone_w[ZONE_WORDS], g_memo[ZONE_WORDS], g_z1700[ZONE_WORDS];

static struct {
	int state;
	uint8_t *block;
	const uint8_t *code;
	uint32_t code_size, nconst;
	const uint8_t *consts;
	uint32_t npc;
	uint16_t index, id;
	uint32_t pc;
	uint16_t calls[CALLS];
	int ncalls;
	int32_t local[LOCALS];
	/* ticks left of a wait (0x1C, 0x6F), below 0 when none */
	float wait;
	/* waiting on another actor's entry it started (0x29) */
	int req;
	int text_open, ask_open, picked, waiting, wait_frames;
	/*
	 * the zone's own block is the main one, and it has shown nothing;
	 * and ticks since anything showed while it waits on the ender
	 */
	int zone_main, shown;
	float quiet;
	/*
	 * the walk (0x1F, 0x31, 0x5A): whether a place is given, it (x, z,
	 * height in thousandths) and the ticks 0x31 gives to get there; and
	 * where the walker is, with the ticks left, 0 before it sets off
	 */
	int has_goal;
	int32_t goal[3];
	float goal_ticks, move_at[3], move_left;
	/* a number asked for (0x71): its digits, and the one given */
	int number_open, digits;
	long given;
	/* text asked for (0x71 0): open, given, and its send due */
	int string_open, string_due;
	char typed[16];
	/* each row's value in a list of 0xD4's */
	int32_t row[ROWS];
	/* the item whose details show (0x93) */
	int item;
	/*
	 * cutscenes started (0x45), for the viewer: their files and names,
	 * a camera's and a fade's together. Each plays until the viewer
	 * says it has ended (ev_cut_done) or the script ends it (0x52).
	 */
	int ncuts, cut_file[CUTS];
	char cut_name[CUTS][4];
	int nplaying;
	char playing[CUTS][4];
	/* actions played on actors, waiting: who, the value, the name */
	int nactions;
	struct {
		uint32_t who, value;
		char name[4];
	} action[ACTIONS];
	/* each actor's action files, by their value (0x66), for 0x2C */
	int nloaded;
	uint32_t loaded[LOADED][2];
	/* actors hidden (1) or shown (0) for the event: who, which */
	int nhides;
	uint32_t hide[HIDES][2];
	/* the NPCs the event uses, and how many ev_cast() has given */
	int ncast, cast_given;
	uint32_t cast[CAST];
	/* the camera held (0x46), and who turns to whom, waiting */
	int camera_held, nlooks;
	/* who turns, and to whom, or to the heading when that is 0 */
	struct {
		uint32_t who, at;
		float yaw;
	} look[LOOKS];
	/* motions played on actors (0x63, 0x6E): who, the emote, waiting */
	int nemotes;
	uint32_t emote[LOOKS][2];
	/*
	 * the actor the script places (its own, or another's after 0x7A
	 * mode 2), and the places it gave, waiting
	 */
	uint32_t actor;
	int nmarks;
	struct ev_mark mark[MARKS];
	char text[TEXT];
	uint32_t speaker;
	/* the choices shown, and the script's number for each */
	char choices[TEXT];
	int nchoices, at, number[CHOICES];
} g_ev;

/* what one entry of a side runs: where, and its own wait */
struct slot {
	uint32_t pc;
	uint16_t calls[CALLS];
	int ncalls, req;
	float wait;
	uint8_t priority, tag;
	/* this entry narrates and has the 0x21 that ends the event */
	uint8_t ends;
	/* this entry's walk, as g_ev's */
	int has_goal;
	int32_t goal[3];
	float goal_ticks, move_at[3], move_left;
};

/* another actor's interpreter: its block and its entries */
static struct side {
	uint32_t id;
	uint8_t *block;
	const uint8_t *code, *consts, *starts;
	uint32_t code_size, nconst, nevents;
	int32_t local[LOCALS];
	struct slot slot[SLOTS];
} g_side[SIDES];
static int g_nsides;
/* the side whose entry is running, or NULL for the event's own */
static struct side *g_in_side;
/* this frame's ticks, for the waits */
static float g_ticks;

/* what a script changes for the viewer: cleared as an event starts */
static struct {
	int nspeeds, hour, weather, volume, hud;
	struct {
		uint32_t who;
		float speed;
	} speed[SPEEDS];
	/* songs for the zone's music slots (0x5C), waiting */
	int nmusic, music[CHANGES][2];
	/* doors opened or shut (0x4C, 0x4D), waiting */
	int ndoors;
	uint32_t door[CHANGES][2];
	/* actors whose motion ends (0x5E, 0x6B), waiting */
	int nstops;
	uint32_t stop[CHANGES];
	/* looks changed (0xB6), spells cast (0x73) and markers (0x8B) */
	int nlooks, ncasts, nmarkers;
	struct ev_wear look[CHANGES];
	struct ev_magic magic[CHANGES];
	struct ev_marker marker[CHANGES];
	/* the map to open (0x89, 0x8D): its zone (0 none) and number */
	int map_zone, map_number;
	int area; /* 0x34's and 0x35's zone */
	uint32_t mute[8]; /* actors whose mouths do not move (0x94) */
	int nmute;
} g_set_by;

static struct {
	uint32_t option;
	int update;
	float pos[3];
	uint8_t dir;
} g_reply[REPLIES], g_last_reply;
static int g_nreplies;

static uint32_t rd32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

/* set k in use: the one in use kept, k's taken up */
static void use_set(int k)
{
	g_set[g_now] = (struct ev_set){ g_evt,	    g_msg,	  g_blocks,
					g_block_at, g_block_size, g_lines,
					g_line_at,  g_msg_size, g_block_actor,
					g_block_order };
	g_now = k;
	g_evt = g_set[k].evt;
	g_msg = g_set[k].msg;
	g_blocks = g_set[k].blocks;
	g_block_at = g_set[k].block_at;
	g_block_size = g_set[k].block_size;
	g_lines = g_set[k].lines;
	g_line_at = g_set[k].line_at;
	g_msg_size = g_set[k].msg_size;
	g_block_actor = g_set[k].block_actor;
	g_block_order = g_set[k].block_order;
}

static void close_zone(void)
{
	for (int k = 0; k < g_nsets; ++k) {
		use_set(k);
		if (g_evt)
			fclose(g_evt);
		if (g_msg)
			fclose(g_msg);
		g_evt = g_msg = NULL;
		free(g_block_at);
		free(g_block_size);
		free(g_block_actor);
		free(g_block_order);
		free(g_line_at);
		g_block_at = g_block_size = g_line_at = NULL;
		g_block_actor = g_block_order = NULL;
		g_blocks = g_lines = 0;
	}
	use_set(0);
	g_nsets = 0;
	memset(g_longest, 0, sizeof(g_longest));
	for (int k = 0; k < SETS; ++k) {
		free(g_block_name[k]);
		g_block_name[k] = NULL;
	}
}

static int by_actor(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;

	if (g_block_actor[x] != g_block_actor[y])
		return g_block_actor[x] < g_block_actor[y] ? -1 : 1;
	return x < y ? -1 : x > y;
}

/* where in g_block_order the blocks of actor start; g_blocks for none */
static uint32_t first_of(uint32_t actor)
{
	uint32_t lo = 0, hi = g_blocks;

	while (lo < hi) {
		uint32_t mid = (lo + hi) / 2;

		if (g_block_actor[g_block_order[mid]] < actor)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo;
}

/*
 * A block's event numbers as 128 bits, hashed: a clear bit says the block
 * does not have the number, so a search reads no block it does not need
 * from the card.
 */
#define MASK_WORDS 4

static uint32_t *block_mask(uint32_t i)
{
	return g_block_actor + g_blocks + MASK_WORDS * i;
}

static uint32_t mask_bit(uint16_t id)
{
	return (uint32_t)(id * 0x9E3779B1u) >> 25;
}

static int may_have(uint32_t i, uint16_t id)
{
	uint32_t bit = mask_bit(id);

	return block_mask(i)[bit / 32] >> (bit % 32) & 1;
}

/* block i's actor and mask; every bit set when its numbers cannot be read */
static void read_mask(uint32_t i)
{
	uint32_t *m = block_mask(i), events, n;
	uint8_t w[64];

	memset(m, 0xFF, 4 * MASK_WORDS);
	if (g_block_size[i] < 8 || fseek(g_evt, g_block_at[i], SEEK_SET) ||
	    fread(w, 8, 1, g_evt) != 1)
		return;
	g_block_actor[i] = rd32(w);
	events = rd32(w + 4);
	if (8 + 4 * (uint64_t)events > g_block_size[i] ||
	    fseek(g_evt, 2 * events, SEEK_CUR))
		return;
	memset(m, 0, 4 * MASK_WORDS);
	for (; events; events -= n) {
		n = events < sizeof(w) / 2 ? events : sizeof(w) / 2;
		if (fread(w, 2, n, g_evt) != n) {
			memset(m, 0xFF, 4 * MASK_WORDS);
			return;
		}
		for (uint32_t k = 0; k < n; ++k) {
			uint32_t bit = mask_bit(w[2 * k] | w[2 * k + 1] << 8);

			m[bit / 32] |= 1u << (bit % 32);
		}
	}
}

static int read_blocks(void)
{
	uint8_t w[4];
	uint32_t at;

	if (fread(w, 4, 1, g_evt) != 1)
		return 0;
	g_blocks = rd32(w);
	if (g_blocks > 4096)
		return 0;
	g_block_at = malloc(4 * g_blocks + 4);
	g_block_size = malloc(4 * g_blocks + 4);
	g_block_actor = malloc(4 * (1 + MASK_WORDS) * g_blocks + 4);
	if (!g_block_at || !g_block_size || !g_block_actor)
		return 0;
	g_block_order = malloc(4 * g_blocks + 4);
	if (!g_block_order)
		return 0;
	at = 4 + 4 * g_blocks;
	for (uint32_t i = 0; i < g_blocks; ++i) {
		if (fread(w, 4, 1, g_evt) != 1)
			return 0;
		g_block_size[i] = rd32(w);
		g_block_at[i] = at;
		at += g_block_size[i];
	}
	/* one pass now, so a search later reads no block it does not need */
	for (uint32_t i = 0; i < g_blocks; ++i) {
		g_block_actor[i] = 0xFFFFFFFF;
		read_mask(i);
	}
	for (uint32_t i = 0; i < g_blocks; ++i)
		g_block_order[i] = i;
	qsort(g_block_order, g_blocks, 4, by_actor);
	return 1;
}

static int read_lines(void)
{
	uint8_t w[8];

	if (fread(w, 8, 1, g_msg) != 1)
		return 0;
	g_msg_size = rd32(w) & 0x0FFFFFFF;
	for (int i = 4; i < 8; ++i)
		w[i] ^= 0x80;
	g_lines = rd32(w + 4) / 4;
	if (!g_lines || g_lines > 0x40000)
		return 0;
	g_line_at = malloc(4 * g_lines + 4);
	if (!g_line_at || fseek(g_msg, 4, SEEK_SET) ||
	    fread(g_line_at, 4, g_lines, g_msg) != g_lines)
		return 0;
	for (uint32_t i = 0; i < g_lines; ++i)
		g_line_at[i] = rd32((uint8_t *)&g_line_at[i]) ^ 0x80808080u;
	g_line_at[g_lines] = g_msg_size;
	return 1;
}

/* set k from <zone><tail>.evt and .msg: 1 when both read */
static int open_set(int zone, const char *tail, int k)
{
	char path[160];

	use_set(k);
	g_nsets = k + 1;
	data_path(path, sizeof(path), "zones/%d%s.msg", zone, tail);
	g_msg = fopen(path, "rb");
	if (g_msg && !read_lines()) {
		fclose(g_msg);
		g_msg = NULL;
	}
	data_path(path, sizeof(path), "zones/%d%s.evt", zone, tail);
	g_evt = fopen(path, "rb");
	if (g_evt && !read_blocks()) {
		fclose(g_evt);
		g_evt = NULL;
	}
	return g_evt && g_msg;
}

int ev_zone(int zone)
{
	int ok;

	close_zone();
	memset(g_zone_w, 0, sizeof(g_zone_w));
	memset(g_memo, 0, sizeof(g_memo));
	memset(g_z1700, 0, sizeof(g_z1700));
	g_ev.state = EV_OFF;
	ok = open_set(zone, "", 0);
	/* a zone with no second set: what was opened of it is let go */
	if (ok && !open_set(zone, "_2", 1)) {
		if (g_evt)
			fclose(g_evt);
		if (g_msg)
			fclose(g_msg);
		free(g_block_at);
		free(g_block_size);
		free(g_block_actor);
		free(g_block_order);
		free(g_line_at);
		g_evt = g_msg = NULL;
		g_block_at = g_block_size = g_line_at = NULL;
		g_block_actor = g_block_order = NULL;
		g_blocks = g_lines = 0;
		g_nsets = 1;
	}
	use_set(0);
	return ok;
}

void ev_player(uint32_t id, const char *name, int job, int level, int race)
{
	g_me.id = id;
	g_me.job = job;
	g_me.level = level;
	g_me.race = race;
	snprintf(g_me.name, sizeof(g_me.name), "%s", name ? name : "");
}

/* entry n of the dialogue file, raw, into out; its length or -1 */
static int read_line(int n, uint8_t *out, int size)
{
	uint32_t at, len;

	if (!g_msg || n < 0 || (uint32_t)n >= g_lines)
		return -1;
	at = g_line_at[n];
	len = g_line_at[n + 1] - at;
	if (at >= g_msg_size || len > g_msg_size - at)
		return -1;
	if (len > (uint32_t)size)
		len = size;
	if (fseek(g_msg, 4 + at, SEEK_SET) || fread(out, 1, len, g_msg) != len)
		return -1;
	for (uint32_t i = 0; i < len; ++i)
		out[i] ^= 0x80;
	return (int)len;
}

/* --- the text of a line --- */

struct out {
	char *p;
	int n, size;
};

static void put(struct out *o, const char *s)
{
	while (*s && o->n + 1 < o->size)
		o->p[o->n++] = *s++;
	o->p[o->n] = 0;
}

static void putc_(struct out *o, char c)
{
	char s[2] = { c, 0 };

	put(o, s);
}

/*
 * One of the words in [a/b/c] at s (its '[' at s[0]) by k: put when
 * k is in range, and s moved past the ']'
 */
static int pick_word(const uint8_t *s, int i, int n, long k, struct out *o)
{
	long w = 0;

	if (i >= n || s[i] != '[')
		return i;
	for (++i; i < n && s[i] != ']'; ++i) {
		if (s[i] == '/')
			++w;
		else if (w == k && s[i] >= 0x20 && s[i] < 0x7F)
			putc_(o, (char)s[i]);
	}
	return i < n ? i + 1 : i;
}

static const char *const g_elements[8] = { "Fire",  "Ice",	 "Wind",
					   "Earth", "Lightning", "Water",
					   "Light", "Dark" };

/* the 0x7F codes' lengths, as the client's choice window steps them */
static int code_7f_length(uint8_t c)
{
	switch (c) {
	case 0x34:
	case 0x35:
	case 0x36:
	case 0x80:
	case 0x84:
	case 0x86:
	case 0x8C:
	case 0x92:
		return 3;
	case 0x38:
		return 4;
	default:
		return 2;
	}
}

/*
 * A line's bytes to text: '\n' between its lines, and '\v' where its
 * choices start. num(k) gives number k for the 0x0A and 0x0C codes.
 */
static void decode(const uint8_t *s, int n, long (*num)(int k), char *out,
		   int size)
{
	struct out o = { out, 0, size };
	char v[16];

	out[0] = 0;
	for (int i = 0; i < n;) {
		uint8_t b = s[i];

		if (b == 0x00) {
			/* the end of the entry, or an argument */
			if (i + 1 >= n || s[i + 1] == 0x07)
				break;
			++i;
		} else if (b == 0x07) {
			putc_(&o, '\n');
			++i;
		} else if (b == 0x08) {
			/* our name, with no argument */
			put(&o, g_me.name);
			++i;
		} else if (b == 0x0B) {
			putc_(&o, '\v');
			++i;
		} else if (b == 0x0A && i + 1 < n) {
			snprintf(v, sizeof(v), "%ld", num(s[i + 1]));
			put(&o, v);
			i += 2;
		} else if (b == 0x0C && i + 1 < n) {
			i = pick_word(s, i + 2, n, num(s[i + 1]), &o);
		} else if (b == 0x19 && i + 1 < n) {
			/* the party member at the place after it (0xC2's) */
			put(&o, ev_member_name(s[i + 1]));
			i += 2;
		} else if (b == 0x01 && i + 1 < n) {
			/*
			 * a name: its table, then 0x82 and 0x80 + k for the
			 * name numbered by number k. A counted one (table
			 * EV_COUNTED, 9 long) has two: how many, then which
			 * item. The count itself is a number code before it.
			 */
			int len = s[i + 1];

			if (len == 5 && i + 6 < n && s[i + 3] == 0x82)
				put(&o,
				    ev_name_in(s[i + 2], num(s[i + 4] & 0x7F)));
			else if (len == 9 && i + 10 < n &&
				 s[i + 2] == EV_COUNTED && s[i + 7] == 0x82)
				put(&o, ev_item_counted(num(s[i + 8] & 0x7F),
							num(s[i + 4] & 0x7F)));
			i += 2 + len;
		} else if (b == 0x1C && i + 1 < n && s[i + 1] < 4 &&
			   g_strings[s[i + 1]][0] && !g_line_name) {
			/* the event's string k (0x033, 0x05D), at most 15 */
			char str[17];

			memcpy(str, g_strings[s[i + 1]], 16);
			str[16] = 0;
			put(&o, str);
			i += 2;
		} else if ((b == 0x18 || b == 0x1C) && i + 1 < n) {
			put(&o, g_line_name ? g_line_name : g_me.name);
			i += 2;
		} else if ((b == 0x02 || b == 0x03) && i + 2 < n &&
			   s[i + 2] <= 1) {
			/* where a narration's line sits, x or y, 16 bits */
			i += 3;
		} else if (b >= 0x0E && b < 0x20 && i + 1 < n) {
			/* colours and other names, an argument each */
			i += 2;
		} else if (b < 0x20) {
			++i;
		} else if (b == 0x7F && i + 1 < n) {
			uint8_t c = s[i + 1];

			i += code_7f_length(c);
			/* sir or madam (races 2, 4, 6, 7), then one or many */
			if (c == 0x85)
				i = pick_word(s, i, n,
					      g_me.race == 2 ||
						      g_me.race == 4 ||
						      g_me.race == 6 ||
						      g_me.race == 7,
					      &o);
			else if (c == 0x92 && i - 1 < n)
				i = pick_word(s, i, n, num(s[i - 1]) != 1, &o);
		} else if (b == 0xEF && i + 1 < n) {
			if (s[i + 1] >= 0x1F && s[i + 1] <= 0x26)
				put(&o, g_elements[s[i + 1] - 0x1F]);
			i += 2;
		} else if (b < 0x80) {
			putc_(&o, (char)b);
			++i;
		} else if (b == 0x81 && i + 1 < n) {
			/* the double-byte punctuation English lines use */
			uint8_t c = s[i + 1];

			putc_(&o, c == 0x69 ? '(' :
				  c == 0x6A ? ')' :
				  c == 0x46 ? ':' :
				  c == 0x40 ? ' ' :
					      '-');
			i += 2;
		} else if (b == 0x87 && i + 1 < n) {
			putc_(&o, '"');
			i += 2;
		} else if ((b >= 0x80 && b <= 0x9F) || b >= 0xE0) {
			putc_(&o, b == 0x85 ? '?' : ' ');
			i += 2;
		} else {
			++i;
		}
	}
}

/* --- the script --- */

static uint16_t code16(uint32_t at)
{
	at += g_ev.pc;
	return at + 1 < g_ev.code_size ?
		       (uint16_t)(g_ev.code[at] | g_ev.code[at + 1] << 8) :
		       0;
}

static uint32_t code32(uint32_t at)
{
	at += g_ev.pc;
	return at + 3 < g_ev.code_size ? rd32(g_ev.code + at) : 0;
}

static uint8_t code8(uint32_t at)
{
	at += g_ev.pc;
	return at < g_ev.code_size ? g_ev.code[at] : 0;
}

/* the word at address v, when it is one a script may change, or NULL */
static int32_t *place(uint32_t v)
{
	if (v < LOCALS)
		return &g_ev.local[v];
	if (v >= 0x1000 && v < 0x1000 + ZONE_WORDS)
		return &g_zone_w[v - 0x1000];
	if (v >= 0x1100 && v < 0x1100 + ZONE_WORDS)
		return &g_memo[v - 0x1100];
	if (v >= 0x1700 && v < 0x1700 + ZONE_WORDS)
		return &g_z1700[v - 0x1700];
	return NULL;
}

static int32_t word_at(uint32_t at, int shift)
{
	uint32_t v = (uint32_t)(code16(at) + shift) & 0xFFFF;
	int32_t *p;

	if (v & 0x8000) {
		v &= 0x7FFF;
		return v < g_ev.nconst ? (int32_t)rd32(g_ev.consts + 4 * v) : 0;
	}
	p = place(v);
	if (p)
		return *p;
	switch (v) {
	case 0x7F0A:
		return (int32_t)g_ev.npc;
	case 0x7F06:
	case 0x7F86:
		return (int32_t)g_me.job;
	case 0x7F07:
	case 0x7F87:
		return (int32_t)g_me.race;
	case 0x7F08:
	case 0x7F88:
		return (int32_t)g_me.level;
	case 0x7F8A:
		return (int32_t)g_me.id;
	default:
		return 0;
	}
}

static int32_t word(uint32_t at)
{
	return word_at(at, 0);
}

static void set_word_at(uint32_t at, int shift, int32_t value)
{
	int32_t *p = place((uint32_t)(code16(at) + shift) & 0xFFFF);

	if (p)
		*p = value;
}

static void set_word(uint32_t at, int32_t value)
{
	set_word_at(at, 0, value);
}

/* an NPC the event's scripts use, for ev_cast() */
static void add_cast(uint32_t id)
{
	if (id < FIRST_NPC_ID || id >= ZONE_ACTOR)
		return;
	for (int k = 0; k < g_ev.ncast; ++k)
		if (g_ev.cast[k] == id)
			return;
	if (g_ev.ncast < CAST)
		g_ev.cast[g_ev.ncast++] = id;
}

/* the ids scripts give for us and for the event's NPC */
static uint32_t actor(uint32_t id)
{
	if (id == 0x7FFFFFC0u || id == 0x7FFFFFF0u || id == 0x7FFFFFF9u)
		return g_me.id;
	if (id == 0x7FFFFFF8u)
		return g_ev.npc;
	add_cast(id);
	return id;
}

int ev_cast(uint32_t *who)
{
	if (g_ev.cast_given == g_ev.ncast)
		return 0;
	*who = g_ev.cast[g_ev.cast_given++];
	return 1;
}

/*
 * A line's number k: the server's eight (Work_Zone 2 to 9), then on from
 * 8 the 0x1700 area's, where scripts keep what they work out
 */
static long event_number(int k)
{
	if (k < 0)
		return 0;
	if (k < 8)
		return g_zone_w[k + 2];
	return k - 8 < ZONE_WORDS ? g_z1700[k - 8] : 0;
}

static void turn_to(uint32_t who, uint32_t at)
{
	if (g_ev.nlooks < LOOKS && who != at) {
		g_ev.look[g_ev.nlooks].who = who;
		g_ev.look[g_ev.nlooks++].at = at;
	}
}

static void face(uint32_t who, int32_t heading)
{
	if (g_ev.nlooks < LOOKS) {
		g_ev.look[g_ev.nlooks].who = who;
		g_ev.look[g_ev.nlooks].at = 0;
		g_ev.look[g_ev.nlooks++].yaw = heading * TURN;
	}
}

/* emote's low byte the emote, its high byte the parameter */
static void play_emote(uint32_t who, uint32_t emote)
{
	if (who && g_ev.nemotes < LOOKS) {
		g_ev.emote[g_ev.nemotes][0] = who;
		g_ev.emote[g_ev.nemotes++][1] = emote;
	}
}

/* x, z and y as the script gives them, in thousandths of a unit */
static void mark(uint32_t who, int32_t x, int32_t z, int32_t y, int turns,
		 int32_t heading, int walks)
{
	struct ev_mark *m;

	if (g_ev.nmarks == MARKS)
		return;
	m = &g_ev.mark[g_ev.nmarks++];
	m->who = who;
	m->pos[0] = x * MILLI;
	m->pos[1] = y * MILLI;
	m->pos[2] = z * MILLI;
	m->turns = turns;
	m->yaw = heading * TURN;
	m->walks = walks;
}

/* something showed; the main script's own doing when no side runs */
static void note_shown(void)
{
	g_ev.quiet = 0.0f;
	if (!g_in_side)
		g_ev.shown = 1;
}

static void show_line(int message, uint32_t speaker)
{
	uint8_t raw[TEXT];
	int n = read_line(message, raw, sizeof(raw));

	g_ev.text[0] = 0;
#ifdef EV_TRACE
	fprintf(stderr, "  line %d\n", message);
#endif
	if (n > 0)
		decode(raw, n, event_number, g_ev.text, sizeof(g_ev.text));
	g_ev.speaker = speaker;
	g_ev.text_open = 1;
	g_ev.state = EV_TEXT;
	note_shown();
}

/* choices from the line: hidden has a bit set for each not shown */
static void show_choices(int message, int32_t first, uint32_t hidden)
{
	uint8_t raw[TEXT];
	char all[TEXT], *c, *line;
	int n = read_line(message, raw, sizeof(raw)), k = 0;
	struct out o = { g_ev.choices, 0, sizeof(g_ev.choices) };

	all[0] = 0;
	if (n > 0)
		decode(raw, n, event_number, all, sizeof(all));
	c = strchr(all, '\v');
	if (c)
		*c++ = 0;
	n = (int)strlen(all);
	while (n > 0 && all[n - 1] == '\n')
		all[--n] = 0;
	snprintf(g_ev.text, sizeof(g_ev.text), "%s", all);
	g_ev.choices[0] = 0;
	g_ev.nchoices = g_ev.at = 0;
	for (line = c; line && *line && g_ev.nchoices < CHOICES; ++k) {
		char *end = strchr(line, '\n');

		if (end)
			*end = 0;
		/*
		 * past the mask's 32, a choice shows only when nothing is
		 * hidden: a battlefield's menu ends in a "." to leave out
		 */
		if (k < 32 ? !((hidden >> k) & 1) : !hidden) {
			if (k == first)
				g_ev.at = g_ev.nchoices;
			if (o.n)
				putc_(&o, '\n');
			put(&o, line);
			g_ev.number[g_ev.nchoices++] = k;
		}
		line = end ? end + 1 : NULL;
	}
	g_ev.speaker = g_ev.npc;
	g_ev.ask_open = 1;
	g_ev.picked = 0;
	g_ev.state = EV_ASK;
	note_shown();
}

static void reply(uint32_t option, int update)
{
	if (g_nreplies == REPLIES)
		return;
	g_reply[g_nreplies].option = option;
	g_reply[g_nreplies].update = update;
	++g_nreplies;
}

/*
 * The end sends Work_Zone[1], which the script sets to its result. A
 * choice cancelled sends CANCELLED instead, as the PC client does.
 */
static void free_sides(void);

static void finish_as(uint32_t option)
{
	reply(option, 0);
	g_ev.state = EV_OFF;
	free(g_ev.block);
	g_ev.block = NULL;
	free_sides();
}

static void finish(void)
{
	finish_as((uint32_t)g_zone_w[1]);
}

/* lengths of the opcodes that have one length, 0 for the others */
static const uint8_t g_length[0xDA] = {
	[0x00] = 1,  [0x01] = 3,  [0x02] = 8,  [0x03] = 5,  [0x04] = 3,
	[0x05] = 3,  [0x06] = 3,  [0x07] = 5,  [0x08] = 5,  [0x09] = 5,
	[0x0A] = 5,  [0x0B] = 3,  [0x0C] = 3,  [0x0D] = 5,  [0x0E] = 5,
	[0x0F] = 5,  [0x10] = 5,  [0x11] = 5,  [0x12] = 3,  [0x13] = 5,
	[0x14] = 5,  [0x15] = 5,  [0x16] = 7,  [0x17] = 7,  [0x18] = 7,
	[0x19] = 5,  [0x1A] = 3,  [0x1B] = 1,  [0x1C] = 3,  [0x1D] = 3,
	[0x1E] = 5,  [0x20] = 2,  [0x21] = 1,  [0x22] = 2,  [0x23] = 1,
	[0x24] = 7,  [0x25] = 1,  [0x26] = 1,  [0x27] = 7,  [0x28] = 7,
	[0x29] = 7,  [0x2A] = 6,  [0x2B] = 7,  [0x2C] = 13, [0x2D] = 13,
	[0x2E] = 1,  [0x2F] = 6,  [0x30] = 1,  [0x32] = 3,  [0x33] = 2,
	[0x34] = 3,  [0x35] = 3,  [0x36] = 7,  [0x37] = 9,  [0x38] = 3,
	[0x39] = 3,  [0x3A] = 7,  [0x3B] = 11, [0x3C] = 7,  [0x3D] = 7,
	[0x3E] = 7,  [0x3F] = 7,  [0x40] = 9,  [0x41] = 9,  [0x42] = 1,
	[0x43] = 2,  [0x44] = 5,  [0x45] = 17, [0x48] = 3,  [0x49] = 7,
	[0x4A] = 9,  [0x4B] = 7,  [0x4C] = 1,  [0x4D] = 1,  [0x4E] = 6,
	[0x4F] = 3,  [0x50] = 13, [0x51] = 13, [0x52] = 15, [0x53] = 13,
	[0x54] = 13, [0x55] = 15, [0x56] = 5,  [0x57] = 3,  [0x58] = 1,
	[0x5B] = 15, [0x5D] = 5,  [0x5E] = 5,  [0x61] = 2,  [0x62] = 17,
	[0x63] = 3,  [0x64] = 11, [0x65] = 11, [0x66] = 15, [0x67] = 5,
	[0x68] = 1,  [0x69] = 4,  [0x6A] = 7,  [0x6B] = 9,  [0x6C] = 9,
	[0x6D] = 7,  [0x6E] = 7,  [0x6F] = 1,  [0x70] = 1,  [0x73] = 11,
	[0x74] = 2,  [0x76] = 5,  [0x77] = 5,  [0x78] = 1,  [0x7B] = 5,
	[0x7C] = 6,  [0x7D] = 3,  [0x7E] = 6,  [0x7F] = 1,  [0x80] = 5,
	[0x81] = 6,  [0x82] = 7,  [0x83] = 3,  [0x84] = 1,  [0x85] = 1,
	[0x86] = 6,  [0x87] = 2,  [0x88] = 2,  [0x89] = 3,  [0x8A] = 1,
	[0x8B] = 25, [0x8D] = 5,  [0x8E] = 1,  [0x8F] = 1,  [0x90] = 1,
	[0x91] = 3,  [0x92] = 6,  [0x93] = 3,  [0x94] = 6,  [0x95] = 3,
	[0x96] = 1,  [0x97] = 5,  [0x98] = 1,  [0x99] = 5,  [0x9A] = 1,
	[0x9B] = 1,  [0x9C] = 3,  [0x9E] = 2,  [0x9F] = 17, [0xA0] = 15,
	[0xA1] = 15, [0xA2] = 15, [0xA3] = 15, [0xA4] = 2,  [0xA5] = 2,
	[0xA8] = 6,  [0xA9] = 3,  [0xAA] = 17, [0xAD] = 12, [0xAF] = 8,
	[0xB0] = 12, [0xB1] = 4,  [0xB5] = 4,  [0xB8] = 27, [0xB9] = 8,
	[0xBA] = 13, [0xBB] = 17, [0xBC] = 15, [0xBD] = 15, [0xBE] = 3,
	[0xC0] = 3,  [0xC1] = 5,  [0xC3] = 7,  [0xC4] = 11, [0xC5] = 17,
	[0xC6] = 15, [0xC7] = 15, [0xC8] = 7,  [0xC9] = 1,  [0xCD] = 17,
	[0xCE] = 15, [0xCF] = 15, [0xD0] = 17, [0xD1] = 15, [0xD2] = 15,
	[0xD3] = 6,  [0xD5] = 17, [0xD6] = 15, [0xD7] = 15, [0xD9] = 2,
};

/* a length by the byte after the opcode: modes[mode], or by default */
static int by_mode(uint8_t mode, const uint8_t *modes, int n, int by_default)
{
	return mode < n && modes[mode] ? modes[mode] : by_default;
}

#define BY_MODE(mode, by_default, ...)                  \
	by_mode(mode, (const uint8_t[]){ __VA_ARGS__ }, \
		sizeof((const uint8_t[]){ __VA_ARGS__ }), by_default)

/* the opcode at pc's length, or 0 when it is not known */
static int length(void)
{
	uint8_t op = code8(0), m = code8(1);

	if (op < sizeof(g_length) && g_length[op])
		return g_length[op];
	switch (op) {
	case 0x1F:
	case 0x5A:
		return m == 0 ? 8 : 2;
	case 0x31:
	case 0x47:
		return m == 0 ? 10 : 2;
	case 0x46:
		return m == 2 ? 4 : 2;
	case 0x59:
		return BY_MODE(m, 4, 4, 8, 4, 8, 8, 7, 6, 4, 8);
	case 0x5C:
		return m & 0x80 || m == 0xA0 || m == 0xA1 ? 6 : 4;
	case 0x5F:
		return BY_MODE(m, 2, 2, 2, 6, 16, 16, 18, 18, 14);
	case 0x60:
		return BY_MODE(m, 2, 4, 4, 6);
	case 0x71:
		return BY_MODE(m, 2, 2, 2, 2, 4, [0x10] = 4, 4, 6,
			       4, [0x20] = 16, 2, [0x30] = 4, 4, 6, [0x40] = 4,
			       8, [0x50] = 4, 2, 4, 2, 10, 4);
	case 0x72:
		return m == 0 ? 10 : 4;
	case 0x75:
		return BY_MODE(m, 6, 4, 2, 8);
	case 0x79:
		return m == 1 ? 12 : 10;
	case 0x7A:
		return BY_MODE(m, 2, 6, 7, 6, 2, 8, 6);
	case 0x8C:
		return BY_MODE(m, 2, 8, 2, 12, 10, 10, 14);
	case 0x9D:
		return BY_MODE(m, 6, 8, 8, 6, 8, 8, 8, 8, 6, 23, 9, 10, 10, 8,
			       10, 8, 10, 10);
	case 0xA6:
		return m == 2 ? 4 : 2;
	case 0xA7:
	case 0xB2:
		return m == 1 ? 4 : 2;
	case 0xAB:
		return m == 0x11 || m == 0x14 ? 4 : 2;
	case 0xAC:
		return BY_MODE(m, 4, 4, 4, 6, 6, 8);
	case 0xAE:
		return BY_MODE(m, 6, 6, 8, 8, 8, 8, 10, 6, 10, 10);
	case 0xB3:
		return BY_MODE(m, 2, 4, 14, 2, 4, 4, 18, 4, 4, 2, 4);
	case 0xB4:
		return BY_MODE(m, 2, 20, 6, 6, 2, 6, 3, 3, 4, 2, 4, 4, 2, 4, 2,
			       2);
	case 0xB6:
		return BY_MODE(m, 2, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 20, 4, 14,
			       16, 4, 2, 4);
	case 0xB7:
		return m == 0 ? 10 : 8;
	case 0xBF:
		return m == 0 ? 8 : 10;
	case 0xC2:
		return BY_MODE(m, 2, 2, 4, 6);
	case 0xCC:
		return BY_MODE(m, 4, 10, 10, 14, 10, [0x10] = 6, 4, [0x20] = 4);
	case 0xD4:
		return BY_MODE(m, 2, 8, 8, 8, 6, 12, 12);
	case 0xD8:
		return BY_MODE(m, 6, 6, 8, 8, 8, 12);
	default:
		return 0;
	}
}

/* whether the cutscene named so is playing */
static int cut_playing(const char name[4])
{
	for (int k = 0; k < g_ev.nplaying; ++k)
		if (!memcmp(g_ev.playing[k], name, 4))
			return 1;
	return 0;
}

/*
 * A schedule of cutscene file may move the actor at +3: offered to the
 * viewer as an action, which 0x2C does not play again.
 */
static void scene_action(int file)
{
	uint32_t name = code32(11);
	uint32_t who = actor(code32(3));

	if (!name || g_ev.nactions == ACTIONS)
		return;
	g_ev.action[g_ev.nactions].who = who;
	g_ev.action[g_ev.nactions].value = (uint32_t)file | EV_SCENE_ACTION |
					   EV_MODEL_ACTION;
	memcpy(g_ev.action[g_ev.nactions++].name, &name, 4);
}

/*
 * A schedule of opcode set's files: the viewer plays its sounds and
 * fades. The script does not wait for it, as its name may be one a
 * camera's schedule has.
 */
static void queue_effects(int set)
{
	uint32_t name = code32(11);
	int n = word(1);

	if (n < 0 || n >= CUT_SET || g_ev.ncuts >= CUTS)
		return;
	g_ev.cut_file[g_ev.ncuts] = set * CUT_SET + n;
	memcpy(g_ev.cut_name[g_ev.ncuts++], &name, 4);
	scene_action(set * CUT_SET + n);
}

/* the 16 bytes of text in the four work values the operand at names */
static char *text_at(uint32_t at)
{
	uint32_t v = code16(at);
	int32_t *p = place(v);

	return p && place(v + 3) == p + 3 ? (char *)p : NULL;
}

/*
 * 0xB4: text stored in work values, from the script (modes 0 and 0x13,
 * the latter with '@' for a space) or from an event string (1), or one
 * of those made an event string (4)
 */
static void move_text(int mode)
{
	char *p = text_at(2);
	int32_t k;

	if (!p)
		return;
	switch (mode) {
	case 0x00:
	case 0x13:
		for (int i = 0; i < 16; ++i) {
			p[i] = (char)code8(4 + i);
			if (mode == 0x13 && p[i] == '@')
				p[i] = ' ';
		}
		p[15] = 0;
		break;
	case 0x01:
	case 0x04:
		k = word(4);
		if (k < 0 || k >= 4)
			k = 0;
		if (mode == 0x01) {
			memcpy(p, g_strings[k], 16);
			p[15] = 0;
		} else {
			memcpy(g_strings[k], p, 16);
		}
		break;
	default:
		break;
	}
}

/*
 * 0xB5: the event's actor takes the name stored in work values.
 */
static void rename_actor(void)
{
	const char *p = text_at(2);
	struct ev_wear *l;

	if (!p || !p[0] || g_set_by.nlooks >= CHANGES)
		return;
	l = &g_set_by.look[g_set_by.nlooks++];
	l->who = g_ev.npc;
	l->slot = EV_WEAR_NAME;
	memcpy(l->name, p, 16);
	l->name[15] = 0;
}

/*
 * 0xB6: the event's actor wears another look. Mode 0 is its face, 1 its
 * race, 2 to 10 one slot of its look, 11 the race and all but ranged,
 * 15 its size.
 */
static void change_look(int mode)
{
	/* each value's place in the opcode and the slot it sets */
	int n = mode == 11 ? 9 : 1;

	if (mode > 11 && mode != 15)
		return;
	for (int k = 0; k < n && g_set_by.nlooks < CHANGES; ++k) {
		struct ev_wear *l = &g_set_by.look[g_set_by.nlooks++];

		l->who = g_ev.npc;
		l->value = word(2 + 2 * k);
		if (mode == 11)
			l->slot = k ? k - 1 : EV_WEAR_RACE;
		else if (mode == 15)
			l->slot = EV_WEAR_SIZE;
		else if (mode >= 2)
			l->slot = mode - 2;
		else
			l->slot = mode ? EV_WEAR_RACE : 0;
	}
}

/* 0x8B: a named place marked on the map of the zone at +1 */
static void add_marker(void)
{
	struct ev_marker *m;

	if (g_set_by.nmarkers >= CHANGES)
		return;
	m = &g_set_by.marker[g_set_by.nmarkers++];
	m->zone = word(1);
	m->index = word(3);
	m->x = word(5) / 1000.0f;
	m->z = word(7) / 1000.0f;
	for (int k = 0; k < 16; ++k) {
		char c = (char)code8(9 + k);

		m->name[k] = c == '_' ? ' ' : c;
	}
	m->name[16] = '\0';
}

/* the cutscene named so no longer playing */
static void cut_ended(const char name[4])
{
	for (int k = 0; k < g_ev.nplaying; ++k)
		if (!memcmp(g_ev.playing[k], name, 4)) {
			memmove(g_ev.playing[k], g_ev.playing[k + 1],
				4 * (size_t)(--g_ev.nplaying - k));
			return;
		}
}

/* an action played on who, from the files of value, for the viewer */
static void play_action(uint32_t who, uint32_t value, uint32_t name)
{
	int k;

	if (!name || name == NO_ACTION || g_ev.nactions == ACTIONS)
		return;
	g_ev.action[g_ev.nactions].who = who;
	g_ev.action[g_ev.nactions].value = value;
	memcpy(g_ev.action[g_ev.nactions++].name, &name, 4);
	for (k = 0; k < g_ev.nloaded && g_ev.loaded[k][0] != who; ++k)
		;
	if (k == g_ev.nloaded && k < LOADED)
		++g_ev.nloaded;
	if (k < LOADED) {
		g_ev.loaded[k][0] = who;
		g_ev.loaded[k][1] = value;
	}
}

/* who hidden for the event, or shown again, for the viewer */
static void hide_actor(uint32_t who, int hidden)
{
	if (g_ev.nhides == HIDES)
		return;
	g_ev.hide[g_ev.nhides][0] = who;
	g_ev.hide[g_ev.nhides++][1] = (uint32_t)hidden;
}

/* the value of who's action files, or -1 when none were loaded */
static int64_t loaded_of(uint32_t who)
{
	for (int k = 0; k < g_ev.nloaded; ++k)
		if (g_ev.loaded[k][0] == who)
			return g_ev.loaded[k][1];
	return -1;
}

static int req_set(uint32_t who, int tag, int priority);
static int req_status(uint32_t who, int tag);
static int req_busy(uint32_t who, int priority);

static float speed_of(uint32_t who)
{
	float speed;

	for (int k = 0; k < g_set_by.nspeeds; ++k)
		if (g_set_by.speed[k].who == who)
			return g_set_by.speed[k].speed;
	speed = ev_actor_speed(who);
	return speed > 0.0f ? speed : WALK_SPEED;
}

static void set_speed(uint32_t who, float speed)
{
	int k;

	for (k = 0; k < g_set_by.nspeeds && g_set_by.speed[k].who != who; ++k)
		;
	if (k == SPEEDS || speed <= 0.0f)
		return;
	if (k == g_set_by.nspeeds)
		++g_set_by.nspeeds;
	g_set_by.speed[k].who = who;
	g_set_by.speed[k].speed = speed;
}

/* a walker's next place; only the last of them waits when the queue fills */
static void walk_mark(const float pos[3], const float *yaw)
{
	struct ev_mark *m;
	int k;

	for (k = 0; k < g_ev.nmarks; ++k)
		if (g_ev.mark[k].walks && g_ev.mark[k].who == g_ev.actor)
			break;
	if (k == MARKS)
		return;
	if (k == g_ev.nmarks)
		++g_ev.nmarks;
	m = &g_ev.mark[k];
	m->who = g_ev.actor;
	memcpy(m->pos, pos, sizeof(m->pos));
	m->turns = yaw != NULL;
	m->yaw = yaw ? *yaw : 0.0f;
	m->walks = 1;
}

/*
 * Mode 1 of a walk: the script's actor goes to its place at its speed
 * and the script waits, as the PC client does. 1 when it is there.
 */
static int walk_on(void)
{
	const float to[3] = { g_ev.goal[0] * MILLI, g_ev.goal[2] * MILLI,
			      g_ev.goal[1] * MILLI };
	float speed = speed_of(g_ev.actor), at[3], d[3], far, step, yaw;

	if (g_ev.move_left <= 0.0f) {
		if (!ev_actor_at(g_ev.actor, at, &yaw))
			memcpy(at, to, sizeof(at));
		memcpy(g_ev.move_at, at, sizeof(at));
		far = hypotf(to[0] - at[0], to[2] - at[2]);
		g_ev.move_left = g_ev.goal_ticks > 0.0f ?
					 g_ev.goal_ticks :
					 1.5f * TICKS * far / speed + 1.0f;
		if (far > WALK_FAR)
			g_ev.move_left = 1.0f;
	}
	for (int i = 0; i < 3; ++i)
		d[i] = to[i] - g_ev.move_at[i];
	far = hypotf(d[0], d[2]);
	step = speed * g_ticks / TICKS;
	g_ev.move_left -= g_ticks;
	if (far <= step || g_ev.move_left <= 0.0f) {
		walk_mark(to, NULL);
		g_ev.move_left = 0.0f;
		return 1;
	}
	for (int i = 0; i < 3; ++i)
		g_ev.move_at[i] += d[i] * step / far;
	yaw = atan2f(-d[2], d[0]);
	walk_mark(g_ev.move_at, &yaw);
	return 0;
}

/*
 * Waits until done, most ticks at the longest: 1 to go on, 0 to stop
 * this frame
 */
static int wait_until(int done, float most)
{
	if (!done) {
		if (g_ev.wait < 0.0f)
			g_ev.wait = most;
		g_ev.wait -= g_ticks;
		if (g_ev.wait >= 0.0f)
			return 0;
	}
	g_ev.wait = -1.0f;
	return 1;
}

/* the distance between two actors in thousandths, 0 when one is unknown */
static int32_t apart(uint32_t a, uint32_t b)
{
	float p[3], q[3], yaw;

	if (!ev_actor_at(a, p, &yaw) || !ev_actor_at(b, q, &yaw))
		return 0;
	return (int32_t)(sqrtf((q[0] - p[0]) * (q[0] - p[0]) +
			       (q[1] - p[1]) * (q[1] - p[1]) +
			       (q[2] - p[2]) * (q[2] - p[2])) /
			 MILLI);
}

static void queue_door(uint32_t who, uint32_t status)
{
	if (g_set_by.ndoors < CHANGES) {
		g_set_by.door[g_set_by.ndoors][0] = who;
		g_set_by.door[g_set_by.ndoors++][1] = status;
	}
}

static void queue_stop(uint32_t who)
{
	if (g_set_by.nstops < CHANGES)
		g_set_by.stop[g_set_by.nstops++] = who;
}

/*
 * 0x5C: mode 0 to 7, or 0x80 to 0x87 with a fade, gives that music slot
 * the song at +2; 0xA0 and 0xA1 set the volume
 */
static void op_music(void)
{
	int mode = code8(1);

	if ((mode < 8 || (mode & 0xF8) == 0x80) && g_set_by.nmusic < CHANGES) {
		g_set_by.music[g_set_by.nmusic][0] = mode & 7;
		g_set_by.music[g_set_by.nmusic++][1] = word(2);
	} else if (mode == 0xA0 || mode == 0xA1) {
		g_set_by.volume = word(2);
	}
}

/*
 * A wait of ticks (0x1C, 0x6F): it yields each frame until they have
 * passed, then goes on by len. 0, to stop this frame.
 */
static int wait_ticks(float ticks, int len)
{
	if (g_ev.wait < 0.0f)
		g_ev.wait = ticks;
	g_ev.wait -= g_ticks;
	if (g_ev.wait < 0.0f) {
		g_ev.wait = -1.0f;
		g_ev.pc += (uint32_t)len;
	}
	return 0;
}

/*
 * 0x27 to 0x29: an entry of tag (the byte at +6) at the priority at +1
 * started on the actor at +2. 0x29 waits until it has run; 0x27 and
 * 0x28 go on once it is set. 1 to go on, 0 to stop this frame.
 */
static int op_req(uint8_t op)
{
	uint32_t who = actor(code32(2));
	int tag = code8(6), r;

	if (op == 0x29 && g_ev.req) {
		if (req_status(who, tag) >= 0)
			return 0;
		g_ev.req = 0;
		g_ev.pc += 7;
		return 1;
	}
	r = req_set(who, tag, code8(1));
	if (r == 2)
		return 0;
	if (op == 0x29 && r == 1) {
		g_ev.req = 1;
		return 0;
	}
	g_ev.pc += 7;
	return 1;
}

/* 0x02: compare two values; jump to its third operand or go on */
static void op_if(void)
{
	int32_t a = word(1), b = word(3);
	int jump;

	switch (code8(5) & 0x0F) {
	case 0:
		jump = a != b;
		break;
	case 1:
	case 7:
		jump = a == b;
		break;
	case 2:
		jump = a <= b;
		break;
	case 3:
		jump = a >= b;
		break;
	case 4:
		jump = a < b;
		break;
	case 5:
		jump = a > b;
		break;
	case 6:
	case 9:
		jump = (a & b) == 0;
		break;
	case 8:
		jump = (a | b) == 0;
		break;
	case 10:
		jump = (~a & b) == 0;
		break;
	default:
		jump = 1;
	}
	g_ev.pc = jump ? code16(6) : g_ev.pc + 8;
}

/* a bit mask of bits first to last */
static uint32_t bits(int32_t first, int32_t last)
{
	uint32_t mask = 0;

	for (int x = 0; x < 32; ++x)
		if (first <= x && last >= x)
			mask |= 1u << x;
	return mask;
}

static void call(uint32_t to, uint32_t back)
{
	if (g_ev.ncalls == CALLS) {
		g_ev.pc = back;
		return;
	}
	g_ev.calls[g_ev.ncalls++] = (uint16_t)back;
	g_ev.pc = to;
}

/* 0x00 to 0x1B: values and jumps. 1 when the op was one of these */
static int op_value(uint8_t op)
{
	int32_t a = word(1), b = word(3);

	switch (op) {
	case 0x01:
		g_ev.pc = code16(1);
		return 1;
	case 0x02:
		op_if();
		return 1;
	case 0x03:
		set_word(1, b);
		break;
	case 0x05:
	case 0x06:
		set_word(1, op == 0x05);
		break;
	case 0x07:
		set_word(1, a + b);
		break;
	case 0x08:
		set_word(1, a - b);
		break;
	case 0x09:
		set_word(1, a | (int32_t)(1u << (b & 31)));
		break;
	case 0x0A:
		set_word(1, a & ~(int32_t)(1u << (b & 31)));
		break;
	case 0x0B:
	case 0x0C:
		set_word(1, op == 0x0B ? a + 1 : a - 1);
		break;
	case 0x0D:
		set_word(1, a & b);
		break;
	case 0x0E:
		set_word(1, a | b);
		break;
	case 0x0F:
		set_word(1, a ^ b);
		break;
	case 0x10:
		set_word(1, (int32_t)((uint32_t)a << (b & 31)));
		break;
	case 0x11:
		set_word(1, (int32_t)((uint32_t)a >> (b & 31)));
		break;
	case 0x12:
		set_word(1, rand());
		break;
	case 0x13:
		set_word(1, b + 1 > 0 ? rand() % (b + 1) : 0);
		break;
	case 0x14:
		set_word(1, a * b);
		break;
	case 0x15:
		set_word(1, a && b ? a / b : 0);
		break;
	case 0x19:
		set_word(1, b);
		set_word(3, a);
		break;
	case 0x1A:
		call(code16(1), g_ev.pc + 3);
		return 1;
	default:
		return 0;
	}
	g_ev.pc += g_length[op];
	return 1;
}

/* 0x3C to 0x41: bits in arrays of words */
static int op_bits(uint8_t op)
{
	int32_t v = word(3);

	switch (op) {
	case 0x3C:
	case 0x3D:
		if (v >> 5 < word(5)) {
			int32_t w = word_at(1, v >> 5);
			uint32_t bit = 1u << (v & 31);

			set_word_at(1, v >> 5,
				    op == 0x3C ? (int32_t)((uint32_t)w | bit) :
						 (int32_t)((uint32_t)w & ~bit));
		}
		break;
	case 0x3E:
		if ((uint32_t)word_at(1, v >> 5) & 1u << (v & 31))
			g_ev.pc += 7;
		else
			g_ev.pc = code16(5);
		return 1;
	case 0x3F: {
		int32_t d = word(5);

		set_word(1, v && d ? v % d : 0);
		break;
	}
	case 0x40: {
		int32_t first = word(1);
		uint32_t mask = bits(first, v);

		set_word(5, (int32_t)(~mask & (uint32_t)word(5)) |
				    (int32_t)(mask &
					      ((uint32_t)word(7) << first)));
		break;
	}
	case 0x41: {
		int32_t first = word(1);

		set_word(7, (int32_t)((bits(first, v) & (uint32_t)word(5)) >>
				      first));
		break;
	}
	default:
		return 0;
	}
	g_ev.pc += g_length[op];
	return 1;
}

/* 0x9D 7: a call through a table of offsets, by a value */
static void op_table_call(void)
{
	uint32_t table = code16(2), k = (uint32_t)word(4), at = table + 2 * k;

	if (at + 1 < g_ev.code_size)
		call(g_ev.code[at] | g_ev.code[at + 1] << 8, g_ev.pc + 6);
	else
		g_ev.pc += 6;
}

/*
 * Only 0x21 ends an event in the PC client; 0x00 ends one script. A zone
 * script that ends having shown nothing waits for a narrating part that
 * holds the 0x21, as an opening's does. One stuck on things not done here
 * is left after ENDER_TICKS of showing nothing.
 */
static int ender_waited(void)
{
	if (!g_ev.zone_main || g_ev.shown || g_ev.quiet > ENDER_TICKS)
		return 0;
	for (int k = 0; k < g_nsides; ++k)
		for (int j = 0; j < SLOTS; ++j)
			if (g_side[k].slot[j].priority != IDLE_SLOT &&
			    g_side[k].slot[j].ends)
				return 1;
	return 0;
}

/*
 * One opcode: 1 to go on, 0 when the script waits (for the player, the
 * server, or the next frame)
 */

static int step(void)
{
	uint8_t op = code8(0);
	int n;

#ifdef EV_TRACE
	fprintf(stderr, "  %04x: %02x %02x %02x %02x\n", g_ev.pc, op, code8(1),
		code8(2), code8(3));
#endif
	if (op_value(op) || op_bits(op))
		return 1;
	/* a side's entry that ends frees itself, not the event */
	if (g_in_side &&
	    (op == 0x00 || op == 0x21 || (op == 0x1B && !g_ev.ncalls))) {
		g_ev.pc = 0;
		g_ev.ncalls = -1;
		return 0;
	}
	switch (op) {
	case 0x00:
		if (ender_waited())
			return 0;
		/* fall through */
	case 0x21:
		finish();
		return 0;
	case 0x1C:
		return wait_ticks((float)word(1), 3);
	case 0x6F:
		return wait_ticks(16.0f, 1);
	case 0x27:
	case 0x28:
	case 0x29:
		return op_req(op);
	case 0x2A:
		if (req_busy(actor(code32(2)), code8(1)))
			return 0;
		break;
	case 0x1B:
		if (!g_ev.ncalls) {
			finish();
			return 0;
		}
		g_ev.pc = g_ev.calls[--g_ev.ncalls];
		return 1;
	case 0x1D:
		show_line(word(1), g_ev.npc);
		break;
	case 0x2B:
		show_line(word(5), actor(code32(1)));
		break;
	case 0x48:
		show_line(word(1), 0);
		break;
	case 0x49:
		show_line(word(5), 0);
		break;
	case 0xB0:
		show_line(word(10), code8(1) ? actor(code32(2)) : g_ev.npc);
		break;
	case 0x23:
		if (g_ev.text_open)
			return 0;
		break;
	case 0x24:
		show_choices(word(1), word(3), (uint32_t)word(5));
		break;
	case 0xD4:
		/*
		 * a list of choices with a value for each row: 0x03 sets row
		 * (operand at +2) to the operand at +4, 0x02 opens the list as
		 * 0x24 opens its choices, one byte on
		 */
		if (code8(1) == 0x03) {
			long row = word(2);

			if (row >= 0 && row < ROWS)
				g_ev.row[row] = word(4);
		} else if (code8(1) == 0x02) {
			show_choices(word(2), word(4), (uint32_t)word(6));
		}
		break;
	case 0x25:
	case 0x7F:
		if (g_ev.ask_open && !g_ev.picked)
			return 0;
		if (g_ev.ask_open) {
			g_ev.ask_open = 0;
			g_ev.state = EV_RUN;
			if (g_ev.picked < 0) {
				g_zone_w[0] = 254;
				finish_as(CANCELLED);
				return 0;
			}
			g_zone_w[0] = g_ev.number[g_ev.picked - 1];
#ifdef EV_TRACE
			fprintf(stderr, "  picked %d of %d: %ld\n", g_ev.picked,
				g_ev.nchoices, (long)g_zone_w[0]);
#endif
		}
		break;
	case 0x26:
	case 0x58:
		g_ev.pc += 1;
		return 0;
	case 0x71:
		/*
		 * text asked for (atom0s's XiEvents, 0x0071): 0 opens the
		 * window, 1 waits for it and sends what was typed (0x060, even
		 * when nothing was), 2 waits for the server's answer
		 */
		if (code8(1) == 0x00) {
			memset(g_ev.typed, 0, sizeof(g_ev.typed));
			g_ev.string_open = 1;
			g_ev.state = EV_STRING;
			break;
		} else if (code8(1) == 0x01) {
			if (g_ev.string_open)
				return 0;
			g_ev.string_due = 1;
			g_ev.waiting = 1;
			g_ev.wait_frames = 0;
			break;
		} else if (code8(1) == 0x02) {
			if (g_ev.waiting)
				return 0;
			break;
		}
		/*
		 * a number asked for: 0x10 (its operand at +2 one less than
		 * the window's limit, 8 digits), 0x12 (the digits at +4) or
		 * 0x30 open the window; 0x11, 0x13 or 0x31 wait for it and
		 * keep it in the operand at +2
		 */
		if (code8(1) == 0x10 || code8(1) == 0x12 || code8(1) == 0x30) {
			g_ev.digits = code8(1) == 0x12 ? (int)word(4) : 8;
			if (g_ev.digits < 1 || g_ev.digits > 9)
				g_ev.digits = 8;
			g_ev.given = 0;
			g_ev.number_open = 1;
			g_ev.state = EV_NUMBER;
		} else if (code8(1) == 0x11 || code8(1) == 0x13 ||
			   code8(1) == 0x31) {
			if (g_ev.number_open)
				return 0;
			set_word(2, g_ev.given < 0 ? 0 : g_ev.given);
		}
		break;
	case 0x43:
		/*
		 * an update asks the server with Work_Zone[1], which scripts
		 * build bit by bit (0x40) just before; the end sends it too
		 */
		if (code8(1) == 0) {
			reply((uint32_t)g_zone_w[1], 1);
			g_ev.waiting = 1;
			g_ev.wait_frames = 0;
		} else if (code8(1) == 1 && g_ev.waiting) {
			return 0;
		}
		break;
	case 0x47:
		/*
		 * as 0x43, with a place: x, z and height in thousandths, and
		 * the turn in 4096ths. A battlefield's menu asks for each
		 * area so; the server sends us there when it lets us in.
		 */
		if (code8(1) == 0) {
			if (g_nreplies < REPLIES) {
				g_reply[g_nreplies].pos[0] = word(2) / 1000.0f;
				g_reply[g_nreplies].pos[1] = word(6) / 1000.0f;
				g_reply[g_nreplies].pos[2] = word(4) / 1000.0f;
				g_reply[g_nreplies].dir =
					(uint8_t)(word(8) >> 4);
			}
			reply((uint32_t)g_zone_w[1], 2);
			g_ev.waiting = 1;
			g_ev.wait_frames = 0;
		} else if (code8(1) == 1 && g_ev.waiting) {
			return 0;
		}
		break;
	case 0x44:
		/* the entity is there: go on */
		break;
	case 0x9C:
		set_word(1, 2);
		break;
	case 0x9D:
		if (code8(1) == 7) {
			op_table_call();
			return 1;
		}
		/*
		 * 0: the operand at +4 is the one of a table's, at the
		 * script's address at +2, that the operand at +6 numbers
		 */
		if (code8(1) == 0) {
			uint32_t pc = g_ev.pc;
			int32_t k = word(6), v;

			g_ev.pc = code16(2);
			v = k >= 0 && k < 256 ? word((uint32_t)(2 * k)) : 0;
			g_ev.pc = pc;
			set_word(4, v);
		}
		break;
	case 0x93:
		g_ev.item = word(1);
		break;
	case 0x45: {
		/* a schedule of file 30704 + the operand at +1, named at +11 */
		uint32_t name = code32(11);

		if (g_ev.ncuts < CUTS) {
			g_ev.cut_file[g_ev.ncuts] = word(1);
			memcpy(g_ev.cut_name[g_ev.ncuts++], &name, 4);
		}
		if (word(1) >= 0 && word(1) < CUT_SET)
			scene_action(word(1));
		note_shown();
		cut_ended((const char *)&name);
		if (g_ev.nplaying < CUTS)
			memcpy(g_ev.playing[g_ev.nplaying++], &name, 4);
		break;
	}
	case 0xB4:
		move_text(code8(1));
		break;
	case 0xB5:
		if (!code8(1))
			rename_actor();
		break;
	case 0xB6:
		change_look(code8(1));
		break;
	case 0x73: {
		/* the actor at +3 casts the spell at +1 on the one at +7 */
		struct ev_magic c = { actor(code32(3)), actor(code32(7)),
				      word(1) };

		if (g_set_by.ncasts < CHANGES)
			g_set_by.magic[g_set_by.ncasts++] = c;
		break;
	}
	case 0x89:
		/* the map of the zone at +1 */
		g_set_by.map_zone = word(1);
		g_set_by.map_number = 0;
		break;
	case 0x94: {
		/* the actor at +2's mouth moves while it talks, or not */
		uint32_t who = actor(code32(2));
		int k = 0;

		while (k < g_set_by.nmute && g_set_by.mute[k] != who)
			++k;
		if (code8(1) && k < g_set_by.nmute)
			g_set_by.mute[k] = g_set_by.mute[--g_set_by.nmute];
		else if (!code8(1) && k == g_set_by.nmute && k < 8)
			g_set_by.mute[g_set_by.nmute++] = who;
		break;
	}
	case 0x34:
	case 0x35:
		/* the scene moves to the zone at +1, 0 back to ours */
		g_set_by.area = word(1);
		break;
	case 0x8D:
		/* as 0x89, its map +3; below 0 the client's region maps */
		if (word(1) > 0) {
			g_set_by.map_zone = word(1);
			g_set_by.map_number = word(3);
		}
		break;
	case 0x8B:
		add_marker();
		break;
	case 0x62:
		queue_effects(1);
		break;
	case 0x9F:
		queue_effects(2);
		break;
	case 0xBB:
		queue_effects(3);
		break;
	case 0xC5:
		queue_effects(4);
		break;
	case 0xCD:
		queue_effects(5);
		break;
	case 0xD0:
		queue_effects(6);
		break;
	case 0xD5:
		queue_effects(7);
		break;
	case 0x66:
		/*
		 * an action of a player race's character (at +3) from the
		 * files the value at +1 gives, by its scheduler at +11
		 */
		play_action(actor(code32(3)), (uint32_t)word(1), code32(11));
		break;
	case 0x5B:
		/* as 0x66, from the files of the NPC's own model or body */
		play_action(actor(code32(3)),
			    (uint32_t)word(1) | EV_MODEL_ACTION, code32(11));
		break;
	case 0x2C: {
		/* an action from files loaded before (0x66) */
		uint32_t who = actor(code32(1));
		int64_t value = loaded_of(who);

		if (value >= 0)
			play_action(who, (uint32_t)value, code32(9));
		break;
	}
	case 0x22:
		/* the event's NPC hidden for the event (1), or shown */
		hide_actor(g_ev.npc, code8(1) & 1);
		break;
	case 0x4E:
		/* as 0x22, the actor at +2 */
		hide_actor(actor(code32(2)), code8(1) & 1);
		break;
	case 0x6C:
		/*
		 * the actor at +1 fades to the alpha at +5 over the ticks at
		 * +7: the viewer hides it at the end when that is 0, else
		 * shows it
		 */
		if (g_ev.wait < 0.0f)
			hide_actor(actor(code32(1)), 0);
		if (!wait_ticks((float)word(7), 0) && g_ev.wait >= 0.0f)
			return 0;
		hide_actor(actor(code32(1)), word(5) == 0);
		break;
	case 0xC2:
		/*
		 * the party members whose Mog House is open (mode 1), into
		 * the word at +2; mode 2 the id of the one the word at +2
		 * places, into the word at +4 (0 for none)
		 */
		if (code8(1) == 1)
			set_word(2, (int32_t)ev_mog_hosts());
		else if (code8(1) == 2)
			set_word(4, (int32_t)ev_mog_host(word(2)));
		break;
	case 0x53:
		/* while the actor at +1 plays an action */
		if (ev_actor_busy(actor(code32(1))))
			return 0;
		break;
	case 0x55: {
		/* until the cutscene named at +11 has played */
		uint32_t name = code32(11);

		if (cut_playing((const char *)&name))
			return 0;
		break;
	}
	case 0x52: {
		uint32_t name = code32(11);

		cut_ended((const char *)&name);
		break;
	}
	case 0x46:
		/* 1 takes the camera from the player, 0 gives it back */
		if (code8(1) == 1)
			g_ev.camera_held = 1;
		else if (code8(1) == 0)
			g_ev.camera_held = 0;
		else if (code8(1) == 2)
			set_word(2, !g_ev.camera_held);
		break;
	case 0x1E:
		/* the event's NPC turns to the entity at +1 and talks */
		turn_to(g_ev.npc, actor(code32(1)));
		break;
	case 0x4A:
		turn_to(actor(code32(1)), actor(code32(5)));
		break;
	case 0x63:
		/* the script's actor plays an emote (its word at +1) */
		play_emote(g_ev.actor, (uint32_t)word(1));
		break;
	case 0x6E:
		/* the actor at +1 plays an emote (its word at +5) */
		play_emote(actor(code32(1)), (uint32_t)word(5));
		break;
	case 0x79:
		if (code8(1) == 1)
			turn_to(actor(code32(2)), actor(code32(6)));
		break;
	case 0xBE:
		set_word(1, (int32_t)g_ev.npc);
		break;
	case 0x7A:
		if (code8(1) == 2)
			g_ev.actor = actor(code32(2));
		else if (code8(1) == 3)
			g_ev.actor = g_ev.npc;
		break;
	case 0x39:
		face(g_ev.actor, word(1));
		break;
	case 0x4B:
		face(actor(code32(1)), word(5));
		break;
	case 0x36:
	case 0x37:
		mark(g_ev.actor, word(1), word(3), word(5), op == 0x37,
		     op == 0x37 ? word(7) : 0, 0);
		break;
	case 0xBA:
		mark(actor(code32(1)), word(5), word(7), word(9), 1, word(11),
		     0);
		break;
	case 0x3A: {
		/* the heading of the actor at +1, to the word at +5 */
		float at[3], yaw;

		if (ev_actor_at(actor(code32(1)), at, &yaw))
			set_word(5, (int32_t)(yaw / TURN) & 0xFFF);
		break;
	}
	case 0x3B: {
		/* its place, to the words at +5 (x), +7 (z) and +9 (y) */
		float at[3], yaw;

		if (ev_actor_at(actor(code32(1)), at, &yaw)) {
			set_word(5, (int32_t)(at[0] / MILLI));
			set_word(7, (int32_t)(at[2] / MILLI));
			set_word(9, (int32_t)(at[1] / MILLI));
		}
		break;
	}
	case 0x16:
		/* a step along z: distance at +5, heading at +3 */
		set_word(1, (int32_t)(-sinf(word(3) * TURN) * word(5)));
		break;
	case 0x17:
		/* the same step's x */
		set_word(1, (int32_t)(cosf(word(3) * TURN) * word(5)));
		break;
	case 0x1F:
	case 0x31:
	case 0x5A:
		/* mode 0 gives the place, mode 1 walks there */
		if (code8(1) == 0) {
			g_ev.goal[0] = word(2);
			g_ev.goal[1] = word(4);
			g_ev.goal[2] = word(6);
			g_ev.goal_ticks = op == 0x31 ? (float)word(8) * MILLI :
						       0.0f;
			g_ev.has_goal = 1;
			g_ev.move_left = 0.0f;
		} else if (code8(1) == 1 && g_ev.has_goal) {
			if (!walk_on())
				return 0;
			g_ev.has_goal = 0;
		}
		break;
	case 0x32:
		set_speed(g_ev.actor, (float)word(1) * 0.1f);
		break;
	case 0x99:
		if (!wait_until(!ev_actor_busy(actor(code32(1))), BUSY_TICKS))
			return 0;
		break;
	case 0x9B:
		if (!wait_until(!ev_actor_busy(g_ev.actor), BUSY_TICKS))
			return 0;
		break;
	case 0x80: {
		/* until the actor at +1 is here */
		uint32_t who = actor(code32(1));
		float at[3], yaw;

		if (!wait_until(ev_actor_at(who, at, &yaw), LOAD_TICKS))
			return 0;
		break;
	}
	case 0x18:
		set_word(1, (int32_t)(atan2(-(double)word(3), (double)word(5)) *
				      4096.0 * 0.31831926));
		break;
	case 0x57:
		/* the word at +1 counts on by the frame's ticks */
		set_word(1, word(1) + (int32_t)(g_ticks + 0.5f));
		break;
	case 0x64: {
		float x = (float)(word(7) - word(3));
		float z = (float)(word(9) - word(5));

		set_word(1, (int32_t)sqrtf(x * x + z * z));
		break;
	}
	case 0x65:
		set_word(1, apart(actor(code32(3)), actor(code32(7))));
		break;
	case 0x77:
		/* the event's hour and weather; 255 leaves either as it is */
		if (word(1) != 255)
			g_set_by.hour = word(1);
		if (word(3) != 255)
			g_set_by.weather = word(3);
		break;
	case 0x78:
		g_set_by.hour = g_set_by.weather = -1;
		break;
	case 0xC9:
		g_set_by.hour = -1;
		break;
	case 0x5C:
		op_music();
		break;
	case 0x5D:
		g_set_by.volume = word(1);
		break;
	case 0x4C:
	case 0x4D:
		queue_door(g_ev.actor, op == 0x4C ? 8 : 9);
		break;
	case 0x5E:
		queue_stop(g_ev.actor);
		break;
	case 0x6B:
		queue_stop(actor(code32(5)));
		break;
	case 0x7C:
		/* the actor at +2 shown (1), or hidden */
		hide_actor(actor(code32(2)), !(code8(1) & 1));
		break;
	case 0x67:
	case 0x68:
		g_set_by.hud = op == 0x67;
		break;
	default:
		break;
	}
	n = length();
	if (!n) {
		/* not an opcode: the script is not read right, so end it */
		finish();
		return 0;
	}
	g_ev.pc += n;
	return 1;
}

/* blocks read since the event began, for the log of a slow start */
static uint32_t g_reads, g_read_bytes;

/* block i of the file, read; NULL when it cannot be */
static uint8_t *read_block(uint32_t i)
{
	uint8_t *b;

	g_reads++;
	g_read_bytes += g_block_size[i];
	if (g_block_size[i] < 16 || fseek(g_evt, g_block_at[i], SEEK_SET))
		return NULL;
	b = malloc(g_block_size[i]);
	if (b && fread(b, g_block_size[i], 1, g_evt) != 1) {
		free(b);
		b = NULL;
	}
	return b;
}

/*
 * Event id in a block of size bytes, or with any set the event that
 * takes any number: 1 with where its code starts and how long it runs,
 * to the next event's start or the code's end
 */
static int event_in(const uint8_t *b, uint32_t size, uint16_t id, int any,
		    uint32_t *pc, uint32_t *len)
{
	uint32_t events = rd32(b + 4), found = 0xFFFFFFFF, nconst, code, end;

	if (8 + 4 * events + 4 > size)
		return 0;
	for (uint32_t k = 0; k < events && found == 0xFFFFFFFF; ++k) {
		uint16_t e = b[8 + 2 * events + 2 * k] |
			     b[9 + 2 * events + 2 * k] << 8;

		if (e == (any ? ANY_EVENT : id))
			found = k;
	}
	nconst = rd32(b + 8 + 4 * events);
	if (found == 0xFFFFFFFF || 12 + 4 * events + 4 * nconst + 4 > size)
		return 0;
	code = rd32(b + 12 + 4 * events + 4 * nconst);
	if (16 + 4 * events + 4 * nconst + code > size)
		return 0;
	*pc = b[8 + 2 * found] | b[9 + 2 * found] << 8;
	end = code;
	for (uint32_t k = 0; k < events; ++k) {
		uint32_t at = b[8 + 2 * k] | b[9 + 2 * k] << 8;

		if (at > *pc && at < end)
			end = at;
	}
	*len = end > *pc ? end - *pc : 0;
	return 1;
}

/* runs the event from block b (block i), which it is in */
static void use_block(uint8_t *b, uint32_t i, uint16_t id, int any)
{
	uint32_t events = rd32(b + 4), len;

	event_in(b, g_block_size[i], id, any, &g_ev.pc, &len);
	g_ev.nconst = rd32(b + 8 + 4 * events);
	g_ev.consts = b + 12 + 4 * events;
	g_ev.code_size = rd32(b + 12 + 4 * events + 4 * g_ev.nconst);
	g_ev.code = b + 16 + 4 * events + 4 * g_ev.nconst;
	g_ev.block = b;
}

/* the side of actor who, made the first time; NULL when it has no block */
static struct side *side_of(uint32_t who)
{
	struct side *s;
	uint32_t n, events;

	for (int k = 0; k < g_nsides; ++k)
		if (g_side[k].id == who)
			return &g_side[k];
	if (g_nsides == SIDES || who == g_ev.npc || who == g_me.id)
		return NULL;
	for (uint32_t j = first_of(who); j < g_blocks; ++j) {
		uint32_t i = g_block_order[j];
		uint8_t *b;

		if (g_block_actor[i] != who)
			break;
		b = read_block(i);
		n = g_block_size[i];
		events = b && n >= 12 ? rd32(b + 4) : 0;
		if (!b || 12 + 4 * events > n ||
		    16 + 4 * events + 4 * rd32(b + 8 + 4 * events) > n) {
			free(b);
			return NULL;
		}
		s = &g_side[g_nsides++];
		memset(s, 0, sizeof(*s));
		s->id = who;
		s->block = b;
		s->nevents = events;
		s->starts = b + 8;
		s->nconst = rd32(b + 8 + 4 * events);
		s->consts = b + 12 + 4 * events;
		s->code_size = rd32(s->consts + 4 * s->nconst);
		s->code = s->consts + 4 * s->nconst + 4;
		if (16 + 4 * events + 4 * s->nconst + s->code_size > n)
			s->code_size = 0;
		for (int k = 0; k < SLOTS; ++k)
			s->slot[k].priority = IDLE_SLOT;
		return s;
	}
	return NULL;
}

/*
 * XiEvent::ReqSet: the entry of tag set on who's side. 0 when it is set
 * there already, 1 when it is set now, 2 when there is no room; -1 when
 * who has no such entry, and is passed by.
 */
static int req_set(uint32_t who, int tag, int priority)
{
	struct side *s = side_of(who);
	int free_slot = -1;

	if (!s || (uint32_t)tag >= s->nevents)
		return -1;
	for (int k = 0; k < SLOTS; ++k) {
		if (s->slot[k].priority == IDLE_SLOT)
			free_slot = k;
		else if (s->slot[k].tag == tag)
			return 0;
	}
	if (free_slot < 0)
		return 2;
	memset(&s->slot[free_slot], 0, sizeof(s->slot[0]));
	s->slot[free_slot].priority = (uint8_t)priority;
	s->slot[free_slot].tag = (uint8_t)tag;
	s->slot[free_slot].pc = s->starts[2 * tag] | s->starts[2 * tag + 1]
							     << 8;
	s->slot[free_slot].wait = -1.0f;
	return 1;
}

/* whether who's side still has tag set: 0 or more while it does, -1 not */
static int req_status(uint32_t who, int tag)
{
	struct side *s = side_of(who);

	for (int k = 0; s && k < SLOTS; ++k)
		if (s->slot[k].priority != IDLE_SLOT && s->slot[k].tag == tag)
			return k;
	return -1;
}

/* XiEvent::GetReqLevel's opposite: who runs or waits to run as urgent */
static int req_busy(uint32_t who, int priority)
{
	struct side *s = side_of(who);

	for (int k = 0; s && k < SLOTS; ++k)
		if (s->slot[k].priority != IDLE_SLOT &&
		    s->slot[k].priority <= priority)
			return 1;
	return 0;
}

/* the fields of g_ev a side's entry runs with, saved and given back */
struct frame {
	const uint8_t *code, *consts;
	uint32_t code_size, nconst, pc, npc, actor;
	uint16_t calls[CALLS];
	int ncalls, req;
	float wait;
	int32_t local[LOCALS];
	int has_goal;
	int32_t goal[3];
	float goal_ticks, move_at[3], move_left;
};

static void frame_save(struct frame *f)
{
	f->code = g_ev.code;
	f->consts = g_ev.consts;
	f->code_size = g_ev.code_size;
	f->nconst = g_ev.nconst;
	f->pc = g_ev.pc;
	f->npc = g_ev.npc;
	f->actor = g_ev.actor;
	memcpy(f->calls, g_ev.calls, sizeof(f->calls));
	f->ncalls = g_ev.ncalls;
	f->req = g_ev.req;
	f->wait = g_ev.wait;
	memcpy(f->local, g_ev.local, sizeof(f->local));
	f->has_goal = g_ev.has_goal;
	memcpy(f->goal, g_ev.goal, sizeof(f->goal));
	f->goal_ticks = g_ev.goal_ticks;
	memcpy(f->move_at, g_ev.move_at, sizeof(f->move_at));
	f->move_left = g_ev.move_left;
}

static void frame_load(const struct frame *f)
{
	g_ev.code = f->code;
	g_ev.consts = f->consts;
	g_ev.code_size = f->code_size;
	g_ev.nconst = f->nconst;
	g_ev.pc = f->pc;
	g_ev.npc = f->npc;
	g_ev.actor = f->actor;
	memcpy(g_ev.calls, f->calls, sizeof(g_ev.calls));
	g_ev.ncalls = f->ncalls;
	g_ev.req = f->req;
	g_ev.wait = f->wait;
	memcpy(g_ev.local, f->local, sizeof(g_ev.local));
	g_ev.has_goal = f->has_goal;
	memcpy(g_ev.goal, f->goal, sizeof(g_ev.goal));
	g_ev.goal_ticks = f->goal_ticks;
	memcpy(g_ev.move_at, f->move_at, sizeof(g_ev.move_at));
	g_ev.move_left = f->move_left;
}

/* each side's most urgent entry, run until it yields */
static void run_sides(void)
{
	struct frame own, f;

	for (int k = 0; k < g_nsides && g_ev.state != EV_OFF; ++k) {
		struct side *s = &g_side[k];
		struct slot *e = NULL;

		for (int j = 0; j < SLOTS; ++j)
			if (s->slot[j].priority != IDLE_SLOT &&
			    (!e || s->slot[j].priority <= e->priority))
				e = &s->slot[j];
		if (!e || !s->code_size)
			continue;
		frame_save(&own);
		f.code = s->code;
		f.consts = s->consts;
		f.code_size = s->code_size;
		f.nconst = s->nconst;
		f.pc = e->pc;
		f.npc = f.actor = s->id;
		memcpy(f.calls, e->calls, sizeof(f.calls));
		f.ncalls = e->ncalls;
		f.req = e->req;
		f.wait = e->wait;
		memcpy(f.local, s->local, sizeof(f.local));
		f.has_goal = e->has_goal;
		memcpy(f.goal, e->goal, sizeof(f.goal));
		f.goal_ticks = e->goal_ticks;
		memcpy(f.move_at, e->move_at, sizeof(f.move_at));
		f.move_left = e->move_left;
		frame_load(&f);
		g_in_side = s;
		for (int i = 0; i < OPS_A_FRAME && g_ev.state != EV_OFF; ++i)
			if (!step())
				break;
		g_in_side = NULL;
		e->pc = g_ev.pc;
		memcpy(e->calls, g_ev.calls, sizeof(e->calls));
		e->ncalls = g_ev.ncalls;
		e->req = g_ev.req;
		e->wait = g_ev.wait;
		memcpy(s->local, g_ev.local, sizeof(s->local));
		e->has_goal = g_ev.has_goal;
		memcpy(e->goal, g_ev.goal, sizeof(e->goal));
		e->goal_ticks = g_ev.goal_ticks;
		memcpy(e->move_at, g_ev.move_at, sizeof(e->move_at));
		e->move_left = g_ev.move_left;
		/* the entry ended (0x00, 0x21): free again */
		if (e->ncalls < 0)
			e->priority = IDLE_SLOT;
		frame_load(&own);
	}
}

/* every side let go, as the event ends or another starts */
static void free_sides(void)
{
	for (int k = 0; k < g_nsides; ++k)
		free(g_side[k].block);
	g_nsides = 0;
}

/*
 * The NPC's block with the event, read from the file: 1 with it found.
 * An NPC may have more than one block (a zone of two event files).
 */
static int find_event(uint32_t actor_id, uint16_t id, int any)
{
	uint32_t pc, len;

	for (uint32_t k = first_of(actor_id); k < g_blocks; ++k) {
		uint32_t i = g_block_order[k];
		uint8_t *b;

		if (g_block_actor[i] != actor_id)
			break;
		if (!may_have(i, any ? ANY_EVENT : id))
			continue;
		b = read_block(i);
		if (b && event_in(b, g_block_size[i], id, any, &pc, &len)) {
			use_block(b, i, id, any);
			return 1;
		}
		free(b);
	}
	return 0;
}

/* 1 when two names are the same, a space and an underscore alike */
static int same_name(const char *a, const char *b)
{
	for (; *a && *b; ++a, ++b)
		if (*a != *b && !(strchr(" _", *a) && strchr(" _", *b)))
			return 0;
	return !*a && !*b;
}

/*
 * The event in the block of another NPC of the same name. The server
 * moves gathering points round, and only one point of a kind has the
 * script, so it plays for any of them.
 */
static int find_named(uint32_t npc, uint16_t id)
{
	char name[32];
	char (*names)[16] = g_block_name[g_now];

	snprintf(name, sizeof(name), "%.15s", ev_name_of(npc));
	if (name[0] && !names && g_blocks) {
		names = calloc(g_blocks, 16);
		g_block_name[g_now] = names;
		for (uint32_t i = 0; names && i < g_blocks; ++i)
			snprintf(names[i], 16, "%.15s",
				 ev_name_of(g_block_actor[i]));
	}
	if (!names)
		return 0;
	for (uint32_t i = 0; name[0] && i < g_blocks; ++i) {
		uint32_t actor_id = g_block_actor[i];

		if (actor_id != npc && actor_id != ZONE_ACTOR &&
		    same_name(names[i], name) &&
		    (find_event(actor_id, id, 0) ||
		     find_event(actor_id, id, 1)))
			return 1;
	}
	return 0;
}

/*
 * A scene the PC client plays in every block that has its number, side
 * by side: its NPCs' parts, ours in the zone's block. Only one runs
 * here, the longest, which is the one that has most to say. 1 when
 * some block has it; the actor is that block's.
 */
static int find_longest(uint16_t id)
{
	uint32_t best = 0xFFFFFFFF, best_len = 0, pc, len;
	uint8_t *b;
	struct longest *m = &g_longest[g_now][id % LONGEST];

	if (m->known && m->id == id) {
		best = m->best;
	} else {
		for (uint32_t i = 0; i < g_blocks; ++i) {
			if (!may_have(i, id))
				continue;
			b = read_block(i);
			if (b && event_in(b, g_block_size[i], id, 0, &pc,
					  &len) &&
			    (best == 0xFFFFFFFF || len > best_len)) {
				best = i;
				best_len = len;
			}
			free(b);
		}
		*m = (struct longest){ 1, id, best };
	}
	b = best == 0xFFFFFFFF ? NULL : read_block(best);
	if (!b)
		return 0;
	use_block(b, best, id, 0);
	g_ev.actor = rd32(b) == ZONE_ACTOR ? g_me.id : rd32(b);
	return 1;
}

/* 1 when the event found does nothing but end */
static int ends_at_once(void)
{
	return g_ev.pc >= g_ev.code_size || g_ev.code[g_ev.pc] == 0x00 ||
	       g_ev.code[g_ev.pc] == 0x21;
}

/*
 * Each entity in the event, the NPC and us, runs it from its own block
 * if that has its number, else by the number that takes any. The zone's
 * own block is ours: a number only it has runs on us. The zone's "any"
 * is a script of nothing much, so a scene's number in other blocks (and
 * sets) comes before it. 1 with the event's block found.
 */
static int find_start(uint32_t npc, uint16_t id)
{
	uint32_t own = npc == g_me.id ? ZONE_ACTOR : npc;

	if (find_event(own, id, 0) || find_event(npc, id, 0) ||
	    find_named(npc, id) ||
	    (own != ZONE_ACTOR && find_event(own, id, 1))) {
		/*
		 * An NPC's part that only ends leaves the scene to ours, in
		 * the zone's block: a battlefield's menu (32000) is there
		 */
		if (own != ZONE_ACTOR && ends_at_once()) {
			uint8_t *b = g_ev.block;

			g_ev.block = NULL;
			if (find_event(ZONE_ACTOR, id, 0)) {
				free(b);
				g_ev.actor = g_me.id;
			} else {
				g_ev.block = b;
			}
		}
		return 1;
	}
	g_ev.actor = g_me.id;
	return find_event(ZONE_ACTOR, id, 0) || find_longest(id);
}

/*
 * The set whose blocks have the event's number, the first set's first;
 * else the zone's "any" in the first set. 1 with the set in use.
 */
static int find_set(uint32_t npc, uint16_t id)
{
	for (int k = 0; k < g_nsets; ++k) {
		use_set(k);
		g_ev.actor = npc;
		if (g_evt && find_start(npc, id))
			return 1;
	}
	use_set(0);
	g_ev.actor = g_me.id;
	return g_evt && find_event(ZONE_ACTOR, id, 1);
}

/*
 * The entry of the block's part in event id, -1 when it has none. ends is
 * set when that entry narrates (0x48, 0x49) and has the 0x21 that ends the
 * event.
 */
static int part_of(const uint8_t *b, uint16_t id, int *ends)
{
	uint32_t events = rd32(b + 4), k, at, end;
	const uint8_t *starts = b + 8, *consts, *code = g_ev.code;
	uint32_t size = g_ev.code_size, pc = g_ev.pc;
	int len, narrates = 0, has_end = 0;

	for (k = 0; k < events && k < 256; ++k)
		if ((starts[2 * (events + k)] | starts[2 * (events + k) + 1]
							<< 8) == id)
			break;
	if (k == events || k == 256)
		return -1;
	consts = b + 12 + 4 * events;
	g_ev.code_size = rd32(consts + 4 * rd32(b + 8 + 4 * events));
	g_ev.code = consts + 4 * rd32(b + 8 + 4 * events) + 4;
	at = starts[2 * k] | starts[2 * k + 1] << 8;
	end = g_ev.code_size;
	for (uint32_t j = 0; j < events; ++j) {
		uint32_t o = starts[2 * j] | starts[2 * j + 1] << 8;

		if (o > at && o < end)
			end = o;
	}
	for (g_ev.pc = at; g_ev.pc < end; g_ev.pc += (uint32_t)len) {
		len = length();
		if (!len)
			break;
		has_end |= code8(0) == 0x21;
		narrates |= code8(0) == 0x48 || code8(0) == 0x49;
	}
	*ends = has_end && narrates;
	g_ev.code = code;
	g_ev.code_size = size;
	g_ev.pc = pc;
	return (int)k;
}

/*
 * The PC client runs an event in every actor's block that has its number,
 * side by side: the other actors' entries set them up for the scene. Past
 * PARTS of them, only the one that ends the event is taken.
 */
static void start_parts(uint16_t id)
{
	uint32_t mine = rd32(g_ev.block), who, pc, len;
	int parts = 0;

	for (uint32_t i = 0; i < g_blocks; ++i) {
		struct side *s;
		uint8_t *b;
		int k = -1, ends = 0, at;

		who = g_block_actor[i];
		if (who == mine || who == ZONE_ACTOR || !may_have(i, id))
			continue;
		b = read_block(i);
		if (b && event_in(b, g_block_size[i], id, 0, &pc, &len))
			k = part_of(b, id, &ends);
		free(b);
		if (k < 0 || (parts >= PARTS && !ends))
			continue;
		s = side_of(who);
		if (!s || req_set(who, k, START_PRIORITY) != 1)
			continue;
		at = req_status(who, k);
		s->slot[at].ends = (uint8_t)ends;
		add_cast(who);
		++parts;
	}
}

int ev_start(uint32_t npc, uint16_t index, uint16_t id, const int32_t num[8])
{
	uint64_t t0;
	int found;

	free(g_ev.block);
	free_sides();
	memset(&g_ev, 0, sizeof(g_ev));
	g_ev.wait = -1.0f;
	memset(&g_set_by, 0, sizeof(g_set_by));
	g_set_by.hour = g_set_by.weather = g_set_by.volume = -1;
	if (!g_evt)
		return 0;
	g_ev.npc = npc;
	g_ev.actor = npc;
	g_ev.index = index;
	g_ev.id = id;
	g_reads = g_read_bytes = 0;
	t0 = xi_ms();
	found = find_set(npc, id);
	if (found) {
		g_zone_w[0] = g_zone_w[1] = 0;
		for (int i = 0; i < 8; ++i)
			g_zone_w[2 + i] = num[i];
		g_ev.state = EV_RUN;
		g_ev.zone_main = rd32(g_ev.block) == ZONE_ACTOR;
		start_parts(id);
	}
	if (xi_ms() - t0 >= 20)
		log_line("event start %d npc %08x: %d ms, %u blocks read, "
			 "%u bytes\n", id, npc, (int)(xi_ms() - t0), g_reads,
			 g_read_bytes);
	return found;
}

int ev_run(float dt)
{
	if (g_ev.state == EV_OFF)
		return EV_OFF;
	g_ticks = dt * TICKS;
	if (g_ev.state == EV_RUN && !g_ev.nplaying)
		g_ev.quiet += g_ticks;
	if (g_ev.waiting && ++g_ev.wait_frames > SERVER_FRAMES)
		g_ev.waiting = 0;
	for (int i = 0; i < OPS_A_FRAME && g_ev.state != EV_OFF; ++i)
		if (!step())
			break;
	run_sides();
	return g_ev.state;
}

void ev_abort(void)
{
	if (g_ev.state == EV_OFF)
		return;
	g_zone_w[0] = 254;
	finish_as(CANCELLED);
}

int ev_hour(void)
{
	return g_ev.state == EV_OFF ? -1 : g_set_by.hour;
}

int ev_weather(void)
{
	return g_ev.state == EV_OFF ? -1 : g_set_by.weather;
}

int ev_volume(void)
{
	return g_ev.state == EV_OFF ? -1 : g_set_by.volume;
}

int ev_hud_hidden(void)
{
	return g_ev.state != EV_OFF && g_set_by.hud;
}

int ev_music(int *slot, int *song)
{
	if (!g_set_by.nmusic)
		return 0;
	*slot = g_set_by.music[0][0];
	*song = g_set_by.music[0][1];
	--g_set_by.nmusic;
	memmove(g_set_by.music[0], g_set_by.music[1],
		sizeof(g_set_by.music[0]) * (size_t)g_set_by.nmusic);
	return 1;
}

int ev_door(uint32_t *who, int *status)
{
	if (!g_set_by.ndoors)
		return 0;
	*who = g_set_by.door[0][0];
	*status = (int)g_set_by.door[0][1];
	--g_set_by.ndoors;
	memmove(g_set_by.door[0], g_set_by.door[1],
		sizeof(g_set_by.door[0]) * (size_t)g_set_by.ndoors);
	return 1;
}

int ev_wear(struct ev_wear *l)
{
	if (!g_set_by.nlooks)
		return 0;
	*l = g_set_by.look[0];
	--g_set_by.nlooks;
	memmove(g_set_by.look, g_set_by.look + 1,
		sizeof(*l) * (size_t)g_set_by.nlooks);
	return 1;
}

int ev_magic(struct ev_magic *c)
{
	if (!g_set_by.ncasts)
		return 0;
	*c = g_set_by.magic[0];
	--g_set_by.ncasts;
	memmove(g_set_by.magic, g_set_by.magic + 1,
		sizeof(*c) * (size_t)g_set_by.ncasts);
	return 1;
}

int ev_marker(struct ev_marker *m)
{
	if (!g_set_by.nmarkers)
		return 0;
	*m = g_set_by.marker[0];
	--g_set_by.nmarkers;
	memmove(g_set_by.marker, g_set_by.marker + 1,
		sizeof(*m) * (size_t)g_set_by.nmarkers);
	return 1;
}

int ev_mouth_off(uint32_t who)
{
	for (int k = 0; k < g_set_by.nmute; ++k)
		if (g_set_by.mute[k] == who)
			return g_ev.state != EV_OFF;
	return 0;
}

int ev_area(void)
{
	return g_ev.state == EV_OFF ? 0 : g_set_by.area;
}

int ev_map(int *zone, int *number)
{
	if (!g_set_by.map_zone)
		return 0;
	*zone = g_set_by.map_zone;
	*number = g_set_by.map_number;
	g_set_by.map_zone = 0;
	return 1;
}

int ev_stop(uint32_t *who)
{
	if (!g_set_by.nstops)
		return 0;
	*who = g_set_by.stop[0];
	--g_set_by.nstops;
	memmove(g_set_by.stop, g_set_by.stop + 1,
		sizeof(g_set_by.stop[0]) * (size_t)g_set_by.nstops);
	return 1;
}

int ev_mark(struct ev_mark *m)
{
	if (!g_ev.nmarks)
		return 0;
	*m = g_ev.mark[0];
	memmove(g_ev.mark, g_ev.mark + 1, --g_ev.nmarks * sizeof(*m));
	return 1;
}

int ev_hide(uint32_t *who, int *hidden)
{
	if (!g_ev.nhides)
		return 0;
	*who = g_ev.hide[0][0];
	*hidden = (int)g_ev.hide[0][1];
	--g_ev.nhides;
	memmove(g_ev.hide, g_ev.hide + 1,
		sizeof(g_ev.hide[0]) * (size_t)g_ev.nhides);
	return 1;
}

int ev_action(uint32_t *who, uint32_t *value, char name[4])
{
	if (!g_ev.nactions)
		return 0;
	*who = g_ev.action[0].who;
	*value = g_ev.action[0].value;
	memcpy(name, g_ev.action[0].name, 4);
	--g_ev.nactions;
	memmove(g_ev.action, g_ev.action + 1,
		sizeof(g_ev.action[0]) * (size_t)g_ev.nactions);
	return 1;
}

int ev_cutscene(int *file, char name[4])
{
	if (!g_ev.ncuts)
		return 0;
	*file = g_ev.cut_file[0];
	memcpy(name, g_ev.cut_name[0], 4);
	--g_ev.ncuts;
	memmove(g_ev.cut_file, g_ev.cut_file + 1,
		sizeof(int) * (size_t)g_ev.ncuts);
	memmove(g_ev.cut_name, g_ev.cut_name + 1, 4 * (size_t)g_ev.ncuts);
	return 1;
}

void ev_cut_done(const char name[4])
{
	cut_ended(name);
}

int ev_camera_held(void)
{
	return g_ev.state != EV_OFF && g_ev.camera_held;
}

int ev_look(uint32_t *who, uint32_t *at, float *yaw)
{
	if (!g_ev.nlooks)
		return 0;
	*who = g_ev.look[0].who;
	*at = g_ev.look[0].at;
	*yaw = g_ev.look[0].yaw;
	memmove(g_ev.look, g_ev.look + 1, sizeof(g_ev.look[0]) * --g_ev.nlooks);
	return 1;
}

int ev_emote(uint32_t *who, int *emote, int *param)
{
	if (!g_ev.nemotes)
		return 0;
	*who = g_ev.emote[0][0];
	*emote = (int)(g_ev.emote[0][1] & 0xFF);
	*param = (int)((g_ev.emote[0][1] >> 8) & 0xFF);
	memmove(g_ev.emote, g_ev.emote + 1,
		sizeof(g_ev.emote[0]) * --g_ev.nemotes);
	return 1;
}

int ev_item(void)
{
	return g_ev.state == EV_OFF ? 0 : g_ev.item;
}

int ev_waiting(void)
{
	return g_ev.state == EV_RUN && g_ev.waiting;
}

int ev_state(void)
{
	return g_ev.state;
}

void ev_numbers(const int32_t num[8])
{
	for (int i = 0; i < 8; ++i)
		g_zone_w[2 + i] = num[i];
}

void ev_answered(void)
{
	g_ev.waiting = 0;
}

const char *ev_text(void)
{
	return g_ev.text;
}

uint32_t ev_speaker(void)
{
	return g_ev.speaker;
}

const char *ev_choice(const char **list, int *n, int *at)
{
	*list = g_ev.choices;
	*n = g_ev.nchoices;
	*at = g_ev.at;
	return g_ev.text;
}

void ev_next(void)
{
	if (g_ev.state != EV_TEXT)
		return;
	g_ev.text_open = 0;
	g_ev.state = EV_RUN;
}

int ev_number_digits(void)
{
	return g_ev.digits;
}

void ev_give_number(long number)
{
	if (g_ev.state != EV_NUMBER)
		return;
	g_ev.given = number;
	g_ev.number_open = 0;
	g_ev.state = EV_RUN;
}

void ev_give_string(const char *text)
{
	if (g_ev.state != EV_STRING)
		return;
	memset(g_ev.typed, 0, sizeof(g_ev.typed));
	if (text)
		strncpy(g_ev.typed, text, sizeof(g_ev.typed) - 1);
	g_ev.string_open = 0;
	g_ev.state = EV_RUN;
}

int ev_string_reply(char text[16])
{
	if (!g_ev.string_due)
		return 0;
	g_ev.string_due = 0;
	memcpy(text, g_ev.typed, 16);
	return 1;
}

void ev_strings(const char strings[4][16])
{
	memcpy(g_strings, strings, sizeof(g_strings));
}

void ev_pick(int k)
{
	if (g_ev.state != EV_ASK)
		return;
	g_ev.picked = k < 0 || k >= g_ev.nchoices ? -1 : k + 1;
	g_ev.state = EV_RUN;
}

int ev_reply(uint32_t *option, int *update)
{
	if (!g_nreplies)
		return 0;
	*option = g_reply[0].option;
	*update = g_reply[0].update;
	g_last_reply = g_reply[0];
	memmove(g_reply, g_reply + 1, sizeof(g_reply[0]) * --g_nreplies);
	return 1;
}

void ev_reply_place(float pos[3], uint8_t *dir)
{
	for (int i = 0; i < 3; ++i)
		pos[i] = g_last_reply.pos[i];
	*dir = g_last_reply.dir;
}

static const int32_t *g_line_num;

static long line_number(int k)
{
	return k < 4 && g_line_num ? g_line_num[k] : 0;
}

void ev_line_named(int message, const int32_t num[4], const char *name,
		   char *out, int size)
{
	g_line_name = name && name[0] ? name : NULL;
	ev_line(message, num, out, size);
	g_line_name = NULL;
}

void ev_line(int message, const int32_t num[4], char *out, int size)
{
	uint8_t raw[TEXT];
	int now = g_now, n;

	/* an NPC's line outside an event is the first set's */
	use_set(0);
	n = read_line(message, raw, sizeof(raw));
	use_set(now);

	out[0] = 0;
	g_line_num = num;
	if (n > 0)
		decode(raw, n, line_number, out, size);
	g_line_num = NULL;
}
