/*
 * Step progress (progress.h), ported from Chronicle's core/progress.lua
 * and core/progress_engine.lua (BSD 3-Clause, Copyright (c) 2026,
 * jintawk). The license's full text, which goes with this code, is in
 * LICENSE-chronicle beside it.
 *
 * chronicle_steps.bin's mapping of an entry is its steps in page order,
 * each with the observations that prove it done or reached. What can
 * matter to some mapping is kept as it happens, in order, for each
 * character in OBS_DIR/<its id>.obs; what we hold and the logs now are
 * added when an entry is judged, as Chronicle's login snapshot. An entry
 * is judged when it is asked for, and the answer kept till something
 * more is seen.
 */
#include "progress.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "iolock.h"

#define OBS_DIR "sdmc:/3ds/xinet/progress"
#define MATCH_BYTES 64
#define MAP_ROW 12
#define STEPS_MOST 96
#define GROUPS_MOST 16
#define LINES 13 /* the mission stories a mapping can name */
#define CHAT_MOST 160
#define CHAT_AGAIN_S 5 /* a line again this soon is the same line */
#define ITEM_WINDOW_MS 1000 /* an item's changes summed over this */
#define LOGS_SETTLE_MS 2000 /* the logs read once they stop coming */
#define CACHE 48

enum {
	T_EVENT = 1,
	T_ZONEIN,
	T_KI,
	T_KI_HAVE,
	T_ITEM,
	T_ITEM_HAVE,
	T_CHAT,
	T_QUEST,
	T_MISSION,
	T_WORD,
	T_MANUAL, /* steps ticked by hand: the entry's, to step value */
};
enum { M_INFERRED = 1, M_RUN1 = 2, M_EQ = 4, M_MIN = 8, M_MAX = 16 };
/* a matcher's three-way fields: 0 any, 1 false, 2 true */
enum { TRI_GAINED = 0, TRI_HAVE = 2, TRI_CURRENT = 4, TRI_COMPLETED = 6 };
enum { KIND_REQUIRED, KIND_OPTIONAL, KIND_BRANCH, KIND_NOTE, KIND_POST };
enum {
	S_NONE,
	S_DONE_OBSERVED,
	S_DONE_INFERRED,
	S_CURRENT,
	S_NOT_YET,
	S_UNKNOWN,
};

/* as tools/chronicle3ds.py writes it */
struct match {
	u8 kind, flags;
	s8 after;
	u8 nib;
	u16 zone, event;
	u32 id;
	u8 line, pmask, tris, item;
	s32 eq, min, max;
	s32 p[8];
	u32 pattern;
};

struct step {
	u8 kind;
	s8 with;
	u8 group;
	s16 line;
	u16 count_item, count_need;
	u32 text;
	u8 nimplies, ndone, nreach;
	const u8 *implies;
	struct match *done, *reach;
};

struct mapping {
	u8 nsteps, ngroups, repeatable, nknown, nrestart, nskip;
	s8 completes;
	struct match *known;
	struct {
		s8 silent_until;
		u8 nstart;
		struct match *start;
	} group[GROUPS_MOST];
	const u8 *restart, *skip;
	struct step step[STEPS_MOST];
	u16 lines; /* the stories it names, a bit each */
	u8 word; /* it reads Promathia's progress word */
	u8 *blob;
};

/* an observation, as kept (its text, for a line, after it on the card) */
struct obs {
	u32 time;
	u8 t, flags, line, snap;
	u16 zone, event;
	u32 id;
	s32 value;
	s32 p[8];
	u8 kind, which;
	u16 entry;
	char *text;
};
enum { O_GAINED = 1, O_HAVE = 2, O_CURRENT = 4, O_COMPLETED = 8 };

static struct io_idle g_steps;
static int g_loaded;
static u32 g_nmaps, g_counts[5], g_strings_at, g_strings_size;
static u8 *g_index;
static u32 *g_wants[5]; /* key items, items, events, zone-ins, patterns */
static char *g_strings;
static struct obs *g_obs;
static int g_nobs, g_obs_room;
static u32 g_stamp = 1; /* moves with every observation and log read */
static u32 g_of = 0xFFFFFFFFu; /* the character the observations are */

static const char *text_at(u32 at)
{
	return g_strings && at < g_strings_size ? g_strings + at : "";
}

int prog_load(const char *path)
{
	u8 head[36];
	u32 at = sizeof(head), size;

	if (g_loaded)
		return 1;
	if (!io_idle_open(&g_steps, path))
		return 0;
	if (io_idle_read(&g_steps, 0, head, sizeof(head)) != sizeof(head) ||
	    memcmp(head, "XC3T0001", 8)) {
		io_idle_shut(&g_steps);
		return 0;
	}
	g_loaded = 1;
	memcpy(&g_nmaps, head + 8, 4);
	memcpy(g_counts, head + 12, sizeof(g_counts));
	memcpy(&g_strings_at, head + 32, 4);
	for (int i = 0; i < 5; ++i) {
		g_wants[i] = malloc(4 * (g_counts[i] + 1));
		if (g_wants[i])
			at += (u32)io_idle_read(&g_steps, at, g_wants[i],
						4 * g_counts[i]);
	}
	g_index = malloc((size_t)MAP_ROW * g_nmaps);
	if (g_index)
		io_idle_read(&g_steps, at, g_index, (size_t)MAP_ROW * g_nmaps);
	size = io_idle_size(&g_steps);
	g_strings_size = size > g_strings_at ? size - g_strings_at : 0;
	g_strings = malloc(g_strings_size + 1);
	if (g_strings) {
		if (io_idle_read(&g_steps, g_strings_at, g_strings,
				 g_strings_size) != g_strings_size)
			g_strings_size = 0;
		g_strings[g_strings_size] = 0;
	}
	return g_index && g_strings;
}

