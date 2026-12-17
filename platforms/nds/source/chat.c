/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>

#include <nds.h>

#include "../../3ds/chatlog.h"
#include "../../3ds/event.h"
#include "../../3ds/target.h"
#include "camera.h"
#include "chat.h"
#include "crossbar.h"
#include "hud.h"
#include "keys.h"
#include "macro.h"
#include "page.h"
#include "ui_tabs.h"

#define TEXT_MAX KEYS_TEXT_MAX
/* the log's rows and columns, inside its window */
/* the buttons are a box of their own above the chat box */
#define BUTTON_BOX 3
#define LOG_ROWS (TAB_ROWS - BUTTON_BOX - 2)
/* the rows of buttons over the log, and how wide each is */
#define BUTTON_ROW (TAB_Y + 1)
#define BUTTON_ROWS 1
#define BUTTON_COLS 9
#define LOG_COLS (PAGE_COLS - 2)

static bool typing;
/* set while a player's line is logged: it is not a system message */
static bool from_players;
static char text[TEXT_MAX + 1];
static int length;

/* a line said, on the Main log, the chat log and its kind's own log */
void chat_log(u8 kind, const char *line)
{
	u32 c = chat_colour(kind);

	hist_add(0, line, c);
	hist_add(1, line, c);
	if (kind == 4)
		hist_add(2, line, c);
	if (kind == 5 || kind == 27)
		hist_add(3, line, c);
}

/*
 * as chat_log, and the game's own words are put on the top band too,
 * except an event's line that its own box already shows
 */
void chat_line(u8 kind, const char *line)
{
	if (kind == 0 && !from_players && ev_state() != EV_TEXT)
		hud_say("", line);
	chat_log(kind, line);
}

static const char *self_name(const struct xi_zone *z)
{
	return z->self_index < XI_ENTITIES ? z->entity[z->self_index].name :
					     NULL;
}

void chat_poll(struct xi_zone *z)
{
	static u32 seen;
	char line[200];

	if (z->nchats - seen > XI_CHATS)
		seen = z->nchats - XI_CHATS;
	for (; seen < z->nchats; ++seen) {
		const struct xi_chat *c = &z->chat[seen % XI_CHATS];

		chat_text(c, self_name(z), line, sizeof(line));
		from_players = c->name[0];
		chat_line(c->kind, line);
		from_players = false;
		if (c->kind == 3)
			hud_say("Tell", line);
	}
}

bool chat_typing(void)
{
	return typing;
}

void chat_say(struct xi_zone *z, int kind, const char *to, const char *line)
{
	const char *me = z && self_name(z) ? self_name(z) : "Testone";
	char shown[160];

	if (kind == 3) {
		if (z)
			xi_zone_tell(z, to, line);
		snprintf(shown, sizeof(shown), ">>%s : %s", to, line);
		chat_line(3, shown);
		hud_say("Tell", shown);
		return;
	}
	if (z)
		xi_zone_say(z, kind, line);
	/* the server does not send our own lines back */
	own_line(kind, me, line, shown, sizeof(shown));
	from_players = true;
	chat_line((u8)kind, shown);
	from_players = false;
}

static void say(struct xi_zone *z)
{
	int kind = say_kind();

	/* a command runs as a macro's line does */
	if (text[0] == '/') {
		if (z)
			macro_line_now(z, text);
		return;
	}
	chat_say(z, kind, g_tell_to[0] ? g_tell_to : g_tell_name, text);
	if (kind == 3)
		g_tell_to[0] = 0;
}

void chat_close(void)
{
	if (!typing)
		return;
	typing = false;
	/* a tell from a page that was not sent goes no further */
	g_tell_to[0] = 0;
	page_clear(0, 24);
	g_tab_dirty = 1;
}

void chat_open_tell(const char *name)
{
	snprintf(g_tell_to, sizeof(g_tell_to), "%s", name);
	typing = true;
	length = 0;
	text[0] = 0;
	keys_open();
	g_tab_dirty = 1;
}

static void next_mode(int step)
{
	g_tell_to[0] = 0;
	g_chat_mode = (g_chat_mode + step) % CHAT_MODES;
	g_tab_dirty = 1;
}

