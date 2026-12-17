/* SPDX-License-Identifier: MIT */
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nds.h>

#include "keys.h"
#include "lid.h"
#include "net.h"
#include "page.h"
#include "profile.h"
#include "settings.h"
#include "signin.h"
#include "wifi.h"

#define WHITE 0xFFFFFFFFu
#define GREY 0x9090A0FFu
#define GOLD 0xFFD870FFu
#define RED 0xFF7070FFu

/* the profiles page: a row a profile, then New profile, then buttons */
#define LIST_Y 3
#define BUTTON_Y 19
#define MESSAGE_Y 21
/* the form: its fields, top to bottom, the order of the D-pad's walk */
enum {
	ITEM_NAME,
	ITEM_SERVER,
	ITEM_USER,
	ITEM_PASSWORD,
	ITEM_KEEP,
	ITEM_SIGNIN,
	ITEM_SAVE,
	ITEM_BACK,
	ITEMS
};

#define FIELDS 4
#define FIELD_Y 3
#define FIELD_H 3
#define KEEP_Y 16
#define FORM_BUTTON_Y 18
#define FORM_MESSAGE_Y 20
#define PICK_Y 3
#define PICK_ROWS 9
/* the columns a value has inside its card */
#define VALUE_W 28

static const char *const label[] = { "Name", "Server", "User", "Password" };
static const char *const race_name[] = { "Hume M", "Hume F",  "Elvaan M",
					 "Elvaan F", "Taru M", "Taru F",
					 "Mithra", "Galka" };

static struct profile list[PROFILES];
static int count;
static int sel;
/* the profile row last picked, for the Edit button */
static int chosen;
/* the profile X asked to forget, until X again or another key */
static int forget = -1;
static char message[160];

static void say(const char *text, ...) __attribute__((format(printf, 1, 2)));

static void say(const char *text, ...)
{
	va_list ap;

	va_start(ap, text);
	vsnprintf(message, sizeof(message), text, ap);
	va_end(ap);
}

static void draw_button(int col, int row, int w, const char *text, bool lit)
{
	page_frame(col, row, w, 1, lit);
	page_text(row, col + (w - (int)strlen(text)) / 2, text, GOLD);
}

/* the profiles page's rows: the profiles, then New profile if there is room */
static int rows(void)
{
	return count + (count < PROFILES);
}

static void draw_list(void)
{
	char text[32];
	int i;

	page_clear(0, 24);
	page_text(1, 1, "XI DS: profiles", GOLD);
	page_text(1, 17, "Y edit X forget", GREY);
	for (i = 0; i < rows(); i++) {
		int y = LIST_Y + i * 2;

		page_frame(1, y, 30, 1, sel == i);
		if (i == count) {
			page_text(y, 3, "New profile", GOLD);
			continue;
		}
		snprintf(text, sizeof(text), "%.12s", list[i].name);
		page_text(y, 3, text, WHITE);
		snprintf(text, sizeof(text), "%.14s", list[i].server);
		page_text(y, 17, text, GREY);
	}
	draw_button(1, BUTTON_Y, 9, "Edit", sel == rows());
	draw_button(11, BUTTON_Y, 9, "Wi-Fi", sel == rows() + 1);
	draw_button(21, BUTTON_Y, 9, "Offline", sel == rows() + 2);
	page_wrap(MESSAGE_Y, 3, 0, message, RED);
}

static void draw_field(const struct profile *p, int i, int at)
{
	static const size_t offset[] = {
		offsetof(struct profile, name),
		offsetof(struct profile, server),
		offsetof(struct profile, user),
		offsetof(struct profile, password),
	};
	char shown[VALUE_W + 1];
	const char *text = (const char *)p + offset[i];
	int row = FIELD_Y + i * FIELD_H;
	size_t n = strlen(text);

	if (i == ITEM_PASSWORD) {
		n = n < VALUE_W ? n : VALUE_W;
		memset(shown, '*', n);
		shown[n] = 0;
		text = shown;
	}
	/* the end of a long value is what was just typed */
	if (n > VALUE_W)
		text += n - VALUE_W;
	page_card(1, row, 30, FIELD_H, at == i);
	page_text(row, 3, label[i], GREY);
	page_text(row + 1, 2, text, WHITE);
}

static void draw_form(const struct profile *p, bool fresh, bool keep, int at)
{
	int i;

	page_clear(0, 24);
	page_text(1, 1, fresh ? "XI DS: new profile" : "XI DS: profile", GOLD);
	for (i = 0; i < FIELDS; i++)
		draw_field(p, i, at);
	page_frame(1, KEEP_Y, 30, 1, at == ITEM_KEEP);
	page_text(KEEP_Y, 3,
		  keep ? "[x] Keep the password" : "[ ] Keep the password",
		  WHITE);
	draw_button(1, FORM_BUTTON_Y, 9, "Sign in", at == ITEM_SIGNIN);
	draw_button(11, FORM_BUTTON_Y, 9, "Save", at == ITEM_SAVE);
	draw_button(21, FORM_BUTTON_Y, 9, "Back", at == ITEM_BACK);
	page_wrap(FORM_MESSAGE_Y, 4, 0, message, RED);
}