/* whether value is in the sorted list of wants k */
static int wanted(int k, u32 value)
{
	u32 lo = 0, hi = g_counts[k];

	while (g_wants[k] && lo < hi) {
		u32 mid = (lo + hi) / 2;

		if (g_wants[k][mid] == value)
			return 1;
		if (g_wants[k][mid] < value)
			lo = mid + 1;
		else
			hi = mid;
	}
	return 0;
}

/* ---------------------------------------------------------------------
 * Lua's patterns, as Chronicle's chat lines are matched: a class (%a,
 * %d, %l, %s, %u, %w, %x, %p, %c, the capital the opposite), any other
 * %x itself, "." anything, a set [...] or [^...], each maybe followed by
 * *, +, - or ?; ^ at the start holds it there, $ at the end
 */
static int in_class(int c, int k)
{
	int r;

	switch (k | 0x20) {
	case 'a':
		r = (c | 0x20) >= 'a' && (c | 0x20) <= 'z';
		break;
	case 'd':
		r = c >= '0' && c <= '9';
		break;
	case 'l':
		r = c >= 'a' && c <= 'z';
		break;
	case 's':
		r = c == ' ' || (c >= 9 && c <= 13);
		break;
	case 'u':
		r = c >= 'A' && c <= 'Z';
		break;
	case 'w':
		r = in_class(c, 'a') || in_class(c, 'd');
		break;
	case 'x':
		r = in_class(c, 'd') ||
		    ((c | 0x20) >= 'a' && (c | 0x20) <= 'f');
		break;
	case 'p':
		r = c > 32 && c < 127 && !in_class(c, 'w');
		break;
	case 'c':
		r = c < 32 || c == 127;
		break;
	default:
		return c == k;
	}
	return k >= 'A' && k <= 'Z' ? !r : r;
}

/* the end of the item at p: past a class, a set or one character */
static const char *item_end(const char *p)
{
	if (*p == '%')
		return p[1] ? p + 2 : p + 1;
	if (*p == '[') {
		const char *q = p + 1;

		if (*q == '^')
			++q;
		do {
			if (*q == '%' && q[1])
				++q;
			if (*q)
				++q;
		} while (*q && *q != ']');
		return *q ? q + 1 : q;
	}
	return p + 1;
}

static int in_set(int c, const char *p, const char *end)
{
	int not = p[1] == '^', found = 0;

	for (p += 1 + not; p < end - 1; ++p) {
		if (*p == '%' && p + 1 < end - 1) {
			found |= in_class(c, *++p);
		} else if (p[1] == '-' && p + 2 < end - 1) {
			found |= c >= p[0] && c <= p[2];
			p += 2;
		} else {
			found |= c == *p;
		}
	}
	return not ? !found : found;
}

static int one(int c, const char *p, const char *end)
{
	if (!c)
		return 0;
	switch (*p) {
	case '.':
		return 1;
	case '%':
		return in_class(c, p[1]);
	case '[':
		return in_set(c, p, end);
	default:
		return *p == c;
	}
}

/* the end of s's match of pattern p, or NULL */
static const char *match_here(const char *s, const char *p)
{
	while (*p) {
		const char *end;

		if (p[0] == '$' && !p[1])
			return *s ? NULL : s;
		end = item_end(p);
		switch (*end) {
		case '?':
			if (one(*s, p, end)) {
				const char *r = match_here(s + 1, end + 1);

				if (r)
					return r;
			}
			p = end + 1;
			continue;
		case '*':
		case '+': {
			int n = 0;

			while (one(s[n], p, end))
				++n;
			for (; n >= (*end == '+'); --n) {
				const char *r = match_here(s + n, end + 1);

				if (r)
					return r;
			}
			return NULL;
		}
		case '-':
			for (;;) {
				const char *r = match_here(s, end + 1);

				if (r)
					return r;
				if (!one(*s, p, end))
					return NULL;
				++s;
			}
		default:
			if (!one(*s, p, end))
				return NULL;
			++s;
			p = end;
		}
	}
	return s;
}

static int pattern_find(const char *s, const char *p)
{
	if (*p == '^')
		return match_here(s, p + 1) != NULL;
	do {
		if (match_here(s, p))
			return 1;
	} while (*s++);
	return 0;
}

/* ---------------------------------------------------------------------
 * observations
 */
static void obs_path(char *path, size_t size, u32 who)
{
	snprintf(path, size, OBS_DIR "/%lu.obs", (unsigned long)who);
}

static struct obs *obs_new(void)
{
	if (g_nobs == g_obs_room) {
		int room = g_obs_room ? g_obs_room * 2 : 256;
		struct obs *o = realloc(g_obs, sizeof(*o) * room);

		if (!o)
			return NULL;
		g_obs = o;
		g_obs_room = room;
	}
	memset(&g_obs[g_nobs], 0, sizeof(*g_obs));
	return &g_obs[g_nobs++];
}

/* o onto the character's file, as it is in memory, its text after it */
static void obs_save(const struct obs *o)
{
	char path[64];
	FILE *f;
	u8 n = o->text ? (u8)strlen(o->text) : 0;

	mkdir(OBS_DIR, 0777);
	obs_path(path, sizeof(path), g_of);
	io_lock();
	f = fopen(path, "ab");
	if (f) {
		fwrite(o, offsetof(struct obs, text), 1, f);
		fwrite(&n, 1, 1, f);
		fwrite(o->text ? o->text : "", 1, n, f);
		fclose(f);
	}
	io_unlock();
}

static void keep(struct obs *o)
{
	o->time = (u32)time(NULL);
	++g_stamp;
	obs_save(o);
}

static void obs_load(u32 who)
{
	char path[64];
	FILE *f;

	for (int i = 0; i < g_nobs; ++i)
		free(g_obs[i].text);
	g_nobs = 0;
	g_of = who;
	++g_stamp;
	obs_path(path, sizeof(path), who);
	f = fopen(path, "rb");
	while (f) {
		struct obs *o = obs_new(), read;
		u8 n;

		if (!o || fread(&read, offsetof(struct obs, text), 1, f) != 1 ||
		    fread(&n, 1, 1, f) != 1) {
			if (o)
				--g_nobs;
			break;
		}
		*o = read;
		o->text = NULL;
		if (n) {
			o->text = malloc(n + 1);
			if (!o->text || fread(o->text, 1, n, f) != n) {
				free(o->text);
				--g_nobs;
				break;
			}
			o->text[n] = 0;
		}
	}
	if (f)
		fclose(f);
}

