#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "../../3ds/chronicle.h"
#include "data.h"
#include "guide.h"

#define ESC 0x1B

/* Adds line, and a newline, to text, which has room for more bytes. */
static void put(char **text, size_t *room, const char *line)
{
	size_t n = strlen(line);

	if (n + 1 >= *room)
		return;
	memcpy(*text, line, n);
	(*text)[n] = '\n';
	(*text)[n + 1] = 0;
	*text += n + 1;
	*room -= n + 1;
}

static void field(char **text, size_t *room, const char *key, const char *value)
{
	char line[320];

	if (!*value)
		return;
	snprintf(line, sizeof(line), "%s: %s", key, value);
	put(text, room, line);
}

/* A walkthrough line: its text without colour codes and tabs. */
static void page_line(char **text, size_t *room, const char *s, size_t n)
{
	char line[320];
	size_t i, out = 0;
	const char *lead = "";

	if (n < 3 || strchr("LZMr", s[0]))
		return;
	if (s[0] == 'b' || s[0] == 'o')
		lead = "- ";
	for (i = 2; i < n && out < sizeof(line) - 4; i++) {
		if (s[i] == ESC) {
			i += i + 1 < n && s[i + 1] == 'I' ? 5 : 1;
			continue;
		}
		line[out++] = s[i] == '\t' ? '|' : s[i];
	}
	line[out] = 0;
	if (out || s[0] == 'h')
		put(text, room, "");
	if (*lead && out) {
		memmove(line + 2, line, out + 1);
		memcpy(line, lead, 2);
	}
	if (out)
		put(text, room, line);
}

static const struct chr_entry *find(bool quest, const char *name,
				    const struct chr_area **area)
{
	int kind = quest ? CHR_QUESTS : CHR_MISSIONS;
	int k, i;

	for (k = 0; k < chr_areas(kind); k++) {
		const struct chr_area *a = chr_area(kind, k);

		for (i = 0; i < a->n; i++) {
			const struct chr_entry *e = chr_entry(a, i);

			if (e && !strcasecmp(chr_text(e->name), name)) {
				*area = a;
				return e;
			}
		}
	}
	return NULL;
}

char *guide_text(bool quest, const char *name)
{
	char path[80], *text, *at, *page;
	const struct chr_area *a = NULL;
	const struct chr_entry *e;
	size_t room, bytes = 0;
	u32 pbytes = 0;
	int i;

	snprintf(path, sizeof(path), "%s/chronicle.bin", data_dir());
	if (!chr_loaded() && !chr_load(path))
		return NULL;
	e = find(quest, name, &a);
	if (!e)
		return NULL;
	snprintf(path, sizeof(path), "%s/chronicle_pages.bin", data_dir());
	page = chr_page(path, a, e, &pbytes);
	room = pbytes * 2 + 4096;
	text = malloc(room);
	if (!text) {
		free(page);
		return NULL;
	}
	at = text;
	*at = 0;
	field(&at, &room, "Code", chr_text(e->code));
	if (page) {
		const char *p;

		for (p = page; *p; p += bytes + (p[bytes] == '\n')) {
			bytes = strcspn(p, "\n");
			page_line(&at, &room, p, bytes);
		}
		free(page);
		return text;
	}
	field(&at, &room, "Start", chr_text(e->npc));
	field(&at, &room, "Zone", chr_text(e->zone));
	field(&at, &room, "Place", chr_text(e->place));
	put(&at, &room, chr_text(e->desc));
	field(&at, &room, "Reward", chr_text(e->reward));
	field(&at, &room, "Fame", chr_text(e->fame));
	field(&at, &room, "Title", chr_text(e->title));
	field(&at, &room, "Before", chr_text(e->before));
	field(&at, &room, "After", chr_text(e->after));
	for (i = 0; i < e->nsteps; i++) {
		char line[320];

		snprintf(line, sizeof(line), "%d. %s", i + 1, chr_step(e, i));
		put(&at, &room, line);
	}
	return text;
}

void guide_close(void)
{
	/* a path that is not there lets go of the file's copy */
	chr_load("");
}
