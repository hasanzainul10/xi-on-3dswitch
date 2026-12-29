/*
 * The cross hotbar's slots, presets and macros, kept in one file of
 * name=value lines: "preset=" starts a preset, its "job=" and "slot="
 * lines follow; "macro=" starts a macro, its "line=" lines follow.
 */
#include "hotbar.h"

#include <3ds.h>
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "iolock.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static const char *const kind_word[HB_KINDS] = {
	"", "magic", "ability", "pet", "skill", "item", "macro",
};

static void copy(char *to, size_t size, const char *s)
{
	snprintf(to, size, "%.*s", (int)size - 1, s);
}

static void preset_empty(struct hb_preset *p, const char *name)
{
	memset(p, 0, sizeof(*p));
	copy(p->name, sizeof(p->name), name);
}

/* line_at: the next line of the macro being read */
static void read_line(struct hotbar *h, char *line, int *line_at)
{
	char *v = strchr(line, '=');
	struct hb_preset *p = h->npresets ? &h->preset[h->npresets - 1] : NULL;
	struct hb_macro *m = h->nmacros ? &h->macro[h->nmacros - 1] : NULL;
	int layer, slot, id;
	char kind[16];

	if (!v)
		return;
	*v++ = 0;
	if (!strcmp(line, "current")) {
		h->current = atoi(v);
	} else if (!strcmp(line, "preset") && h->npresets < HB_PRESETS) {
		preset_empty(&h->preset[h->npresets++], v);
	} else if (!strcmp(line, "job") && p) {
		p->job = (uint8_t)atoi(v);
	} else if (!strcmp(line, "slot") && p &&
		   sscanf(v, "%d,%d,%15[a-z],%d", &layer, &slot, kind, &id) ==
			   4 &&
		   layer >= 0 && layer < HB_LAYERS && slot >= 0 &&
		   slot < HB_SLOTS) {
		for (int k = 1; k < HB_KINDS; ++k)
			if (!strcmp(kind, kind_word[k])) {
				p->slot[layer][slot].kind = (uint8_t)k;
				p->slot[layer][slot].id = (uint16_t)id;
			}
	} else if (!strcmp(line, "macro") && h->nmacros < HB_MACROS) {
		memset(&h->macro[h->nmacros], 0, sizeof(*m));
		copy(h->macro[h->nmacros++].name, HB_NAME, v);
		*line_at = 0;
	} else if (!strcmp(line, "icon") && m) {
		m->icon = (uint8_t)atoi(v);
	} else if (!strcmp(line, "line") && m && *line_at < HB_LINES) {
		copy(m->line[(*line_at)++], HB_LINE, v);
	}
}

int hb_load(struct hotbar *h, const char *path)
{
	FILE *f = io_fopen(path, "r");
	char line[HB_LINE + 16], part[128];
	int line_at = 0, there = 1;

	if (!f && errno == ENOENT) {
		/* a save cut short between its remove and its rename */
		snprintf(part, sizeof(part), "%s.new", path);
		f = io_fopen(part, "r");
		there = f || errno != ENOENT;
	}
	memset(h, 0, sizeof(*h));
	while (f && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		read_line(h, line, &line_at);
	}
	if (f)
		fclose(f);
	if (!h->npresets)
		preset_empty(&h->preset[h->npresets++], "Hotbar 1");
	if (h->current < 0 || h->current >= h->npresets)
		h->current = 0;
	return f ? 1 : there ? -1 : 0;
}