void prog_event(u16 zone, u16 event, const u32 num[8])
{
	struct obs *o;

	if (!g_loaded || g_of == 0xFFFFFFFFu ||
	    !wanted(2, (u32)zone << 16 | event))
		return;
	o = obs_new();
	if (!o)
		return;
	o->t = T_EVENT;
	o->zone = zone;
	o->event = event;
	for (int i = 0; i < 8; ++i)
		o->p[i] = (s32)num[i];
	keep(o);
}

void prog_zonein(u16 zone, u16 event)
{
	struct obs *o;

	if (!g_loaded || g_of == 0xFFFFFFFFu || !event ||
	    !wanted(3, (u32)zone << 16 | event))
		return;
	o = obs_new();
	if (!o)
		return;
	o->t = T_ZONEIN;
	o->zone = zone;
	o->event = event;
	keep(o);
}

void prog_chat(const char *line)
{
	static char last[CHAT_MOST + 1];
	static u32 last_at;
	char clean[CHAT_MOST + 1];
	size_t n = 0, len = strlen(line);
	struct obs *o;
	u32 now = (u32)time(NULL);

	if (!g_loaded || g_of == 0xFFFFFFFFu || !g_counts[4])
		return;
	/* a control byte and digits ending it go, the others are spaces */
	while (len && line[len - 1] >= '0' && line[len - 1] <= '9')
		--len;
	if (!(len && (u8)line[len - 1] < 32))
		len = strlen(line);
	else
		--len;
	for (size_t i = 0; i < len && n < CHAT_MOST; ++i) {
		char c = (u8)line[i] < 32 || line[i] == 127 ? ' ' : line[i];

		if (c == ' ' && (!n || clean[n - 1] == ' '))
			continue;
		clean[n++] = c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c;
	}
	while (n && clean[n - 1] == ' ')
		--n;
	clean[n] = 0;
	if (!n)
		return;
	for (u32 i = 0; i < g_counts[4]; ++i)
		if (pattern_find(clean, text_at(g_wants[4][i])))
			break;
		else if (i + 1 == g_counts[4])
			return;
	if (!strcmp(clean, last) && now - last_at <= CHAT_AGAIN_S)
		return;
	strcpy(last, clean);
	last_at = now;
	o = obs_new();
	if (!o)
		return;
	o->t = T_CHAT;
	o->text = strdup(clean);
	keep(o);
}

/* ---------------------------------------------------------------------
 * what we hold and the logs, as they change
 */
#define KEY_ITEMS (XI_KEY_TABLES * 512)
static u8 g_ki_base[XI_KEY_TABLES][64];
static u8 g_ki_based; /* the tables a first copy is of */
static s32 *g_item_base, *g_item_pending;
static int g_items_based;
static u32 g_item_due, g_bags_were, g_logs_were, g_logs_at, g_logs_read;

static int find_area_entry(int kind, int which, u16 id,
			   const struct chr_area **pa,
			   const struct chr_entry **pe);

/* how many of item id we hold, every bag */
static s32 held(const struct xi_zone *z, u16 id)
{
	s32 n = 0;

	for (int b = 0; b < XI_BAGS; ++b)
		for (int i = 0; i < XI_BAG_SLOTS; ++i)
			if (z->bag[b][i].id == id)
				n += (s32)z->bag[b][i].count;
	return n;
}

static void key_items_tick(const struct xi_zone *z)
{
	for (int t = 0; t < XI_KEY_TABLES; ++t) {
		if (!(z->key_seen >> t & 1))
			continue;
		if (!(g_ki_based >> t & 1)) {
			memcpy(g_ki_base[t], z->key_items[t], 64);
			g_ki_based |= (u8)(1 << t);
			continue;
		}
		for (int k = 0; k < 512; ++k) {
			int was = g_ki_base[t][k >> 3] >> (k & 7) & 1;
			int is = z->key_items[t][k >> 3] >> (k & 7) & 1;
			struct obs *o;

			if (was == is || !wanted(0, (u32)(t * 512 + k)))
				continue;
			o = obs_new();
			if (!o)
				continue;
			o->t = T_KI;
			o->id = (u32)(t * 512 + k);
			o->flags = is ? O_GAINED : 0;
			keep(o);
		}
		memcpy(g_ki_base[t], z->key_items[t], 64);
	}
}

static void items_tick(const struct xi_zone *z)
{
	u32 now = (u32)osGetTime();

	if (!g_counts[1] || !z->bags_ready)
		return;
	if (!g_items_based) {
		g_item_base = calloc(g_counts[1], sizeof(s32));
		g_item_pending = calloc(g_counts[1], sizeof(s32));
		if (!g_item_base || !g_item_pending)
			return;
		for (u32 i = 0; i < g_counts[1]; ++i)
			g_item_base[i] = held(z, (u16)g_wants[1][i]);
		g_items_based = 1;
		g_bags_were = z->bag_changes;
		return;
	}
	if (z->bag_changes != g_bags_were) {
		g_bags_were = z->bag_changes;
		for (u32 i = 0; i < g_counts[1]; ++i) {
			s32 now_held = held(z, (u16)g_wants[1][i]);

			g_item_pending[i] += now_held - g_item_base[i];
			g_item_base[i] = now_held;
		}
		g_item_due = now + ITEM_WINDOW_MS;
	}
	/* a move between bags sums to nothing: only a net change is kept */
	if (g_item_due && now >= g_item_due) {
		g_item_due = 0;
		for (u32 i = 0; i < g_counts[1]; ++i) {
			struct obs *o;

			if (!g_item_pending[i])
				continue;
			o = obs_new();
			if (o) {
				o->t = T_ITEM;
				o->id = g_wants[1][i];
				o->value = g_item_pending[i];
				keep(o);
			}
			g_item_pending[i] = 0;
		}
	}
}

