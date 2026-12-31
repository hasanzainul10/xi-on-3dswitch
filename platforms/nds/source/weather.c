/* SPDX-License-Identifier: MIT */
#include <stdlib.h>
#include <string.h>

#include "map3d.h"
#include "settings.h"
#include "weather.h"

/*
 * The tile is in the last 128 bytes of bank G, which the HUD leaves free
 * (hud.c uses 16,000 of its 16 KB). 1D sprite mapping steps 128 bytes, so
 * there is room for one shape: it is drawn again when the kind changes.
 */
#define TILE_GFX (SPRITE_GFX + (0x10000 + 0x4000 - 128) / 2)
/* hud.c's palette, and its colours used here */
#define PAL 15
#define WHITE 1
#define GREY 2
#define ORANGE 12

/* weather numbers */
enum {
	RAIN = 6,
	SQUALL,
	DUST,
	SAND,
	WIND,
	GALES,
	SNOW,
	BLIZZARD,
	THUNDER,
	STORM,
};

enum kind { NONE, STREAK, FLAKE, GRAIN };

struct look {
	enum kind kind;
	/* sprites, speed down and across in 1/256 pixel a frame */
	int n, down, across;
};

static bool on = true;
static enum kind drawn = NONE;
static struct {
	int x, y, speed;
} drop[WEATHER_SPRITES];
static int flash, next_flash = 120;
static float last_yaw;
static unsigned int seed = 1, frame;

static unsigned int roll(unsigned int n)
{
	seed = seed * 1103515245u + 12345u;
	return (seed >> 16) % n;
}

static struct look look_of(int weather)
{
	switch (weather) {
	case RAIN:
		return (struct look){ STREAK, 12, 1536, -256 };
	case SQUALL:
	case STORM:
		return (struct look){ STREAK, 16, 2048, -640 };
	case DUST:
	case WIND:
		return (struct look){ GRAIN, 10, 128, -1280 };
	case SAND:
	case GALES:
		return (struct look){ GRAIN, 16, 256, -2048 };
	case SNOW:
		return (struct look){ FLAKE, 12, 192, 0 };
	case BLIZZARD:
		return (struct look){ FLAKE, 16, 512, -768 };
	default:
		return (struct look){ NONE, 0, 0, 0 };
	}
}

static void pixel(u16 *tile, int x, int y, int c)
{
	u16 *v = tile + (y / 8) * 16 + (y & 7) * 2 + ((x & 7) >> 2);
	int shift = (x & 3) * 4;

	*v = (u16)((*v & ~(15 << shift)) | c << shift);
}

/* the kind's shape: an 8 x 16 streak, or the top 8 x 8 for the others */
static void draw_tile(enum kind kind)
{
	u16 t[64];
	int i;

	memset(t, 0, sizeof(t));
	if (kind == STREAK) {
		for (i = 2; i < 16; i++)
			pixel(t, 5 - i / 5, i, GREY);
	} else if (kind == FLAKE) {
		pixel(t, 3, 2, WHITE);
		pixel(t, 2, 3, WHITE);
		pixel(t, 3, 3, WHITE);
		pixel(t, 4, 3, WHITE);
		pixel(t, 3, 4, WHITE);
	} else if (kind == GRAIN) {
		pixel(t, 3, 3, ORANGE);
		pixel(t, 4, 3, ORANGE);
	}
	for (i = 0; i < 64; i++)
		TILE_GFX[i] = t[i];
	drawn = kind;
}

/*
 * Puts a drop anywhere on the screen, or where it comes in: the top, or
 * the right side in a sideways wind.
 */
static void scatter(int i, bool coming, bool sideways)
{
	drop[i].x = (int)roll(SCREEN_WIDTH) << 8;
	drop[i].y = (int)roll(SCREEN_HEIGHT) << 8;
	if (coming && sideways)
		drop[i].x = SCREEN_WIDTH << 8;
	else if (coming)
		drop[i].y = -(16 << 8);
	/* two depths: the far half is slower */
	drop[i].speed = i & 1 ? 256 : 160;
}

void weather_init(void)
{
	on = strcmp(settings_get("weather", "on"), "off") != 0;
}

bool weather_on(void)
{
	return on;
}

void weather_set_on(bool value)
{
	on = value;
	settings_set("weather", on ? "on" : "off");
}

/* thunder flashes now and then, in a few bright frames */
static void lightning(int weather)
{
	static const int steps[] = { 0, 12, 4, 14, 8, 2 };

	if (weather != THUNDER && weather != STORM) {
		flash = 0;
		return;
	}
	if (next_flash > 0) {
		next_flash--;
		flash = 0;
		return;
	}
	flash = steps[-next_flash];
	if (--next_flash < -5)
		next_flash = (int)(weather == STORM ? 120 + roll(240) :
						      240 + roll(360));
}

int weather_flash(void)
{
	return flash;
}

void weather_frame(int weather, bool shown)
{
	struct look l = look_of(on && shown ? weather : 0);
	float yaw = map3d_yaw(), turn = yaw - last_yaw;
	int i, swing;

	frame++;
	lightning(on && shown ? weather : 0);
	last_yaw = yaw;
	if (turn > 180.0f)
		turn -= 360.0f;
	else if (turn < -180.0f)
		turn += 360.0f;
	/* the drops stay put in the world as the camera turns */
	swing = (int)(turn * 4.0f * 256.0f);
	if (l.kind != drawn && l.kind != NONE) {
		draw_tile(l.kind);
		for (i = 0; i < WEATHER_SPRITES; i++)
			scatter(i, false, false);
	}
	for (i = 0; i < WEATHER_SPRITES; i++) {
		int o = WEATHER_OAM + i, wobble = 0;

		if (i >= l.n) {
			oamClearSprite(&oamMain, o);
			continue;
		}
		if (l.kind == FLAKE)
			wobble = ((frame + i * 16) & 63) < 32 ? 64 : -64;
		drop[i].y += l.down * drop[i].speed >> 8;
		drop[i].x += (l.across * drop[i].speed >> 8) + wobble - swing;
		if (drop[i].y >= SCREEN_HEIGHT << 8 || drop[i].x < -(8 << 8) ||
		    drop[i].x > SCREEN_WIDTH << 8)
			scatter(i, true, l.across < -l.down);
		oamSet(&oamMain, o, drop[i].x >> 8, drop[i].y >> 8, 1, PAL,
		       l.kind == STREAK ? SpriteSize_8x16 : SpriteSize_8x8,
		       SpriteColorFormat_16Color, TILE_GFX, -1, false, false,
		       false, false, false);
	}
}