int hb_save(const struct hotbar *h, const char *path)
{
	char part[128];
	FILE *f;
	int bad;

	snprintf(part, sizeof(part), "%s.new", path);
	f = io_fopen(part, "w");
	if (!f)
		return 0;
	fprintf(f, "current=%d\n", h->current);
	for (int k = 0; k < h->npresets; ++k) {
		const struct hb_preset *p = &h->preset[k];

		fprintf(f, "preset=%s\njob=%u\n", p->name, p->job);
		for (int l = 0; l < HB_LAYERS; ++l)
			for (int s = 0; s < HB_SLOTS; ++s)
				if (p->slot[l][s].kind)
					fprintf(f, "slot=%d,%d,%s,%u\n", l, s,
						kind_word[p->slot[l][s].kind],
						p->slot[l][s].id);
	}
	for (int k = 0; k < h->nmacros; ++k) {
		fprintf(f, "macro=%s\n", h->macro[k].name);
		if (h->macro[k].icon)
			fprintf(f, "icon=%u\n", h->macro[k].icon);
		/* empty lines too: each line is read back to its own place */
		for (int i = 0; i < HB_LINES; ++i)
			fprintf(f, "line=%s\n", h->macro[k].line[i]);
	}
	bad = ferror(f);
	if (fclose(f) || bad) {
		remove(part);
		return 0;
	}
	/* the card's rename does not replace a file */
	remove(path);
	return !rename(part, path);
}

struct hb_slot *hb_slot(struct hotbar *h, int layer, int slot)
{
	return &h->preset[h->current].slot[layer][slot];
}

int hb_preset_copy(struct hotbar *h, const char *name)
{
	struct hb_preset *p;

	if (h->npresets >= HB_PRESETS)
		return -1;
	p = &h->preset[h->npresets];
	*p = h->preset[h->current];
	copy(p->name, sizeof(p->name), name);
	h->current = h->npresets++;
	return h->current;
}

void hb_preset_delete(struct hotbar *h, int k)
{
	if (h->npresets <= 1 || k < 0 || k >= h->npresets)
		return;
	memmove(&h->preset[k], &h->preset[k + 1],
		(size_t)(h->npresets - k - 1) * sizeof(h->preset[0]));
	--h->npresets;
	if (h->current > k || h->current >= h->npresets)
		--h->current;
	if (h->current < 0)
		h->current = 0;
}

int hb_macro_new(struct hotbar *h, const char *name)
{
	if (h->nmacros >= HB_MACROS)
		return -1;
	memset(&h->macro[h->nmacros], 0, sizeof(h->macro[0]));
	copy(h->macro[h->nmacros].name, HB_NAME, name);
	return h->nmacros++;
}

void hb_macro_delete(struct hotbar *h, int k)
{
	if (k < 0 || k >= h->nmacros)
		return;
	memmove(&h->macro[k], &h->macro[k + 1],
		(size_t)(h->nmacros - k - 1) * sizeof(h->macro[0]));
	--h->nmacros;
	for (int p = 0; p < h->npresets; ++p)
		for (int l = 0; l < HB_LAYERS; ++l)
			for (int s = 0; s < HB_SLOTS; ++s) {
				struct hb_slot *t = &h->preset[p].slot[l][s];

				if (t->kind != HB_MACRO || t->id < k)
					continue;
				if (t->id == k)
					t->kind = HB_EMPTY;
				else
					--t->id;
			}
}

static int same_macro(const struct hb_macro *a, const struct hb_macro *b)
{
	for (int i = 0; i < HB_LINES; ++i)
		if (strcmp(a->line[i], b->line[i]))
			return 0;
	return !strcmp(a->name, b->name);
}

static int same_slots(const struct hb_preset *a, const struct hb_preset *b)
{
	for (int l = 0; l < HB_LAYERS; ++l)
		for (int s = 0; s < HB_SLOTS; ++s)
			if (a->slot[l][s].kind != b->slot[l][s].kind ||
			    (a->slot[l][s].kind &&
			     a->slot[l][s].id != b->slot[l][s].id))
				return 0;
	return 1;
}