/* ---------------------------------------------------------------------
 * the stories: each one's number now and its missions done
 */
struct line {
	int has_current, has_done;
	u32 current;
	u8 done[32]; /* by mission number, a bit each */
};

static u32 rd32(const u8 *p)
{
	u32 v;

	memcpy(&v, p, 4);
	return v;
}

static int log_bit(const struct xi_zone *z, int log, int k)
{
	return k >= 0 && k < 256 && z->log[log][k >> 3] >> (k & 7) & 1;
}

static void line_read(const struct xi_zone *z, int which, struct line *l)
{
	const u8 *m = z->missions, *t = z->log[XI_LOG_QUESTS + 6];
	u32 addons = m[20] | m[21] << 8;
	int base = -1, log = 0;

	memset(l, 0, sizeof(*l));
	switch (which) {
	case 0:
	case 1:
	case 2:
		l->has_current = rd32(m) == (u32)which;
		l->current = rd32(m + 4);
		log = XI_LOG_MISSIONS_DONE;
		base = which * 64;
		break;
	case 3:
		log = XI_LOG_MISSIONS_DONE;
		base = 192;
		break;
	case 4:
		l->has_current = 1;
		l->current = rd32(m + 12);
		break;
	case 5:
		l->has_current = 1;
		l->current = rd32(t + 20);
		log = XI_LOG_MISSIONS_DONE2;
		base = 0;
		break;
	case 6:
		l->has_current = 1;
		l->current = rd32(t + 24);
		log = XI_LOG_MISSIONS_DONE2;
		base = 64;
		break;
	case 7:
	case 8:
	case 9:
		l->has_current = 1;
		l->current = addons >> (4 * (which - 7)) & 15;
		break;
	case 10:
		l->has_current = 1;
		l->current = rd32(m + 24);
		break;
	case 11:
		l->has_current = 1;
		l->current = rd32(m + 28);
		break;
	case 12:
		l->has_current = 1;
		l->current = rd32(z->voracious) & 0x7FFFFFFFu & 0xEFFF;
		break;
	}
	if (base < 0)
		return;
	l->has_done = 1;
	for (int k = 0; k < 64; ++k)
		if (log_bit(z, log, base + k))
			l->done[k >> 3] |= (u8)(1 << (k & 7));
}

static struct line g_line_was[LINES];
static u32 g_word_was;
/* each mapped quest when the logs were last read: 1 under way, 2 done */
static u8 *g_quest_was;

/* the logs, when they have stopped coming: a change since the last read */
static void logs_tick(const struct xi_zone *z)
{
	u32 now = (u32)osGetTime();
	int first = !g_logs_read;

	if (z->logs != g_logs_were) {
		g_logs_were = z->logs;
		g_logs_at = now;
		return;
	}
	if (!z->logs || g_logs_read == z->logs ||
	    now - g_logs_at < LOGS_SETTLE_MS)
		return;
	g_logs_read = z->logs;
	++g_stamp;
	if (!g_quest_was)
		g_quest_was = calloc(g_nmaps, 1);
	for (u32 i = 0; g_quest_was && i < g_nmaps; ++i) {
		const u8 *r = g_index + i * MAP_ROW;
		const struct chr_area *a;
		const struct chr_entry *e;
		int s;
		u8 now_state;
		struct obs *o;

		if (r[0] != CHR_QUESTS ||
		    !find_area_entry(r[0], r[1], (u16)(r[2] | r[3] << 8), &a,
				     &e))
			continue;
		s = chr_status(z, a, e);
		now_state = s == CHR_DONE ? 2 : s == CHR_NOW ? 1 : 0;
		o = !first && now_state != g_quest_was[i] ? obs_new() : NULL;
		if (o) {
			o->t = T_QUEST;
			o->kind = r[0];
			o->which = r[1];
			o->entry = (u16)(r[2] | r[3] << 8);
			o->flags = (now_state == 1 ? O_CURRENT : 0) |
				   (now_state == 2 ? O_COMPLETED : 0);
			keep(o);
		}
		g_quest_was[i] = now_state;
	}
	for (int w = 0; w < LINES; ++w) {
		struct line l;

		line_read(z, w, &l);
		if (!first && l.has_current && g_line_was[w].has_current &&
		    l.current != g_line_was[w].current) {
			struct obs *o = obs_new();

			if (o) {
				o->t = T_MISSION;
				o->line = (u8)w;
				o->value = (s32)l.current;
				keep(o);
			}
		}
		for (int k = 0; !first && l.has_done && k < 64; ++k) {
			struct obs *o;

			if (!(l.done[k >> 3] >> (k & 7) & 1) ||
			    g_line_was[w].done[k >> 3] >> (k & 7) & 1)
				continue;
			o = obs_new();
			if (o) {
				o->t = T_MISSION;
				o->line = (u8)w;
				o->value = k;
				o->flags = O_COMPLETED;
				keep(o);
			}
		}
		g_line_was[w] = l;
	}
	if (!first && rd32(z->missions + 16) != g_word_was) {
		struct obs *o = obs_new();

		if (o) {
			o->t = T_WORD;
			o->value = (s32)rd32(z->missions + 16);
			keep(o);
		}
	}
	g_word_was = rd32(z->missions + 16);
}

void prog_tick(const struct xi_zone *z)
{
	u32 who = z->login ? z->login->character : 0;

	if (!g_loaded || !who)
		return;
	if (who != g_of) {
		obs_load(who);
		g_ki_based = 0;
		g_logs_read = 0;
		g_items_based = 0;
		free(g_item_base);
		free(g_item_pending);
		g_item_base = g_item_pending = NULL;
	}
	key_items_tick(z);
	items_tick(z);
	logs_tick(z);
}

/* ---------------------------------------------------------------------
 * a mapping, read when an entry is judged
 */
