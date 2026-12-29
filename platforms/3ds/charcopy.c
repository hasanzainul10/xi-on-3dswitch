/*
 * Copying a character from another server onto the offline card
 * (charcopy.h).
 *
 * The snapshot is charcapture's JSON. Its quest and mission logs are
 * the game's own 0x056 messages, 32 bytes each, keyed by their type in
 * hex. The import turns them into the server's four blobs as
 * char_import.py's story() does (src/common/mmo.h):
 *   quests:   11 areas, each 32 bytes under way then 32 bytes done
 *   missions: 15 logs, each 3 words (current, upper, lower) and 64 bools
 *   assault:  a word (current) and 128 bools
 *   campaign: a word (current) and 512 bools
 */
#include "charcopy.h"
#include "net/json.h"
#include "net/local.h"

#include <ctype.h>
#include <dirent.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif

#define JOBS 22
#define ERA_LAST_JOB 18 /* PUP: Wings of the Goddess's jobs and later stay */
#define CRAFT_BASE 48
#define CRAFT_CAP 100
#define KEY_TABLES 8
#define KEY_BITS 512
#define KEY_BLOB (KEY_TABLES * KEY_BITS / 8 * 2)
#define TITLE_BYTES 143
#define QUEST_AREAS 11
#define QUEST_BLOB (QUEST_AREAS * 64)
#define MISSION_LOGS 15
#define MISSION_SIZE 70
#define MISSION_BLOB (MISSION_LOGS * MISSION_SIZE)
#define ASSAULT_BLOB (2 + 128)
#define CAMPAIGN_BLOB (2 + 512)
#define CONTAINERS 17
#define BAG_MOST 80
#define ITEM_RARE 0x8000
#define GIL 65535
#define SPELLS 1024
/*
 * char_unlocks' teleports: home points and survival guides are 16 bytes
 * of bits, then the menu's 10 favourites (32 bits each); waypoints are 8
 * bytes of bits and a word whose first byte is a flag
 */
#define TELE_BITS 16
#define TELE_BLOB (TELE_BITS + 10 * 4)
#define WAY_BITS 8
#define WAY_BLOB (WAY_BITS + 4)

static const char *const job_col[JOBS] = {
	"war", "mnk", "whm", "blm", "rdm", "thf", "pld", "drk",
	"bst", "brd", "rng", "sam", "nin", "drg", "smn", "blu",
	"cor", "pup", "dnc", "sch", "geo", "run",
};

static const uint8_t genkai_step[] = { 50, 55, 60, 65, 70, 75,
				       80, 85, 90, 95, 99 };

/* the best (A+) combat skill at a level cap of 75, and of 99 */
#define COMBAT_CAP_75 276
#define COMBAT_CAP_99 424

/* the char_storage column that sizes each bag; NULL for those not filled */
static const char *const bag_col[CONTAINERS] = {
	[0] = "inventory",  [1] = "safe",	[4] = "locker",
	[5] = "satchel",    [6] = "sack",	[7] = "case",
	[8] = "wardrobe",   [9] = "safe",	[10] = "wardrobe2",
	[11] = "wardrobe3", [12] = "wardrobe4", [13] = "wardrobe5",
	[14] = "wardrobe6", [15] = "wardrobe7", [16] = "wardrobe8",
};

static const uint8_t fill_order[] = { 0,  1,  9,  4,  5,  6,  7, 8,
				      10, 11, 12, 13, 14, 15, 16 };

/* Linkshell, Pearlsack, Linkpearl: they belong to the other game's shells */
static int linkshell_item(int id)
{
	return id >= 513 && id <= 515;
}

/*
 * The Mog House exits that five quests open: a bit each in
 * char_stats.mhflag, which the game never sends (char_import.py)
 */
static const struct {
	uint8_t area, quest, bit;
} mog_exit[] = {
	{ 0, 58, 0x01 }, { 1, 50, 0x02 }, { 2, 65, 0x04 },
	{ 3, 43, 0x08 }, { 6, 0, 0x10 },
};

/* the 0x113 currencies, by char_points column: where, and bytes */
static const struct {
	const char *col;
	uint8_t at, size;
} currency[] = {
	{ "sandoria_cp", 0x04, 4 },
	{ "bastok_cp", 0x08, 4 },
	{ "windurst_cp", 0x0C, 4 },
	{ "beastman_seal", 0x10, 2 },
	{ "kindred_seal", 0x12, 2 },
	{ "kindred_crest", 0x14, 2 },
	{ "high_kindred_crest", 0x16, 2 },
	{ "sacred_kindred_crest", 0x18, 2 },
	{ "ancient_beastcoin", 0x1A, 2 },
	{ "valor_point", 0x1C, 2 },
	{ "scyld", 0x1E, 2 },
	{ "guild_fishing", 0x20, 4 },
	{ "guild_woodworking", 0x24, 4 },
	{ "guild_smithing", 0x28, 4 },
	{ "guild_goldsmithing", 0x2C, 4 },
	{ "guild_weaving", 0x30, 4 },
	{ "guild_leathercraft", 0x34, 4 },
	{ "guild_bonecraft", 0x38, 4 },
	{ "guild_alchemy", 0x3C, 4 },
	{ "guild_cooking", 0x40, 4 },
	{ "cinder", 0x44, 4 },
	{ "fire_fewell", 0x48, 1 },
	{ "ice_fewell", 0x49, 1 },
	{ "wind_fewell", 0x4A, 1 },
	{ "earth_fewell", 0x4B, 1 },
	{ "lightning_fewell", 0x4C, 1 },
	{ "water_fewell", 0x4D, 1 },
	{ "light_fewell", 0x4E, 1 },
	{ "dark_fewell", 0x4F, 1 },
	{ "ballista_point", 0x50, 4 },
	{ "fellow_point", 0x54, 4 },
	{ "chocobuck_sandoria", 0x58, 2 },
	{ "chocobuck_bastok", 0x5A, 2 },
	{ "chocobuck_windurst", 0x5C, 2 },
	{ "research_mark", 0x60, 4 },
	{ "tunnel_worm", 0x64, 1 },
	{ "morion_worm", 0x65, 1 },
	{ "phantom_worm", 0x66, 1 },
	{ "moblin_marble", 0x68, 4 },
	{ "infamy", 0x6C, 2 },
	{ "prestige", 0x6E, 2 },
	{ "legion_point", 0x70, 4 },
	{ "spark_of_eminence", 0x74, 4 },
	{ "shining_star", 0x78, 4 },
	{ "imperial_standing", 0x7C, 4 },
	{ "leujaoam_assault_point", 0x80, 4 },
	{ "mamool_assault_point", 0x84, 4 },
	{ "lebros_assault_point", 0x88, 4 },
	{ "periqia_assault_point", 0x8C, 4 },
	{ "ilrusi_assault_point", 0x90, 4 },
	{ "nyzul_isle_assault_point", 0x94, 4 },
	{ "zeni_point", 0x98, 4 },
	{ "jetton", 0x9C, 4 },
	{ "therion_ichor", 0xA0, 4 },
	{ "allied_notes", 0xA4, 4 },
	{ "aman_vouchers", 0xA8, 2 },
	{ "login_points", 0xAA, 2 },
	{ "cruor", 0xAC, 4 },
	{ "resistance_credit", 0xB0, 4 },
	{ "dominion_note", 0xB4, 4 },
	{ "fifth_echelon_trophy", 0xB8, 1 },
	{ "fourth_echelon_trophy", 0xB9, 1 },
	{ "third_echelon_trophy", 0xBA, 1 },
	{ "second_echelon_trophy", 0xBB, 1 },
	{ "first_echelon_trophy", 0xBC, 1 },
	{ "cave_points", 0xBD, 1 },
	{ "id_tags", 0xBE, 1 },
	{ "op_credits", 0xBF, 1 },
	{ "voidstones", 0xC4, 4 },
	{ "kupofried_corundums", 0xC8, 4 },
	{ "pheromone_sacks", 0xCC, 1 },
	{ "rems_ch1", 0xCE, 1 },
	{ "rems_ch2", 0xCF, 1 },
	{ "rems_ch3", 0xD0, 1 },
	{ "rems_ch4", 0xD1, 1 },
	{ "rems_ch5", 0xD2, 1 },
	{ "rems_ch6", 0xD3, 1 },
	{ "rems_ch7", 0xD4, 1 },
	{ "rems_ch8", 0xD5, 1 },
	{ "rems_ch9", 0xD6, 1 },
	{ "rems_ch10", 0xD7, 1 },
	{ "reclamation_marks", 0xE0, 2 },
	{ "unity_accolades", 0xE4, 4 },
	{ "fire_crystals", 0xE8, 2 },
	{ "ice_crystals", 0xEA, 2 },
	{ "wind_crystals", 0xEC, 2 },
	{ "earth_crystals", 0xEE, 2 },
	{ "lightning_crystals", 0xF0, 2 },
	{ "water_crystals", 0xF2, 2 },
	{ "light_crystals", 0xF4, 2 },
	{ "dark_crystals", 0xF6, 2 },
	{ "deeds", 0xF8, 2 },
};
#define CURRENCIES ((int)ARRAY_SIZE(currency))

/* ------------------------------------------------ a growing string */

struct sb {
	char *p;
	size_t len, cap;
	int bad;
};

