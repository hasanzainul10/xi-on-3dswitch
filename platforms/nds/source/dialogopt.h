/* SPDX-License-Identifier: MIT */
/*
 * How dialogue shows, per kind of text, set in Options: its box (a
 * window or a see-through band) and how many seconds before it moves on
 * by itself, 0 for never. Kept in settings.txt as dialog_say_style,
 * dialog_say_auto and so on.
 */
#ifndef XINDS_DIALOGOPT_H
#define XINDS_DIALOGOPT_H

#include <stdbool.h>

enum dialog_type {
	DIALOG_SAY, /* lines said outside events, and system messages */
	DIALOG_EVENT, /* an NPC's event */
	DIALOG_CUTSCENE, /* the words of a cutscene */
	DIALOG_TYPES
};

/* A type's name, as the menu shows it. */
const char *dialogopt_type_name(enum dialog_type type);

/* Whether the type's text goes on a band rather than in a window. */
bool dialogopt_band(enum dialog_type type);
void dialogopt_set_band(enum dialog_type type, bool band);

/* Seconds before the text moves on by itself; 0 is never. */
int dialogopt_auto(enum dialog_type type);
/* Moves the type to the next choice of seconds, and wraps. */
void dialogopt_next_auto(enum dialog_type type);

#endif
