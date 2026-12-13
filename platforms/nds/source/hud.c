/* SPDX-License-Identifier: MIT */
/*
 * The HUD (hud.h). Each piece is a box of text and bars up to 32
 * pixels high, kept as 4-bit tiles in RAM and copied into bank G when
 * it changes. A box shows as a row of sprites of one shape. Behind each
 * sprite is a panel of the same shape, half see-through over the map,
 * all made of one block of solid tiles.
 *
 * Text and panels use OBJ palette 15, the cross's (main.c), whose white
 * is entry 1 here as well. Characters are drawn at priority 1, so the
 * HUD at 0 is in front of them.
 */
#include <stdio.h>
#include <string.h>

#include <nds.h>

#include "hud.h"
#include "page.h"

#define PAL 15
/* bank G, after bank E's 64 KB of character slots */
#define G_GFX (SPRITE_GFX + 0x10000 / 2)
/* the solid block a panel is made of: 64 x 32 in entry PANEL */
#define PANEL 15
#define PANEL_GFX G_GFX
#define BOXES_GFX (G_GFX + 64 * 32 / 4)
/* the HUD's OAM entries, after the characters' and before the ghost's */
#define FIRST_OAM 32
#define LAST_OAM (SPRITE_COUNT - 3)
/*
 * the HP bar under a name over a head, and the gap from the head to
 * them, in pixels
 */
#define LABEL_BAR 40
#define LABEL_GAP 10
/* how long a log line stays on the top screen */
#define LOG_MS 8000

enum colour {
	CLEAR,
	WHITE,
	GREY,
	GOLD,
	RED,
	GREEN,
	BLUE,
	TP_BLUE,
	BAR_BACK,
	PURPLE,
	YELLOW,
	CYAN,
	ORANGE,
	PALE_GREEN,
	PINK,
};

static const u16 palette[16] = {
	0,
	RGB15(31, 31, 31),
	RGB15(18, 18, 20),
	RGB15(31, 27, 14),
	RGB15(29, 9, 7),
	RGB15(13, 27, 13),
	RGB15(9, 17, 31),
	RGB15(12, 24, 29),
	RGB15(4, 4, 6),
	RGB15(22, 12, 29),
	RGB15(31, 30, 8),
	RGB15(17, 27, 31),
	RGB15(31, 18, 7),
	RGB15(17, 28, 18),
	RGB15(31, 17, 22),
	RGB15(2, 3, 6),
};

enum box_id {
	CAST,
	LOG,
	SLOT_UP,
	SLOT_LEFT,
	SLOT_RIGHT,
	SLOT_DOWN,
	LABEL,
	BOXES = LABEL + HUD_LABELS
};

#define LOGS 4

struct box {
	int16_t x, y;
	uint16_t w; /* in pixels, a multiple of 64 */
	uint8_t h; /* up to 32 */
	uint8_t sw, sh; /* its sprites' shape */
	uint16_t used; /* how far from the left anything is drawn */
	bool shown, dirty;
	u16 *gfx;
	u16 *tiles;
};

static struct box boxes[BOXES];
static const struct {
	int16_t x, y;
	uint16_t w;
	uint8_t h;
} places[BOXES] = {
	[CAST] = { 64, 128, 128, 8 },
	[LOG] = { 0, SCREEN_HEIGHT - 8 * LOGS - 1, 256, 8 * LOGS },
	/* L's cross bar, under the cast bar at the left; R's is to the right */
	[SLOT_UP] = { 36, 138, 64, 8 },
	[SLOT_LEFT] = { 2, 147, 64, 8 },
	[SLOT_RIGHT] = { 70, 147, 64, 8 },
	[SLOT_DOWN] = { 36, 156, 64, 8 },
	[LABEL... BOXES - 1] = { 0, 0, 128, 16 },
};
/* every box's tiles, as many as its places[] size takes */
static u16 tiles[(128 * 8 + 256 * 32 + 4 * 64 * 8 + HUD_LABELS * 128 * 16) / 4];

static char log_text[LOGS][PAGE_COLS + 1];
static u8 log_colour[LOGS];
static uint64_t log_at[LOGS];

static int nearest(uint32_t c)
{
	int r = c >> 27, g = (c >> 19) & 31, b = (c >> 11) & 31;
	int i, best = WHITE, far = 1 << 30;

	for (i = WHITE; i < PANEL; i++) {
		int dr = r - (palette[i] & 31);
		int dg = g - ((palette[i] >> 5) & 31);
		int db = b - ((palette[i] >> 10) & 31);
		int d = dr * dr + dg * dg + db * db;

		if (i != BAR_BACK && d < far) {
			far = d;
			best = i;
		}
	}
	return best;
}