static void sb_add(struct sb *b, const char *fmt, ...)
{
	va_list ap;
	size_t cap;
	char *p;
	int k;

	while (!b->bad) {
		va_start(ap, fmt);
		k = vsnprintf(b->p ? b->p + b->len : NULL,
			      b->p ? b->cap - b->len : 0, fmt, ap);
		va_end(ap);
		if (k < 0) {
			b->bad = 1;
			return;
		}
		if (b->p && b->len + (size_t)k < b->cap) {
			b->len += (size_t)k;
			return;
		}
		cap = b->cap ? b->cap : 4096;
		while (cap <= b->len + (size_t)k)
			cap *= 2;
		p = realloc(b->p, cap);
		if (!p) {
			b->bad = 1;
			return;
		}
		b->p = p;
		b->cap = cap;
	}
}

static void sb_hex(struct sb *b, const uint8_t *d, size_t n)
{
	for (size_t i = 0; i < n; ++i)
		sb_add(b, "%02X", d[i]);
}

/* ------------------------------------------------ small helpers */

static int bit(const uint8_t *bits, int i)
{
	return bits[i >> 3] >> (i & 7) & 1;
}

static void set_bit(uint8_t *bits, size_t size, int i)
{
	if (i >= 0 && (size_t)(i >> 3) < size)
		bits[i >> 3] |= (uint8_t)(1 << (i & 7));
}

static unsigned int rd(const uint8_t *m, int at, int size)
{
	unsigned int v = 0;

	for (int i = size - 1; i >= 0; --i)
		v = v << 8 | m[at + i];
	return v;
}

static void wr16(uint8_t *m, unsigned int v)
{
	m[0] = (uint8_t)v;
	m[1] = (uint8_t)(v >> 8);
}

static int any_set(const uint8_t *d, size_t n)
{
	for (size_t i = 0; i < n; ++i)
		if (d[i])
			return 1;
	return 0;
}

static int hex_digit(int c)
{
	return c >= '0' && c <= '9' ? c - '0' :
	       c >= 'a' && c <= 'f' ? c - 'a' + 10 :
	       c >= 'A' && c <= 'F' ? c - 'A' + 10 :
				      -1;
}

/* hex text (len characters) into out, zero filled; bytes read */
static size_t unhex(const char *s, size_t len, uint8_t *out, size_t n)
{
	size_t k = 0;

	memset(out, 0, n);
	for (; k < n && 2 * k + 1 < len; ++k) {
		int hi = hex_digit(s[2 * k]), lo = hex_digit(s[2 * k + 1]);

		if (hi < 0 || lo < 0)
			break;
		out[k] = (uint8_t)(hi << 4 | lo);
	}
	return k;
}

/* ------------------------------------------------ saving a snapshot */

static void save_logs(struct sb *b, const struct xi_zone *z)
{
	int first = 1;

	sb_add(b, "\"quest_mission_packets\":{");
	for (int t = 0; t < XI_LOGS; ++t) {
		if (!any_set(z->log[t], sizeof(z->log[t])))
			continue;
		sb_add(b, "%s\"%X\":\"", first ? "" : ",", t * 8);
		sb_hex(b, z->log[t], sizeof(z->log[t]));
		sb_add(b, "\"");
		first = 0;
	}
	if (z->logs) {
		sb_add(b, "%s\"FFFF\":\"", first ? "" : ",");
		sb_hex(b, z->missions, sizeof(z->missions));
		sb_add(b, "\"");
	}
	sb_add(b, "},");
}

/* the home points, survival guides and waypoints we have, as bits */
static void save_teleports(struct sb *b, const struct xi_zone *z)
{
	if (!z->teleports_ready)
		return;
	sb_add(b, "\"teleports\":{\"home_points\":\"");
	sb_hex(b, z->teleports, TELE_BITS);
	sb_add(b, "\",\"survival_guides\":\"");
	sb_hex(b, z->teleports + TELE_BITS, TELE_BITS);
	sb_add(b, "\",\"waypoints\":\"");
	sb_hex(b, z->teleports + 2 * TELE_BITS, WAY_BITS);
	sb_add(b, "\"},");
}

static int save_bags(struct sb *b, const struct xi_zone *z)
{
	int items = 0, open = 0;

	sb_add(b, "\"inventory\":{");
	for (int bag = 0; bag < XI_BAGS; ++bag) {
		int first = 1;

		for (int s = 1; s < XI_BAG_SLOTS; ++s) {
			const struct xi_item *it = &z->bag[bag][s];

			if (!it->id || it->id == GIL)
				continue;
			if (first)
				sb_add(b, "%s\"%d\":[", open++ ? "," : "", bag);
			sb_add(b, "%s{\"slot\":%d,\"id\":%u,\"count\":%lu",
			       first ? "" : ",", s, it->id,
			       (unsigned long)it->count);
			if (any_set(it->ext, sizeof(it->ext))) {
				sb_add(b, ",\"extra\":\"");
				sb_hex(b, it->ext, sizeof(it->ext));
				sb_add(b, "\"");
			}
			sb_add(b, "}");
			first = 0;
			++items;
		}
		if (!first)
			sb_add(b, "]");
	}
	sb_add(b, "},");
	return items;
}

static int save_jobs(struct sb *b, const struct xi_zone *z)
{
	int jobs = 0;

	sb_add(b, "\"jobs\":{\"levels\":{");
	for (int j = 1; j <= JOBS; ++j) {
		int level = z->job_info[0x49 + j - 1];

		if (level)
			sb_add(b, "%s\"%d\":%d", jobs++ ? "," : "", j, level);
	}
	sb_add(b,
	       "},\"main\":%u,\"sub\":%u,\"sub_level\":%u,\"merits\":{\"points\":%u},\"limit_points\":%u},",
	       z->stats.job, z->stats.sub_job, z->stats.sub_level,
	       rd(z->merits, 0x0A, 2) & 0x7F, rd(z->merits, 0x08, 2));
	return jobs;
}

static void save_skills(struct sb *b, const struct xi_zone *z)
{
	int first = 1;

	sb_add(b, "\"skills\":{\"combat\":{");
	for (int id = 1; id < CRAFT_BASE; ++id) {
		unsigned int w = rd(z->skills, 0x80 + 2 * id, 2) & 0x7FFF;

		if (w)
			sb_add(b, "%s\"%d\":{\"skill\":%u}", first ? "" : ",",
			       id, w);
		first &= !w;
	}
	sb_add(b, "},\"craft\":{");
	first = 1;
	for (int i = 0; i < 10; ++i) {
		unsigned int w = rd(z->skills, 0x80 + 2 * (CRAFT_BASE + i), 2);

		if (w & 0x7FFF)
			sb_add(b, "%s\"%d\":{\"skill\":%u,\"rank\":%u}",
			       first ? "" : ",", i, w >> 5 & 0x3FF, w & 31);
		first &= !(w & 0x7FFF);
	}
	sb_add(b, "}},");
}

static void save_lists(struct sb *b, const struct xi_zone *z)
{
	int first = 1;

	sb_add(b, "\"spells\":[");
	for (int i = 0; i < (int)sizeof(z->spells) * 8; ++i)
		if (bit(z->spells, i)) {
			sb_add(b, "%s%d", first ? "" : ",", i);
			first = 0;
		}
	sb_add(b, "],\"key_items\":[");
	first = 1;
	for (int t = 0; t < XI_KEY_TABLES; ++t)
		for (int i = 0; i < KEY_BITS; ++i)
			if (bit(z->key_items[t], i)) {
				sb_add(b, "%s%d", first ? "" : ",",
				       t * KEY_BITS + i);
				first = 0;
			}
	sb_add(b, "],\"merit_upgrades\":{");
	first = 1;
	for (int i = 0; i < z->merit_count && i < XI_MERITS; ++i)
		if (z->merit[i].count) {
			sb_add(b, "%s\"%u\":%u", first ? "" : ",",
			       z->merit[i].id, z->merit[i].count);
			first = 0;
		}
	sb_add(b, "},");
	if (!z->currency[0])
		return;
	sb_add(b, "\"currencies\":{");
	for (int i = 0; i < CURRENCIES; ++i)
		sb_add(b, "%s\"%s\":%u", i ? "," : "", currency[i].col,
		       rd(z->currency, currency[i].at, currency[i].size));
	sb_add(b, "},");
}

static void save_worn(struct sb *b, const struct xi_zone *z,
		      const struct xi_entity *me)
{
	static const char *const piece[8] = {
		"head", "body", "hands", "legs", "feet", "main", "sub", "ranged"
	};
	int first = 1;

	sb_add(b, "\"equipment\":{");
	for (int e = 0; e < 16; ++e)
		if (z->worn[e].slot) {
			sb_add(b, "%s\"%d\":{\"container\":%u,\"slot\":%u}",
			       first ? "" : ",", e, z->worn[e].bag,
			       z->worn[e].slot);
			first = 0;
		}
	/* the pieces as char_look keeps them: without 0x00D's slot nibble */
	sb_add(b, "},\"look\":{");
	for (int k = 0; k < 8; ++k)
		sb_add(b, "%s\"%s\":%u", k ? "," : "", piece[k],
		       me->look[k + 1] & 0x0FFF);
	sb_add(b, "},");
}

