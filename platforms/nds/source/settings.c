/* SPDX-License-Identifier: MIT */
/* The settings (settings.h): read once, kept in memory, written whole. */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "data.h"
#include "settings.h"

#define MOST 32
#define KEY 24
#define VALUE 40

static struct {
	char key[KEY], value[VALUE];
} kept[MOST];
static int count;
static bool read;

static void path_of(char *path, size_t size)
{
	snprintf(path, size, "%s/settings.txt", data_dir());
}

static void load(void)
{
	char path[96], line[KEY + VALUE + 8];
	FILE *f;

	read = true;
	path_of(path, sizeof(path));
	f = fopen(path, "r");
	if (!f)
		return;
	while (count < MOST && fgets(line, sizeof(line), f)) {
		char *eq = strchr(line, '=');

		if (!eq)
			continue;
		*eq = 0;
		line[strcspn(line, " \t")] = 0;
		eq[1 + strcspn(eq + 1, "\r\n")] = 0;
		snprintf(kept[count].key, KEY, "%.*s", KEY - 1, line);
		snprintf(kept[count].value, VALUE, "%.*s", VALUE - 1, eq + 1);
		count++;
	}
	fclose(f);
}

const char *settings_get(const char *key, const char *fallback)
{
	int i;

	if (!read)
		load();
	for (i = 0; i < count; i++) {
		if (!strcmp(kept[i].key, key))
			return kept[i].value;
	}
	return fallback;
}

void settings_set(const char *key, const char *value)
{
	char path[96];
	FILE *f;
	int i;

	if (!read)
		load();
	for (i = 0; i < count && strcmp(kept[i].key, key); i++)
		;
	if (i == count) {
		if (count == MOST)
			return;
		snprintf(kept[count++].key, KEY, "%s", key);
	}
	snprintf(kept[i].value, VALUE, "%s", value);
	path_of(path, sizeof(path));
	f = fopen(path, "w");
	if (!f)
		return;
	for (i = 0; i < count; i++)
		fprintf(f, "%s=%s\n", kept[i].key, kept[i].value);
	fclose(f);
}
