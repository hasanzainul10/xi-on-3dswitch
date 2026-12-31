/* SPDX-License-Identifier: MIT */
/*
 * The HUD (hud.h). Each piece is a box of text and shapes, kept as 4-bit
 * tiles in RAM and copied into sprite memory when it changes. A box shows
 * as a row of sprites of one shape. Behind the cast bar and the list of
 * names is a panel, half see-through over the map.
 *
 * Bank G holds most boxes. The talk window, the radar and the status
 * icons do not fit and take the character slots of bank E from BIG_SLOT,
 * which npc.c leaves free. Framed boxes use the window art's palette at
 * OBJ 14, the rest OBJ 15. Characters are drawn at priority 1, so the
 * HUD at 0 is in front of them.
 */
#include <stdio.h>
#include <string.h>

#include <nds.h>

#include "../../3ds/hotbar.h"
#include "data.h"
#include "dialogopt.h"
#include "frame.h"
#include "hud.h"
#include "icons.h"
#include "map.h"
#include "map3d.h"
#include "nametag.h"
#include "npc.h"
#include "page.h"
#include "weather.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define PAL 15
#define FRAME_PAL 14
/* bank E's character slots from here on, 4 KB each (npc.c) */
#define BIG_SLOT 9
#define E_GFX (SPRITE_GFX + BIG_SLOT * 2048)
/* bank G, after bank E's 64 KB of character slots */
#define G_GFX (SPRITE_GFX + 0x10000 / 2)
/* the solid block a panel is made of: 64 x 32 in entry PANEL */
#define PANEL 15
#define PANEL_GFX G_GFX
#define BOXES_GFX (G_GFX + 64 * 32 / 4)
/* the HUD's OAM entries, after the characters' and before the weather's */
#define FIRST_OAM 32
#define LAST_OAM (WEATHER_OAM - 1)
/* the box of a name over a head, in pixels, and its picture's bytes */
#define LABEL_W 128
#define LABEL_H 16
#define LABEL_BYTES (LABEL_W * LABEL_H / 2)
/*
 * In a 3D map a name is a texture. From these depths (1/16 yalm) its
 * letters are a size smaller, and two; it takes LABEL_STAY nearer than
 * that to grow again, so that it does not flicker between two sizes.
 */
#define LABEL_SMALL (9 * 16)
#define LABEL_TINY (15 * 16)
#define LABEL_STAY 12
#define TEX_D 0x60000
#define TEX_16 3
/* a character a column, inside the talk window's edges */
#define TALK_COLS (PAGE_COLS - 2)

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

/* in the order they are drawn, each in front of the next */
enum box_id {
	TALK,
	CAST,
	NAMES,
	SLOT, /* L's D-pad and face buttons, then R's */
	RADAR = SLOT + 2 * HB_SLOTS,
	MARK,
	LABEL,
	EFFECT = LABEL + HUD_LABELS,
	BOXES = EFFECT + HUD_EFFECTS
};

struct box {
	int16_t x, y;
	uint16_t w; /* in pixels, a multiple of sw */
	uint8_t sw, sh; /* its sprites' shape */
	uint8_t pal;
	uint16_t used; /* how far from the left anything is drawn */
	bool shown, dirty;
	u16 *gfx;
	u16 *tiles;
};

static struct box boxes[BOXES];
/* a fish's fight has the names' box */
static bool fish_shown;
/*
 * A cutscene's words go over the picture on a see-through band, as on
 * the 3DS, as tall as the lines in band_h
 */
static bool subtitle;
static int band_h;
/* whether the talk box drawn last is a band */
static bool band_on;

/* the radar at the left of the foot, then L's slots and R's */
#define SLOTS_Y 144
/* a slot's box, dx and dy from its diamond's left and SLOTS_Y */
#define SLOT_AT(x, dx, dy) { (x) + (dx), SLOTS_Y + (dy), 16, 16, 16, PAL }

static const struct {
	int16_t x, y;
	uint16_t w;
	uint8_t sw, sh, pal;
} places[BOXES] = {
	[TALK] = { 0, 128, 256, 64, 64, FRAME_PAL },
	[CAST] = { 64, 130, 128, 32, 8, PAL },
	[NAMES] = { 0, SLOTS_Y - 48, 256, 64, 32, PAL },
	/*
	 * each side's D-pad diamond, then its face buttons', each slot up,
	 * left, right and down as its button sits
	 */
	[SLOT] = SLOT_AT(68, 14, 0),
	SLOT_AT(68, 0, 16),
	SLOT_AT(68, 28, 16),
	SLOT_AT(68, 14, 32),
	SLOT_AT(114, 14, 0),
	SLOT_AT(114, 0, 16),
	SLOT_AT(114, 28, 16),
	SLOT_AT(114, 14, 32),
	SLOT_AT(164, 14, 0),
	SLOT_AT(164, 0, 16),
	SLOT_AT(164, 28, 16),
	SLOT_AT(164, 14, 32),
	SLOT_AT(210, 14, 0),
	SLOT_AT(210, 0, 16),
	SLOT_AT(210, 28, 16),
	SLOT_AT(210, 14, 32),
	[RADAR] = { 0, 128, 64, 64, 64, PAL },
	[MARK] = { 0, 0, 16, 16, 16, PAL },
	[LABEL... EFFECT - 1] = { 0, 0, LABEL_W, 32, LABEL_H, PAL },
	[EFFECT... BOXES - 1] = { 0, 0, 16, 16, 16, PAL },
};
/* the RAM copies, a half word each four pixels */
#define BIG_TILES ((256 * 64 + 64 * 64 + HUD_EFFECTS * 16 * 16) / 4)
#define SMALL_TILES                                     \
	((128 * 8 + 256 * 32 + (2 * HB_SLOTS + 1) * 16 * 16 + \
	  HUD_LABELS * 128 * 16) /                            \
	 4)