int charcopy_save(const struct xi_zone *z, char *why, size_t n)
{
	const struct xi_entity *me;
	struct sb b = { 0 };
	char name[24], path[96];
	int jobs, items, ok;
	FILE *f;
	size_t k = 0;

	if (z->self_index >= XI_ENTITIES || !z->entity[z->self_index].name[0]) {
		snprintf(why, n, "Not in a zone yet.");
		return 0;
	}
	if (!z->bags_ready || !z->job_info[0] || !z->skills[0]) {
		snprintf(why, n, "The server has not sent it all yet.");
		return 0;
	}
	me = &z->entity[z->self_index];
	for (const char *s = me->name; *s && k + 1 < sizeof(name); ++s)
		if (isalnum((unsigned char)*s))
			name[k++] = *s;
	name[k] = 0;
	json_string(path, sizeof(path), name);
	sb_add(&b, "{\"addon\":\"charcapture\",");
	sb_add(&b, "\"made_by\":\"xi-on-anything 3DS\",");
	sb_add(&b, "\"character\":{\"name\":%s,\"race\":%u,\"face\":%u,", path,
	       me->race, me->look[0]);
	sb_add(&b, "\"title\":%u,\"nation\":%u,\"rank\":%u,", z->stats.title,
	       z->stats.nation, z->stats.rank);
	sb_add(&b, "\"rank_points\":%u},", z->stats.rank_points);
	jobs = save_jobs(&b, z);
	save_skills(&b, z);
	save_lists(&b, z);
	sb_add(&b, "\"gil\":%lu,",
	       z->bag[0][0].id == GIL ? (unsigned long)z->bag[0][0].count : 0);
	items = save_bags(&b, z);
	save_worn(&b, z, me);
	save_logs(&b, z);
	save_teleports(&b, z);
	sb_add(&b, "\"currencies_sent\":%s}",
	       z->currency[0] ? "true" : "false");
	if (b.bad || !jobs) {
		free(b.p);
		snprintf(why, n,
			 b.bad ? "Out of memory." : "No job levels yet.");
		return 0;
	}
	mkdir(CHARCOPY_DIR, 0777);
	snprintf(path, sizeof(path), CHARCOPY_DIR "/%s.json", name);
	f = fopen(path, "wb");
	ok = f && fwrite(b.p, 1, b.len, f) == b.len;
	if (f)
		ok &= fclose(f) == 0;
	free(b.p);
	if (!ok) {
		snprintf(why, n, "Could not write %s.", path);
		return 0;
	}
	snprintf(why, n, "Saved %s: %d jobs, %d items.%s", name, jobs, items,
		 z->currency[0] ? "" : " No currencies yet.");
	return 1;
}

int charcopy_list(char names[][20], int most)
{
	DIR *d = opendir(CHARCOPY_DIR);
	struct dirent *e;
	int count = 0;

	if (!d)
		return 0;
	while (count < most && (e = readdir(d))) {
		size_t len = strlen(e->d_name);

		if (len > 5 && len - 5 < 20 &&
		    !strcmp(e->d_name + len - 5, ".json")) {
			memcpy(names[count], e->d_name, len - 5);
			names[count++][len - 5] = 0;
		}
	}
	closedir(d);
	return count;
}

/* ------------------------------------------------ reading JSON */

enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ };

struct jnode {
	uint8_t type;
	int next, child; /* the next in its parent, the first inside; -1 */
	const char *key, *str; /* not ended: a key's and string's text */
	int keylen, len;
	long long num;
};

struct jtree {
	struct jnode *n;
	int count, cap;
};

static int jnew(struct jtree *t, int type)
{
	struct jnode *n;

	if (t->count == t->cap) {
		int cap = t->cap ? 2 * t->cap : 1024;

		n = realloc(t->n, (size_t)cap * sizeof(*n));
		if (!n)
			return -1;
		t->n = n;
		t->cap = cap;
	}
	n = &t->n[t->count];
	memset(n, 0, sizeof(*n));
	n->type = (uint8_t)type;
	n->next = n->child = -1;
	return t->count++;
}

static const char *jspace(const char *p)
{
	while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
		++p;
	return p;
}

/* p at a string's opening quote: its text, and where after it */
static const char *jtext(const char *p, const char **s, int *len)
{
	const char *q = ++p;

	while (*q && *q != '"')
		q += q[0] == '\\' && q[1] ? 2 : 1;
	if (*q != '"')
		return NULL;
	*s = p;
	*len = (int)(q - p);
	return q + 1;
}

static const char *jvalue(struct jtree *t, const char *p, int *out, int depth);

static const char *jlist(struct jtree *t, const char *p, int k, int depth)
{
	int obj = t->n[k].type == J_OBJ, last = -1;
	char close = obj ? '}' : ']';

	p = jspace(p + 1);
	if (*p == close)
		return p + 1;
	for (;;) {
		const char *key = NULL;
		int keylen = 0, c;

		if (obj) {
			if (*p != '"')
				return NULL;
			p = jtext(p, &key, &keylen);
			if (!p)
				return NULL;
			p = jspace(p);
			if (*p++ != ':')
				return NULL;
		}
		p = jvalue(t, p, &c, depth + 1);
		if (!p)
			return NULL;
		t->n[c].key = key;
		t->n[c].keylen = keylen;
		if (last < 0)
			t->n[k].child = c;
		else
			t->n[last].next = c;
		last = c;
		p = jspace(p);
		if (*p == close)
			return p + 1;
		if (*p != ',')
			return NULL;
		p = jspace(p + 1);
	}
}

static const char *jvalue(struct jtree *t, const char *p, int *out, int depth)
{
	char *end;
	int k;

	p = jspace(p);
	if (depth > 32)
		return NULL;
	k = jnew(t, *p == '{'		   ? J_OBJ :
		    *p == '['		   ? J_ARR :
		    *p == '"'		   ? J_STR :
		    *p == 't' || *p == 'f' ? J_BOOL :
		    *p == 'n'		   ? J_NULL :
					     J_NUM);
	if (k < 0)
		return NULL;
	*out = k;
	switch (t->n[k].type) {
	case J_OBJ:
	case J_ARR:
		return jlist(t, p, k, depth);
	case J_STR:
		return jtext(p, &t->n[k].str, &t->n[k].len);
	case J_BOOL:
		t->n[k].num = *p == 't';
		return p + (*p == 't' ? 4 : 5);
	case J_NULL:
		return p + 4;
	default:
		t->n[k].num = (long long)strtod(p, &end);
		return end == p ? NULL : end;
	}
}

static int jget(const struct jtree *t, int obj, const char *key)
{
	size_t len = strlen(key);

	if (obj < 0 || t->n[obj].type != J_OBJ)
		return -1;
	for (int c = t->n[obj].child; c >= 0; c = t->n[c].next)
		if ((size_t)t->n[c].keylen == len &&
		    !memcmp(t->n[c].key, key, len))
			return c;
	return -1;
}

/* a number, or a string of one; def for anything else */
static long long jint(const struct jtree *t, int k, long long def)
{
	if (k < 0)
		return def;
	if (t->n[k].type == J_NUM || t->n[k].type == J_BOOL)
		return t->n[k].num;
	if (t->n[k].type == J_STR && t->n[k].len)
		return strtoll(t->n[k].str, NULL, 10);
	return def;
}

static long long jfield(const struct jtree *t, int obj, const char *key,
			long long def)
{
	return jint(t, jget(t, obj, key), def);
}

static int jis(const struct jtree *t, int k, const char *s)
{
	return k >= 0 && t->n[k].type == J_STR &&
	       (size_t)t->n[k].len == strlen(s) &&
	       !memcmp(t->n[k].str, s, strlen(s));
}

/* a member's key as a number (its text ends at its quote) */
static long jkey(const struct jtree *t, int k, int base)
{
	return strtol(t->n[k].key, NULL, base);
}

/* ------------------------------------------------ the logs */

struct story {
	uint8_t quests[QUEST_BLOB], missions[MISSION_BLOB];
	uint8_t assault[ASSAULT_BLOB], campaign[CAMPAIGN_BLOB];
	int quests_done, missions_done;
};

#define PACKETS 48
struct packets {
	int count;
	int port[PACKETS];
	uint8_t d[PACKETS][32];
};

static const uint8_t *packet(const struct packets *p, int port)
{
	for (int i = 0; i < p->count; ++i)
		if (p->port[i] == port)
			return p->d[i];
	return NULL;
}

static const struct {
	uint16_t offer, done;
} quest_port[QUEST_AREAS] = {
	{ 0x50, 0x90 }, { 0x58, 0x98 }, { 0x60, 0xA0 },	  { 0x68, 0xA8 },
	{ 0x70, 0xB0 }, { 0x78, 0xB8 }, { 0x80, 0xC0 },	  { 0x88, 0xC8 },
	{ 0xE0, 0xE8 }, { 0xF0, 0xF8 }, { 0x100, 0x108 },
};

static void story_missions(struct story *s, const struct packets *p)
{
	unsigned int current[MISSION_LOGS] = { 0 }, upper[MISSION_LOGS] = { 0 };
	unsigned int lower[MISSION_LOGS] = { 0 };
	uint8_t done[MISSION_LOGS][64] = { { 0 } };
	const uint8_t *m = packet(p, 0xFFFF), *d;

	current[0] = current[1] = current[2] = 0xFFFF;
	if (m) {
		unsigned int nation = rd(m, 0, 4), addons = rd(m, 20, 2);

		if (nation < 3)
			current[nation] = rd(m, 4, 2);
		current[3] = rd(m, 8, 2);
		current[6] = rd(m, 12, 2);
		upper[6] = rd(m, 18, 2);
		lower[6] = rd(m, 16, 2);
		current[9] = addons & 0xF;
		current[10] = addons >> 4 & 0xF;
		current[11] = addons >> 8 & 0xF;
	}
	d = packet(p, 0xD0); /* the nations' and Zilart's done */
	for (int i = 0; d && i < 256; ++i)
		done[i / 64][i % 64] = (uint8_t)bit(d, i);
	d = packet(p, 0xD8); /* Aht Urhgan's and the Goddess's done */
	for (int i = 0; d && i < 128; ++i)
		done[4 + i / 64][i % 64] = (uint8_t)bit(d, i);
	d = packet(p, 0x80); /* Aht Urhgan's quests carry these as well */
	if (d) {
		current[4] = rd(d, 20, 2);
		current[5] = rd(d, 24, 2);
	}
	for (int log = 0; log < MISSION_LOGS; ++log) {
		uint8_t *r = s->missions + log * MISSION_SIZE;

		wr16(r, current[log]);
		wr16(r + 2, upper[log]);
		wr16(r + 4, lower[log]);
		memcpy(r + 6, done[log], 64);
		for (int i = 0; log < 7 && i < 64; ++i)
			s->missions_done += done[log][i];
	}
}