static int find_area_entry(int kind, int which, u16 id,
			   const struct chr_area **pa,
			   const struct chr_entry **pe)
{
	const struct chr_area *a = chr_area(kind, which);

	for (int i = 0; a && i < a->n; ++i)
		if (chr_entry(a, i)->id == id) {
			*pa = a;
			*pe = chr_entry(a, i);
			return 1;
		}
	return 0;
}

static const u8 *matchers(const u8 *p, const u8 *end, u8 *n, struct match **out,
			  struct mapping *m)
{
	if (p >= end)
		return end;
	*n = *p++;
	if (p + (size_t)*n * MATCH_BYTES > end) {
		*n = 0;
		return end;
	}
	*out = (struct match *)malloc((size_t)*n * sizeof(struct match) + 1);
	if (*out)
		memcpy(*out, p, (size_t)*n * MATCH_BYTES);
	else
		*n = 0;
	for (int i = 0; i < *n; ++i) {
		if ((*out)[i].kind == T_MISSION && (*out)[i].line < LINES)
			m->lines |= (u16)(1 << (*out)[i].line);
		if ((*out)[i].kind == T_WORD)
			m->word = 1;
	}
	return p + (size_t)*n * MATCH_BYTES;
}

static void mapping_free(struct mapping *m)
{
	if (!m)
		return;
	free(m->known);
	for (int g = 0; g < m->ngroups && g < GROUPS_MOST; ++g)
		free(m->group[g].start);
	for (int s = 0; s < m->nsteps && s < STEPS_MOST; ++s) {
		free(m->step[s].done);
		free(m->step[s].reach);
	}
	free(m->blob);
	free(m);
}

static struct mapping *mapping_read(int kind, int which, u16 id)
{
	u32 lo = 0, hi = g_nmaps, key = (u32)kind << 24 | (u32)which << 16 | id;
	struct mapping *m;
	const u8 *p, *end;
	u32 at = 0, n = 0;

	while (g_index && lo < hi) {
		u32 mid = (lo + hi) / 2;
		const u8 *r = g_index + mid * MAP_ROW;
		u32 k = (u32)r[0] << 24 | (u32)r[1] << 16 | (r[2] | r[3] << 8);

		if (k == key) {
			memcpy(&at, r + 4, 4);
			memcpy(&n, r + 8, 4);
			break;
		}
		if (k < key)
			lo = mid + 1;
		else
			hi = mid;
	}
	if (!n)
		return NULL;
	m = calloc(1, sizeof(*m));
	if (m)
		m->blob = malloc(n);
	if (!m || !m->blob) {
		free(m);
		return NULL;
	}
	io_lock();
	if (io_idle_read(&g_steps, at, m->blob, n) != n) {
		io_unlock();
		mapping_free(m);
		return NULL;
	}
	io_unlock();
	p = m->blob;
	end = p + n;
	m->nsteps = p[0] < STEPS_MOST ? p[0] : STEPS_MOST;
	m->ngroups = p[1] < GROUPS_MOST ? p[1] : GROUPS_MOST;
	m->completes = (s8)p[2];
	m->repeatable = p[3];
	p += 5;
	p = matchers(p, end, &m->nknown, &m->known, m);
	for (int g = 0; g < m->ngroups && p < end; ++g) {
		m->group[g].silent_until = (s8)*p++;
		p = matchers(p, end, &m->group[g].nstart, &m->group[g].start,
			     m);
	}
	if (p + 1 <= end) {
		m->nrestart = *p++;
		m->restart = p;
		p += m->nrestart;
	}
	if (p + 1 <= end) {
		m->nskip = *p++;
		m->skip = p;
		p += m->nskip;
	}
	for (int s = 0; s < m->nsteps && p + 13 <= end; ++s) {
		struct step *t = &m->step[s];

		t->kind = p[0];
		t->with = (s8)p[1];
		t->group = p[2] < GROUPS_MOST ? p[2] : 0;
		memcpy(&t->line, p + 3, 2);
		memcpy(&t->count_item, p + 5, 2);
		memcpy(&t->count_need, p + 7, 2);
		memcpy(&t->text, p + 9, 4);
		p += 13;
		t->nimplies = *p++;
		t->implies = p;
		p += t->nimplies;
		p = matchers(p, end, &t->ndone, &t->done, m);
		p = matchers(p, end, &t->nreach, &t->reach, m);
	}
	return m;
}

/* ---------------------------------------------------------------------
 * the engine (progress_engine.lua's evaluate)
 */
#define C_NONE 0
#define C_OBSERVED 1
#define C_INFERRED 2

static int tri_ok(const struct match *m, int at, int value)
{
	int want = m->tris >> at & 3;

	return !want || (want == 2) == !!value;
}

/* matcher m against observation o: C_NONE, C_OBSERVED or C_INFERRED */
static int match(const struct match *m, const struct obs *o)
{
	int conf = m->flags & M_INFERRED ? C_INFERRED : C_OBSERVED;

	if (m->kind != o->t)
		return C_NONE;
	if ((m->zone != 0xFFFF && m->zone != o->zone) ||
	    (m->event != 0xFFFF && m->event != o->event) ||
	    (m->id != 0xFFFFFFFFu && m->id != o->id) ||
	    (m->line != 0xFF && m->line != o->line))
		return C_NONE;
	switch (o->t) {
	case T_EVENT:
		for (int i = 0; i < 8; ++i)
			if (m->pmask >> i & 1 && o->p[i] != m->p[i])
				return C_NONE;
		break;
	case T_KI:
		if (!tri_ok(m, TRI_GAINED, o->flags & O_GAINED))
			return C_NONE;
		break;
	case T_KI_HAVE:
		if (!tri_ok(m, TRI_HAVE, o->flags & O_HAVE))
			return C_NONE;
		break;
	case T_ITEM:
		if ((m->item & 1 && o->value <= 0) ||
		    (m->item & 2 && o->value >= 0))
			return C_NONE;
		break;
	case T_ITEM_HAVE:
		if (o->value < (m->flags & M_MIN ? m->min : 1))
			return C_NONE;
		break;
	case T_CHAT:
		if (!o->text || !pattern_find(o->text, text_at(m->pattern)))
			return C_NONE;
		break;
	case T_QUEST:
		if (!tri_ok(m, TRI_CURRENT, o->flags & O_CURRENT) ||
		    !tri_ok(m, TRI_COMPLETED, o->flags & O_COMPLETED))
			return C_NONE;
		break;
	case T_MISSION:
	case T_WORD: {
		s32 v;

		/* a word matcher with no nibble names none of it */
		if (o->t == T_WORD && m->nib == 0xFF)
			break;
		v = o->t == T_WORD ? (s32)((u32)o->value >> (4 * m->nib) & 15) :
				     o->value;
		if (o->t == T_MISSION &&
		    !tri_ok(m, TRI_COMPLETED, o->flags & O_COMPLETED))
			return C_NONE;
		if ((m->flags & M_EQ && v != m->eq) ||
		    (m->flags & M_MIN && v < m->min))
			return C_NONE;
		if (m->flags & M_MAX && v > m->max)
			return C_INFERRED;
		break;
	}
	}
	return conf;
}

