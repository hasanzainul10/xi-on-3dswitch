/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>

#include <nds.h>

#include "../../3ds/chatlog.h"
#include "chat.h"
#include "macro.h"
#include "hud.h"
#include "page.h"
#include "ui_tabs.h"

/* where the keyboard goes in the sub screen's VRAM: see page.h */
#define KB_LAYER 1
#define KB_MAP_BASE (PAGE_MAP_BASE + 1)
#define KB_TILE_BASE 1
/* the rows left above the keyboard while it shows */
#define TYPE_ROWS 14
/* the keyboard's 256 x 512 layer: 4 KB of map, more than it loads */
#define KB_MAP_BYTES 4096
#define TEXT_MAX 100

static bool typing;
static char text[TEXT_MAX + 1];
static int length;

static void no_putc(int c)
{
	(void)c;
}

void chat_init(void)
{
	Keyboard *kb;
	u16 *map = (u16 *)BG_MAP_RAM_SUB(KB_MAP_BASE);
	int i;

	/* the rows its map leaves out would show what VRAM held */
	for (i = 0; i < KB_MAP_BYTES / 2; i++)
		map[i] = 0;
	kb = keyboardInit(NULL, KB_LAYER, BgType_Text4bpp, BgSize_T_256x512,
			  KB_MAP_BASE, KB_TILE_BASE, false, true);
	kb->OnKeyPutc = no_putc;
	keyboardHide();
	/*
	 * Its layer holds the other case's keys above its own. A window
	 * shows the layer only where the keyboard is.
	 */
	windowEnableSub(WINDOW_0);
	windowSetBoundsSub(WINDOW_0, 0, TYPE_ROWS * 8, 255, SCREEN_HEIGHT);
	bgWindowEnable(kb->background, WINDOW_0);
	bgWindowDisable(kb->background, WINDOW_OUT);
	bgWindowEnable(page_bg(), WINDOW_0);
	bgWindowEnable(page_bg(), WINDOW_OUT);
}

/* a line said, on the Main log, the chat log and its kind's own log */
void chat_line(u8 kind, const char *line)
{
	u32 c = chat_colour(kind);

	hist_add(0, line, c);
	hist_add(1, line, c);
	if (kind == 4)
		hist_add(2, line, c);
	if (kind == 5 || kind == 27)
		hist_add(3, line, c);
	hud_log(line, c);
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
		chat_line(c->kind, line);
	}
}

int chat_rows(void)
{
	return typing ? TYPE_ROWS : 24;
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
		return;
	}
	if (z)
		xi_zone_say(z, kind, line);
	/* the server does not send our own lines back */
	own_line(kind, me, line, shown, sizeof(shown));
	chat_line((u8)kind, shown);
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

static void close_keyboard(void)
{
	typing = false;
	keyboardHide();
	g_tab_dirty = 1;
}

void chat_input(struct xi_zone *z, uint32_t down, int touch_y)
{
	int key;

	if (!typing) {
		if (down & KEY_TOUCH && tab_shown() == TAB_LOG &&
		    touch_y / 8 >= TAB_Y && touch_y / 8 < TAB_Y + TAB_ROWS) {
			typing = true;
			tab_show(TAB_LOG);
			length = 0;
			text[0] = 0;
			keyboardShow();
			g_tab_dirty = 1;
		}
		return;
	}
	if (down & KEY_B) {
		close_keyboard();
		return;
	}
	if (down & (KEY_L | KEY_R)) {
		int step = down & KEY_R ? 1 : CHAT_MODES - 1;

		g_chat_mode = (g_chat_mode + step) % CHAT_MODES;
		g_tab_dirty = 1;
	}
	key = keyboardUpdate();
	if (key == DVK_ENTER) {
		if (length)
			say(z);
		close_keyboard();
	} else if (key == DVK_BACKSPACE) {
		if (length)
			text[--length] = 0;
		g_tab_dirty = 1;
	} else if (key >= ' ' && key < 127 && length < TEXT_MAX) {
		text[length++] = (char)key;
		text[length] = 0;
		g_tab_dirty = 1;
	}
}

/* the last rows lines of log 0, wrapped to the screen, from row top */
static void draw_log(int top, int rows)
{
	char wrapped[2 * TAB_ROWS][PAGE_COLS + 1];
	u32 colour[2 * TAB_ROWS];
	int n = 0, k, first;
	u32 back;

	/* newest first, each line's pieces in order, until rows are full */
	for (back = 0; back < HIST && back < g_nhist[0] && n < rows; back++) {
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
		pieces = len ? (len + PAGE_COLS - 1) / PAGE_COLS : 1;
		for (p = pieces - 1; p >= 0 && n < rows; p--, n++) {
			snprintf(wrapped[n], PAGE_COLS + 1, "%s",
				 line + p * PAGE_COLS);
			colour[n] = h->colour;
		}
	}
	first = top + rows - n;
	for (k = 0; k < n; k++)
		page_text(first + k, 0, wrapped[n - 1 - k], colour[n - 1 - k],
			  false);
}

void chat_draw(void)
{
	char line[PAGE_COLS + 1];
	const char *shown;
	int len;

	if (!typing) {
		if (!g_nhist[0])
			page_text(TAB_Y, 1, "No messages yet. Touch to chat.",
				  0x9090A0FFu, false);
		draw_log(TAB_Y, TAB_ROWS);
		return;
	}
	draw_log(TAB_Y, TYPE_ROWS - 2 - TAB_Y);
	snprintf(line, sizeof(line), "To %s  L/R  B quits",
		 say_name(say_kind()));
	page_text(TYPE_ROWS - 2, 0, line, 0xFFD870FFu, false);
	/* the end of a long line, with the cursor */
	len = strlen(text);
	shown = len > PAGE_COLS - 2 ? text + len - (PAGE_COLS - 2) : text;
	snprintf(line, sizeof(line), "%.*s_", PAGE_COLS - 2, shown);
	page_text(TYPE_ROWS - 1, 0, line, 0xFFFFFFFFu, true);
}