void hud_init(void)
{
	/*
	 * every other pixel of the panel, which reads as see-through: the
	 * display's blending is the effects' (fx.c)
	 */
	u16 even = PANEL | PANEL << 8, odd = PANEL << 4 | PANEL << 12;
	u16 *gfx = BOXES_GFX, *t = tiles;
	int i;

	vramSetBankG(VRAM_G_MAIN_SPRITE_0x06410000);
	for (i = 0; i < 16; i++)
		SPRITE_PALETTE[PAL * 16 + i] = palette[i];
	/* two u16 a tile's row of 8 pixels, the rows in turn */
	for (i = 0; i < 64 * 32 / 4; i++)
		PANEL_GFX[i] = (i / 2) & 1 ? odd : even;
	for (i = 0; i < BOXES; i++) {
		struct box *b = &boxes[i];

		b->x = places[i].x;
		b->y = places[i].y;
		b->w = places[i].w;
		b->h = places[i].h;
		b->sw = b->h > 16 ? 64 : 32;
		b->sh = b->h > 16 ? 32 : b->h > 8 ? 16 : 8;
		b->gfx = gfx;
		b->tiles = t;
		gfx += b->w * b->sh / 4;
		t += b->w * b->sh / 4;
	}
}

static void put_pixel(struct box *b, int px, int py, int c)
{
	int tiles = b->sw / 8 * (b->sh / 8), tile, shift;
	u16 *v;

	if (px < 0 || py < 0 || px >= b->w || py >= b->sh)
		return;
	tile = px / b->sw * tiles + py / 8 * (b->sw / 8) + px % b->sw / 8;
	v = b->tiles + tile * 16 + (py & 7) * 2 + ((px & 7) >> 2);
	shift = (px & 3) * 4;
	*v = (*v & ~(15 << shift)) | c << shift;
	if (px >= b->used)
		b->used = px + 1;
}

static void box_clear(struct box *b)
{
	memset(b->tiles, 0, b->w * b->sh / 2);
	b->used = 0;
	b->dirty = true;
}

static void box_text(struct box *b, int px, int py, const char *s,
		     int colour)
{
	int r, c;

	for (; *s && px < b->w; s++, px += 8) {
		const u16 *glyph = page_glyph(*s);

		for (r = 0; r < 8; r++)
			for (c = 0; c < 8; c++)
				if ((glyph[r * 2 + (c >> 2)] >> (c & 3) * 4) &
				    15)
					put_pixel(b, px + c, py + r, colour);
	}
	b->dirty = true;
}

/* a bar w pixels long at px, py, percent of it in colour */
static void box_bar(struct box *b, int px, int py, int w, int percent,
		    int colour)
{
	int x, y, full = w * percent / 100;

	for (x = 0; x < w; x++)
		for (y = 2; y < 6; y++)
			put_pixel(b, px + x, py + y,
				  x < full ? colour : BAR_BACK);
	b->dirty = true;
}

void hud_cast(const char *what, int percent)
{
	struct box *b = &boxes[CAST];

	b->shown = what;
	if (!what)
		return;
	box_clear(b);
	box_text(b, 0, 0, what, WHITE);
	box_bar(b, 72, 0, 54, percent, GOLD);
}

/* one line of the log's, at most the box's width */
static void log_push(const char *text, int n, uint32_t colour)
{
	memmove(log_text, log_text[1], sizeof(log_text[0]) * (LOGS - 1));
	memmove(log_colour, log_colour + 1, LOGS - 1);
	memmove(log_at, log_at + 1, sizeof(log_at[0]) * (LOGS - 1));
	snprintf(log_text[LOGS - 1], sizeof(log_text[0]), "%.*s", n, text);
	log_colour[LOGS - 1] = nearest(colour);
	log_at[LOGS - 1] = xi_ms();
}

void hud_log(const char *line, uint32_t colour)
{
	struct box *b = &boxes[LOG];
	int width = b->w / 8, n, cut, i;

	/* a long line is broken at spaces, as the bottom screen's log is */
	while (*line) {
		n = strlen(line);
		cut = n;
		if (n > width) {
			for (cut = width; cut > width / 2 && line[cut] != ' ';
			     cut--)
				;
			if (line[cut] != ' ')
				cut = width;
		}
		log_push(line, cut, colour);
		line += cut;
		while (*line == ' ')
			line++;
	}
	box_clear(b);
	for (i = 0; i < LOGS; i++)
		box_text(b, 0, 8 * i, log_text[i], log_colour[i]);
}