int hb_merge(struct hotbar *to, const struct hotbar *from)
{
	static const struct hb_preset none;
	int at[HB_MACROS], left = 0;

	for (int k = 0; k < from->nmacros; ++k) {
		int i = 0;

		while (i < to->nmacros &&
		       !same_macro(&to->macro[i], &from->macro[k]))
			++i;
		if (i >= HB_MACROS) {
			at[k] = -1;
			++left;
			continue;
		}
		if (i == to->nmacros)
			to->macro[to->nmacros++] = from->macro[k];
		at[k] = i;
	}
	for (int k = 0; k < from->npresets; ++k) {
		struct hb_preset p = from->preset[k];
		int i = 0;

		for (int l = 0; l < HB_LAYERS; ++l)
			for (int s = 0; s < HB_SLOTS; ++s) {
				struct hb_slot *t = &p.slot[l][s];

				if (t->kind != HB_MACRO)
					continue;
				if (t->id < from->nmacros && at[t->id] >= 0)
					t->id = (uint16_t)at[t->id];
				else
					t->kind = HB_EMPTY;
			}
		if (same_slots(&p, &none))
			continue;
		while (i < to->npresets &&
		       (strcmp(to->preset[i].name, p.name) ||
			!same_slots(&to->preset[i], &p)))
			++i;
		if (i < to->npresets)
			continue;
		if (to->npresets < HB_PRESETS)
			to->preset[to->npresets++] = p;
		else
			++left;
	}
	return left;
}

int hb_lib_load(const char *path, struct hb_lib *out, int most)
{
	FILE *f = fopen(path, "r");
	char line[320], *v;
	int n = 0, at = 0;

	while (f && fgets(line, sizeof(line), f)) {
		struct hb_lib *l = n ? &out[n - 1] : NULL;

		line[strcspn(line, "\r\n")] = 0;
		v = strchr(line, '=');
		if (!v)
			continue;
		*v++ = 0;
		if (!strcmp(line, "job") && n < most) {
			memset(&out[n], 0, sizeof(out[0]));
			out[n++].job = (uint8_t)atoi(v);
			at = 0;
		} else if (l && !strcmp(line, "title")) {
			copy(l->title, sizeof(l->title), v);
		} else if (l && !strcmp(line, "desc")) {
			copy(l->desc, sizeof(l->desc), v);
		} else if (l && !strcmp(line, "line") && at < HB_LINES) {
			copy(l->line[at++], HB_LINE, v);
		}
	}
	if (f)
		fclose(f);
	return n;
}

int hb_macro_has_lib(const struct hotbar *h, const struct hb_lib *l)
{
	char name[HB_NAME];

	copy(name, sizeof(name), l->title);
	for (int k = 0; k < h->nmacros; ++k)
		if (!strcmp(h->macro[k].name, name) &&
		    !strcmp(h->macro[k].line[0], l->line[0]))
			return k;
	return -1;
}

int hb_macro_from_lib(struct hotbar *h, const struct hb_lib *l)
{
	int k = hb_macro_has_lib(h, l);

	if (k >= 0)
		return k;
	k = hb_macro_new(h, l->title);
	if (k < 0)
		return -1;
	h->macro[k].icon = (uint8_t)(l->job + 1);
	for (int i = 0; i < HB_LINES; ++i)
		copy(h->macro[k].line[i], HB_LINE, l->line[i]);
	return k;
}

static const uint32_t slot_key[HB_SLOTS] = {
	KEY_DUP, KEY_DRIGHT, KEY_DDOWN, KEY_DLEFT, KEY_X, KEY_A, KEY_B, KEY_Y,
};

int hb_button_slot(uint32_t down)
{
	for (int s = 0; s < HB_SLOTS; ++s)
		if (down & slot_key[s])
			return s;
	return -1;
}

const char *hb_button_name(int slot)
{
	static const char *const name[HB_SLOTS] = {
		"Up", "Right", "Down", "Left", "X", "A", "B", "Y",
	};

	return slot >= 0 && slot < HB_SLOTS ? name[slot] : "";
}

const char *hb_layer_name(int layer)
{
	static const char *const name[HB_LAYERS] = { "ZL",   "ZR", "ZLx2",
						     "ZRx2", "R",  "Rx2" };

	return layer >= 0 && layer < HB_LAYERS ? name[layer] : "";
}

/*
 * A trigger let go after a button was used with it was not a tap, so a
 * quick ZL+A, ZL+B does not take the doubled layer.
 */