/* 0 when the snapshot has no logs (an older charcapture) */
static int story(const struct jtree *t, int root, struct story *s)
{
	int logs = jget(t, root, "quest_mission_packets");
	struct packets *p = calloc(1, sizeof(*p));
	const uint8_t *d;

	memset(s, 0, sizeof(*s));
	if (!p)
		return 0;
	for (int c = logs >= 0 ? t->n[logs].child : -1; c >= 0;
	     c = t->n[c].next) {
		if (p->count == PACKETS || t->n[c].type != J_STR)
			continue;
		p->port[p->count] = (int)jkey(t, c, 16);
		unhex(t->n[c].str, (size_t)t->n[c].len, p->d[p->count], 32);
		++p->count;
	}
	if (!p->count) {
		free(p);
		return 0;
	}
	/* Aht Urhgan's last 16 bytes are its missions and Assaults instead */
	for (int a = 0; a < QUEST_AREAS; ++a) {
		size_t n = a == 6 ? 16 : 32;

		d = packet(p, quest_port[a].offer);
		if (d)
			memcpy(s->quests + a * 64, d, n);
		d = packet(p, quest_port[a].done);
		if (d)
			memcpy(s->quests + a * 64 + 32, d, n);
		for (size_t i = 0; i < n; ++i)
			for (int k = 0; k < 8; ++k)
				s->quests_done +=
					s->quests[a * 64 + 32 + i] >> k & 1;
	}
	story_missions(s, p);
	d = packet(p, 0x80);
	wr16(s->assault, d ? rd(d, 16, 2) : 0);
	wr16(s->campaign, d ? rd(d, 28, 2) : 0);
	d = packet(p, 0xC0);
	for (int i = 0; d && i < 128; ++i)
		s->assault[2 + i] = (uint8_t)bit(d + 16, i);
	d = packet(p, 0x30);
	for (int i = 0; d && i < 256; ++i)
		s->campaign[2 + i] = (uint8_t)bit(d, i);
	d = packet(p, 0x38);
	for (int i = 0; d && i < 256; ++i)
		s->campaign[2 + 256 + i] = (uint8_t)bit(d, i);
	free(p);
	return 1;
}

static int mog_exits(const uint8_t *quests)
{
	int flags = 0;

	for (size_t i = 0; i < ARRAY_SIZE(mog_exit); ++i) {
		int at = mog_exit[i].area * 64 + 32 + mog_exit[i].quest / 8;

		if (quests[at] >> (mog_exit[i].quest % 8) & 1)
			flags |= mog_exit[i].bit;
	}
	return flags;
}

/*
 * Merges the snapshot's logs into ours: quests and finished missions
 * from both; each mission log's place from the side that finished more
 * of it; Assault and Campaign from both, our current one kept.
 */
static void merge_story(struct story *s, const uint8_t *quests,
			const uint8_t *missions, const uint8_t *assault,
			const uint8_t *campaign)
{
	for (int a = 0; a < QUEST_AREAS; ++a) {
		uint8_t *q = s->quests + a * 64;

		for (int i = 0; i < 32; ++i) {
			q[32 + i] |= quests[a * 64 + 32 + i];
			q[i] = (uint8_t)((q[i] | quests[a * 64 + i]) &
					 ~q[32 + i]);
		}
	}
	for (int log = 0; log < MISSION_LOGS; ++log) {
		uint8_t *r = s->missions + log * MISSION_SIZE;
		const uint8_t *h = missions + log * MISSION_SIZE;
		int theirs = 0, ours = 0;

		for (int i = 0; i < 64; ++i) {
			theirs += r[6 + i] != 0;
			ours += h[6 + i] != 0;
		}
		if (ours >= theirs)
			memcpy(r, h, 6);
		for (int i = 0; i < 64; ++i)
			r[6 + i] = r[6 + i] || h[6 + i];
	}
	if (rd(assault, 0, 2))
		memcpy(s->assault, assault, 2);
	if (rd(campaign, 0, 2))
		memcpy(s->campaign, campaign, 2);
	for (int i = 2; i < ASSAULT_BLOB; ++i)
		s->assault[i] = s->assault[i] || assault[i];
	for (int i = 2; i < CAMPAIGN_BLOB; ++i)
		s->campaign[i] = s->campaign[i] || campaign[i];
}

/* ------------------------------------------------ the import */

struct item {
	uint8_t bag, slot, to_bag, to_slot;
	uint16_t id;
	uint32_t count;
	uint8_t ext[24];
};

/* what the import reads of the card's database, and works out */
struct plan {
	int charid, mode, max_level;
	/* item_basic: 1 known, 2 above the level cap, 4 rare */
	uint8_t *item_info;
	uint8_t spell_ok[SPELLS / 8];
	uint8_t *had; /* the items we have, a bit each */
	uint8_t used[CONTAINERS][BAG_MOST + 1], size[CONTAINERS];
	int point_col[CURRENCIES];
	/* our blobs, from chars */
	uint8_t keys[KEY_BLOB], titles[TITLE_BYTES];
	uint8_t quests[QUEST_BLOB], missions[MISSION_BLOB];
	uint8_t assault[ASSAULT_BLOB], campaign[CAMPAIGN_BLOB];
	int nation, have_storage;
	/* from char_unlocks */
	uint8_t home[TELE_BLOB], guides[TELE_BLOB], ways[WAY_BLOB];
	int homes, guides_had; /* -1 when the snapshot has none */
	/* from the snapshot */
	int level[JOBS + 1], main, sub, genkai;
	unsigned int unlocked;
	int skill[CRAFT_BASE + 10], skill_rank[CRAFT_BASE + 10];
	struct item *items;
	int nitems, placed;
	/* what is left out, counted */
	int out_jobs, out_capped, out_spells, out_unknown, out_high;
	int out_shells, out_room, out_rare;
};

static int got_item(void *user, int n, char **v, char **names)
{
	struct plan *p = user;
	int id = n > 0 && v[0] ? atoi(v[0]) : -1;

	(void)names;
	if (id < 0 || id > 0xFFFF)
		return 0;
	p->item_info[id] = 1;
	if (n > 1 && v[1] && atoi(v[1]) & ITEM_RARE)
		p->item_info[id] |= 4;
	if (n > 2 && v[2] && atoi(v[2]) > p->max_level)
		p->item_info[id] |= 2;
	return 0;
}

static int got_spell(void *user, int n, char **v, char **names)
{
	struct plan *p = user;
	int id = n > 0 && v[0] ? atoi(v[0]) : -1;

	(void)names;
	set_bit(p->spell_ok, sizeof(p->spell_ok), id);
	return 0;
}

static int got_storage(void *user, int n, char **v, char **names)
{
	struct plan *p = user;

	for (int c = 0; c < CONTAINERS; ++c)
		for (int i = 0; bag_col[c] && i < n; ++i)
			if (v[i] && !strcmp(names[i], bag_col[c]))
				p->size[c] = (uint8_t)(atoi(v[i]) < BAG_MOST ?
							       atoi(v[i]) :
							       BAG_MOST);
	p->have_storage = 1;
	return 0;
}

static int got_held(void *user, int n, char **v, char **names)
{
	struct plan *p = user;
	int bag, slot, id;

	(void)names;
	if (n < 3 || !v[0] || !v[1] || !v[2])
		return 0;
	bag = atoi(v[0]);
	slot = atoi(v[1]);
	id = atoi(v[2]);
	if (bag >= 0 && bag < CONTAINERS && slot >= 0 && slot <= BAG_MOST)
		p->used[bag][slot] = 1;
	set_bit(p->had, 0x10000 / 8, id);
	return 0;
}

static int got_blobs(void *user, int n, char **v, char **names)
{
	struct plan *p = user;

	(void)names;
	if (n < 7)
		return 0;
	unhex(v[0] ? v[0] : "", v[0] ? strlen(v[0]) : 0, p->keys,
	      sizeof(p->keys));
	unhex(v[1] ? v[1] : "", v[1] ? strlen(v[1]) : 0, p->titles,
	      sizeof(p->titles));
	unhex(v[2] ? v[2] : "", v[2] ? strlen(v[2]) : 0, p->quests,
	      sizeof(p->quests));
	unhex(v[3] ? v[3] : "", v[3] ? strlen(v[3]) : 0, p->missions,
	      sizeof(p->missions));
	unhex(v[4] ? v[4] : "", v[4] ? strlen(v[4]) : 0, p->assault,
	      sizeof(p->assault));
	unhex(v[5] ? v[5] : "", v[5] ? strlen(v[5]) : 0, p->campaign,
	      sizeof(p->campaign));
	p->nation = v[6] ? atoi(v[6]) : 0;
	return 0;
}

static int got_unlocks(void *user, int n, char **v, char **names)
{
	struct plan *p = user;

	(void)names;
	if (n < 3)
		return 0;
	unhex(v[0] ? v[0] : "", v[0] ? strlen(v[0]) : 0, p->home,
	      sizeof(p->home));
	unhex(v[1] ? v[1] : "", v[1] ? strlen(v[1]) : 0, p->guides,
	      sizeof(p->guides));
	unhex(v[2] ? v[2] : "", v[2] ? strlen(v[2]) : 0, p->ways,
	      sizeof(p->ways));
	return 0;
}

