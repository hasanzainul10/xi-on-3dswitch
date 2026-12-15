/* SPDX-License-Identifier: MIT */
/*
 * The keyboard (keys.h): ten columns and four rows of keys, the same two
 * pages as the 3DS's. A key is 3 characters a column and 5 rows high.
 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include <nds.h>

#include "keys.h"
#include "page.h"

#define WHITE 0xFFFFFFFFu
#define GREY 0x9090A0FFu
#define GOLD 0xFFD870FFu

#define COLS 10
#define ROWS 4
/* the keys' top left, and a column's and a row's size, in characters */
#define LEFT 1
#define TOP 4
#define KEY_W 3
#define KEY_H 5
/* the line typed: what its window holds, on two rows */
#define LINE_W (PAGE_COLS - 2)
#define LINE_ROWS 2

enum kind { K_CHAR, K_SHIFT, K_BACK, K_SPACE, K_MODE, K_SEND };

struct key {
	int col, span;
	enum kind kind;
	char ch;
};

static const char *const chars[2][ROWS] = {
	{ "qwertyuiop", "asdfghjkl'", "zxcvbnm,", "." },
	{ "1234567890", "-/:;()&@\"?", "#%*+=_!,", "." },
};

static bool numbers, shift;
/* the key under the stylus, lit until it lifts */
static int lit_row = -1, lit_col;

/* the key at col, row */
static struct key key_at(int col, int row)
{
	struct key k = { col, 1, K_CHAR, 0 };

	if (row == 2 && col == 0)
		k.kind = K_SHIFT;
	else if (row == 2 && col == COLS - 1)
		k.kind = K_BACK;
	else if (row == 2)
		k.ch = chars[numbers][2][col - 1];
	else if (row == 3 && col < 2)
		k = (struct key){ 0, 2, K_MODE, 0 };
	else if (row == 3 && col < 7)
		k = (struct key){ 2, 5, K_SPACE, ' ' };
	else if (row == 3 && col == 7)
		k.ch = chars[numbers][3][0];
	else if (row == 3)
		k = (struct key){ 8, 2, K_SEND, 0 };
	else
		k.ch = chars[numbers][row][col];
	return k;
}

static char cased(char c)
{
	return shift && c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c;
}

void keys_open(void)
{
	numbers = shift = false;
	lit_row = -1;
}

void keys_digits(void)
{
	numbers = true;
}

static int press(const struct key *k)
{
	char c;

	switch (k->kind) {
	case K_SHIFT:
		shift = !shift;
		return KEYS_REDRAW;
	case K_BACK:
		return '\b';
	case K_MODE:
		numbers = !numbers;
		return KEYS_REDRAW;
	case K_SEND:
		return KEYS_SEND;
	default:
		c = cased(k->ch);
		shift = false;
		return c;
	}
}

int keys_input(uint32_t down, int x, int y)
{
	struct key k;
	int col, row;

	if (!(down & KEY_TOUCH)) {
		if (lit_row < 0 || keysHeld() & KEY_TOUCH)
			return KEYS_NONE;
		lit_row = -1;
		return KEYS_REDRAW;
	}
	if (y < TOP * 8)
		return KEYS_MODE;
	col = (x - LEFT * 8) / (KEY_W * 8);
	row = (y - TOP * 8) / (KEY_H * 8);
	if (x < LEFT * 8 || col >= COLS || row >= ROWS)
		return KEYS_NONE;
	k = key_at(col, row);
	lit_row = row;
	lit_col = k.col;
	return press(&k);
}

static const char *label(const struct key *k, char one[2])
{
	switch (k->kind) {
	case K_SHIFT:
		return "Aa";
	case K_BACK:
		return "Del";
	case K_SPACE:
		return "space";
	case K_MODE:
		return numbers ? "abc" : "123";
	case K_SEND:
		return "Send";
	default:
		one[0] = cased(k->ch);
		return one;
	}
}

static void draw_key(const struct key *k, int row)
{
	int x = LEFT + k->col * KEY_W, y = TOP + row * KEY_H;
	int w = k->span * KEY_W;
	bool lit = (row == lit_row && k->col == lit_col) ||
		   (k->kind == K_SHIFT && shift);
	char one[2] = { 0, 0 };
	const char *s = label(k, one);

	page_card(x, y, w, KEY_H, lit);
	page_text(y + KEY_H / 2, x + (w - (int)strlen(s)) / 2, s,
		  k->kind == K_CHAR ? WHITE : GOLD);
}

/* the end of "<to> line_", which is what is being worked on */
static void draw_line(const char *to, const char *line, const char *hint)
{
	char all[160], row[LINE_W + 1];
	int n, from, i;

	n = snprintf(all, sizeof(all), "<%s> %s_", to, line);
	from = n > LINE_W * LINE_ROWS ? n - LINE_W * LINE_ROWS : 0;
	page_frame(0, 0, PAGE_COLS, TOP, false);
	for (i = 0; i < LINE_ROWS && from < n; i++, from += LINE_W) {
		snprintf(row, sizeof(row), "%s", all + from);
		page_text(1 + i, 1, row, WHITE);
	}
	if (n <= LINE_W)
		page_text(2, 1, hint, GREY);
}

void keys_draw(const char *to, const char *line, const char *hint)
{
	struct key k;
	int row, col;

	page_clear(0, 24);
	draw_line(to, line, hint);
	for (row = 0; row < ROWS; row++)
		for (col = 0; col < COLS; col += k.span) {
			k = key_at(col, row);
			draw_key(&k, row);
		}
}

bool keys_type(const char *to, char *text, size_t size)
{
	char line[KEYS_TEXT_MAX + 1];
	size_t n;
	bool dirty = true;

	snprintf(line, sizeof(line), "%s", text);
	n = strlen(line);
	keys_open();
	for (;;) {
		uint32_t down;
		touchPosition touch = { 0 };
		int key;

		if (dirty) {
			keys_draw(to, line, "A sends  B leaves it");
			dirty = false;
		}
		cothread_yield_irq(IRQ_VBLANK);
		scanKeys();
		down = keysDown();
		if (down & KEY_TOUCH)
			touchRead(&touch);
		if (down & KEY_B)
			return false;
		key = down ? keys_input(down, touch.px, touch.py) : KEYS_NONE;
		if (key == KEYS_SEND || down & KEY_A) {
			snprintf(text, size, "%s", line);
			return true;
		}
		if (key == '\b' && n) {
			line[--n] = 0;
		} else if (key >= ' ' && key < 127 && n + 1 < size &&
			   n < KEYS_TEXT_MAX) {
			line[n++] = (char)key;
			line[n] = 0;
		} else if (key != KEYS_REDRAW) {
			continue;
		}
		dirty = true;
	}
}