static int any(const struct match *list, int n, const struct obs *o,
	       const struct match **which)
{
	int best = C_NONE;

	for (int i = 0; i < n; ++i) {
		int c = match(&list[i], o);

		if (c == C_OBSERVED) {
			if (which)
				*which = &list[i];
			return c;
		}
		if (c && !best) {
			best = c;
			if (which)
				*which = &list[i];
		}
	}
	return best;
}

struct judged {
	u8 obs[STEPS_MOST], inf[STEPS_MOST], live[STEPS_MOST],
		reached[STEPS_MOST], state[STEPS_MOST];
	s32 inv_item[STEPS_MOST];
	int known, run, complete;
};

static int done_of(const struct judged *j, int s)
{
	return j->obs[s] || j->inf[s];
}

static void mark(const struct mapping *m, struct judged *j, int s, int c,
		 int live)
{
	if (c == C_OBSERVED)
		j->obs[s] = 1;
	else
		j->inf[s] = 1;
	j->live[s] |= (u8)live;
	for (int k = 0; k < m->step[s].nimplies; ++k) {
		int t = m->step[s].implies[k];

		if (t < m->nsteps && !done_of(j, t))
			mark(m, j, t, C_INFERRED, live);
	}
}

static int may(const struct match *mt, const struct judged *j,
	       const struct obs *o, int retry)
{
	int history = o->t == T_MISSION && o->snap && o->flags & O_COMPLETED &&
		      j->run > 1;

	if (retry && mt->after < 0)
		return 0;
	return (mt->after < 0 || done_of(j, mt->after)) &&
	       (!(mt->flags & M_RUN1) || j->run == 1) && !history;
}

/* one observation against every step: 1 when something moved */
static int scan(const struct mapping *m, struct judged *j, const struct obs *o,
		int retry)
{
	int changed = 0;

	for (int s = 0; s < m->nsteps; ++s) {
		const struct step *t = &m->step[s];

		if (!(retry && done_of(j, s)))
			for (int k = 0; k < t->ndone; ++k) {
				int c = may(&t->done[k], j, o, retry) ?
						match(&t->done[k], o) :
						C_NONE;

				if (c) {
					j->known = 1;
					mark(m, j, s, c, !o->snap);
					changed = 1;
					break;
				}
			}
		if (!(retry && j->reached[s]))
			for (int k = 0; k < t->nreach; ++k)
				if (may(&t->reach[k], j, o, retry) &&
				    match(&t->reach[k], o)) {
					j->known = 1;
					j->reached[s] = 1;
					changed = 1;
					break;
				}
	}
	return changed;
}

/* a restart step seen after a run done: another run, the skipped done */
static void restart(const struct mapping *m, struct judged *j,
		    const struct obs *o)
{
	for (int r = 0; r < m->nrestart; ++r) {
		const struct step *t = &m->step[m->restart[r]];
		const struct match *w = NULL;
		int run = j->run + 1, known = j->known;

		if (!any(t->done, t->ndone, o, &w) || w->flags & M_RUN1)
			continue;
		memset(j->obs, 0, sizeof(j->obs));
		memset(j->inf, 0, sizeof(j->inf));
		memset(j->live, 0, sizeof(j->live));
		memset(j->reached, 0, sizeof(j->reached));
		j->run = run;
		j->known = known;
		for (int k = 0; k < m->nskip; ++k)
			if (m->skip[k] < m->nsteps)
				mark(m, j, m->skip[k], C_INFERRED, 0);
		return;
	}
}

static void evaluate(const struct mapping *m, const struct obs *list, int n,
		     struct judged *j)
{
	u8 gactive[GROUPS_MOST] = { 0 };
	int again, ticked = -1;

