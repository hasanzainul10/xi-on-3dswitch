/* SPDX-License-Identifier: MIT */
/*
 * The 3DS's list pages (page.h) on the DS's bottom screen, as text on
 * the libnds console. A row takes one line: its left text, then its
 * right text at its end, so eight rows and a title fill the tab.
 *
 * Colours are 0xRRGGBBAA as on the 3DS. Palettes 1 to 15 each hold one
 * text colour (entry 1). Palette 0 is the window art's (frame.h), drawn
 * on a layer of its own behind the text.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nds.h>

#include "frame.h"
#include "page.h"

#define WHITE 0xFFFFFFFFu
#define GREY 0x9090A0FFu
#define GOLD 0xFFD870FFu
#define BAR 0x60C0E8FFu
/* the first line of the rows, and of the line under them */
#define ROWS_Y (TAB_Y + 2)
#define MORE_Y (ROWS_Y + PAGE_ROWS)
/* a bar's dark part, entry 3 of each palette */
#define BAR_BACK_RGB RGB15(4, 4, 7)

bool page_tall;
static PrintConsole *con;
static u16 *map, *frames, first, bar_first, frame_first;
/* the font's characters, 1 where drawn, as ink_font() leaves them */
static u16 *glyphs;
/* the colour of each palette, from palette 1 */
static u16 shown_rgb[16];
static int colours;

static void ink_font(void)
{
	const ConsoleFont *f = &con->font;
	u16 *gfx = con->fontBgGfx + con->fontCharOffset * 16;
	int i, k;

	first = con->fontCharOffset;
	for (i = 0; i < f->numChars * 16; i++) {
		u16 v = gfx[i], ink = 0;

		for (k = 0; k < 16; k += 4)
			ink |= ((v >> k) & 15 ? 1 : 0) << k;
		gfx[i] = ink;
	}
	/* the HUD and the map draw from a copy: the map takes the VRAM */
	if (!glyphs)
		glyphs = malloc(f->numChars * 32);
	if (glyphs)
		memcpy(glyphs, gfx, f->numChars * 32);
	/* bar k: its first k columns lit (entry 1), the rest dark (3) */
	bar_first = first + f->numChars;
	for (k = 0; k <= 8; k++) {
		u16 *t = gfx + (f->numChars + k) * 16;
		int row, px;

		for (i = 0; i < 16; i++)
			t[i] = 0;
		for (row = 2; row < 6; row++)
			for (px = 0; px < 8; px++)
				t[row * 2 + px / 4] |= (px < k ? 1 : 3)
						       << (px % 4 * 4);
	}
}

/* the window art's tiles after the bars, and its colours */
static void install_art(void)
{
	const u16 *t = frame_tiles(), *p = frame_palette();
	u16 *gfx;
	int i;

	frame_first = bar_first + 9;
	gfx = con->fontBgGfx + frame_first * 16;
	for (i = 0; i < FRAME_TILES * 16; i++)
		gfx[i] = t[i];
	for (i = 0; i < 16; i++)
		BG_PALETTE_SUB[i] = p[i];
}

void page_init(void)
{
	int bg, i;

	con = consoleInit(NULL, 0, BgType_Text4bpp, BgSize_T_256x256,
			  PAGE_MAP_BASE, 0, false, true);
	map = con->fontBgMap;
	ink_font();
	install_art();
	bg = bgInitSub(1, BgType_Text4bpp, BgSize_T_256x256, PAGE_MAP_BASE + 1,
		       0);
	bgSetPriority(con->bgId, 0);
	bgSetPriority(bg, 1);
	frames = bgGetMapPtr(bg);
	for (i = 0; i < 32 * 32; i++)
		frames[i] = frame_first + FRAME_EMPTY;
	shown_rgb[1] = RGB15(31, 31, 31);
	colours = 2;
	BG_PALETTE_SUB[16 + 1] = shown_rgb[1];
	BG_PALETTE_SUB[16 + 3] = BAR_BACK_RGB;
}

