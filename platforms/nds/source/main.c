// SPDX-License-Identifier: MIT
/*
 * A viewer for one zone: the map, its roofs and its NPCs. The D-pad
 * moves the view (B held moves it faster). The cross in the middle of
 * the screen stands in for the player: the roof over it is hidden.
 */
#include <stdio.h>

#include <filesystem.h>
#include <nds.h>

#include "map.h"
#include "npc.h"

#define ZONE "nitro:/maps/235"
/* Brunhilde, in Bastok Markets, in 1/256 yalm */
static const int32_t start[3] = { -305775 * 256 / 1000, -10319 * 256 / 1000,
				  -152173 * 256 / 1000 };

static void setup_video(void)
{
	videoSetMode(MODE_5_2D);
	vramSetPrimaryBanks(VRAM_A_MAIN_BG_0x06000000,
			    VRAM_B_MAIN_BG_0x06020000,
			    VRAM_C_MAIN_BG_0x06040000,
			    VRAM_D_MAIN_BG_0x06060000);
	vramSetBankE(VRAM_E_MAIN_SPRITE);
	videoSetModeSub(MODE_0_2D);
	vramSetBankH(VRAM_H_SUB_BG);
	consoleInit(NULL, 0, BgType_Text4bpp, BgSize_T_256x256, 15, 0, false,
		    true);
}

static void stop(const char *why)
{
	printf("%s\n", why);
	for (;;)
		swiWaitForVBlank();
}

static void draw_cross(void)
{
	/* the cross is an 8 x 8 sprite in the last OAM entry */
	static const uint32_t cross[8] = {
		0x00010000, 0x00010000, 0x00010000, 0x11101110,
		0x00010000, 0x00010000, 0x00010000, 0x00000000,
	};
	uint16_t *gfx = SPRITE_GFX + 16 * 1024;
	int i;

	for (i = 0; i < 8; i++) {
		gfx[2 * i] = cross[i] & 0xFFFF;
		gfx[2 * i + 1] = cross[i] >> 16;
	}
	SPRITE_PALETTE[15 * 16 + 1] = RGB15(31, 31, 31);
	oamSet(&oamMain, SPRITE_COUNT - 1, SCREEN_WIDTH / 2 - 4,
	       SCREEN_HEIGHT / 2 - 3, 0, 15, SpriteSize_8x8,
	       SpriteColorFormat_16Color, gfx, -1, false, false, false, false,
	       false);
}

int main(void)
{
	int x, y, depth, frames = 0;

	setup_video();
	printf("XI DS\n");
	if (!nitroFSInit(NULL))
		stop("NitroFS did not start");
	if (map_open(ZONE))
		stop("no map in " ZONE);
	if (npc_open(ZONE))
		printf("no NPCs in " ZONE "\n");
	map_project(start, &x, &y, &depth);
	x -= SCREEN_WIDTH / 2;
	y -= SCREEN_HEIGHT / 2;

	for (;;) {
		int cx, cy, step;
		uint32_t held;
		bool changed;
		const char *near;

		scanKeys();
		held = keysHeld();
		step = held & KEY_B ? 6 : 2;
		if (held & KEY_LEFT)
			x -= step;
		if (held & KEY_RIGHT)
			x += step;
		if (held & KEY_UP)
			y -= step;
		if (held & KEY_DOWN)
			y += step;
		cx = x + SCREEN_WIDTH / 2;
		cy = y + SCREEN_HEIGHT / 2;

		changed = map_view(x, y);
		changed |= map_hide_roof(map_roof_at(cx, cy));
		npc_draw(x, y, changed);
		draw_cross();

		if (!(++frames & 15)) {
			near = npc_near(cx, cy, 24);
			printf("\x1b[2;0Hpixel %6d %6d\n", cx, cy);
			printf("roof %3d\n", map_roof_at(cx, cy));
			printf("%-31s\n", near ? near : "");
		}
		swiWaitForVBlank();
		bgUpdate();
		oamUpdate(&oamMain);
	}
}
