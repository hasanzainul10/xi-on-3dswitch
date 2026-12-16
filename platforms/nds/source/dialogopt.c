/* SPDX-License-Identifier: MIT */
/* How dialogue shows (dialogopt.h). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dialogopt.h"
#include "settings.h"

static const char *const type_name[DIALOG_TYPES] = {
	"Messages", "Events", "Cutscenes",
};
static const char *const type_key[DIALOG_TYPES] = {
	"say", "event", "cutscene",
};
static const int steps[] = { 0, 3, 5, 8, 12, 20 };
#define STEPS ((int)(sizeof(steps) / sizeof(steps[0])))
/* messages left by themselves after 8 s, as before; the rest wait */
static const int auto_fallback[DIALOG_TYPES] = { 8, 0, 0 };
static const bool band_fallback[DIALOG_TYPES] = { false, false, true };

static bool read;
static int seconds[DIALOG_TYPES];
static bool band[DIALOG_TYPES];

static void load(void)
{
	char key[32], value[16];
	int t;

	read = true;
	for (t = 0; t < DIALOG_TYPES; t++) {
		snprintf(key, sizeof(key), "dialog_%s_auto", type_key[t]);
		snprintf(value, sizeof(value), "%d", auto_fallback[t]);
		seconds[t] = atoi(settings_get(key, value));
		snprintf(key, sizeof(key), "dialog_%s_style", type_key[t]);
		band[t] = !strcmp(settings_get(key, band_fallback[t] ?
							    "band" :
							    "window"),
				  "band");
	}
}

const char *dialogopt_type_name(enum dialog_type type)
{
	return type_name[type];
}

bool dialogopt_band(enum dialog_type type)
{
	if (!read)
		load();
	return band[type];
}

void dialogopt_set_band(enum dialog_type type, bool on)
{
	char key[32];

	if (!read)
		load();
	band[type] = on;
	snprintf(key, sizeof(key), "dialog_%s_style", type_key[type]);
	settings_set(key, on ? "band" : "window");
}

int dialogopt_auto(enum dialog_type type)
{
	if (!read)
		load();
	return seconds[type];
}

void dialogopt_next_auto(enum dialog_type type)
{
	char key[32], value[16];
	int i;

	if (!read)
		load();
	for (i = 0; i < STEPS && steps[i] != seconds[type]; i++)
		;
	seconds[type] = steps[(i + 1) % STEPS];
	snprintf(key, sizeof(key), "dialog_%s_auto", type_key[type]);
	snprintf(value, sizeof(value), "%d", seconds[type]);
	settings_set(key, value);
}