/* the log's lines past LOG_MS emptied, the box hidden once all are */
static void log_fade(void)
{
	struct box *b = &boxes[LOG];
	uint64_t now = xi_ms();
	bool any = false, gone = false;
	int i;

	for (i = 0; i < LOGS; i++) {
		if (log_text[i][0] && now - log_at[i] >= LOG_MS) {
			log_text[i][0] = 0;
			gone = true;
		}
		any |= log_text[i][0];
	}
	if (gone) {
		box_clear(b);
		for (i = 0; i < LOGS; i++)
			box_text(b, 0, 8 * i, log_text[i], log_colour[i]);
	}
	b->shown = any;
}

void hud_slots(const char *const names[4], const bool ready[4], bool right)
{
	int i;

	for (i = 0; i < 4; i++) {
		struct box *b = &boxes[SLOT_UP + i];

		b->shown = names;
		if (!names)
			continue;
		b->x = places[SLOT_UP + i].x + (right ? SCREEN_WIDTH / 2 : 0);
		box_clear(b);
		box_text(b, 0, 0, names[i] ? names[i] : "-",
			 ready[i] ? WHITE : GREY);
	}
}

void hud_label(int k, const char *name, int hpp, int x, int y)
{
	static char was[HUD_LABELS][40];
	struct box *b = &boxes[LABEL + k];
	char now[40];
	int n, w, tx;

	b->shown = name;
	if (!name)
		return;
	n = strlen(name);
	if (n > (b->w - 2) / 8)
		n = (b->w - 2) / 8;
	w = n * 8 + 2 > LABEL_BAR ? n * 8 + 2 : LABEL_BAR;
	b->x = x - w / 2;
	b->y = y - 16 - LABEL_GAP;
	snprintf(now, sizeof(now), "%s %d", name, hpp);
	if (!strcmp(was[k], now))
		return;
	strcpy(was[k], now);
	box_clear(b);
	/* no panel behind it: a dark edge keeps it readable on the map */
	tx = (w - n * 8) / 2;
	box_text(b, tx - 1, 1, name, BAR_BACK);
	box_text(b, tx + 1, 1, name, BAR_BACK);
	box_text(b, tx, 0, name, BAR_BACK);
	box_text(b, tx, 2, name, BAR_BACK);
	box_text(b, tx, 1, name, WHITE);
	if (hpp >= 0)
		box_bar(b, (w - LABEL_BAR) / 2, 10, LABEL_BAR, hpp,
			hpp > 25 ? GREEN : RED);
}

static SpriteSize shape(const struct box *b)
{
	return b->sh == 32 ? SpriteSize_64x32 :
	       b->sh == 16 ? SpriteSize_32x16 :
			     SpriteSize_32x8;
}

static int put(int j, int x, int y, SpriteSize size, u16 *gfx)
{
	if (j > LAST_OAM)
		return j;
	oamSet(&oamMain, j, x, y, 0, PAL, size, SpriteColorFormat_16Color,
	       gfx, -1, false, false, false, false, false);
	return j + 1;
}

void hud_draw(void)
{
	int i, k, j = FIRST_OAM, pass;

	log_fade();
	/* text first, as the lower entry shows in front */
	for (pass = 0; pass < 2; pass++) {
		for (i = 0; i < BOXES; i++) {
			struct box *b = &boxes[i];
			int n = (b->used + b->sw - 1) / b->sw;

			if (!b->shown || (pass && i >= LABEL))
				continue;
			for (k = 0; k < n; k++)
				j = put(j, b->x + b->sw * k, b->y, shape(b),
					pass ? PANEL_GFX :
					       b->gfx + k * b->sw * b->sh / 4);
		}
	}
	for (; j <= LAST_OAM; j++)
		oamClearSprite(&oamMain, j);
}

void hud_vblank(void)
{
	int i, k;

	for (i = 0; i < BOXES; i++) {
		struct box *b = &boxes[i];

		if (!b->dirty)
			continue;
		for (k = 0; k < b->w * b->sh / 4; k++)
			b->gfx[k] = b->tiles[k];
		b->dirty = false;
	}
}