static int got_column(void *user, int n, char **v, char **names)
{
	struct plan *p = user;

	(void)names;
	for (int i = 0; n > 1 && v[1] && i < CURRENCIES; ++i)
		if (!strcmp(v[1], currency[i].col))
			p->point_col[i] = 1;
	return 0;
}

/* the server's level cap: MAX_LEVEL in its settings, as the server reads */
static int level_cap(void)
{
	static const char *const file[] = {
		LOCAL_DIR "/settings/main.lua",
		LOCAL_DIR "/settings/default/main.lua",
	};
	char line[256];

	for (size_t i = 0; i < ARRAY_SIZE(file); ++i) {
		FILE *f = fopen(file[i], "r");
		int cap = 0;

		if (!f)
			continue;
		while (!cap && fgets(line, sizeof(line), f)) {
			const char *s = line;

			while (*s == ' ' || *s == '\t')
				++s;
			if (!strncmp(s, "MAX_LEVEL", 9) &&
			    sscanf(s + 9, " = %d", &cap) != 1)
				cap = 0;
		}
		fclose(f);
		if (cap > 0)
			return cap < 99 ? cap : 99;
	}
	return 75;
}

/* item_basic's rows for ids, in pieces the statement can hold */
static void read_items(struct plan *p, const int *ids, int n)
{
	struct sb q = { 0 };

	for (int at = 0; at < n; at += 400) {
		q.len = 0;
		sb_add(&q, "SELECT b.itemid, b.flags, (SELECT e.level FROM ");
		sb_add(&q, "item_equipment e WHERE e.itemId = b.itemid) ");
		sb_add(&q, "FROM item_basic b WHERE b.itemid IN (");
		for (int i = at; i < n && i < at + 400; ++i)
			sb_add(&q, "%s%d", i > at ? "," : "", ids[i]);
		sb_add(&q, ")");
		if (!q.bad)
			local_sql(q.p, got_item, p);
	}
	free(q.p);
}

static void plan_jobs(struct plan *p, const struct jtree *t, int jobs)
{
	int levels = jget(t, jobs, "levels"), top = 0;

	for (int c = levels >= 0 ? t->n[levels].child : -1; c >= 0;
	     c = t->n[c].next) {
		int job = (int)jkey(t, c, 10), level = (int)jint(t, c, 0);

		if (job < 1 || job > JOBS || level <= 0)
			continue;
		if (job > ERA_LAST_JOB) {
			++p->out_jobs;
			continue;
		}
		p->out_capped += level > p->max_level;
		p->level[job] = level < p->max_level ? level : p->max_level;
		p->unlocked |= 1u << job;
		top = p->level[job] > top ? p->level[job] : top;
	}
	p->main = (int)jfield(t, jobs, "main", 0);
	if (p->main < 1 || p->main > JOBS || !p->level[p->main])
		for (int j = 1; j <= JOBS; ++j)
			if (p->level[j] == top)
				p->main = j;
	p->sub = (int)jfield(t, jobs, "sub", 0);
	if (p->sub < 1 || p->sub > JOBS || !p->level[p->sub] ||
	    p->sub == p->main)
		p->sub = 0;
	if (p->sub || jfield(t, jobs, "sub_level", 0) > 0)
		p->unlocked |= 1; /* the support job itself */
	top = top < p->max_level ? top : p->max_level;
	for (size_t i = 0; i < sizeof(genkai_step); ++i)
		if (!p->genkai && genkai_step[i] >= top)
			p->genkai = genkai_step[i];
}

/* combat skills are the character's: the best reading of each wins */
static void plan_skill_reading(struct plan *p, const struct jtree *t, int r)
{
	int cap = p->max_level <= 75 ? COMBAT_CAP_75 : COMBAT_CAP_99;

	for (int c = r >= 0 ? t->n[r].child : -1; c >= 0; c = t->n[c].next) {
		int id = (int)jkey(t, c, 10);
		int v = (int)jfield(t, c, "skill", 0);

		if (id <= 0 || id >= CRAFT_BASE || v <= 0)
			continue;
		v = v < cap ? v : cap;
		p->skill[id] = v > p->skill[id] ? v : p->skill[id];
	}
}

static void plan_skills(struct plan *p, const struct jtree *t, int root)
{
	int sk = jget(t, root, "skills"), by_job = jget(t, sk, "by_job");
	int craft = jget(t, sk, "craft");

	plan_skill_reading(p, t, jget(t, sk, "combat"));
	for (int c = by_job >= 0 ? t->n[by_job].child : -1; c >= 0;
	     c = t->n[c].next)
		plan_skill_reading(p, t, jget(t, c, "combat"));
	for (int c = craft >= 0 ? t->n[craft].child : -1; c >= 0;
	     c = t->n[c].next) {
		int i = (int)jkey(t, c, 10), v = (int)jfield(t, c, "skill", 0);

		if (i < 0 || i > 9 || v <= 0)
			continue;
		p->skill[CRAFT_BASE + i] = v < CRAFT_CAP ? v : CRAFT_CAP;
		p->skill_rank[CRAFT_BASE + i] = (int)jfield(t, c, "rank", 0);
	}
}

static int plan_read_items(struct plan *p, const struct jtree *t, int root)
{
	int inv = jget(t, root, "inventory"), most = 0, nids = 0;
	int *ids;

	for (int c = inv >= 0 ? t->n[inv].child : -1; c >= 0; c = t->n[c].next)
		for (int i = t->n[c].child; i >= 0; i = t->n[i].next)
			++most;
	p->items = calloc((size_t)most + 1, sizeof(*p->items));
	ids = calloc((size_t)most + 1, sizeof(*ids));
	if (!p->items || !ids) {
		free(ids);
		return 0;
	}
	for (int c = inv >= 0 ? t->n[inv].child : -1; c >= 0;
	     c = t->n[c].next) {
		int bag = (int)jkey(t, c, 10);

		for (int i = t->n[c].child; i >= 0; i = t->n[i].next) {
			struct item *it = &p->items[p->nitems];
			int id = (int)jfield(t, i, "id", 0);
			int extra = jget(t, i, "extra");
			long long count = jfield(t, i, "count", 1);

			if (id <= 0 || id >= GIL)
				continue;
			it->bag = (uint8_t)(bag >= 0 && bag < 256 ? bag : 0);
			it->slot = (uint8_t)jfield(t, i, "slot", 0);
			it->id = (uint16_t)id;
			it->count = (uint32_t)(count > 0 ? count : 1);
			if (extra >= 0 && t->n[extra].type == J_STR)
				unhex(t->n[extra].str, (size_t)t->n[extra].len,
				      it->ext, sizeof(it->ext));
			ids[nids++] = id;
			++p->nitems;
		}
	}
	read_items(p, ids, nids);
	free(ids);
	return 1;
}

static int free_slot(struct plan *p, int bag)
{
	for (int s = 1; s <= p->size[bag]; ++s)
		if (!p->used[bag][s])
			return s;
	return 0;
}

/* where each item goes: its own bag and slot if free, else the first free */
static void plan_place(struct plan *p)
{
	for (int i = 0; i < p->nitems; ++i) {
		struct item *it = &p->items[i];
		uint8_t info = p->item_info[it->id];
		int bag = it->bag, slot = it->slot;

		if (!(info & 1)) {
			++p->out_unknown;
			continue;
		}
		if (info & 2) {
			++p->out_high;
			continue;
		}
		if (linkshell_item(it->id)) {
			++p->out_shells;
			continue;
		}
		if (info & 4 && bit(p->had, it->id)) {
			++p->out_rare;
			continue;
		}
		if (bag >= CONTAINERS || !bag_col[bag] || slot < 1 ||
		    slot > p->size[bag] || p->used[bag][slot]) {
			slot = 0;
			for (size_t k = 0; !slot && k < sizeof(fill_order); ++k)
				slot = free_slot(p, bag = fill_order[k]);
		}
		if (!slot) {
			++p->out_room;
			continue;
		}
		p->used[bag][slot] = 1;
		set_bit(p->had, 0x10000 / 8, it->id);
		it->to_bag = (uint8_t)bag;
		it->to_slot = (uint8_t)slot;
		++p->placed;
	}
}

/* the card's rows the import needs; 0 when the character has none */
static int plan_read_card(struct plan *p)
{
	char q[200];

	snprintf(q, sizeof(q), "SELECT * FROM char_storage WHERE charid = %d",
		 p->charid);
	local_sql(q, got_storage, p);
	if (!p->have_storage)
		return 0;
	p->used[0][0] = 1; /* gil */
	if (p->mode == CHARCOPY_MERGE) {
		snprintf(
			q, sizeof(q),
			"SELECT location, slot, itemId FROM char_inventory WHERE charid = %d",
			p->charid);
		local_sql(q, got_held, p);
	} else {
		/* replaced, but the Mog House's own two are kept */
		snprintf(
			q, sizeof(q),
			"SELECT location, slot, itemId FROM char_inventory WHERE charid = %d AND location IN (2, 3)",
			p->charid);
		local_sql(q, got_held, p);
	}
	snprintf(
		q, sizeof(q),
		"SELECT hex(keyitems), hex(titles), hex(quests), hex(missions), hex(assault), hex(campaign), nation FROM chars WHERE charid = %d",
		p->charid);
	local_sql(q, got_blobs, p);
	snprintf(
		q, sizeof(q),
		"SELECT hex(homepoints), hex(survivals), hex(waypoints) FROM char_unlocks WHERE charid = %d",
		p->charid);
	local_sql(q, got_unlocks, p);
	local_sql("PRAGMA table_info(char_points)", got_column, p);
	return 1;
}

