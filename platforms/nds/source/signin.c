/* SPDX-License-Identifier: MIT */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <nds.h>

#include "keys.h"
#include "net.h"
#include "page.h"
#include "signin.h"
#include "wifi.h"

#define WHITE 0xFFFFFFFFu
#define GREY 0x9090A0FFu
#define GOLD 0xFFD870FFu
#define RED 0xFF7070FFu

/* what the form holds, top to bottom, the order of the D-pad's walk */
enum {
	ITEM_SERVER,
	ITEM_USER,
	ITEM_PASSWORD,
	ITEM_REMEMBER,
	ITEM_SIGNIN,
	ITEM_WIFI,
	ITEM_OFFLINE,
	ITEMS
};

#define FIELD_Y 3
#define FIELD_H 3
#define REMEMBER_Y 13
#define BUTTON_Y 15
#define MESSAGE_Y 17
#define PICK_Y 3
#define PICK_ROWS 9
/* the columns a value has inside its card */
#define VALUE_W 28

static const char *const label[] = { "Server", "User", "Password" };
static const char *const race_name[] = { "Hume M", "Hume F",  "Elvaan M",
					 "Elvaan F", "Taru M", "Taru F",
					 "Mithra", "Galka" };

static int sel;
static bool remember = true;
static char message[160];

static void say(const char *text, ...) __attribute__((format(printf, 1, 2)));

static void say(const char *text, ...)
{
	va_list ap;

	va_start(ap, text);
	vsnprintf(message, sizeof(message), text, ap);
	va_end(ap);
}

static void draw_field(int i)
{
	char shown[VALUE_W + 1];
	size_t size, n;
	char *text = net_field(i, &size);
	int row = FIELD_Y + i * FIELD_H;

	n = strlen(text);
	if (i == ITEM_PASSWORD) {
		memset(shown, '*', n);
		shown[n] = 0;
		text = shown;
	}
	/* the end of a long value is what was just typed */
	if (n > VALUE_W)
		text += n - VALUE_W;
	page_card(1, row, 30, FIELD_H, sel == i);
	page_text(row, 3, label[i], GREY);
	page_text(row + 1, 2, text, WHITE);
}

static void draw_button(int col, int w, const char *text, bool lit)
{
	page_frame(col, BUTTON_Y, w, 1, lit);
	page_text(BUTTON_Y, col + (w - (int)strlen(text)) / 2, text, GOLD);
}

static void draw_form(void)
{
	int i;

	page_clear(0, 24);
	page_text(1, 1, "XI DS: sign in", GOLD);
	for (i = ITEM_SERVER; i <= ITEM_PASSWORD; i++)
		draw_field(i);
	page_frame(1, REMEMBER_Y, 30, 1, sel == ITEM_REMEMBER);
	page_text(REMEMBER_Y, 3,
		  remember ? "[x] Remember on the card" : "[ ] Remember on the card",
		  WHITE);
	draw_button(1, 9, "Sign in", sel == ITEM_SIGNIN);
	draw_button(11, 9, "Wi-Fi", sel == ITEM_WIFI);
	draw_button(21, 9, "Offline", sel == ITEM_OFFLINE);
	page_wrap(MESSAGE_Y, 6, 0, message, RED);
}

static void draw_picks(int top)
{
	int n = net_characters(), i;

	page_clear(0, 24);
	page_text(1, 1, "Who plays?", GOLD);
	for (i = top; i < n && i < top + PICK_ROWS; i++) {
		int race, y = PICK_Y + (i - top) * 2;
		const char *name = net_character(i, &race);

		page_frame(1, y, 30, 1, i == sel);
		page_text(y, 3, name, WHITE);
		if (race >= 1 && race <= 8)
			page_text(y, 21, race_name[race - 1], GREY);
	}
	page_wrap(PICK_Y + PICK_ROWS * 2, 2, 0, message, RED);
}