static u16 tiles[BIG_TILES + SMALL_TILES] __attribute__((aligned(4)));

/* what the talk window holds: an event's line, or what was said last */
static struct {
	char by[32], text[600];
	uint64_t at;
	int page, adv;
	bool note;
} said;
static struct {
	char by[32], text[400];
	int skip;
	bool on;
} event;
static bool talk_changed;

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

void hud_art(void)
{
	const u16 *art = frame_palette();
	int i;

	for (i = 1; i < 16; i++)
		SPRITE_PALETTE[FRAME_PAL * 16 + i] = art[i];
}

void hud_init(void)
{
	/*
	 * every other pixel of the panel, which reads as see-through: the
	 * display's blending is the effects' (fx.c)
	 */
	u16 even = PANEL | PANEL << 8, odd = PANEL << 4 | PANEL << 12;
	u16 *gfx = BOXES_GFX, *big = E_GFX, *t = tiles;
	int i;

	vramSetBankG(VRAM_G_MAIN_SPRITE_0x06410000);
	for (i = 0; i < 16; i++)
		SPRITE_PALETTE[PAL * 16 + i] = palette[i];
	hud_art();
	/* two u16 a tile's row of 8 pixels, the rows in turn */
	for (i = 0; i < 64 * 32 / 4; i++)
		PANEL_GFX[i] = (i / 2) & 1 ? odd : even;
	for (i = 0; i < BOXES; i++) {
		struct box *b = &boxes[i];
		int size = places[i].w * places[i].sh / 4;
		u16 **from = i == TALK || i == RADAR || i >= EFFECT ? &big :
								      &gfx;

		b->x = places[i].x;
		b->y = places[i].y;
		b->w = places[i].w;
		b->sw = places[i].sw;
		b->sh = places[i].sh;
		b->pal = places[i].pal;
		b->gfx = *from;
		b->tiles = t;
		*from += size;
		t += size;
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

/*
 * A row of a glyph, a bit a column. Thin leaves out the second pixel of
 * a stroke two wide, as an upright is: shrunk whole, a letter's uprights
 * run together.
 */
static unsigned int glyph_row(const u16 *row, bool thin)
{
	unsigned int lit = 0;
	int c;

	for (c = 0; c < 8; c++)
		lit |= (row[c >> 2] >> (c & 3) * 4 & 1u) << c;
	return thin ? lit & ~(lit << 1 & ~(lit << 2) & ~(lit >> 1)) : lit;
}

/*
 * Text w x h pixels a letter: the 8 x 8 font shrunk, a pixel lit when
 * any of the font's it covers is.
 */
static void box_text_sized(struct box *b, int px, int py, const char *s,
			   int colour, int w, int h, bool thin)
{
	int r, c, j;

	for (; *s && px < b->w; s++, px += w) {
		const u16 *glyph = page_glyph(*s);

		for (r = 0; r < h; r++) {
			unsigned int lit = 0;

			for (j = r * 8 / h; j < (r + 1) * 8 / h; j++)
				lit |= glyph_row(glyph + j * 2, thin);
			for (c = 0; lit && c < w; c++)
				if (lit & ((1u << (c + 1) * 8 / w) -
					   (1u << c * 8 / w)))
					put_pixel(b, px + c, py + r, colour);
		}
	}
	b->dirty = true;
}

static void box_text(struct box *b, int px, int py, const char *s,
		     int colour)
{
	box_text_sized(b, px, py, s, colour, 8, 8, false);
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
	static char was[32];
	static int was_percent = -1;
	struct box *b = &boxes[CAST];

	b->shown = what;
	if (!what ||
	    (percent == was_percent && !strncmp(was, what, sizeof(was) - 1)))
		return;
	strncpy(was, what, sizeof(was) - 1);
	was_percent = percent;
	box_clear(b);
	box_text(b, 0, 0, what, WHITE);
	box_bar(b, 72, 0, 54, percent, GOLD);
}

/* text with a dark edge, to read on the map with no panel behind */
static void box_edged(struct box *b, int px, int py, const char *s, int colour)
{
	box_text(b, px - 1, py, s, BAR_BACK);
	box_text(b, px + 1, py, s, BAR_BACK);
	box_text(b, px, py - 1, s, BAR_BACK);
	box_text(b, px, py + 1, s, BAR_BACK);
	box_text(b, px, py, s, colour);
}

/* the box filled with the window art */
static void box_frame(struct box *b)
{
	int across = b->w / 8, down = b->sh / 8;
	int wide = b->sw / 8, x, y;

	for (y = 0; y < down; y++)
		for (x = 0; x < across; x++) {
			int tile = x / wide * wide * down + y * wide + x % wide;
			int piece = frame_piece(x, y, across, down, 0);

			memcpy(b->tiles + tile * 16, frame_tiles() + piece * 16,
			       32);
		}
	b->used = b->w;
	b->dirty = true;
}

/* what a list's cursor is on, kept while it is asked for each frame */
static struct {
	char by[32], text[400];
	uint64_t seen, since;
	int rows;
	int page;
	uint16_t item;
	bool on;
} hint;
/* a window of a long hint stays up this long */
#define HINT_MS 3000
/* the tab is drawn every 16 frames when nothing is pressed */
#define HINT_KEEP_MS 700

void hud_hint(const char *by, const char *text, uint16_t item)
{
	uint64_t now = xi_ms();

	hint.seen = now;
	if (hint.on && hint.item == item && !strcmp(hint.text, text) &&
	    !strcmp(hint.by, by))
		return;
	hint.item = item;
	snprintf(hint.by, sizeof(hint.by), "%s", by);
	snprintf(hint.text, sizeof(hint.text), "%s", text);
	hint.on = true;
	hint.since = now;
	hint.rows = 0;
	talk_changed = true;
}

/* the type of what was said, and how long each window of it stays up */
static enum dialog_type said_type(void)
{
	return subtitle ? DIALOG_CUTSCENE : DIALOG_SAY;
}

static uint64_t said_ms(void)
{
	return dialogopt_auto(said_type()) * 1000;
}

void hud_say(const char *by, const char *text)
{
	uint64_t now = xi_ms();
	bool more = said.text[0] && (!said_ms() || now - said.at < said_ms()) &&
		    !strcmp(said.by, by ? by : "");
	size_t n = more ? strlen(said.text) : 0;

	if (n + strlen(text) + 2 > sizeof(said.text)) {
		more = false;
		n = 0;
	}
	snprintf(said.by, sizeof(said.by), "%s", by ? by : "");
	snprintf(said.text + n, sizeof(said.text) - n, "%s%s", more ? "\n" : "",
		 text);
	if (!more)
		said.page = said.adv = 0;
	said.at = now;
	said.note = false;
	talk_changed = true;
}

void hud_note(const char *by, const char *text)
{
	hud_say(by, text);
	said.note = true;
}

bool hud_talking(void)
{
	return !event.on && said.text[0] && said.by[0];
}

bool hud_say_next(void)
{
	if (event.on || !said.text[0])
		return false;
	/* the next window of the line, or none left: the box goes */
	said.adv++;
	talk_changed = true;
	return !said.note;
}

void hud_event(const char *speaker, const char *text, int skip)
{
	if (!text) {
		talk_changed |= event.on;
		event.on = false;
		return;
	}
	if (!speaker)
		speaker = "";
	if (event.on && event.skip == skip && !strcmp(event.by, speaker) &&
	    !strncmp(event.text, text, sizeof(event.text) - 1))
		return;
	snprintf(event.by, sizeof(event.by), "%s", speaker);
	snprintf(event.text, sizeof(event.text), "%s", text);
	event.skip = skip;
	event.on = true;
	talk_changed = true;
}

/* the nearest of the talk box's colours to 4-bit r, g, b */
static int icon_colour(const struct box *b, int r, int g, int bl)
{
	const u16 *pal = SPRITE_PALETTE + b->pal * 16;
	int i, best = 1, far = 1 << 30;

	r = r * 31 / 15;
	g = g * 31 / 15;
	bl = bl * 31 / 15;
	for (i = 1; i < 16; i++) {
		int dr = r - (pal[i] & 31);
		int dg = g - ((pal[i] >> 5) & 31);
		int db = bl - ((pal[i] >> 10) & 31);
		int d = dr * dr + dg * dg + db * db;

		if (d < far) {
			far = d;
			best = i;
		}
	}
	return best;
}

/*
 * item's icon at px, py in the box's own colours, as no sprite palette
 * is free for it. Kept from the last ask, as a long hint is drawn again
 * for each window of it.
 */
static bool talk_icon(struct box *b, int px, int py, uint16_t item)
{
	static uint16_t was, pix[ICON_PX * ICON_PX];
	static bool had;
	int x, y;

	if (item != was) {
		was = item;
		had = icon_read(item, pix);
	}
	if (!item || !had)
		return false;
	for (y = 0; y < ICON_PX; y++)
		for (x = 0; x < ICON_PX; x++) {
			u16 v = pix[y * ICON_PX + x];

			if ((v & 15) >= 8)
				put_pixel(b, px + x, py + y,
					  icon_colour(b, v >> 12, (v >> 8) & 15,
						      (v >> 4) & 15));
		}
	return true;
}

/*
 * The speaker and the rows from skip on, with item's icon before the
 * speaker if item is not 0; returns the rows in all
 */
static int talk_draw(const char *by, const char *text, int skip,
		     enum dialog_type type, uint16_t item)
{
	bool band = dialogopt_band(type);
	struct box *b = &boxes[TALK];
	char line[PAGE_COLS + 1];
	const char *p;
	int row = 0, rows = 0, top = 0, head, name_x = 8;

	band_on = band;
	if (band) {
		for (p = text; *p; row++)
			p = page_line(p, line);
		rows = row - skip < HUD_TALK_ROWS ? row - skip : HUD_TALK_ROWS;
		/* an icon makes the speaker's row 18 pixels, not 12 */
		head = !by[0] ? 2 : item ? 18 : 12;
		band_h = (by[0] ? head : 4) + 10 * rows;
		top = b->sh - band_h;
		b->pal = PAL;
		box_clear(b);
		if (talk_icon(b, 8, top + 1, item))
			name_x = 28;
		if (by[0])
			box_edged(b, name_x, top + (item ? 6 : 2), by, GOLD);
		top += head;
		row = 0;
	} else {
		b->pal = FRAME_PAL;
		box_frame(b);
		if (talk_icon(b, 8, 2, item))
			name_x = 28;
		box_text(b, name_x, 6, by, FRAME_GOLD);
	}
	while (*text) {
		text = page_line(text, line);
		if (row >= skip && row < skip + HUD_TALK_ROWS) {
			if (band)
				box_edged(b, 8, top + 10 * (row - skip), line,
					  WHITE);
			else
				box_text(b, 8, 18 + 10 * (row - skip), line,
					 FRAME_WHITE);
		}
		row++;
	}
	return row;
}

void hud_subtitle(bool on)
{
	if (on == subtitle)
		return;
	subtitle = on;
	talk_changed = true;
}

/*
 * An event's line while it has one, else what was said, a window of rows
 * at a time.
 */
static void talk_update(void)
{
	struct box *b = &boxes[TALK];
	int page = said.text[0] ? said.adv : 0;

	if (said.text[0] && said_ms())
		page += (int)((xi_ms() - said.at) / said_ms());

	/* a list's description goes over what was said, which comes back */
	if (hint.on && xi_ms() - hint.seen > HINT_KEEP_MS) {
		hint.on = false;
		talk_changed = true;
	}
	if (event.on) {
		if (talk_changed)
			talk_draw(event.by, event.text, event.skip,
				  subtitle ? DIALOG_CUTSCENE : DIALOG_EVENT, 0);
		b->shown = true;
	} else if (hint.on) {
		int pages = hint.rows > HUD_TALK_ROWS ?
				    (hint.rows + HUD_TALK_ROWS - 1) /
					    HUD_TALK_ROWS :
				    1;
		int shown = (int)((xi_ms() - hint.since) / HINT_MS) % pages;

		if (talk_changed || shown != hint.page) {
			hint.page = shown;
			hint.rows = talk_draw(hint.by, hint.text,
					      shown * HUD_TALK_ROWS, DIALOG_SAY,
					      hint.item);
		}
		b->shown = true;
	} else if (!said.text[0]) {
		b->shown = false;
	} else if (talk_changed || page != said.page) {
		said.page = page;
		b->shown = talk_draw(said.by, said.text, page * HUD_TALK_ROWS,
				     said_type(), 0) > page * HUD_TALK_ROWS;
		if (!b->shown)
			said.text[0] = 0;
	}
	talk_changed = false;
}

/* a slot: its kind's colour, two letters of its name, a border */
/* a recast's seconds, or its minutes from 100 seconds on */
static void wait_text(char *out, size_t size, unsigned int seconds)
{
	if (seconds < 100)
		snprintf(out, size, "%u", seconds);
	else
		snprintf(out, size, "%um", (seconds + 59) / 60);
}

static void draw_slot(struct box *b, const struct hud_slot *s, bool lit)
{
	static const u8 kinds[HB_KINDS] = { CLEAR, BLUE,  ORANGE, PURPLE,
					    RED,   GREEN, CYAN };
	char two[8];
	int x, y, n;

	box_clear(b);
	for (y = 0; y < 16; y++)
		for (x = 0; x < 16; x++) {
			bool edge = !x || !y || x == 15 || y == 15;
			int fill = !s->name ? ((x + y) & 1 ? PANEL : CLEAR) :
				   !s->ready || s->kind >= HB_KINDS ?
					      BAR_BACK :
					      kinds[s->kind];

			put_pixel(b, x, y, edge ? (lit ? GOLD : GREY) : fill);
		}
	if (!s->name)
		return;
	if (!s->ready && s->wait) {
		wait_text(two, sizeof(two), s->wait);
		n = (int)strlen(two);
		/* three letters fit only narrowed */
		box_text_sized(b, (16 - n * (n > 2 ? 5 : 8)) / 2, 4, two, WHITE,
			       n > 2 ? 5 : 8, 8, false);
		return;
	}
	snprintf(two, sizeof(two), "%.2s", s->name);
	box_text(b, 0, 4, two, s->ready ? WHITE : GREY);
}

/* what a slot last showed; a zero kind and no name before the first */
struct shown_slot {
	char name[14];
	uint8_t kind;
	uint16_t wait;
	bool ready, lit, drawn;
};

/* whether the slot no longer shows s, which is noted */
static bool slot_changed(struct shown_slot *was, const struct hud_slot *s,
			 bool lit)
{
	const char *name = s->name ? s->name : "";

	if (was->drawn && was->kind == s->kind && was->ready == s->ready &&
	    was->wait == s->wait && was->lit == lit &&
	    !strncmp(was->name, name, sizeof(was->name) - 1))
		return false;
	was->wait = s->wait;
	strncpy(was->name, name, sizeof(was->name) - 1);
	was->kind = s->kind;
	was->ready = s->ready;
	was->lit = lit;
	was->drawn = true;
	return true;
}

void hud_bar_hide(void)
{
	int i;

	for (i = 0; i < 2 * HB_SLOTS; i++)
		boxes[SLOT + i].shown = false;
	boxes[NAMES].shown = fish_shown;
}

void hud_bar(const struct hud_slot slot[2][HB_SLOTS], int held)
{
	static const char *const button[HB_SLOTS] = {
		"Up", "Lf", "Rt", "Dn", "X", "Y", "A", "B",
	};
	static struct shown_slot was[2 * HB_SLOTS], listed[HB_SLOTS];
	struct box *names = &boxes[NAMES];
	bool changed = false;
	char name[16];
	int side, k;

	for (side = 0; side < 2; side++)
		for (k = 0; k < HB_SLOTS; k++) {
			const struct hud_slot *s = &slot[side][k];
			int i = side * HB_SLOTS + k;
			bool lit = held == side + 1;

			boxes[SLOT + i].shown = true;
			if (slot_changed(&was[i], s, lit))
				draw_slot(&boxes[SLOT + i], s, lit);
		}
	names->shown = held || fish_shown;
	if (!held || fish_shown) {
		memset(listed, 0, sizeof(listed));
		return;
	}
	for (k = 0; k < HB_SLOTS; k++)
		changed |= slot_changed(&listed[k], &slot[held - 1][k], false);
	if (!changed)
		return;
	box_clear(names);
	/* the D-pad's in the left column, the face buttons' in the right */
	for (k = 0; k < HB_SLOTS; k++) {
		const struct hud_slot *s = &slot[held - 1][k];
		int x = k / 4 * 128, y = k % 4 * 8;

		box_text(names, x + 4, y, button[k], GOLD);
		snprintf(name, sizeof(name), "%.13s", s->name ? s->name : "-");
		box_text(names, x + 24, y, name, s->ready ? WHITE : GREY);
	}
	/* the panel behind spans the box */
	names->used = names->w;
}

void hud_fish(const struct fish_view *v)
{
	static struct fish_view was;
	struct box *b = &boxes[NAMES];
	char time[16];
	const char *act = "";
	int colour = WHITE;

	if (!v) {
		if (fish_shown)
			b->shown = false;
		fish_shown = false;
		return;
	}
	b->shown = true;
	if (fish_shown && was.percent == v->percent &&
	    was.seconds == v->seconds && was.arrow == v->arrow &&
	    was.golden == v->golden && was.reel == v->reel)
		return;
	fish_shown = true;
	was = *v;
	if (v->arrow != FISH_NO_ARROW) {
		act = v->arrow == FISH_LEFT ? "<<<<  LEFT" : "RIGHT  >>>>";
		colour = v->golden ? GOLD : WHITE;
	} else if (v->reel) {
		act = "A: reel in";
		colour = GOLD;
	}
	box_clear(b);
	box_text(b, 4, 0, "Fish", WHITE);
	snprintf(time, sizeof(time), "%d s", v->seconds);
	box_text(b, b->w - 4 - 8 * (int)strlen(time), 0, time,
		 v->seconds <= 10 ? RED : WHITE);
	box_bar(b, 4, 8, b->w - 8, v->percent, GREEN);
	box_text(b, (b->w - 8 * (int)strlen(act)) / 2, 16, act, colour);
	box_text(b, 4, 24, "B: let go", GREY);
	/* the panel behind spans the box */
	b->used = b->w;
}

/* the dial: a dithered ellipse with a rim */
static void draw_dial(struct box *b)
{
	const int rx = HUD_DIAL_RX, ry = HUD_DIAL_RY;
	int x, y;

	for (y = -ry; y <= ry; y++)
		for (x = -rx; x <= rx; x++) {
			int d = x * x * ry * ry + y * y * rx * rx;
			int all = rx * rx * ry * ry;
			int c;

			if (d > all)
				continue;
			c = d > all - all / 8 ? GREY :
			    (x + y) & 1	      ? PANEL :
						CLEAR;
			put_pixel(b, HUD_DIAL_X + x, HUD_DIAL_Y + y, c);
		}
}

/*
 * The weather's signs, 8 x 8: '#' in the weather's colour, 'g' grey. The
 * strong weathers show theirs twice, as the game does.
 */
enum sign {
	SIGN_SUN,
	SIGN_CLOUD,
	SIGN_FOG,
	SIGN_RAIN,
	SIGN_WIND,
	SIGN_SNOW,
	SIGN_BOLT,
	SIGN_STAR,
	SIGN_MOON
};
static const char signs[][8][9] = {
	[SIGN_SUN] = { "...#....", ".#...#..", "..###...", "#.###.#.",
		       "..###...", ".#...#..", "...#....", "........" },
	[SIGN_CLOUD] = { "........", "...##...", "..####..", ".######.",
			 "########", "########", ".######.", "........" },
	[SIGN_FOG] = { "........", "######..", "........", "..######",
		       "........", "######..", "........", "..######" },
	[SIGN_RAIN] = { "..gg....", ".gggg.g.", "gggggggg", ".gggggg.",
			"........", "#..#..#.", ".#..#..#", "#..#..#." },
	[SIGN_WIND] = { "........", "#####...", ".....#..", "#######.",
			"......#.", "..####..", "........", "........" },
	[SIGN_SNOW] = { "#..#..#.", ".#.#.#..", "..###...", "#######.",
			"..###...", ".#.#.#..", "#..#..#.", "........" },
	[SIGN_BOLT] = { "....##..", "...##...", "..##....", ".#####..",
			"...##...", "..##....", ".##.....", ".#......" },
	[SIGN_STAR] = { "...#....", "...#....", "..###...", "#######.",
			"..###...", "...#....", "...#....", "........" },
	[SIGN_MOON] = { "..###...", ".##.....", "##......", "##......",
			"##......", ".##.....", "..###...", "........" },
};

/* by weather number: its sign, its colour and whether it shows twice */
static const struct {
	uint8_t sign, colour, twice;
} weather_signs[] = {
	[1] = { SIGN_SUN, GOLD, 0 },
	[2] = { SIGN_CLOUD, WHITE, 0 },
	[3] = { SIGN_FOG, GREY, 0 },
	[4] = { SIGN_SUN, ORANGE, 0 },
	[5] = { SIGN_SUN, ORANGE, 1 },
	[6] = { SIGN_RAIN, BLUE, 0 },
	[7] = { SIGN_RAIN, BLUE, 1 },
	[8] = { SIGN_WIND, ORANGE, 0 },
	[9] = { SIGN_WIND, ORANGE, 1 },
	[10] = { SIGN_WIND, PALE_GREEN, 0 },
	[11] = { SIGN_WIND, PALE_GREEN, 1 },
	[12] = { SIGN_SNOW, CYAN, 0 },
	[13] = { SIGN_SNOW, CYAN, 1 },
	[14] = { SIGN_BOLT, PURPLE, 0 },
	[15] = { SIGN_BOLT, PURPLE, 1 },
	[16] = { SIGN_STAR, WHITE, 0 },
	[17] = { SIGN_STAR, WHITE, 1 },
	[18] = { SIGN_MOON, PURPLE, 0 },
	[19] = { SIGN_MOON, PURPLE, 1 },
};

/* a sign at px, py with a dark edge, to read on the map */
static void draw_sign(struct box *b, int px, int py, int sign, int colour)
{
	int x, y;

	for (y = 0; y < 8; y++)
		for (x = 0; x < 8; x++)
			if (signs[sign][y][x] != '.') {
				put_pixel(b, px + x - 1, py + y, BAR_BACK);
				put_pixel(b, px + x + 1, py + y, BAR_BACK);
				put_pixel(b, px + x, py + y - 1, BAR_BACK);
				put_pixel(b, px + x, py + y + 1, BAR_BACK);
			}
	for (y = 0; y < 8; y++)
		for (x = 0; x < 8; x++)
			if (signs[sign][y][x] != '.')
				put_pixel(b, px + x, py + y,
					  signs[sign][y][x] == 'g' ? GREY :
								     colour);
}

/* the weather's sign in the radar's top corners, clear of the dial */
static void draw_weather(struct box *b, int weather)
{
	int n = (int)ARRAY_SIZE(weather_signs);

	if (weather <= 0 || weather >= n)
		return;
	draw_sign(b, 1, 1, weather_signs[weather].sign,
		  weather_signs[weather].colour);
	if (weather_signs[weather].twice)
		draw_sign(b, b->w - 9, 1, weather_signs[weather].sign,
			  weather_signs[weather].colour);
}

/* whether the radar no longer shows these, which are noted */
static bool radar_changed(const struct hud_mark *mark, int n, const char *time,
			  const char *square, int weather)
{
	static struct hud_mark was[64];
	static char time_was[8], square_was[16];
	static int count = -1, weather_was;
	bool same;
	int i;

	same = n == count && weather == weather_was &&
	       !strcmp(time_was, time) && !strcmp(square_was, square);
	for (i = 0; same && i < n; i++)
		same = was[i].x == mark[i].x && was[i].y == mark[i].y &&
		       was[i].letter == mark[i].letter &&
		       was[i].colour == mark[i].colour;
	if (same)
		return false;
	count = n <= 64 ? n : -1;
	if (count > 0)
		memcpy(was, mark, n * sizeof(*mark));
	weather_was = weather;
	snprintf(time_was, sizeof(time_was), "%s", time);
	snprintf(square_was, sizeof(square_was), "%s", square);
	return true;
}

void hud_radar(const struct hud_mark *mark, int n, const char *time,
	       const char *square, int weather)
{
	/* the dial alone, drawn the first time and copied after */
	static u16 dial[64 * 64 / 4];
	static bool drawn;
	struct box *b = &boxes[RADAR];
	int i, x, y;

	b->shown = true;
	if (!radar_changed(mark, n, time, square, weather))
		return;
	if (!drawn) {
		box_clear(b);
		draw_dial(b);
		memcpy(dial, b->tiles, sizeof(dial));
		drawn = true;
	}
	memcpy(b->tiles, dial, sizeof(dial));
	b->dirty = true;
	for (i = 0; i < n; i++) {
		const struct hud_mark *m = &mark[i];

		if (m->letter) {
			char letter[2] = { m->letter, 0 };

			box_edged(b, m->x - 4, m->y - 4, letter,
				  nearest(m->colour));
			continue;
		}
		for (y = -1; y <= 1; y++)
			for (x = -1; x <= 1; x++)
				put_pixel(b, m->x + x, m->y + y,
					  nearest(m->colour));
	}
	box_edged(b, (b->w - 8 * (int)strlen(time)) / 2, 45, time, WHITE);
	box_edged(b, (b->w - 8 * (int)strlen(square)) / 2, 55, square, GOLD);
	draw_weather(b, weather);
	b->used = b->w;
}

_Static_assert(NPC_FX_TEX + NPC_FX_CELLS * 64 * 64 / 2 <= NPC_NAME_TEX,
	       "the effects' textures run into the names'");
_Static_assert(NPC_NAME_TEX + HUD_LABELS * LABEL_BYTES <= TEX_D + 0x20000,
	       "the names' textures run out of bank D");

/* while on, only the talk box is drawn */
static bool all_hidden;

/* The size of tag k's letters at depth, was the size it has. */
static int label_size(int was, int depth)
{
	int size = nametag_size(), far = size;

	if (!map_is_3d())
		return size;
	if (depth >= LABEL_SMALL - (was > size ? LABEL_STAY : 0))
		far++;
	if (depth >= LABEL_TINY - (was > size + 1 ? LABEL_STAY : 0))
		far++;
	return far < NAMETAG_SIZES ? far : NAMETAG_SIZES - 1;
}

/* Stands tag k in the 3D map, w pixels of it. */
static void label_stand(int k, int w, int x, int y, int depth)
{
	const struct box *b = &boxes[LABEL + k];
	struct map3d_sprite s = {
		.x = x,
		.y = y,
		.dx = b->x - x,
		.dy = b->y - y,
		.w = w,
		.h = LABEL_H,
		.depth = depth,
		/* 128 x 16, colour 0 clear */
		.texture = (NPC_NAME_TEX + k * LABEL_BYTES) >> 3 | 4 << 20 |
			   1 << 23 | TEX_16 << 26 | 1 << 29,
		.palette = NPC_NAME_PALETTE / 16,
		.alpha = 31,
		.flat = true,
	};

	map3d_sprite(&s);
}

void hud_labels_refresh(void)
{
	int k;

	for (k = 0; k < HUD_LABELS; k++)
		boxes[LABEL + k].dirty = true;
}

void hud_labels_vblank(void)
{
	static bool was_3d;
	bool any = false;
	int k, row, col;

	if (map_is_3d() != was_3d) {
		was_3d = !was_3d;
		hud_labels_refresh();
	}
	if (!was_3d)
		return;
	for (k = 0; k < HUD_LABELS; k++)
		any |= boxes[LABEL + k].shown && boxes[LABEL + k].dirty;
	if (!any)
		return;
	vramSetBankD(VRAM_D_LCD);
	for (k = 0; k < HUD_LABELS; k++) {
		struct box *b = &boxes[LABEL + k];
		/* a tile's row of 8 pixels is a word */
		const uint32_t *from = (const uint32_t *)b->tiles;
		vuint32 *to = (vuint32 *)VRAM_D +
			      (NPC_NAME_TEX - TEX_D + k * LABEL_BYTES) / 4;
		int wide = b->sw / 8, tiles = wide * LABEL_H / 8;

		if (!b->shown || !b->dirty)
			continue;
		for (row = 0; row < LABEL_H; row++)
			for (col = 0; col < LABEL_W / 8; col++)
				*to++ = from[(col / wide * tiles +
					      row / 8 * wide + col % wide) *
						     8 +
					     row % 8];
		b->dirty = false;
	}
	vramSetBankD(VRAM_D_TEXTURE_SLOT3);
	vramSetBankF(VRAM_F_LCD);
	for (k = 0; k < 16; k++)
		VRAM_F[NPC_NAME_PALETTE / 2 + k] = palette[k];
	vramSetBankF(VRAM_F_TEX_PALETTE);
}

void hud_label(int k, const char *name, int hpp, int x, int y, int depth)
{
	static struct {
		char name[40];
		int hpp, size;
	} was[HUD_LABELS];
	struct box *b = &boxes[LABEL + k];
	static const uint8_t across[NAMETAG_SIZES] = { 8, 6, 5 };
	static const uint8_t down[NAMETAG_SIZES] = { 8, 7, 6 };
	/* the HP bar's length, and the gap from the head to the tag */
	static const uint8_t bars[NAMETAG_SIZES] = { 40, 30, 25 };
	static const uint8_t gaps[NAMETAG_SIZES] = { 5, 4, 3 };
	int size = label_size(was[k].size, depth);
	int step = across[size], tall = down[size], bar = bars[size];
	int n, w, tx, ty;

	b->shown = name;
	if (!name)
		return;
	n = strlen(name);
	if (n > (b->w - 2) / step)
		n = (b->w - 2) / step;
	w = n * step + 2 > bar ? n * step + 2 : bar;
	b->x = x - w / 2;
	/* the bar's room is under the name; with no bar the name drops */
	b->y = y - LABEL_H - gaps[size] + (hpp < 0 ? 6 : 0);
	if (map_is_3d() && !all_hidden)
		label_stand(k, w, x, y, depth);
	if (was[k].hpp == hpp && was[k].size == size &&
	    !strncmp(was[k].name, name, sizeof(was[k].name) - 1))
		return;
	strncpy(was[k].name, name, sizeof(was[k].name) - 1);
	was[k].hpp = hpp;
	was[k].size = size;
	box_clear(b);
	/* no panel behind it: a dark edge keeps it readable on the map */
	tx = (w - n * step) / 2;
	ty = 9 - tall;
	box_text_sized(b, tx - 1, ty, name, BAR_BACK, step, tall, step < 8);
	box_text_sized(b, tx + 1, ty, name, BAR_BACK, step, tall, step < 8);
	box_text_sized(b, tx, ty - 1, name, BAR_BACK, step, tall, step < 8);
	box_text_sized(b, tx, ty + 1, name, BAR_BACK, step, tall, step < 8);
	box_text_sized(b, tx, ty, name, WHITE, step, tall, step < 8);
	if (hpp >= 0)
		box_bar(b, (w - bar) / 2, 10, bar, hpp, hpp > 25 ? GREEN : RED);
}

/* the target's arrow: 13 pixels across, 7 down, pointing down */
static void draw_mark(struct box *b, int colour)
{
	int r, c;

	box_clear(b);
	for (r = 0; r < 7; r++)
		for (c = r; c <= 12 - r; c++)
			put_pixel(b, c + 1, r, BAR_BACK);
	for (r = 1; r < 6; r++)
		for (c = r + 1; c <= 11 - r; c++)
			put_pixel(b, c + 1, r, colour);
}

void hud_mark(bool shown, int x, int y, bool over_label, bool locked)
{
	static const uint8_t bob[8] = { 0, 0, 1, 2, 2, 2, 1, 0 };
	static int was = -1;
	static unsigned int frame;
	struct box *b = &boxes[MARK];
	int colour = locked ? RED : GOLD;

	if (over_label && boxes[LABEL].shown)
		y = boxes[LABEL].y;
	b->shown = shown && x > -16 && x < SCREEN_WIDTH + 16 && y > 0 &&
		   y < SCREEN_HEIGHT + 8;
	if (!b->shown)
		return;
	if (colour != was) {
		draw_mark(b, colour);
		was = colour;
	}
	frame++;
	b->x = x - 7;
	b->y = y - 9 - bob[frame / 6 % 8];
}

/* an effect's four tiles into b, false without them */
static bool read_icon(struct box *b, int effect)
{
	static FILE *f;
	static bool tried;
	static uint32_t count;
	char path[64], head[8];

	if (!tried) {
		tried = true;
		snprintf(path, sizeof(path), "%s/effect_icons.bin", data_dir());
		f = fopen(path, "rb");
		if (f && fread(head, 1, 8, f) == 8 && !memcmp(head, "XNI1", 4))
			memcpy(&count, head + 4, 4);
	}
	return (uint32_t)effect < count &&
	       !fseek(f, 8 + 128 * effect, SEEK_SET) &&
	       fread(b->tiles, 1, 128, f) == 128;
}

void hud_effects(const uint16_t *effect, const int *left, int n)
{
	static uint32_t was[HUD_EFFECTS];
	char s[4];
	int k;

	for (k = 0; k < HUD_EFFECTS; k++) {
		struct box *b = &boxes[EFFECT + k];
		int seconds = k < n && left[k] < 60 ? left[k] : -1;
		uint32_t now;

		b->shown = k < n;
		if (!b->shown)
			continue;
		now = effect[k] | (uint32_t)(seconds + 1) << 16;
		if (was[k] == now)
			continue;
		was[k] = now;
		/* 8 a row, from the right edge */
		b->x = SCREEN_WIDTH - 4 - 16 - k % 8 * 17;
		b->y = 4 + k / 8 * 17;
		box_clear(b);
		if (!read_icon(b, effect[k]))
			continue;
		b->used = b->w;
		if (seconds >= 0) {
			snprintf(s, sizeof(s), "%d", seconds);
			box_edged(b, b->w - 8 * (int)strlen(s), 8, s, WHITE);
		}
	}
}

static SpriteSize shape(const struct box *b)
{
	switch (b->sh) {
	case 64:
		return SpriteSize_64x64;
	case 32:
		return SpriteSize_64x32;
	case 8:
		return SpriteSize_32x8;
	default:
		return b->sw == 16 ? SpriteSize_16x16 : SpriteSize_32x16;
	}
}

static int put(int j, int x, int y, SpriteSize size, int pal, u16 *gfx)
{
	if (j > LAST_OAM)
		return j;
	oamSet(&oamMain, j, x, y, 0, pal, size, SpriteColorFormat_16Color, gfx,
	       -1, false, false, false, false, false);
	return j + 1;
}

/* the talk window covers the foot, where these are */
static bool under_talk(int i)
{
	return boxes[TALK].shown && i >= SLOT && i <= RADAR;
}

void hud_hide(bool on)
{
	all_hidden = on;
}

void hud_draw(void)
{
	int i, k, j = FIRST_OAM, pass;
	bool three_d = map_is_3d();

	talk_update();
	/* the cast bar goes over the talk box, which a spell's own help is */
	boxes[CAST].y = !boxes[TALK].shown ? places[CAST].y :
			band_on		   ? SCREEN_HEIGHT - band_h - 10 :
					     places[TALK].y - 10;
	/* text first, as the lower entry shows in front; then the panels */
	for (pass = 0; pass < 2; pass++) {
		for (i = 0; i < BOXES; i++) {
			struct box *b = &boxes[i];
			int n = (b->used + b->sw - 1) / b->sw;

			if (!b->shown || under_talk(i) ||
			    (three_d && i >= LABEL && i < EFFECT) ||
			    (all_hidden && i != TALK) ||
			    (pass && i != CAST && i != NAMES))
				continue;
			for (k = 0; k < n; k++)
				j = put(j, b->x + b->sw * k, b->y, shape(b),
					pass ? PAL : b->pal,
					pass ? PANEL_GFX :
					       b->gfx + k * b->sw * b->sh / 4);
		}
	}
	if (band_on && boxes[TALK].shown) {
		int y;

		for (y = 192 - 32; y > 192 - band_h - 32; y -= 32)
			for (k = 0; k < 4; k++)
				j = put(j, 64 * k, y, SpriteSize_64x32, PAL,
					PANEL_GFX);
	}
	for (; j <= LAST_OAM; j++)
		oamClearSprite(&oamMain, j);
}

static void copy_box(struct box *b)
{
	int k;

	if (!b->dirty)
		return;
	for (k = 0; k < b->w * b->sh / 4; k++)
		b->gfx[k] = b->tiles[k];
	b->dirty = false;
}

void hud_vblank(void)
{
	bool three_d = map_is_3d();
	int i;

	for (i = 0; i < BOXES; i++)
		if (!three_d || i < LABEL || i >= EFFECT)
			copy_box(&boxes[i]);
}