/*
 * The lite server keeps its spells in data/spells.yaml, not spell_list:
 * each spell's own "id:" is the one indented four spaces
 */
static void spells_from_yaml(struct plan *p)
{
	FILE *f = fopen(LOCAL_DIR "/data/spells.yaml", "r");
	char line[160];
	int id;

	if (!f)
		return;
	while (fgets(line, sizeof(line), f))
		if (!strncmp(line, "    id:", 7) &&
		    sscanf(line + 7, "%d", &id) == 1)
			set_bit(p->spell_ok, sizeof(p->spell_ok), id);
	fclose(f);
}

static void plan_spells(struct plan *p, const struct jtree *t, int root,
			uint8_t *want)
{
	int spells = jget(t, root, "spells"), asked = 0;
	struct sb q = { 0 };

	sb_add(&q, "SELECT spellid FROM spell_list WHERE spellid IN (");
	for (int c = spells >= 0 ? t->n[spells].child : -1; c >= 0;
	     c = t->n[c].next) {
		int id = (int)jint(t, c, -1);

		if (id < 0 || id >= SPELLS || bit(want, id))
			continue;
		set_bit(want, SPELLS / 8, id);
		sb_add(&q, "%s%d", asked++ ? "," : "", id);
	}
	sb_add(&q, ")");
	if (asked && !q.bad && !local_sql(q.p, got_spell, p))
		spells_from_yaml(p);
	free(q.p);
	for (int i = 0; i < SPELLS; ++i)
		p->out_spells += bit(want, i) && !bit(p->spell_ok, i);
}

/* ------------------------------------------------ the statements */

static void sql_jobs(struct sb *q, const struct plan *p, int merge)
{
	int id = p->charid;

	/* a job raised starts its new level with no experience */
	sb_add(q, "UPDATE char_exp SET merits = merits");
	for (int j = 1; j <= JOBS; ++j)
		if (!merge)
			sb_add(q, ", %s = 0", job_col[j - 1]);
		else if (p->level[j])
			sb_add(q,
			       ", %s = CASE WHEN (SELECT %s FROM char_jobs WHERE charid = %d) < %d THEN 0 ELSE %s END",
			       job_col[j - 1], job_col[j - 1], id, p->level[j],
			       job_col[j - 1]);
	sb_add(q, " WHERE charid = %d;\n", id);
	sb_add(q, "UPDATE char_jobs SET unlocked = unlocked | %u, ",
	       p->unlocked);
	sb_add(q, merge ? "genkai = MAX(genkai, %d)" : "genkai = %d",
	       p->genkai);
	for (int j = 1; j <= JOBS; ++j)
		if (p->level[j] && merge)
			sb_add(q, ", %s = MAX(%s, %d)", job_col[j - 1],
			       job_col[j - 1], p->level[j]);
		else if (p->level[j] || (!merge && j > 6))
			sb_add(q, ", %s = %d", job_col[j - 1], p->level[j]);
	sb_add(q, " WHERE charid = %d;\n", id);
	if (!merge) {
		sb_add(q, "UPDATE char_stats SET mjob = %d, sjob = %d, ",
		       p->main, p->sub);
		sb_add(q, "mlvl = %d, slvl = %d WHERE charid = %d;\n",
		       p->level[p->main], p->sub ? p->level[p->sub] : 0, id);
		return;
	}
	/* our own jobs stay: their levels as they are after the merge */
	sb_add(q, "UPDATE char_stats SET mlvl = (SELECT CASE char_stats.mjob");
	for (int j = 1; j <= JOBS; ++j)
		sb_add(q, " WHEN %d THEN %s", j, job_col[j - 1]);
	sb_add(q, " ELSE mlvl END FROM char_jobs WHERE charid = %d), ", id);
	sb_add(q, "slvl = (SELECT CASE char_stats.sjob");
	for (int j = 1; j <= JOBS; ++j)
		sb_add(q, " WHEN %d THEN %s", j, job_col[j - 1]);
	sb_add(q, " ELSE 0 END FROM char_jobs WHERE charid = %d) ", id);
	sb_add(q, "WHERE charid = %d;\n", id);
}

static void sql_skills(struct sb *q, const struct plan *p, int merge,
		       const uint8_t *spells)
{
	int id = p->charid;

	if (!merge) {
		sb_add(q, "DELETE FROM char_skills WHERE charid = %d;\n", id);
		sb_add(q, "DELETE FROM char_spells WHERE charid = %d;\n", id);
	}
	for (int s = 1; s < CRAFT_BASE + 10; ++s) {
		if (!p->skill[s])
			continue;
		sb_add(q,
		       "INSERT OR IGNORE INTO char_skills (charid, skillid, value, rank) VALUES (%d, %d, 0, 0);\n",
		       id, s);
		sb_add(q,
		       "UPDATE char_skills SET value = MAX(value, %d), rank = MAX(rank, %d) WHERE charid = %d AND skillid = %d;\n",
		       p->skill[s] * 10, p->skill_rank[s], id, s);
	}
	for (int s = 0; s < SPELLS; ++s)
		if (bit(spells, s) && bit(p->spell_ok, s))
			sb_add(q,
			       "INSERT OR IGNORE INTO char_spells (charid, spellid) VALUES (%d, %d);\n",
			       id, s);
}

static void sql_items(struct sb *q, const struct plan *p, int merge,
		      const struct jtree *t, int root, long long gil)
{
	int id = p->charid, worn = jget(t, root, "equipment");

	if (!merge) {
		sb_add(q, "DELETE FROM char_equip WHERE charid = %d;\n", id);
		sb_add(q,
		       "DELETE FROM char_inventory WHERE charid = %d AND location NOT IN (2, 3);\n",
		       id);
		sb_add(q,
		       "INSERT INTO char_inventory (charid, location, slot, itemId, quantity) VALUES (%d, 0, 0, %d, %lld);\n",
		       id, GIL, gil);
	} else {
		sb_add(q,
		       "UPDATE char_inventory SET quantity = MAX(quantity, %lld) WHERE charid = %d AND location = 0 AND itemId = %d;\n",
		       gil, id, GIL);
	}
	for (int i = 0; i < p->nitems; ++i) {
		const struct item *it = &p->items[i];

		if (!it->to_slot)
			continue;
		sb_add(q,
		       "INSERT INTO char_inventory (charid, location, slot, itemId, quantity, extra) VALUES (%d, %d, %d, %d, %lu, X'",
		       id, it->to_bag, it->to_slot, it->id,
		       (unsigned long)it->count);
		sb_hex(q, it->ext, sizeof(it->ext));
		sb_add(q, "');\n");
	}
	/* what was worn, where it went; our own stays worn in a merge */
	for (int c = merge || worn < 0 ? -1 : t->n[worn].child; c >= 0;
	     c = t->n[c].next) {
		int bag = (int)jfield(t, c, "container", 0);
		int slot = (int)jfield(t, c, "slot", 0);

		for (int i = 0; i < p->nitems; ++i)
			if (p->items[i].to_slot && p->items[i].bag == bag &&
			    p->items[i].slot == slot)
				sb_add(q,
				       "INSERT INTO char_equip (charid, slotid, equipslotid, containerid) VALUES (%d, %d, %ld, %d);\n",
				       id, p->items[i].to_slot, jkey(t, c, 10),
				       p->items[i].to_bag);
	}
}

static void sql_blob(struct sb *q, const char *col, const uint8_t *d, size_t n)
{
	sb_add(q, "%s = X'", col);
	sb_hex(q, d, n);
	sb_add(q, "'");
}

/* key items, title, nation and rank, and the logs */
static void sql_story(struct sb *q, struct plan *p, int merge,
		      const struct jtree *t, int root, struct story *s,
		      int have_story)
{
	int ch = jget(t, root, "character"), keys = jget(t, root, "key_items");
	int title = (int)jfield(t, ch, "title", 0);
	int nation = (int)jfield(t, ch, "nation", 0);
	int rank = (int)jfield(t, ch, "rank", 1);
	static const char *const rank_col[3] = { "rank_sandoria", "rank_bastok",
						 "rank_windurst" };

	nation = nation >= 0 && nation <= 2 ? nation : 0;
	rank = rank < 1 ? 1 : rank > 10 ? 10 : rank;
	/* each table: 64 bytes of "have it" bits, then 64 of "seen it" */
	for (int c = keys >= 0 ? t->n[keys].child : -1; c >= 0;
	     c = t->n[c].next) {
		int k = (int)jint(t, c, -1);

		if (k < 0 || k >= KEY_TABLES * KEY_BITS)
			continue;
		set_bit(p->keys, sizeof(p->keys),
			(k / KEY_BITS) * 1024 + k % KEY_BITS);
		set_bit(p->keys, sizeof(p->keys),
			(k / KEY_BITS) * 1024 + 512 + k % KEY_BITS);
	}
	if (title > 0)
		set_bit(p->titles, sizeof(p->titles), title);
	if (have_story && merge)
		merge_story(s, p->quests, p->missions, p->assault, p->campaign);
	sb_add(q, "UPDATE chars SET ");
	sql_blob(q, "keyitems", p->keys, sizeof(p->keys));
	sb_add(q, ", ");
	sql_blob(q, "titles", p->titles, sizeof(p->titles));
	if (have_story) {
		sb_add(q, ", ");
		sql_blob(q, "quests", s->quests, sizeof(s->quests));
		sb_add(q, ", ");
		sql_blob(q, "missions", s->missions, sizeof(s->missions));
		sb_add(q, ", ");
		sql_blob(q, "assault", s->assault, sizeof(s->assault));
		sb_add(q, ", ");
		sql_blob(q, "campaign", s->campaign, sizeof(s->campaign));
	}
	if (!merge)
		sb_add(q, ", nation = %d", nation);
	sb_add(q, " WHERE charid = %d;\n", p->charid);
	if (have_story && mog_exits(s->quests))
		sb_add(q,
		       "UPDATE char_stats SET mhflag = mhflag | %d WHERE charid = %d;\n",
		       mog_exits(s->quests), p->charid);
	if (!merge)
		sb_add(q,
		       "UPDATE char_stats SET title = %d WHERE charid = %d;\nUPDATE char_profile SET %s = %d, rank_points = %lld WHERE charid = %d;\n",
		       title, p->charid, rank_col[nation], rank,
		       jfield(t, ch, "rank_points", 0), p->charid);
	else if (nation == p->nation)
		sb_add(q,
		       "UPDATE char_profile SET %s = MAX(%s, %d), rank_points = MAX(rank_points, %lld) WHERE charid = %d;\n",
		       rank_col[nation], rank_col[nation], rank,
		       jfield(t, ch, "rank_points", 0), p->charid);
}