int hb_layer(uint32_t held, uint32_t down, uint64_t now, int r_ok)
{
	static const uint32_t key[3] = { KEY_ZL, KEY_ZR, KEY_R };
	static uint64_t let_go[3];
	static int twice[3], used[3], last = -1;
	static uint32_t was;
	int t;

	if (!r_ok) {
		held &= ~(uint32_t)KEY_R;
		down &= ~(uint32_t)KEY_R;
	}
	for (t = 0; t < 3; ++t) {
		if (down & key[t]) {
			twice[t] = let_go[t] && now - let_go[t] < HB_TWICE_MS;
			used[t] = 0;
			last = t;
		}
		if (held & key[t] && hb_button_slot(down) >= 0)
			used[t] = 1;
		if (was & key[t] && !(held & key[t]))
			let_go[t] = used[t] || twice[t] ? 0 : now;
	}
	was = held;
	t = last >= 0 && held & key[last] ? last :
	    held & KEY_ZL		  ? 0 :
	    held & KEY_ZR		  ? 1 :
	    held & KEY_R		  ? 2 :
					    -1;
	if (t == 2)
		return twice[t] ? 5 : 4;
	return t < 0 ? -1 : t + (twice[t] ? 2 : 0);
}

static char *trim(char *s)
{
	char *e;

	while (isspace((unsigned char)*s))
		++s;
	e = s + strlen(s);
	while (e > s && isspace((unsigned char)e[-1]))
		*--e = 0;
	return s;
}

static uint32_t seconds_ms(const char *s)
{
	double v = strtod(s, NULL);

	return v <= 0 ? 0 : v >= 60 ? 60000 : (uint32_t)(v * 1000);
}

/* "<wait N>" anywhere in s: its milliseconds, and s cut short there */
static uint32_t take_wait(char *s)
{
	for (char *p = s; *p; ++p)
		if (!strncasecmp(p, "<wait", 5)) {
			uint32_t ms = seconds_ms(p + 5);

			*p = 0;
			return ms;
		}
	return 0;
}

/* "<t>" in s, lowercased into to; "" with none */
static void take_target(const char *s, char *to, size_t size)
{
	const char *a = strchr(s, '<'), *b = a ? strchr(a, '>') : NULL;
	size_t n = 0;

	to[0] = 0;
	if (!a || !b)
		return;
	for (++a; a < b && n + 1 < size; ++a)
		to[n++] = (char)tolower((unsigned char)*a);
	to[n] = 0;
}

/* an action's name: up to its target, its quotes taken off */
static void take_name(char *s, char *to, size_t size)
{
	char *lt = strchr(s, '<');

	if (lt)
		*lt = 0;
	s = trim(s);
	if (*s == '"') {
		char *q = strchr(++s, '"');

		if (q)
			*q = 0;
	}
	copy(to, size, trim(s));
}