int chat_button(uint32_t down, int touch_x, int touch_y)
{
	if (typing || !(down & KEY_TOUCH) || tab_shown() != TAB_LOG ||
	    touch_y / 8 < TAB_Y || touch_y / 8 >= TAB_Y + BUTTON_BOX)
		return 0;
	if (touch_x / 8 < 1 + BUTTON_COLS)
		return CHAT_L3;
	if (touch_x / 8 >= PAGE_COLS - 1 - BUTTON_COLS)
		return CHAT_R3;
	if (touch_x / 8 >= (PAGE_COLS - BUTTON_COLS) / 2 &&
	    touch_x / 8 < (PAGE_COLS + BUTTON_COLS) / 2)
		return CHAT_BAR;
	return CHAT_ROW;
}

static void draw_buttons(void)
{
	const uint32_t off = 0xB0B0C0FFu, on = 0xFFD060FFu;

	page_text(BUTTON_ROW, 1, g_target >= 0 ? "[L3 Lock]" : "[L3 Heal]",
		  camera_locked() ? on : off);
	page_text(BUTTON_ROW, (PAGE_COLS - BUTTON_COLS) / 2,
		  crossbar_shown() ? "[Bar On]" : "[Bar Off]",
		  crossbar_shown() ? on : off);
	page_text(BUTTON_ROW, PAGE_COLS - 1 - BUTTON_COLS, "[R3 View]",
		  camera_first() ? on : off);
}

void chat_input(struct xi_zone *z, uint32_t down, int touch_x, int touch_y)
{
	int key;

	if (!typing) {
		if (down & KEY_TOUCH && tab_shown() == TAB_LOG &&
		    touch_y / 8 >= TAB_Y + BUTTON_BOX &&
		    touch_y / 8 < TAB_Y + TAB_ROWS) {
			typing = true;
			length = 0;
			text[0] = 0;
			keys_open();
			g_tab_dirty = 1;
		}
		return;
	}
	if (down & KEY_B) {
		chat_close();
		return;
	}
	if (down & (KEY_L | KEY_R))
		next_mode(down & KEY_R ? 1 : CHAT_MODES - 1);
	key = keys_input(down, touch_x, touch_y);
	if (key == KEYS_SEND) {
		if (length)
			say(z);
		chat_close();
	} else if (key == KEYS_MODE) {
		next_mode(1);
	} else if (key == '\b') {
		if (length)
			text[--length] = 0;
		g_tab_dirty = 1;
	} else if (key == KEYS_REDRAW) {
		g_tab_dirty = 1;
	} else if (key >= ' ' && key < 127 && length < TEXT_MAX) {
		text[length++] = (char)key;
		text[length] = 0;
		g_tab_dirty = 1;
	}
}

/* the last lines of log 0, wrapped to the window */
static void draw_log(void)
{
	char wrapped[LOG_ROWS][LOG_COLS + 1];
	u32 colour[LOG_ROWS];
	int n = 0, k, first;
	u32 back;

	/* newest first, each line's pieces in order, until rows are full */
	for (back = 0; back < HIST && back < g_nhist[0] && n < LOG_ROWS;
	     back++) {
		const struct hist_line *h =
			&g_hist[0][(g_nhist[0] - 1 - back) % HIST];
		char line[sizeof(h->text) + 8];
		int len, pieces, p;

		if (h->count > 1)
			snprintf(line, sizeof(line), "%s x%u", h->text,
				 h->count);
		else
			snprintf(line, sizeof(line), "%s", h->text);
		len = strlen(line);
		pieces = len ? (len + LOG_COLS - 1) / LOG_COLS : 1;
		for (p = pieces - 1; p >= 0 && n < LOG_ROWS; p--, n++) {
			snprintf(wrapped[n], LOG_COLS + 1, "%s",
				 line + p * LOG_COLS);
			colour[n] = h->colour;
		}
	}
	first = TAB_Y + BUTTON_BOX + 1 + LOG_ROWS - n;
	for (k = 0; k < n; k++)
		page_text(first + k, 1, wrapped[n - 1 - k], colour[n - 1 - k]);
}

void chat_draw(void)
{
	if (typing) {
		keys_draw(say_name(say_kind()), text,
			  "L/R or touch here  B closes");
		return;
	}
	page_frame(0, TAB_Y, PAGE_COLS, BUTTON_BOX, false);
	page_frame(0, TAB_Y + BUTTON_BOX, PAGE_COLS, TAB_ROWS - BUTTON_BOX,
		   false);
	if (!g_nhist[0])
		page_text(TAB_Y + BUTTON_BOX + 1, 1,
			  "No messages yet. Touch to chat.", 0x9090A0FFu);
	draw_buttons();
	draw_log();
}
