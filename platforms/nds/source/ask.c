/* SPDX-License-Identifier: MIT */
#include <nds.h>

#include "../../3ds/chatlog.h"
#include "ask.h"
#include "keys.h"
#include "sound.h"
#include "ui_tabs.h"

/* a player's name is the longest thing asked for */
#define ASK_MAX 15

static const char *title;
static char line[ASK_MAX + 1];
static int length;
static bool typing;

void ask_open(const char *what, bool number)
{
	title = what;
	length = 0;
	line[0] = 0;
	typing = true;
	keys_open();
	if (number)
		keys_digits();
	g_tab_dirty = 1;
}

bool ask_typing(void)
{
	return typing;
}

const char *ask_text(void)
{
	return line;
}

void ask_close(void)
{
	if (!typing)
		return;
	typing = false;
	g_tab_dirty = 1;
}

enum ask_result ask_input(uint32_t down, int x, int y)
{
	int key;

	if (down & KEY_B) {
		sound_play(SOUND_CANCEL);
		ask_close();
		return ASK_DROPPED;
	}
	key = down ? keys_input(down, x, y) : KEYS_NONE;
	if (key == KEYS_SEND || down & KEY_A) {
		sound_play(SOUND_CONFIRM);
		ask_close();
		return length ? ASK_SENT : ASK_DROPPED;
	}
	if (key == '\b') {
		if (length)
			line[--length] = 0;
	} else if (key >= ' ' && key < 127 && length < ASK_MAX) {
		line[length++] = (char)key;
		line[length] = 0;
	} else if (key != KEYS_REDRAW) {
		return ASK_TYPING;
	}
	g_tab_dirty = 1;
	return ASK_TYPING;
}

void ask_draw(void)
{
	keys_draw(title, line, "");
}
