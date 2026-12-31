/* SPDX-License-Identifier: MIT */
#include <nds.h>
#include <stdio.h>
#include <string.h>

#include "dialog.h"
#include "loading.h"
#include "music.h"
#include "page.h"
#include "../../3ds/chatlog.h"
#include "../../3ds/net/xinet.h"

/*
 * Frames the map must say it is ready in a row: a frame the 3D engine
 * skips says nothing is wanted.
 */
#define READY_FRAMES 8
#define LIMIT_MS 10000
/* the bar's share for the open's steps; the wait has the rest */
#define OPEN_SHARE 70

static bool shown;
static int zone, percent, ready_frames;
/* the top screen's darkening, 16 black to 0 */
static int dark;
static uint64_t began;

void loading_begin(int z)
{
	if (!shown) {
		shown = true;
		percent = 0;
		began = xi_ms();
	}
	if (z)
		zone = z;
	ready_frames = 0;
	dark = 16;
	loading_draw();
}

void loading_step(int step, int steps)
{
	if (!shown)
		return;
	percent = OPEN_SHARE * step / steps;
	loading_draw();
	music_frame();
}

void loading_tick(bool ready)
{
	if (!shown) {
		if (dark > 0)
			dark--;
		return;
	}
	ready_frames = ready ? ready_frames + 1 : 0;
	if (percent < OPEN_SHARE)
		percent = OPEN_SHARE;
	if (ready_frames >= READY_FRAMES || xi_ms() - began > LIMIT_MS) {
		shown = false;
		zone = 0;
		g_tab_dirty = 1;
		return;
	}
	/* the wait's share creeps up, so the screen is seen to be alive */
	if (percent < 95 && !(xi_ms() & 0x100))
		percent++;
	loading_draw();
}

bool loading_shown(void)
{
	return shown;
}

void loading_draw(void)
{
	const char *name = zone ? dialog_zone_name(zone) : NULL;
	int y = TAB_Y + TAB_ROWS / 2 - 2;

	page_clear(TAB_Y, TAB_Y + TAB_ROWS);
	page_frame(0, TAB_Y, PAGE_COLS, TAB_ROWS, false);
	if (name && *name)
		page_text(y, (PAGE_COLS - (int)strlen(name)) / 2, name,
			  0xFFFFFFFFu);
	page_text(y + 2, 11, "Loading...", 0x9090A0FFu);
	page_bar(y + 4, 4, PAGE_COLS - 8, percent, 0xFFFFFFFFu);
}

int loading_dark(void)
{
	return dark;
}