	memset(j, 0, sizeof(*j));
	j->run = 1;
	for (int i = 0; i < n; ++i) {
		const struct obs *o = &list[i];

		if (o->t == T_MANUAL) {
			ticked = o->value;
			continue;
		}
		for (int s = 0; s < m->nsteps; ++s)
			if (m->step[s].count_item &&
			    o->id == m->step[s].count_item)
				j->inv_item[s] =
					o->t == T_ITEM ?
						j->inv_item[s] + o->value :
					o->t == T_ITEM_HAVE ? o->value :
							      j->inv_item[s];
		if (any(m->known, m->nknown, o, NULL))
			j->known = 1;
		/*
		 * a repeatable quest: a restart seen after a run done starts
		 * another
		 */
		if (m->repeatable && m->completes >= 0 &&
		    done_of(j, m->completes))
			restart(m, j, o);
		scan(m, j, o, 0);
		for (int g = 0; g < m->ngroups; ++g)
			if (any(m->group[g].start, m->group[g].nstart, o,
				NULL)) {
				j->known = 1;
				gactive[g] = 1;
			}
	}
	/*
	 * ticked by hand: that step and those before it on its route (its
	 * group, and the first group, which all routes share)
	 */
	for (int s = 0; ticked >= 0 && ticked < m->nsteps && s <= ticked; ++s)
		if (m->step[s].group == m->step[ticked].group ||
		    !m->step[s].group)
			mark(m, j, s, C_OBSERVED, 0);
	/* snapshots again, for matchers that wait on another step */
	do {
		again = 0;
		for (int i = 0; i < n; ++i)
			if (list[i].snap && scan(m, j, &list[i], 1))
				again = 1;
	} while (again);
	j->complete = m->completes >= 0 && done_of(j, m->completes);
	/* the states, group by group in page order */
	for (int g = 0; g < m->ngroups; ++g) {
		int last = 0, lastreq = 0, k = 0, active, finished, silent;
		int now_set = 0, passed_silent = 0, lastreq_at = -1;

		for (int s = 0; s < m->nsteps; ++s) {
			const struct step *t = &m->step[s];

			if (t->group != g)
				continue;
			++k;
			if ((done_of(j, s) || j->reached[s]) &&
			    (t->kind == KIND_REQUIRED || t->kind == KIND_POST))
				last = k;
			if (t->kind == KIND_REQUIRED || t->kind == KIND_POST) {
				lastreq = k;
				lastreq_at = s;
			}
		}
		active = last > 0 || gactive[g];
		finished = lastreq > 0 && last == lastreq &&
			   done_of(j, lastreq_at);
		silent = m->group[g].silent_until >= 0;
		k = 0;
		for (int s = 0; s < m->nsteps; ++s) {
			const struct step *t = &m->step[s];
			int st;

			if (t->group != g)
				continue;
			++k;
			if (s == m->group[g].silent_until)
				passed_silent = 1;
			if (j->obs[s]) {
				st = S_DONE_OBSERVED;
			} else if (j->inf[s]) {
				st = S_DONE_INFERRED;
			} else if (t->kind == KIND_NOTE) {
				st = S_NONE;
			} else if (t->kind == KIND_POST && k > last) {
				int c = m->completes;

				if (now_set)
					st = S_NOT_YET;
				else if (c >= 0 && j->live[c] && done_of(j, c))
					st = S_CURRENT, now_set = 1;
				else if (c >= 0 && done_of(j, c))
					st = S_UNKNOWN;
				else
					st = S_NOT_YET;
			} else if (t->kind != KIND_REQUIRED &&
				   t->kind != KIND_POST) {
				st = k < last || finished || !j->known ?
					     S_UNKNOWN :
					     S_NOT_YET;
			} else if (k < last) {
				st = S_DONE_INFERRED;
			} else if (!j->known) {
				st = S_UNKNOWN;
			} else if (active && !now_set) {
				st = S_CURRENT;
				now_set = 1;
			} else if (!active && silent && !passed_silent) {
				st = S_UNKNOWN;
			} else {
				st = S_NOT_YET;
			}
			j->state[s] = (u8)st;
		}
	}
	for (int s = 0; s < m->nsteps; ++s)
		if (m->step[s].kind == KIND_NOTE && m->step[s].with >= 0 &&
		    m->step[s].with < m->nsteps) {
			int w = j->state[(int)m->step[s].with];

			j->state[s] = (u8)(w == S_DONE_OBSERVED ?
						   S_DONE_INFERRED :
						   w);
		}
}

/* ---------------------------------------------------------------------
 * an entry's steps: the observations it is judged on, then shown
 */
static struct obs *snapshot(const struct xi_zone *z, const struct mapping *m,
			    const struct chr_area *a, const struct chr_entry *e,
			    int *n)
{
	int room = g_nobs + 256, k = 0;
	struct obs *list = malloc(sizeof(*list) * room);

	if (!list)
		return NULL;
	for (int i = 0; i < g_nobs; ++i) {
		const struct obs *o = &g_obs[i];

		if (((o->t == T_QUEST || o->t == T_MANUAL) &&
		     (o->kind != a->kind || o->which != a->which ||
		      o->entry != e->id)) ||
		    (o->t == T_MISSION && !(m->lines >> o->line & 1)) ||
		    (o->t == T_WORD && !m->word))
			continue;
		list[k++] = *o;
	}
	/* the key items the mapping names, held or not */
	for (int s = -1; s < m->nsteps; ++s) {
		const struct match *ms = s < 0 ? m->known : m->step[s].done;
		int nm = s < 0 ? m->nknown : m->step[s].ndone;

		for (int i = 0; i < nm && k < room; ++i) {
			u32 id = ms[i].id;

			if (ms[i].kind != T_KI_HAVE || id >= KEY_ITEMS)
				continue;
			memset(&list[k], 0, sizeof(*list));
			list[k].t = T_KI_HAVE;
			list[k].id = id;
			list[k].snap = 1;
			list[k++].flags =
				z->key_items[id / 512][id % 512 >> 3] >>
							(id & 7) &
						1 ?
					O_HAVE :
					0;
		}
	}
	if (a->kind == CHR_QUESTS && k < room) {
		int s = chr_status(z, a, e);

		memset(&list[k], 0, sizeof(*list));
		list[k].t = T_QUEST;
		list[k].snap = 1;
		list[k++].flags = (s == CHR_NOW ? O_CURRENT : 0) |
				  (s == CHR_DONE ? O_COMPLETED : 0);
	}
	for (int w = 0; w < LINES; ++w) {
		struct line l;

		if (!(m->lines >> w & 1))
			continue;
		line_read(z, w, &l);
		if (l.has_current && k < room) {
			memset(&list[k], 0, sizeof(*list));
			list[k].t = T_MISSION;
			list[k].line = (u8)w;
			list[k].value = (s32)l.current;
			list[k++].snap = 1;
		}
		for (int id = 0; l.has_done && id < 64 && k < room; ++id) {
			if (!(l.done[id >> 3] >> (id & 7) & 1))
				continue;
			memset(&list[k], 0, sizeof(*list));
			list[k].t = T_MISSION;
			list[k].line = (u8)w;
			list[k].value = id;
			list[k].flags = O_COMPLETED;
			list[k++].snap = 1;
		}
	}
	if (m->word && k < room) {
		memset(&list[k], 0, sizeof(*list));
		list[k].t = T_WORD;
		list[k].value = (s32)rd32(z->missions + 16);
		list[k++].snap = 1;
	}
	*n = k;
	return list;
}