static const struct {
	const char *word;
	int verb, chat;
} g_command[] = {
	{ "ma", HB_CAST, 0 },
	{ "magic", HB_CAST, 0 },
	{ "nin", HB_CAST, 0 },
	{ "ninjutsu", HB_CAST, 0 },
	{ "so", HB_CAST, 0 },
	{ "song", HB_CAST, 0 },
	{ "sing", HB_CAST, 0 },
	{ "ja", HB_JA, 0 },
	{ "jobability", HB_JA, 0 },
	{ "pet", HB_PETV, 0 },
	{ "ws", HB_WS, 0 },
	{ "weaponskill", HB_WS, 0 },
	{ "item", HB_USE, 0 },
	{ "a", HB_ATTACK, 0 },
	{ "attack", HB_ATTACK, 0 },
	{ "ta", HB_TARGET, 0 },
	{ "target", HB_TARGET, 0 },
	{ "wait", HB_WAIT, 0 },
	{ "echo", HB_ECHO, 0 },
	{ "s", HB_SAY, 0 },
	{ "say", HB_SAY, 0 },
	{ "sh", HB_SAY, 1 },
	{ "shout", HB_SAY, 1 },
	{ "t", HB_SAY, 3 },
	{ "tell", HB_SAY, 3 },
	{ "p", HB_SAY, 4 },
	{ "party", HB_SAY, 4 },
	{ "l", HB_SAY, 5 },
	{ "linkshell", HB_SAY, 5 },
	{ "l2", HB_SAY, 27 },
	{ "linkshell2", HB_SAY, 27 },
	{ "equip", HB_EQUIP, 0 },
	{ "recast", HB_RECAST, 0 },
	{ "check", HB_CHECK, 0 },
	{ "c", HB_CHECK, 0 },
	{ "follow", HB_FOLLOW, 0 },
	{ "assist", HB_ASSIST, 0 },
	{ "as", HB_ASSIST, 0 },
	{ "macro", HB_BOOK, 0 },
	{ "yell", HB_SAY, 26 },
	{ "heal", HB_HEAL, 0 },
	{ "lockon", HB_LOCKON, 0 },
	{ "attackoff", HB_ATTACKOFF, 0 },
	{ "ra", HB_RANGED, 0 },
	{ "range", HB_RANGED, 0 },
	{ "shoot", HB_RANGED, 0 },
	{ "throw", HB_RANGED, 0 },
	{ "fish", HB_FISH, 0 },
	{ "lsmes", HB_LSMES, 0 },
	{ "sea", HB_SEARCH, 0 },
	{ "blacklist", HB_BLACKLIST, 0 },
	{ "bl", HB_BLACKLIST, 0 },
	{ "search", HB_SEARCH, 0 },
	{ "linkshellmes", HB_LSMES, 0 },
	{ "map", HB_MAP, 0 },
	{ "mount", HB_MOUNT, 0 },
	{ "dismount", HB_DISMOUNT, 0 },
	{ "dig", HB_DIG, 0 },
	{ "sitchair", HB_SITCHAIR, 0 },
	{ "targetnpc", HB_NEAREST, 0 },
	{ "targetbnpc", HB_NEAREST, 0 },
	{ "targetpc", HB_NEAREST, 1 },
	/* the emotes: in place of a chat kind, the emote's number */
	{ "point", HB_EMOTE, 0 },
	{ "bow", HB_EMOTE, 1 },
	{ "salute", HB_EMOTE, 2 },
	{ "kneel", HB_EMOTE, 3 },
	{ "laugh", HB_EMOTE, 4 },
	{ "cry", HB_EMOTE, 5 },
	{ "no", HB_EMOTE, 6 },
	{ "yes", HB_EMOTE, 7 },
	{ "nod", HB_EMOTE, 7 },
	{ "wave", HB_EMOTE, 8 },
	{ "goodbye", HB_EMOTE, 9 },
	{ "farewell", HB_EMOTE, 9 },
	{ "welcome", HB_EMOTE, 10 },
	{ "joy", HB_EMOTE, 11 },
	{ "cheer", HB_EMOTE, 12 },
	{ "clap", HB_EMOTE, 13 },
	{ "praise", HB_EMOTE, 14 },
	{ "smile", HB_EMOTE, 15 },
	{ "poke", HB_EMOTE, 16 },
	{ "slap", HB_EMOTE, 17 },
	{ "stagger", HB_EMOTE, 18 },
	{ "sigh", HB_EMOTE, 19 },
	{ "comfort", HB_EMOTE, 20 },
	{ "surprised", HB_EMOTE, 21 },
	{ "amazed", HB_EMOTE, 22 },
	{ "stare", HB_EMOTE, 23 },
	{ "blush", HB_EMOTE, 24 },
	{ "angry", HB_EMOTE, 25 },
	{ "disgusted", HB_EMOTE, 26 },
	{ "upset", HB_EMOTE, 26 },
	{ "muted", HB_EMOTE, 27 },
	{ "doze", HB_EMOTE, 28 },
	{ "panic", HB_EMOTE, 29 },
	{ "grin", HB_EMOTE, 30 },
	{ "dance", HB_EMOTE, 31 },
	{ "think", HB_EMOTE, 32 },
	{ "fume", HB_EMOTE, 33 },
	{ "doubt", HB_EMOTE, 34 },
	{ "sulk", HB_EMOTE, 35 },
	{ "psych", HB_EMOTE, 36 },
	{ "huh", HB_EMOTE, 37 },
	{ "shocked", HB_EMOTE, 38 },
	{ "hurray", HB_EMOTE, 43 },
	{ "toss", HB_EMOTE, 44 },
	{ "dance1", HB_EMOTE, 65 },
	{ "dance2", HB_EMOTE, 66 },
	{ "dance3", HB_EMOTE, 67 },
	{ "dance4", HB_EMOTE, 68 },
};

