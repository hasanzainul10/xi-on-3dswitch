#include <nds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "../../3ds/page.h"
#include "data.h"
#include "fx.h"
#include "map.h"
#include "map3d.h"
#include "npc.h"
#include "photo.h"

/*
 * The capture unit can write only 256x64 pixels into the little video
 * memory left over, so a picture is three strips. The view is shifted up
 * by a strip between them. Bank D's tail holds the effects' cells and is
 * the one place a strip fits.
 */
#define STRIPS 3
#define STRIP_H 64
#define STRIP_WORDS (256 * STRIP_H)
#define TAIL_OFFSET 3 /* units of 32 KB */
#define TAIL_WORDS (TAIL_OFFSET * 0x4000)
#define SETTLE_FRAMES 3

enum state { IDLE, SETTLE, WAIT };

static bool on;
static enum state state;
static int strip, wait;
static bool in_lcd;
static uint16_t *shot;

bool photo_active(void)
{
	return on;
}

bool photo_busy(void)
{
	return state != IDLE;
}

bool photo_enter(void)
{
	if (!map_is_3d()) {
		chat_line(0, "Photo mode needs the 3D map.");
		return false;
	}
	on = true;
	chat_line(0, "Photo: A takes a picture, B leaves.");
	return true;
}

void photo_keys(uint32_t *held, uint32_t *down)
{
	if (!on)
		return;
	if (state == IDLE) {
		if (*down & KEY_A) {
			shot = malloc(STRIPS * STRIP_WORDS * 2);
			if (!shot) {
				chat_line(0, "No memory for a picture.");
			} else {
				strip = 0;
				in_lcd = false;
				state = SETTLE;
				wait = SETTLE_FRAMES;
			}
		} else if (*down & KEY_B) {
			on = false;
		}
	}
	*held &= ~(KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT | KEY_A);
	*down = 0;
}

static void put32(FILE *f, uint32_t v)
{
	fputc(v & 255, f);
	fputc(v >> 8 & 255, f);
	fputc(v >> 16 & 255, f);
	fputc(v >> 24, f);
}

static void put16(FILE *f, unsigned int v)
{
	fputc(v & 255, f);
	fputc(v >> 8 & 255, f);
}

/* Writes the picture as photos/photoNNNN.bmp, a number higher than any. */
static void save(void)
{
	static int next;
	char path[96];
	struct stat st;
	FILE *f;
	int x, y;

	snprintf(path, sizeof(path), "%s/photos", data_dir());
	mkdir(path, 0777);
	do {
		snprintf(path, sizeof(path), "%s/photos/photo%04d.bmp",
			 data_dir(), ++next);
	} while (stat(path, &st) == 0 && next < 9999);
	f = fopen(path, "wb");
	if (!f) {
		chat_line(0, "The picture could not be saved.");
		log_line("photo: cannot write %s", path);
		return;
	}
	fputc('B', f);
	fputc('M', f);
	put32(f, 54 + 256 * 192 * 3);
	put32(f, 0);
	put32(f, 54);
	put32(f, 40);
	put32(f, 256);
	put32(f, 192);
	put16(f, 1);
	put16(f, 24);
	put32(f, 0);
	put32(f, 256 * 192 * 3);
	put32(f, 2835);
	put32(f, 2835);
	put32(f, 0);
	put32(f, 0);
	for (y = 191; y >= 0; y--) {
		uint8_t row[256 * 3];

		for (x = 0; x < 256; x++) {
			uint16_t c = shot[y * 256 + x];

			row[x * 3] = (c >> 10 & 31) * 255 / 31;
			row[x * 3 + 1] = (c >> 5 & 31) * 255 / 31;
			row[x * 3 + 2] = (c & 31) * 255 / 31;
		}
		fwrite(row, 1, sizeof(row), f);
	}
	fclose(f);
	log_line("photo: saved %s", path);
	chat_line(0, "Picture saved.");
}

static void start_capture(void)
{
	uint16_t *tail = VRAM_D + TAIL_WORDS;
	int i;

	/* so that a capture that never wrote shows */
	vramSetBankD(VRAM_D_LCD);
	for (i = 0; i < STRIP_WORDS; i++)
		tail[i] = 0;
	if (!in_lcd)
		vramSetBankD(VRAM_D_TEXTURE_SLOT3);
	REG_DISPCAPCNT = DCAP_ENABLE | DCAP_MODE(DCAP_MODE_A) |
			 DCAP_SRC_A(DCAP_SRC_A_3DONLY) |
			 DCAP_SIZE(DCAP_SIZE_256x64) |
			 DCAP_OFFSET(TAIL_OFFSET) | DCAP_BANK(DCAP_BANK_VRAM_D);
}

/* True when the capture wrote something. */
static bool take_strip(void)
{
	const uint16_t *tail = VRAM_D + TAIL_WORDS;
	bool wrote = false;
	int i;

	vramSetBankD(VRAM_D_LCD);
	for (i = 0; i < STRIP_WORDS; i++) {
		shot[strip * STRIP_WORDS + i] = tail[i];
		wrote |= tail[i] != 0;
	}
	vramSetBankD(VRAM_D_TEXTURE_SLOT3);
	return wrote;
}

static void finish(bool ok)
{
	map3d_shift(0);
	npc_refresh();
	fx_refresh();
	if (ok)
		save();
	else
		chat_line(0, "The picture failed.");
	free(shot);
	shot = NULL;
	state = IDLE;
}

void photo_vblank(void)
{
	if (state == IDLE)
		return;
	if (state == SETTLE) {
		if (--wait > 0)
			return;
		start_capture();
		if (in_lcd)
			vramSetBankD(VRAM_D_LCD);
		state = WAIT;
		wait = 2;
		return;
	}
	if (--wait > 0 || REG_DISPCAPCNT & DCAP_ENABLE)
		return;
	if (!take_strip()) {
		if (in_lcd) {
			log_line("photo: capture wrote nothing");
			finish(false);
			return;
		}
		/* the bank must be plain video memory for the capture */
		log_line("photo: capture needs the bank as LCD");
		in_lcd = true;
		state = SETTLE;
		wait = 1;
		return;
	}
	if (++strip == STRIPS) {
		finish(true);
		return;
	}
	map3d_shift(strip * STRIP_H);
	state = SETTLE;
	wait = SETTLE_FRAMES;
}