/* The character to play, or -1 if the player went back to the form */
static int pick(void)
{
	int n = net_characters(), top = 0;
	bool dirty = true;

	sel = 0;
	for (;;) {
		uint32_t down;
		touchPosition touch = { 0 };

		cothread_yield_irq(IRQ_VBLANK);
		scanKeys();
		down = keysDown();
		if (down & KEY_TOUCH)
			touchRead(&touch);
		if (down & KEY_B)
			return -1;
		if (down & KEY_A)
			return sel;
		if (down & KEY_UP && sel > 0)
			sel--, dirty = true;
		if (down & KEY_DOWN && sel + 1 < n)
			sel++, dirty = true;
		if (down & KEY_TOUCH) {
			int row = (touch.py / 8 - PICK_Y) / 2;

			if (touch.py / 8 >= PICK_Y && top + row < n)
				return top + row;
		}
		if (sel < top)
			top = sel;
		if (sel >= top + PICK_ROWS)
			top = sel - PICK_ROWS + 1;
		if (dirty) {
			draw_picks(top);
			dirty = false;
		}
	}
}

/* Signs in and enters with the player's choice of character. */
static bool go(void)
{
	char err[160];
	int who;

	page_clear(0, 24);
	page_text(10, 6, "Connecting...", WHITE);
	if (!wifi_connect(err, sizeof(err)) && !wifi_page()) {
		say("%s", err);
		return false;
	}
	page_clear(0, 24);
	page_text(10, 6, "Signing in...", WHITE);
	if (!net_signin(err, sizeof(err))) {
		say("%s", err);
		return false;
	}
	if (net_characters() == 0) {
		say("This account has no characters");
		return false;
	}
	who = 0;
	if (net_characters() > 1)
		who = pick();
	if (who < 0) {
		message[0] = 0;
		return false;
	}
	page_clear(0, 24);
	page_text(10, 4, "Entering the zone...", WHITE);
	if (!net_enter(who, err, sizeof(err))) {
		say("%s", err);
		return false;
	}
	if (remember)
		net_save();
	return true;
}

/* What the form does for its item i; true once the game is entered. */
static bool use(int i, bool *offline)
{
	size_t size;
	char *text;

	switch (i) {
	case ITEM_SERVER:
	case ITEM_USER:
	case ITEM_PASSWORD:
		text = net_field(i, &size);
		keys_type(label[i], text, size);
		message[0] = 0;
		break;
	case ITEM_REMEMBER:
		remember = !remember;
		break;
	case ITEM_SIGNIN:
		message[0] = 0;
		return go();
	case ITEM_WIFI:
		message[0] = 0;
		wifi_page();
		break;
	default:
		*offline = true;
	}
	return false;
}

/* The item under a touch, or -1 */
static int item_at(int px, int py)
{
	int row = py / 8;

	if (row >= FIELD_Y && row < FIELD_Y + FIELD_H * 3)
		return (row - FIELD_Y) / FIELD_H;
	if (row == REMEMBER_Y)
		return ITEM_REMEMBER;
	if (row >= BUTTON_Y - 1 && row <= BUTTON_Y + 1)
		return px < 80 ? ITEM_SIGNIN : px < 160 ? ITEM_WIFI :
							 ITEM_OFFLINE;
	return -1;
}

bool signin_run(const char *why)
{
	bool offline = false, dirty = true;

	net_configured();
	say("%s", why ? why : "");
	sel = net_field(ITEM_SERVER, &(size_t){ 0 })[0] ? ITEM_SIGNIN
							 : ITEM_SERVER;
	while (!offline) {
		uint32_t down;
		touchPosition touch = { 0 };
		int hit = -1;

		cothread_yield_irq(IRQ_VBLANK);
		scanKeys();
		down = keysDown();
		if (down & KEY_TOUCH) {
			touchRead(&touch);
			hit = item_at(touch.px, touch.py);
			if (hit >= 0)
				sel = hit;
		}
		if (down & KEY_UP && sel > 0)
			sel--, dirty = true;
		if (down & KEY_DOWN && sel + 1 < ITEMS)
			sel++, dirty = true;
		if (down & KEY_LEFT && sel >= ITEM_WIFI)
			sel--, dirty = true;
		if (down & KEY_RIGHT && sel >= ITEM_SIGNIN &&
		    sel < ITEM_OFFLINE)
			sel++, dirty = true;
		if (hit >= 0 || down & KEY_A) {
			if (use(sel, &offline))
				return true;
			dirty = true;
		}
		if (dirty) {
			draw_form();
			dirty = false;
		}
	}
	return false;
}