/* one teleport list's bits from the snapshot: ours too in a merge */
static void take_bits(uint8_t *ours, size_t n, const struct jtree *t, int k,
		      int merge)
{
	uint8_t bits[TELE_BITS] = { 0 };

	if (k < 0)
		return;
	unhex(t->n[k].str, (size_t)t->n[k].len, bits, n);
	for (size_t i = 0; i < n; ++i)
		ours[i] = merge ? ours[i] | bits[i] : bits[i];
}

/*
 * The home points, survival guides and waypoints: the menu's favourites
 * stay the card's own
 */
static void sql_teleports(struct sb *q, struct plan *p, int merge,
			  const struct jtree *t, int root)
{
	int tp = jget(t, root, "teleports");

	p->homes = p->guides_had = -1;
	if (tp < 0)
		return;
	take_bits(p->home, TELE_BITS, t, jget(t, tp, "home_points"), merge);
	take_bits(p->guides, TELE_BITS, t, jget(t, tp, "survival_guides"),
		  merge);
	take_bits(p->ways, WAY_BITS, t, jget(t, tp, "waypoints"), merge);
	sb_add(q, "UPDATE char_unlocks SET ");
	sql_blob(q, "homepoints", p->home, sizeof(p->home));
	sb_add(q, ", ");
	sql_blob(q, "survivals", p->guides, sizeof(p->guides));
	sb_add(q, ", ");
	sql_blob(q, "waypoints", p->ways, sizeof(p->ways));
	sb_add(q, " WHERE charid = %d;\n", p->charid);
	p->homes = p->guides_had = 0;
	for (int i = 0; i < TELE_BITS * 8; ++i) {
		p->homes += bit(p->home, i);
		p->guides_had += bit(p->guides, i);
	}
}

static void sql_look(struct sb *q, const struct plan *p, const struct jtree *t,
		     int root)
{
	static const char *const piece[8] = {
		"head", "body", "hands", "legs", "feet", "main", "sub", "ranged"
	};
	int ch = jget(t, root, "character"), look = jget(t, root, "look");
	int race = (int)jfield(t, ch, "race", 0);
	long long size = jfield(t, ch, "size", -1);

	if (race < 1 || race > 8)
		return;
	sb_add(q, "UPDATE char_look SET race = %d, face = %lld", race,
	       jfield(t, ch, "face", 0));
	if (size >= 0)
		sb_add(q, ", size = %lld", size <= 2 ? size : 1);
	for (int k = 0; k < 8; ++k)
		sb_add(q, ", %s = %lld", piece[k],
		       jfield(t, look, piece[k], 0));
	sb_add(q, " WHERE charid = %d;\n", p->charid);
}

static void sql_points(struct sb *q, const struct plan *p, int merge,
		       const struct jtree *t, int root)
{
	int cur = jget(t, root, "currencies"), jobs = jget(t, root, "jobs");
	int merits = jget(t, root, "merit_upgrades"), any = 0;
	long long mp = jfield(t, jget(t, jobs, "merits"), "points", 0);
	long long lp = jfield(t, jobs, "limit_points", 0);

	for (int i = 0; i < CURRENCIES; ++i)
		any |= p->point_col[i] &&
		       jfield(t, cur, currency[i].col, 0) > 0;
	if (any) {
		sb_add(q,
		       "INSERT OR IGNORE INTO char_points (charid) VALUES (%d);\nUPDATE char_points SET charid = charid",
		       p->charid);
		for (int i = 0; i < CURRENCIES; ++i) {
			long long v = jfield(t, cur, currency[i].col, 0);

			if (!p->point_col[i] || v <= 0)
				continue;
			if (merge)
				sb_add(q, ", %s = MAX(%s, %lld)",
				       currency[i].col, currency[i].col, v);
			else
				sb_add(q, ", %s = %lld", currency[i].col, v);
		}
		sb_add(q, " WHERE charid = %d;\n", p->charid);
	}
	if (merits < 0 || (t->n[merits].child < 0 && mp <= 0))
		return;
	mp = mp < 0 ? 0 : mp > 255 ? 255 : mp;
	lp = lp < 0 ? 0 : lp > 65535 ? 65535 : lp;
	if (!merge)
		sb_add(q, "DELETE FROM char_merit WHERE charid = %d;\n",
		       p->charid);
	for (int c = t->n[merits].child; c >= 0; c = t->n[c].next) {
		long long n = jint(t, c, 0);

		if (n <= 0)
			continue;
		sb_add(q,
		       "INSERT OR IGNORE INTO char_merit (charid, meritid, upgrades) VALUES (%d, %ld, 0);\n",
		       p->charid, jkey(t, c, 10));
		sb_add(q,
		       "UPDATE char_merit SET upgrades = MAX(upgrades, %lld) WHERE charid = %d AND meritid = %ld;\n",
		       n, p->charid, jkey(t, c, 10));
	}
	if (merge)
		sb_add(q,
		       "UPDATE char_exp SET merits = MAX(merits, %lld), limits = MAX(limits, %lld) WHERE charid = %d;\n",
		       mp, lp, p->charid);
	else
		sb_add(q,
		       "UPDATE char_exp SET merits = %lld, limits = %lld WHERE charid = %d;\n",
		       mp, lp, p->charid);
}

/* ------------------------------------------------ files */

static char *read_file(const char *path)
{
	FILE *f = fopen(path, "rb");
	char *text = NULL;
	long size;

	if (!f)
		return NULL;
	size = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
	if (size > 0 && size < 16 * 1024 * 1024 && fseek(f, 0, SEEK_SET) == 0) {
		text = malloc((size_t)size + 1);
		if (text && fread(text, 1, (size_t)size, f) != (size_t)size) {
			free(text);
			text = NULL;
		}
		if (text)
			text[size] = 0;
	}
	fclose(f);
	return text;
}

static int copy_file(const char *from, const char *to)
{
	FILE *in = fopen(from, "rb"), *out = in ? fopen(to, "wb") : NULL;
	char *buf = malloc(64 * 1024);
	size_t n;
	int ok = in && out && buf;

	while (ok && (n = fread(buf, 1, 64 * 1024, in)) > 0)
		ok = fwrite(buf, 1, n, out) == n;
	if (in)
		ok &= !ferror(in) && fclose(in) == 0;
	if (out)
		ok &= fclose(out) == 0;
	free(buf);
	return ok;
}

/* ------------------------------------------------ putting it together */

static void report_of(const struct plan *p, const struct story *s,
		      int have_story, char *out, size_t n)
{
	static const char *const done[] = { "Replaced", "Merged",
					    "New character" };
	struct sb r = { 0 };
	int jobs = 0, left = p->out_jobs + p->out_spells + p->out_unknown +
			     p->out_high + p->out_shells + p->out_room +
			     p->out_rare;

	for (int j = 1; j <= JOBS; ++j)
		jobs += p->level[j] > 0;
	sb_add(&r, "%s: %d jobs, %d items", done[p->mode], jobs, p->placed);
	if (have_story)
		sb_add(&r, ", %d quests done", s->quests_done);
	if (p->homes >= 0)
		sb_add(&r, ", %d home points, %d survival guides", p->homes,
		       p->guides_had);
	sb_add(&r, ".");
	if (p->out_capped)
		sb_add(&r, " %d jobs capped at %d.", p->out_capped,
		       p->max_level);
	if (left)
		sb_add(&r, " Left out:");
	if (p->out_jobs)
		sb_add(&r, " %d later jobs,", p->out_jobs);
	if (p->out_unknown)
		sb_add(&r, " %d items not here,", p->out_unknown);
	if (p->out_spells)
		sb_add(&r, " %d spells not here,", p->out_spells);
	if (p->out_high)
		sb_add(&r, " %d above the cap,", p->out_high);
	if (p->out_rare)
		sb_add(&r, " %d rare already had,", p->out_rare);
	if (p->out_shells)
		sb_add(&r, " %d linkshells,", p->out_shells);
	if (p->out_room)
		sb_add(&r, " %d with no room,", p->out_room);
	if (left && r.p && r.len)
		r.p[r.len - 1] = '.';
	snprintf(out, n, "%s", r.bad || !r.p ? "Done." : r.p);
	free(r.p);
}