static void draw_picks(int top, int at)
{
	int n = net_characters(), i;

	page_clear(0, 24);
	page_text(1, 1, "Who plays?", GOLD);
	for (i = top; i < n && i < top + PICK_ROWS; i++) {
		int race, y = PICK_Y + (i - top) * 2;
		const char *name = net_character(i, &race);

		page_frame(1, y, 30, 1, i == at);
		page_text(y, 3, name, WHITE);
		if (race >= 1 && race <= 8)
			page_text(y, 21, race_name[race - 1], GREY);
	}
	page_wrap(PICK_Y + PICK_ROWS * 2, 2, 0, message, RED);
}

/* The character to play, from first, or -1 if the player went back */
static int pick(int first)
{
	int n = net_characters(), top = 0, at;
	bool dirty = true;

	at = first >= 0 && first < n ? first : 0;
	for (;;) {
		uint32_t down;
		touchPosition touch = { 0 };

		cothread_yield_irq(IRQ_VBLANK);
		scanKeys();
		lid_watch();
		down = keysDown();
		if (down & KEY_TOUCH)
			touchRead(&touch);
		if (down & KEY_B)
			return -1;
		if (down & KEY_A)
			return at;
		if (down & KEY_UP && at > 0)
			at--, dirty = true;
		if (down & KEY_DOWN && at + 1 < n)
			at++, dirty = true;
		if (down & KEY_TOUCH) {
			int row = (touch.py / 8 - PICK_Y) / 2;

			if (touch.py / 8 >= PICK_Y && top + row < n)
				return top + row;
		}
		if (at < top)
			top = at;
		if (at >= top + PICK_ROWS)
			top = at - PICK_ROWS + 1;
		if (dirty) {
			draw_picks(top, at);
			dirty = false;
		}
	}
}

/*
 * Signs in with p, profile k, and enters with the player's choice of
 * character, which becomes the profile's own.
 */
static bool go(struct profile *p, int k)
{
	char err[160], number[8];
	int who;

	if (!p->password[0] &&
	    !keys_type("Password", p->password, sizeof(p->password)))
		return false;
	net_use(p, true);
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
		who = pick(p->character);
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
	snprintf(number, sizeof(number), "%d", k);
	settings_set("profile", number);
	if (list[k].character != who) {
		list[k].character = who;
		profiles_save(list, count);
	}
	return true;
}

/* profiles.txt splits lines at "|", so only the password may hold one */
static void no_bars(char *text)
{
	for (; *text; text++)
		if (*text == '|')
			*text = '/';
}

/* Keeps the form's p as profile k, the password only with keep */
static void keep_profile(const struct profile *p, int k, bool keep)
{
	list[k] = *p;
	no_bars(list[k].name);
	no_bars(list[k].server);
	no_bars(list[k].user);
	if (!list[k].name[0])
		snprintf(list[k].name, sizeof(list[k].name), "%.23s",
			 p->server);
	if (!keep)
		list[k].password[0] = 0;
	if (k == count)
		count++;
	if (!profiles_save(list, count))
		say("Could not write profiles.txt");
}

/* The form's item under a touch, or -1 */
static int form_item_at(int px, int py)
{
	int row = py / 8;

	if (row >= FIELD_Y && row < FIELD_Y + FIELD_H * FIELDS)
		return (row - FIELD_Y) / FIELD_H;
	if (row == KEEP_Y)
		return ITEM_KEEP;
	if (row >= FORM_BUTTON_Y - 1 && row <= FORM_BUTTON_Y + 1)
		return px < 80 ? ITEM_SIGNIN : px < 160 ? ITEM_SAVE : ITEM_BACK;
	return -1;
}

static char *form_text(struct profile *p, int i, size_t *size)
{
	switch (i) {
	case ITEM_NAME:
		*size = sizeof(p->name);
		return p->name;
	case ITEM_SERVER:
		*size = sizeof(p->server);
		return p->server;
	case ITEM_USER:
		*size = sizeof(p->user);
		return p->user;
	default:
		*size = sizeof(p->password);
		return p->password;
	}
}

/*
 * Edits profile k, or makes a new one when k is count. True once a
 * character is in its zone; false when the player went back.
 */