/*
 * A line with no "/" is said as R's keyboard would say it: chat -1 asks
 * the caller for the mode its tab is in.
 */
void hb_parse(const char *line, struct hb_cmd *c)
{
	char buf[HB_LINE], word[16], *s, *rest;
	size_t n = 0;

	memset(c, 0, sizeof(*c));
	copy(buf, sizeof(buf), line);
	c->ms = take_wait(buf);
	s = trim(buf);
	if (!*s) {
		c->verb = c->ms ? HB_WAIT : HB_NONE;
		return;
	}
	if (*s != '/') {
		c->verb = HB_SAY;
		c->chat = -1;
		copy(c->what, sizeof(c->what), s);
		return;
	}
	for (++s; *s && !isspace((unsigned char)*s) && n + 1 < sizeof(word);
	     ++s)
		word[n++] = (char)tolower((unsigned char)*s);
	word[n] = 0;
	rest = trim(s);
	c->verb = HB_BAD;
	copy(c->what, sizeof(c->what), word);
	for (size_t k = 0; k < ARRAY_SIZE(g_command); ++k)
		if (!strcmp(word, g_command[k].word)) {
			c->verb = g_command[k].verb;
			c->chat = g_command[k].chat;
		}
	switch (c->verb) {
	case HB_BAD:
		return;
	case HB_WAIT:
		c->ms = seconds_ms(rest);
		return;
	case HB_ECHO:
	case HB_LSMES:
	case HB_SEARCH:
	case HB_BLACKLIST:
		copy(c->what, sizeof(c->what), rest);
		return;
	case HB_SAY:
		if (c->chat == 3) {
			n = strcspn(rest, " \t");
			snprintf(c->tell_to, sizeof(c->tell_to), "%.*s", (int)n,
				 rest);
			rest = trim(rest + n);
		}
		copy(c->what, sizeof(c->what), rest);
		return;
	case HB_EMOTE:
		c->number = c->chat;
		c->chat = 0;
		take_target(rest, c->target, sizeof(c->target));
		c->what[0] = 0;
		return;
	case HB_HEAL:
	case HB_LOCKON:
		c->number = !strncmp(rest, "on", 2)  ? 1 :
			    !strncmp(rest, "off", 3) ? 2 :
						       0;
		c->what[0] = 0;
		return;
	case HB_SITCHAIR:
		c->number = !strncmp(rest, "off", 3) ? -1 : atoi(rest);
		c->what[0] = 0;
		return;
	case HB_NEAREST:
		c->number = c->chat;
		c->chat = 0;
		c->what[0] = 0;
		return;
	case HB_ATTACKOFF:
	case HB_MAP:
		c->what[0] = 0;
		return;
	case HB_ATTACK:
	case HB_TARGET:
	case HB_CHECK:
	case HB_FOLLOW:
	case HB_ASSIST:
		take_target(rest, c->target, sizeof(c->target));
		c->what[0] = 0;
		return;
	case HB_EQUIP:
	case HB_BOOK:
		/* the first word: a slot, or "book" or "set" */
		for (n = 0; *rest && !isspace((unsigned char)*rest); ++rest)
			if (n + 1 < sizeof(c->slot))
				c->slot[n++] =
					(char)tolower((unsigned char)*rest);
		c->slot[n] = 0;
		if (c->verb == HB_BOOK) {
			c->number = atoi(rest);
			if (strcmp(c->slot, "book") && strcmp(c->slot, "set"))
				c->verb = HB_BAD;
			return;
		}
		take_name(rest, c->what, sizeof(c->what));
		return;
	default:
		take_target(rest, c->target, sizeof(c->target));
		take_name(rest, c->what, sizeof(c->what));
		return;
	}
}
