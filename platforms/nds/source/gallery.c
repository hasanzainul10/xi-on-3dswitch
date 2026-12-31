/* SPDX-License-Identifier: MIT */
/*
 * The gallery (gallery.h). The main screen shows bank D as it is, in 15-bit
 * colour, so a picture needs no memory but the bank. The characters', the
 * effects' and the names' pictures are copied to it again afterwards.
 */
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <nds.h>

#include "data.h"
#include "fx.h"
#include "gallery.h"
#include "hud.h"
#include "map.h"
#include "npc.h"
#include "page.h"
#include "sound.h"

/* the newest are kept when there are more */
#define MOST 512
#define HEAD_BYTES 54
#define ROW_BYTES (SCREEN_WIDTH * 3)
/* rows read a frame, and the frames the cursor rests before a read */
#define ROWS_A_FRAME 16
#define REST_FRAMES 8

static uint16_t number[MOST];
static int n, at, top;
static bool shown, held;
/* the picture on the screen or on its way there, -1 for none */
static int picture = -1;
static int file = -1, row, rest;
static uint8_t *rows;

static int newest_first(const void *a, const void *b)
{
	return *(const uint16_t *)b - *(const uint16_t *)a;
}

static void list_photos(void)
{
	char path[64];
	struct dirent *e;
	DIR *d;
	int k;

	n = 0;
	snprintf(path, sizeof(path), "%s/photos", data_dir());
	d = opendir(path);
	if (!d)
		return;
	while ((e = readdir(d))) {
		unsigned int v;
		int end = 0;

		if (sscanf(e->d_name, "photo%4u.bmp%n", &v, &end) != 1 ||
		    !end || e->d_name[end])
			continue;
		if (n < MOST) {
			number[n++] = v;
			continue;
		}
		for (k = 0, end = 0; k < n; k++)
			if (number[k] < number[end])
				end = k;
		if (v > number[end])
			number[end] = v;
	}
	closedir(d);
	qsort(number, n, sizeof(number[0]), newest_first);
}

static void stop_reading(void)
{
	if (file >= 0)
		close(file);
	file = -1;
	free(rows);
	rows = NULL;
}

bool gallery_open(void)
{
	if (!map_is_3d()) {
		chat_line(0, "The gallery needs the 3D map.");
		return false;
	}
	list_photos();
	at = 0;
	top = 0;
	rest = REST_FRAMES;
	shown = true;
	return true;
}

bool gallery_shown(void)
{
	return shown;
}

void gallery_close(void)
{
	shown = false;
	stop_reading();
}

void gallery_input(uint32_t down, int touch_y)
{
	int was = at, k;

	if (down & KEY_B) {
		sound_play(SOUND_CANCEL);
		gallery_close();
		return;
	}
	if (down & KEY_TOUCH) {
		k = page_row_at(touch_y, n, top);
		if (k >= 0)
			at = k;
	} else {
		list_move(down, n, PAGE_ROWS, &at, &top);
	}
	if (at != was) {
		rest = 0;
		sound_play(SOUND_MOVE);
	}
}

static void photo_row(int k, struct row *r)
{
	snprintf(r->left, sizeof(r->left), "Picture %d", number[k]);
}

void gallery_draw(void)
{
	char corner[16] = "";

	if (n)
		snprintf(corner, sizeof(corner), "%d/%d", at + 1, n);
	page_list("Gallery", corner, n, at, top, photo_row,
		  "No pictures yet. Photo Mode takes them.",
		  "Up/Down  B back  START close");
}

static uint32_t u32_at(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Opens the picture at the cursor. False when it is not one of ours. */
static bool start_reading(void)
{
	uint8_t head[HEAD_BYTES];
	char path[64];

	stop_reading();
	picture = at;
	row = 0;
	snprintf(path, sizeof(path), "%s/photos/photo%04d.bmp", data_dir(),
		 number[at]);
	file = open(path, O_RDONLY);
	if (file < 0)
		return false;
	if (read(file, head, sizeof(head)) != sizeof(head) ||
	    memcmp(head, "BM", 2) || u32_at(head + 18) != SCREEN_WIDTH ||
	    u32_at(head + 22) != SCREEN_HEIGHT ||
	    (head[28] | head[29] << 8) != 24 || u32_at(head + 30) ||
	    lseek(file, u32_at(head + 10), SEEK_SET) < 0)
		return false;
	rows = malloc(ROWS_A_FRAME * ROW_BYTES);
	return rows;
}

void gallery_work(void)
{
	int k, x;

	if (!held || !shown)
		return;
	if (rest < REST_FRAMES) {
		rest++;
		return;
	}
	if (picture != at && !start_reading())
		goto bad;
	if (file < 0)
		return;
	if (read(file, rows, ROWS_A_FRAME * ROW_BYTES) !=
	    ROWS_A_FRAME * ROW_BYTES)
		goto bad;
	/* a BMP's first row is the bottom one */
	for (k = 0; k < ROWS_A_FRAME; k++, row++) {
		uint16_t *to =
			VRAM_D + (SCREEN_HEIGHT - 1 - row) * SCREEN_WIDTH;
		const uint8_t *from = rows + k * ROW_BYTES;

		for (x = 0; x < SCREEN_WIDTH; x++, from += 3)
			to[x] = RGB15(from[2] >> 3, from[1] >> 3,
				      from[0] >> 3) |
				BIT(15);
	}
	if (row >= SCREEN_HEIGHT)
		stop_reading();
	return;
bad:
	log_line("gallery: cannot read picture %d\n", number[at]);
	chat_line(0, "This picture could not be read.");
	stop_reading();
	dmaFillWords(0, VRAM_D, SCREEN_WIDTH * SCREEN_HEIGHT * 2);
}

void gallery_release(void)
{
	if (!held)
		return;
	held = false;
	stop_reading();
	vramSetBankD(VRAM_D_TEXTURE_SLOT3);
	REG_DISPCNT =
		(REG_DISPCNT & ~(DISPLAY_MODE_MASK | DISPLAY_VRAM_BANK(3))) |
		DISPLAY_MODE_NORMAL;
	npc_refresh();
	fx_refresh();
	hud_labels_refresh();
}

bool gallery_vblank(bool ok)
{
	if (!shown || !n || !ok || !map_is_3d()) {
		gallery_release();
		return false;
	}
	if (held)
		return true;
	held = true;
	picture = -1;
	vramSetBankD(VRAM_D_LCD);
	dmaFillWords(0, VRAM_D, SCREEN_WIDTH * SCREEN_HEIGHT * 2);
	REG_DISPCNT = (REG_DISPCNT & ~DISPLAY_MODE_MASK) | DISPLAY_MODE_FB |
		      DISPLAY_VRAM_BANK(3);
	return true;
}