static int import_tree(struct plan *p, const struct jtree *t, int root,
		       char *report, size_t n)
{
	uint8_t want[SPELLS / 8] = { 0 };
	struct story *s = malloc(sizeof(*s));
	struct sb q = { 0 };
	int merge = p->mode == CHARCOPY_MERGE, have_story, ok;
	long long gil = jfield(t, root, "gil", 0);

	if (!s)
		return 0;
	plan_jobs(p, t, jget(t, root, "jobs"));
	if (!p->main) {
		snprintf(report, n, "The snapshot has no job this world has.");
		free(s);
		return 0;
	}
	plan_skills(p, t, root);
	plan_spells(p, t, root, want);
	if (!plan_read_items(p, t, root)) {
		snprintf(report, n, "Out of memory.");
		free(s);
		return 0;
	}
	plan_place(p);
	have_story = story(t, root, s);
	gil = gil < 0 ? 0 : gil > 999999999 ? 999999999 : gil;

	sb_add(&q, "BEGIN;\n");
	sb_add(&q, "DELETE FROM accounts_sessions WHERE charid = %d;\n",
	       p->charid);
	sql_jobs(&q, p, merge);
	sql_skills(&q, p, merge, want);
	sql_items(&q, p, merge, t, root, gil);
	sql_story(&q, p, merge, t, root, s, have_story);
	if (!merge)
		sql_look(&q, p, t, root);
	sql_teleports(&q, p, merge, t, root);
	sql_points(&q, p, merge, t, root);
	sb_add(&q, "COMMIT;\n");
	ok = !q.bad && local_sql(q.p, NULL, NULL);
	free(q.p);
	if (ok)
		report_of(p, s, have_story, report, n);
	else
		snprintf(report, n, "The database said no. Nothing changed.");
	free(s);
	return ok;
}

static int got_int(void *user, int n, char **v, char **names)
{
	(void)names;
	*(int *)user = n > 0 && v[0] ? atoi(v[0]) : 0;
	return 0;
}

static int card_int(const char *q)
{
	int v = -1;

	return local_sql(q, got_int, &v) ? v : -1;
}

/* the highest slot the snapshot fills in each bag */
static void snapshot_bags(const struct jtree *t, int root, int most[CONTAINERS])
{
	int inv = jget(t, root, "inventory");

	for (int b = inv >= 0 ? t->n[inv].child : -1; b >= 0;
	     b = t->n[b].next) {
		long bag = jkey(t, b, 10);

		if (bag < 0 || bag >= CONTAINERS)
			continue;
		for (int it = t->n[b].child; it >= 0; it = t->n[it].next) {
			int slot = (int)jfield(t, it, "slot", 0);

			if (slot > most[bag])
				most[bag] = slot < BAG_MOST ? slot : BAG_MOST;
		}
	}
}

/*
 * Makes a character on the card for the snapshot, as the lobby makes
 * one, on the account of character from. It starts in its nation's
 * town, at the Mog House door, and the server's first-login script
 * gives it what a new character gets. Its id, or 0 and why.
 */
static int new_character(const struct jtree *t, int root, int from, char *why,
			 size_t n)
{
	static const int town[3] = { 230, 234, 238 };
	static const char *const table[] = {
		"char_exp",	"char_flags",	  "char_jobs",
		"char_points",	"char_unlocks",	  "char_profile",
		"char_storage", "char_inventory",
	};
	int ch = jget(t, root, "character"), most[CONTAINERS] = { 0 };
	int nation = (int)jfield(t, ch, "nation", 0);
	int race = (int)jfield(t, ch, "race", 1);
	int face = (int)jfield(t, ch, "face", 0);
	int size = (int)jfield(t, ch, "size", 1);
	int nameat = jget(t, ch, "name"), accid, id, ok;
	char name[16] = "", q[200];
	struct sb s = { 0 };
	size_t k = 0;

	for (int i = 0; nameat >= 0 && i < t->n[nameat].len; ++i) {
		char c = t->n[nameat].str[i];

		if (k + 1 < sizeof(name) &&
		    ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')))
			name[k++] = c;
	}
	name[k] = 0;
	if (k < 3) {
		snprintf(why, n, "The snapshot has no name to use.");
		return 0;
	}
	snprintf(q, sizeof(q),
		 "SELECT COUNT(*) FROM chars WHERE charname = '%s'", name);
	if (card_int(q) != 0) {
		snprintf(why, n,
			 "%s is already on this card: use replace or merge.",
			 name);
		return 0;
	}
	snprintf(q, sizeof(q), "SELECT accid FROM chars WHERE charid = %d",
		 from);
	accid = card_int(q);
	snprintf(
		q, sizeof(q),
		"SELECT (SELECT COUNT(*) FROM chars WHERE accid = %d) >= (SELECT content_ids FROM accounts WHERE id = %d)",
		accid, accid);
	if (accid <= 0 || card_int(q) != 0) {
		snprintf(why, n, "The account has no free character slot.");
		return 0;
	}
	/* bots are 16000000 and up */
	id = card_int(
		"SELECT COALESCE(MAX(charid), 0) + 1 FROM chars WHERE charid < 16000000");
	if (id <= 0) {
		snprintf(why, n, "The database said no. Nothing changed.");
		return 0;
	}
	nation = nation >= 0 && nation <= 2 ? nation : 0;
	race = race >= 1 && race <= 8 ? race : 1;
	face = face >= 0 && face <= 15 ? face : 0;
	size = size >= 0 && size <= 2 ? size : 1;
	snapshot_bags(t, root, most);

	sb_add(&s, "BEGIN;\n");
	sb_add(&s,
	       "INSERT INTO chars (charid, accid, charname, pos_zone, nation) VALUES (%d, %d, '%s', %d, %d);\n",
	       id, accid, name, town[nation], nation);
	sb_add(&s,
	       "INSERT INTO char_look (charid, face, race, size) VALUES (%d, %d, %d, %d);\n",
	       id, face, race, size);
	sb_add(&s, "INSERT INTO char_stats (charid, mjob) VALUES (%d, 1);\n",
	       id);
	/* the schema's char_insert trigger makes most of these already */
	for (size_t i = 0; i < ARRAY_SIZE(table); ++i)
		sb_add(&s, "INSERT OR IGNORE INTO %s (charid) VALUES (%d);\n",
		       table[i], id);
	for (int c = 0; c < CONTAINERS; ++c)
		if (bag_col[c] && most[c] > 0)
			sb_add(&s,
			       "UPDATE char_storage SET \"%s\" = MAX(\"%s\", %d) WHERE charid = %d;\n",
			       bag_col[c], bag_col[c], most[c], id);
	sb_add(&s, "COMMIT;\n");
	ok = !s.bad && local_sql(s.p, NULL, NULL);
	free(s.p);
	if (!ok) {
		snprintf(why, n, "The database said no. Nothing changed.");
		return 0;
	}
	return id;
}

/* takes away a character new_character made, when its import failed */
static void drop_character(int id)
{
	char q[160];

	/* the schema's char_delete trigger clears the rest */
	snprintf(
		q, sizeof(q),
		"BEGIN; DELETE FROM char_flags WHERE charid = %d; DELETE FROM chars WHERE charid = %d; COMMIT;",
		id, id);
	local_sql(q, NULL, NULL);
}

int charcopy_import(const char *name, int charid, int mode, char *report,
		    size_t n)
{
	struct plan *p = calloc(1, sizeof(*p));
	struct jtree t = { 0 };
	char path[96], *text;
	static const char *const mode_name[] = { "replace", "merge", "new" };
	const char *end;
	int root = -1, ok = 0, made = 0, id = 0;

	if (mode < CHARCOPY_REPLACE || mode > CHARCOPY_NEW)
		mode = CHARCOPY_REPLACE;
	snprintf(path, sizeof(path), CHARCOPY_DIR "/%s.json", name);
	text = read_file(path);
	if (p) {
		p->item_info = calloc(0x10000, 1);
		p->had = calloc(0x10000 / 8, 1);
	}
	if (!p || !p->item_info || !p->had || !text) {
		snprintf(report, n,
			 text ? "Out of memory." : "Could not read %s.", path);
		goto out;
	}
	end = jvalue(&t, text, &root, 0);
	if (!end || root < 0 ||
	    !jis(&t, jget(&t, root, "addon"), "charcapture") ||
	    jget(&t, root, "character") < 0 || jget(&t, root, "jobs") < 0) {
		snprintf(report, n, "%s is not a character snapshot.", path);
		goto out;
	}
	mkdir(CHARCOPY_DIR, 0777);
	if (!copy_file(LOCAL_DIR "/xi.sqlite", CHARCOPY_DIR "/backup.sqlite")) {
		snprintf(report, n, "Could not keep a copy of the database.");
		goto out;
	}
	p->charid = charid;
	p->mode = mode;
	p->max_level = level_cap();
	if (mode == CHARCOPY_NEW) {
		made = new_character(&t, root, charid, report, n);
		if (!made)
			goto out;
		p->charid = made;
	}
	if (!plan_read_card(p)) {
		snprintf(report, n,
			 "That character has no bags yet: play it once first.");
		goto out;
	}
	ok = import_tree(p, &t, root, report, n);
out:
	if (made && !ok)
		drop_character(made);
	if (p) {
		FILE *f = fopen(CHARCOPY_DIR "/last_import.txt", "w");

		if (f) {
			fprintf(f, "%s onto character %d (%s)\n%s\n", name,
				p->charid ? p->charid : charid, mode_name[mode],
				report);
			fclose(f);
		}
	}
	if (p) {
		id = p->charid;
		free(p->items);
		free(p->item_info);
		free(p->had);
	}
	free(p);
	free(t.n);
	free(text);
	return ok ? id : 0;
}
