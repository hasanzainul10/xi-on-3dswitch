/* SPDX-License-Identifier: MIT */
/*
 * The keyboard of chat: the 3DS client's full one (3ds/kb.c) over the
 * whole bottom screen, the line being typed above it. chat.c keeps the
 * line.
 */
#ifndef XINDS_KEYS_H
#define XINDS_KEYS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define KEYS_TEXT_MAX 100

/* what keys_input() returns besides a character and '\b' */
enum {
	KEYS_NONE,
	/* a key's look changed: draw again */
	KEYS_REDRAW = 256,
	KEYS_SEND,
	/* the line above was touched, to say it elsewhere */
	KEYS_MODE,
};

/* the letters, with nothing held */
void keys_open(void);
/* the page with the digits */
void keys_digits(void);
/* the buttons pressed, and the touch's place when one is KEY_TOUCH */
int keys_input(uint32_t down, int x, int y);
/*
 * The whole screen: to is who hears the line, hint is shown under a short
 * one
 */
void keys_draw(const char *to, const char *line, const char *hint);
/*
 * Takes over the screen to type a line, starting from text (size bytes).
 * True with the line in text when A or Send ends it, false on B.
 */
bool keys_type(const char *to, char *text, size_t size);

#endif
