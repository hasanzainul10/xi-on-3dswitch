/* SPDX-License-Identifier: MIT */
/*
 * The top screen's HUD, drawn as sprites over the map: names over heads,
 * the cast bar, what is being said to us, the cross bar and the radar.
 * Colours are 0xRRGGBBAA, shown as the nearest of the
 * HUD's palette.
 */
#ifndef XINDS_HUD_H
#define XINDS_HUD_H

#include <stdbool.h>
#include <stdint.h>

#include "../../3ds/fish.h"
#include "../../3ds/hotbar.h"

/* the sprite memory and palettes, after the video banks are set */
void hud_init(void);
/* the window art's palette, again once it is read (frame.h) */
void hud_art(void);
/* the cast bar; what NULL hides it */
void hud_cast(const char *what, int percent);

/*
 * The talk window, across the foot and over the cross bar. A line said
 * shows for some seconds, by NULL or "" for no speaker; more from the
 * same speaker meanwhile follows it.
 */
void hud_say(const char *by, const char *text);
/*
 * An event's line, from its row skip on, which stays until the call with
 * text NULL.
 */
void hud_subtitle(bool on);

/*
 * A pressed: moves what was said on to its next window, or takes it
 * off. False when nothing said is up.
 */
bool hud_say_next(void);
/*
 * A text for the band to hold while it is asked for again each frame, in
 * pages of its own: a list's help on the row under the cursor, with
 * item's icon if item is not 0. An event comes first; what was said
 * comes back when the text is no longer asked for.
 */
void hud_hint(const char *by, const char *text, uint16_t item);
void hud_event(const char *speaker, const char *text, int skip);
/* how many rows of an event's line the window shows at once */
#define HUD_TALK_ROWS 4

/* one of the cross bar's slots; name NULL for an empty one */
struct hud_slot {
	const char *name;
	uint8_t kind; /* hotbar.h's HB_ */
	bool ready;
	uint16_t wait; /* the recast's seconds left; 0 for none */
};

/*
 * The cross bar: L's four slots and R's, each up, left, right and down.
 * held 1 (L) or 2 (R) lights that side and lists its names above the
 * bar. A slot on recast shows its seconds.
 */
/* the bar off the screen, as while no layer is held and it is not shown */
void hud_bar_hide(void);
void hud_bar(const struct hud_slot slot[2][HB_SLOTS], int held);
/*
 * a fish's fight, where the cross bar's names show: its stamina, the
 * time left and the arrow to press; NULL takes it down
 */
void hud_fish(const struct fish_view *v);

/* the radar's dial: its middle and half sizes, in the radar's box */
#define HUD_DIAL_X 32
#define HUD_DIAL_Y 22
#define HUD_DIAL_RX 28
#define HUD_DIAL_RY 19

/* a mark on the dial: a letter, or a dot for letter 0 */
struct hud_mark {
	uint8_t x, y;
	char letter;
	uint32_t colour;
};

/* the radar, with the time and the map's square under its dial */
void hud_radar(const struct hud_mark *mark, int n, const char *time,
	       const char *square);

/* how many names show over heads at once */
#define HUD_LABELS 8
/*
 * name tag k: a name in white with its HP bar (hpp -1 for none) under
 * it, over screen pixel x, y; name NULL hides it
 */
void hud_label(int k, const char *name, int hpp, int x, int y);
/*
 * The arrow over the target, its point at screen pixel x, y, or over
 * name tag 0 when over_label and that tag shows. Gold, or red while
 * the camera is locked on the target.
 */
void hud_mark(bool shown, int x, int y, bool over_label, bool locked);
/* how many of our status effects show */
#define HUD_EFFECTS 16
/*
 * our status effects' icons at the top right, n of them by number, from
 * tools/status_nds.py's effect_icons.bin; left the seconds until each
 * ends, shown in its last minute, or -1
 */
void hud_effects(const uint16_t *effect, const int *left, int n);
/* the HUD's OAM entries, once a frame after npc_draw() */
/* While on, only the talk box is drawn: a scene that hides the HUD. */
void hud_hide(bool on);
void hud_draw(void);
/* what changed since the last vertical blank, into VRAM */
void hud_vblank(void);

#endif