static bool edit(int k)
{
	struct profile p;
	bool fresh = k == count, keep = true, dirty = true;
	int at;

	if (fresh) {
		memset(&p, 0, sizeof(p));
		if (count)
			snprintf(p.server, sizeof(p.server), "%s",
				 list[0].server);
	} else {
		p = list[k];
		keep = p.password[0] != 0;
	}
	at = fresh ? ITEM_NAME : ITEM_SIGNIN;
	message[0] = 0;
	for (;;) {
		uint32_t down;
		touchPosition touch = { 0 };
		int hit = -1;
		size_t size;
		char *text;

		cothread_yield_irq(IRQ_VBLANK);
		scanKeys();
		lid_watch();
		down = keysDown();
		if (down & KEY_B) {
			message[0] = 0;
			return false;
		}
		if (down & KEY_TOUCH) {
			touchRead(&touch);
			hit = form_item_at(touch.px, touch.py);
			if (hit >= 0)
				at = hit;
		}
		if (down & KEY_UP && at > 0) {
			at = at > ITEM_SIGNIN ? ITEM_KEEP : at - 1;
			dirty = true;
		}
		if (down & KEY_DOWN && at < ITEM_SIGNIN)
			at++, dirty = true;
		if (down & KEY_LEFT && at > ITEM_SIGNIN)
			at--, dirty = true;
		if (down & KEY_RIGHT && at >= ITEM_SIGNIN && at < ITEM_BACK)
			at++, dirty = true;
		if (hit >= 0 || down & KEY_A) {
			dirty = true;
			switch (at) {
			case ITEM_KEEP:
				keep = !keep;
				break;
			case ITEM_SIGNIN:
			case ITEM_SAVE:
				if (!p.server[0] || !p.user[0]) {
					say("A profile needs a server and a user");
					break;
				}
				keep_profile(&p, k, keep);
				if (at == ITEM_SAVE) {
					sel = k;
					return false;
				}
				sel = k;
				message[0] = 0;
				if (go(&p, k))
					return true;
				break;
			case ITEM_BACK:
				message[0] = 0;
				return false;
			default:
				text = form_text(&p, at, &size);
				keys_type(label[at], text, size);
				message[0] = 0;
			}
		}
		if (dirty) {
			draw_form(&p, fresh, keep, at);
			dirty = false;
		}
	}
}

static void forget_profile(int k)
{
	int i;

	for (i = k + 1; i < count; i++)
		list[i - 1] = list[i];
	count--;
	if (!profiles_save(list, count))
		say("Could not write profiles.txt");
	if (sel > count)
		sel = count;
}

/* The profiles page's item under a touch, or -1 */
static int list_item_at(int px, int py)
{
	int row = py / 8;

	if (row >= LIST_Y - 1 && row < LIST_Y - 1 + rows() * 2)
		return (row - LIST_Y + 1) / 2;
	if (row >= BUTTON_Y - 1 && row <= BUTTON_Y + 1)
		return rows() + (px < 80 ? 0 : px < 160 ? 1 : 2);
	return -1;
}

/* What the page does for its item i; true once the game is entered. */
static bool use(int i, bool *offline)
{
	struct profile p;

	if (i < count) {
		message[0] = 0;
		p = list[i];
		return go(&p, i);
	}
	if (i == count && count < PROFILES)
		return edit(count);
	i -= rows();
	if (i == 0) {
		if (chosen < count)
			return edit(chosen);
		say("Pick a profile to edit first");
	} else if (i == 1) {
		message[0] = 0;
		wifi_page();
	} else {
		*offline = true;
	}
	return false;
}

bool signin_saved(bool *tried)
{
	struct profile p;

	count = profiles_load(list, PROFILES);
	*tried = count == 1 && list[0].password[0];
	if (!*tried)
		return false;
	p = list[0];
	net_use(&p, false);
	return net_start() != NULL;
}

bool signin_run(const char *why)
{
	bool offline = false, dirty = true;

	count = profiles_load(list, PROFILES);
	say("%s", why ? why : "");
	sel = atoi(settings_get("profile", "0"));
	if (sel < 0 || sel >= count)
		sel = 0;
	while (!offline) {
		uint32_t down;
		touchPosition touch = { 0 };
		int hit = -1, items = rows() + 3;

		cothread_yield_irq(IRQ_VBLANK);
		scanKeys();
		lid_watch();
		down = keysDown();
		if (down)
			dirty = true;
		if (down & ~KEY_X)
			forget = -1;
		if (down & KEY_TOUCH) {
			touchRead(&touch);
			hit = list_item_at(touch.px, touch.py);
			/* a touch picks a row; a second touch on it uses it */
			if (hit >= 0 && hit < rows() && hit != sel) {
				sel = hit;
				hit = -1;
			} else if (hit >= 0) {
				sel = hit;
			}
		}
		if (down & KEY_UP && sel > 0)
			sel = sel > rows() ? rows() - 1 : sel - 1;
		if (down & KEY_DOWN && sel < rows())
			sel++;
		if (down & KEY_LEFT && sel > rows())
			sel--;
		if (down & KEY_RIGHT && sel >= rows() && sel + 1 < items)
			sel++;
		if (sel < count)
			chosen = sel;
		if (down & KEY_Y && sel < count && edit(sel))
			return true;
		if (down & KEY_X && sel < count) {
			if (forget == sel) {
				say("Forgot %s", list[sel].name);
				forget_profile(sel);
				forget = -1;
			} else {
				forget = sel;
				say("X again forgets %s", list[sel].name);
			}
		}
		if (hit >= 0 || down & KEY_A) {
			if (use(sel, &offline))
				return true;
		}
		if (dirty) {
			draw_list();
			dirty = false;
		}
	}
	return false;
}