void page_art(const char *path)
{
	frame_load(path);
	install_art();
}

static u16 to_rgb15(uint32_t c)
{
	return RGB15(c >> 27, (c >> 19) & 31, (c >> 11) & 31);
}

static int distance(u16 a, u16 b)
{
	int d = 0, s, x;

	for (s = 0; s < 15; s += 5) {
		x = ((a >> s) & 31) - ((b >> s) & 31);
		d += x * x;
	}
	return d;
}

/*
 * The palette of a colour. Colours keep their palette for the run, so
 * text already shown never changes colour. Past 16, the nearest is used.
 */
static int palette(uint32_t colour)
{
	u16 c = to_rgb15(colour);
	int i, best = 1;

	for (i = 1; i < colours; i++)
		if (shown_rgb[i] == c)
			return i;
	if (colours < 16) {
		shown_rgb[colours] = c;
		BG_PALETTE_SUB[colours * 16 + 1] = c;
		BG_PALETTE_SUB[colours * 16 + 3] = BAR_BACK_RGB;
		return colours++;
	}
	for (i = 2; i < 16; i++)
		if (distance(shown_rgb[i], c) < distance(shown_rgb[best], c))
			best = i;
	return best;
}

static u16 cell(char ch, int pal)
{
	unsigned c = (unsigned char)ch;

	if (c < con->font.asciiOffset ||
	    c >= con->font.asciiOffset + con->font.numChars)
		c = '?';
	c -= con->font.asciiOffset;
	return (u16)(first + c) | (u16)(pal << 12);
}

const u16 *page_glyph(char ch)
{
	return glyphs + ((cell(ch, 0) & 0x3FF) - first) * 16;
}

void page_clear(int from, int to)
{
	u16 blank = cell(' ', 1);
	int i;

	for (i = from * 32; i < to * 32; i++) {
		map[i] = blank;
		frames[i] = frame_first + FRAME_EMPTY;
	}
}

void page_set_tall(bool tall)
{
	if (tall == page_tall)
		return;
	page_tall = tall;
	page_clear(0, HINT_Y);
}

static void draw_box(int col, int row, int w, int h, bool lit,
		     int (*piece)(int, int, int, int, int))
{
	int x, y;

	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++)
			if (row + y >= 0 && row + y < 24 && col + x >= 0 &&
			    col + x < PAGE_COLS)
				frames[(row + y) * 32 + col + x] =
					frame_first + piece(x, y, w, h, lit);
}

void page_frame(int col, int row, int w, int h, bool lit)
{
	draw_box(col, row, w, h, lit, frame_piece);
}

void page_card(int col, int row, int w, int h, bool lit)
{
	draw_box(col, row, w, h, lit, frame_thin_piece);
}

void page_text(int row, int col, const char *text, uint32_t colour)
{
	int pal = palette(colour);

	if (row < 0 || row >= 24)
		return;
	for (; *text && col < PAGE_COLS; text++, col++)
		if (col >= 0)
			map[row * 32 + col] = cell(*text, pal);
}

void page_bar(int row, int col, int cells, int percent, uint32_t colour)
{
	int pal = palette(colour), full = cells * 8 * percent / 100, k;

	if (row < 0 || row >= 24)
		return;
	for (k = 0; k < cells && col + k < PAGE_COLS; k++) {
		int lit = full - 8 * k;

		lit = lit < 0 ? 0 : lit > 8 ? 8 : lit;
		map[row * 32 + col + k] = (u16)(bar_first + lit) |
					  (u16)(pal << 12);
	}
}

/* where text is best cut to fit width columns: at a space if one is near */
static int cut_at(const char *text, int width)
{
	int n = strlen(text), k;

	if (n <= width)
		return n;
	for (k = width; k > width / 2; k--)
		if (text[k] == ' ')
			return k;
	return width;
}