/* one step as shown, by its state and where it stands in its group */
static int shown_of(const struct step *t, int st, int k, int last, int complete,
		    int *next_set)
{
	if (t->kind == KIND_NOTE)
		return STEP_HIDDEN;
	if (k <= last)
		return STEP_DONE;
	if (complete)
		return t->kind == KIND_REQUIRED || st == S_DONE_OBSERVED ||
				       st == S_DONE_INFERRED ?
			       STEP_DONE :
			       STEP_HIDDEN;
	if (!*next_set &&
	    (st == S_CURRENT || (last > 0 && t->kind == KIND_REQUIRED))) {
		*next_set = 1;
		return STEP_NEXT;
	}
	return STEP_TODO;
}

/*
 * What is shown (progress.lua's fold): done up to the last done step,
 * all done once the entry is (by the engine, or by the log for one that
 * is not repeated), the next once
 */
static void fold(const struct mapping *m, const struct judged *j, int complete,
		 struct prog_step *out, struct prog_sum *sum)
{
	for (int g = 0; g < m->ngroups; ++g) {
		int last = 0, k = 0, next_set = 0;

		for (int s = 0; s < m->nsteps; ++s)
			if (m->step[s].group == g) {
				++k;
				if (j->state[s] == S_DONE_OBSERVED ||
				    j->state[s] == S_DONE_INFERRED)
					last = k;
			}
		k = 0;
		for (int s = 0; s < m->nsteps; ++s) {
			const struct step *t = &m->step[s];
			int shown;
			long have;

			if (t->group != g)
				continue;
			shown = shown_of(t, j->state[s], ++k, last, complete,
					 &next_set);
			out[s].line = t->line;
			out[s].shown = (u8)shown;
			if (shown == STEP_HIDDEN)
				continue;
			++sum->total;
			sum->done += shown == STEP_DONE;
			if (shown != STEP_NEXT || sum->next)
				continue;
			sum->next = text_at(t->text);
			have = j->inv_item[s] < t->count_need ? j->inv_item[s] :
								t->count_need;
			if (t->count_need)
				snprintf(sum->count, sizeof(sum->count),
					 "%ld/%u", have, t->count_need);
		}
	}
}

static struct {
	u8 kind, which;
	u16 id;
	u32 stamp;
	int n;
	struct prog_step step[STEPS_MOST];
	struct prog_sum sum;
} g_cache[CACHE];
static int g_cache_next;

int prog_steps(const struct xi_zone *z, const struct chr_area *a,
	       const struct chr_entry *e, struct prog_step *out, int max,
	       struct prog_sum *sum)
{
	struct mapping *m;
	struct judged j;
	struct obs *list;
	int n = 0, c = -1, complete;

	for (int i = 0; i < CACHE; ++i)
		if (g_cache[i].stamp == g_stamp && g_cache[i].id == e->id &&
		    g_cache[i].kind == a->kind && g_cache[i].which == a->which)
			c = i;
	if (c < 0 && g_loaded) {
		m = mapping_read(a->kind, a->which, e->id);
		if (!m)
			return 0;
		list = snapshot(z, m, a, e, &n);
		evaluate(m, list ? list : g_obs, list ? n : 0, &j);
		free(list);
		c = g_cache_next;
		g_cache_next = (g_cache_next + 1) % CACHE;
		g_cache[c].kind = a->kind;
		g_cache[c].which = a->which;
		g_cache[c].id = e->id;
		g_cache[c].stamp = g_stamp;
		memset(&g_cache[c].sum, 0, sizeof(g_cache[c].sum));
		complete = j.complete ||
			   (!m->repeatable && chr_status(z, a, e) == CHR_DONE);
		fold(m, &j, complete, g_cache[c].step, &g_cache[c].sum);
		g_cache[c].n = m->nsteps;
		mapping_free(m);
	}
	if (c < 0)
		return 0;
	for (int s = 0; out && s < g_cache[c].n && s < max; ++s)
		out[s] = g_cache[c].step[s];
	if (sum)
		*sum = g_cache[c].sum;
	return g_cache[c].n;
}

static void tick_to(const struct chr_area *a, const struct chr_entry *e,
		    int step)
{
	struct obs *o;

	if (!g_loaded || g_of == 0xFFFFFFFFu)
		return;
	o = obs_new();
	if (!o)
		return;
	o->t = T_MANUAL;
	o->kind = (u8)a->kind;
	o->which = (u8)a->which;
	o->entry = e->id;
	o->value = step;
	keep(o);
}

int prog_tick_next(const struct xi_zone *z, const struct chr_area *a,
		   const struct chr_entry *e)
{
	struct prog_step st[STEPS_MOST];
	int n = prog_steps(z, a, e, st, STEPS_MOST, NULL);

	for (int s = 0; s < n && s < STEPS_MOST; ++s)
		if (st[s].shown == STEP_NEXT) {
			tick_to(a, e, s);
			return 1;
		}
	return 0;
}

int prog_untick(const struct chr_area *a, const struct chr_entry *e)
{
	struct mapping *m;
	int ticked = -1, back = -1;

	for (int i = 0; i < g_nobs; ++i)
		if (g_obs[i].t == T_MANUAL && g_obs[i].kind == a->kind &&
		    g_obs[i].which == a->which && g_obs[i].entry == e->id)
			ticked = g_obs[i].value;
	if (ticked < 0)
		return 0;
	m = mapping_read(a->kind, a->which, e->id);
	if (!m)
		return 0;
	for (int s = 0; s < ticked && s < m->nsteps; ++s)
		if (ticked < m->nsteps &&
		    (m->step[s].group == m->step[ticked].group ||
		     !m->step[s].group))
			back = s;
	mapping_free(m);
	tick_to(a, e, back);
	return 1;
}