static void draw_row(int y, struct row *w, bool lit)
{
	int x = 1, end = PAGE_COLS - 1, right = strlen(w->right), room;
	uint32_t c = lit ? GOLD : w->colour;
	char line[PAGE_COLS + 1];

	if (lit)
		page_frame(0, y, PAGE_COLS, 1, true);
	if (w->tag[0]) {
		page_text(y, 1, w->tag, w->tag_colour);
		x = 4;
	}
	if (right > end - x)
		right = end - x;
	room = end - x - right - (right ? 1 : 0);
	if (w->bar) {
		room -= 9;
		page_bar(y, end - right - (right ? 1 : 0) - 8, 8, w->bar - 1,
			 BAR);
	}
	if (room > 0) {
		snprintf(line, sizeof(line), "%.*s", room, w->left);
		page_text(y, x, line, c);
	}
	page_text(y, end - right, w->right, c);
}

void page_keys(const char *keys)
{
	char out[2 * PAGE_COLS + 1];
	int n = 0, cut;

	for (; *keys && n < 2 * PAGE_COLS; keys++)
		if (!(keys[0] == 'Z' && (keys[1] == 'L' || keys[1] == 'R')))
			out[n++] = *keys;
	out[n] = 0;
	page_clear(HINT_Y, HINT_Y + 2);
	cut = cut_at(out, PAGE_COLS);
	page_text(HINT_Y + 1, 0, out + cut + (out[cut] == ' '), GREY);
	out[cut] = 0;
	page_text(HINT_Y, 0, out, GREY);
}

void page_window(const char *title, const char *corner)
{
	page_clear(TAB_Y, TAB_Y + TAB_ROWS);
	page_frame(0, TAB_Y, PAGE_COLS, 1, false);
	page_text(TAB_Y, 1, title, GOLD);
	if (corner)
		page_text(TAB_Y, PAGE_COLS - 1 - (int)strlen(corner), corner,
			  GREY);
	page_frame(0, TAB_Y + 1, PAGE_COLS, TAB_ROWS - 1, false);
}

void page_list(const char *title, const char *corner, int n, int at, int top,
	       row_of row, const char *empty, const char *keys)
{
	char more[PAGE_COLS + 1];
	int r;

	page_window(title, corner);
	if (!n && empty)
		page_text(ROWS_Y, 1, empty, GREY);
	for (r = 0; r < PAGE_ROWS && top + r < n; r++) {
		struct row w = { "", "", WHITE, 0 };

		row(top + r, &w);
		draw_row(ROWS_Y + r, &w, top + r == at);
	}
	if (n > PAGE_ROWS) {
		snprintf(more, sizeof(more), "%d-%d of %d", top + 1,
			 top + r, n);
		page_text(MORE_Y, PAGE_COLS - 1 - (int)strlen(more), more,
			  GREY);
	}
	if (keys)
		page_keys(keys);
}

const char *page_line(const char *text, char *line)
{
	const int width = PAGE_COLS - 2;
	int n = strcspn(text, "\n\v");
	int cut = n <= width ? n : cut_at(text, width);

	snprintf(line, PAGE_COLS + 1, "%.*s", cut, text);
	text += cut;
	if (*text == ' ' || *text == '\n' || *text == '\v')
		text++;
	return text;
}

int page_wrap(int row, int rows, int skip, const char *text,
	      uint32_t colour)
{
	char line[PAGE_COLS + 1];
	int lines = 0;

	while (*text) {
		text = page_line(text, line);
		if (lines >= skip && lines - skip < rows)
			page_text(row + lines - skip, 1, line, colour);
		lines++;
	}
	return lines;
}

void page_say(const char *fmt, ...)
{
	static int row;
	char line[160];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	log_line("%s\n", line);
	if (row >= 24) {
		page_clear(0, 24);
		row = 0;
	}
	row += page_wrap(row, 24 - row, 0, line, WHITE);
}

int page_row_at(int py, int n, int top)
{
	int r = py / 8 - ROWS_Y;

	if (py < ROWS_Y * 8 || r >= PAGE_ROWS || top + r >= n)
		return -1;
	return top + r;
}
