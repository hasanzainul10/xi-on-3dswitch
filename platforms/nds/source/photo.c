#include <nds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "../../3ds/page.h"
#include "data.h"
#include "map.h"
#include "photo.h"

/*
 * The capture unit writes only to a bank the 3D engine is not reading, and
 * the engine reads all four: A to C are the map's textures and D is the
 * characters', the effects' and the names'. So D's textures are lent to
 * another bank while the frame is captured into D. That is never B, which
 * holds the colour indices of the compressed textures in A and C.
 *
 * With C lent, only C's surfaces are wrong. A second shot with A's texels
 * turned over changes A's surfaces, so the pixels that stay the same are
 * not A's, and the last shot, with A lent, has those right. The engine
 * draws the last frame again until it is sent another, so the three shots
 * are of one scene.
 */
#define BLOCK_WORDS 0x1000 /* 16 KB */
#define BANK_BLOCKS 8
#define SHOT_BLOCKS 6
#define ROWS_A_BLOCK 32
/* a pixel to take from the last shot */
#define NOT_A BIT(15)
#define WHITE_OUT (1 << 14 | 16)

static bool on, asked;
/*
 * a lent bank's own textures, and the picture. A shot leaves the end of D
 * free, so the last blocks of the textures are kept there.
 */
static uint32_t *kept[SHOT_BLOCKS], *shot[SHOT_BLOCKS];

bool photo_active(void)
{
	return on;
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
	if (*down & KEY_A)
		asked = true;
	else if (*down & KEY_B)
		on = false;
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
		log_line("photo: cannot write %s\n", path);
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
		const uint16_t *from = (uint16_t *)shot[y / ROWS_A_BLOCK] +
				       y % ROWS_A_BLOCK * 256;
		uint8_t row[256 * 3];

		for (x = 0; x < 256; x++) {
			uint16_t c = from[x];

			row[x * 3] = (c >> 10 & 31) * 255 / 31;
			row[x * 3 + 1] = (c >> 5 & 31) * 255 / 31;
			row[x * 3 + 2] = (c & 31) * 255 / 31;
		}
		fwrite(row, 1, sizeof(row), f);
	}
	fclose(f);
	log_line("photo: saved %s\n", path);
	chat_line(0, "Picture saved.");
}

static void drop_blocks(void)
{
	int k;

	for (k = 0; k < SHOT_BLOCKS; k++) {
		free(kept[k]);
		kept[k] = NULL;
		free(shot[k]);
		shot[k] = NULL;
	}
}

/* Blocks, as a plain DS has seldom so much memory in one piece. */
static bool get_blocks(void)
{
	bool all = true;
	int k;

	for (k = 0; k < SHOT_BLOCKS; k++) {
		all &= !!(kept[k] = malloc(BLOCK_WORDS * 4));
		all &= !!(shot[k] = malloc(BLOCK_WORDS * 4));
	}
	return all;
}

static vuint32 *bank(int k)
{
	return (vuint32 *)VRAM_A + k * BANK_BLOCKS * BLOCK_WORDS;
}

static vuint32 *kept_at(int b)
{
	return b < SHOT_BLOCKS ? kept[b] : bank(3) + b * BLOCK_WORDS;
}

static void banks_to_cpu(void)
{
	vramSetPrimaryBanks(VRAM_A_LCD, VRAM_B_LCD, VRAM_C_LCD, VRAM_D_LCD);
}

/*
 * Moves D's textures from one bank to the next, D itself being the first.
 * The bank they leave gets its own back, and those of the next are kept.
 */
static void lend(int from_bank, int to_bank)
{
	vuint32 *from = bank(from_bank), *to = bank(to_bank);
	int b, i;

	for (b = 0; b < BANK_BLOCKS; b++) {
		vuint32 *own = kept_at(b);

		for (i = 0; i < BLOCK_WORDS; i++) {
			uint32_t t = *to;

			*to++ = *from;
			if (from_bank != 3)
				*from = own[i];
			from++;
			own[i] = t;
		}
	}
}

/* Puts the textures of D, and of the bank they were lent to, back. */
static void take_back(int k)
{
	vuint32 *from = bank(k), *to = bank(3);
	int b, i;

	for (b = 0; b < BANK_BLOCKS; b++) {
		vuint32 *own = kept_at(b);

		for (i = 0; i < BLOCK_WORDS; i++) {
			uint32_t t = own[i];

			*to++ = *from;
			*from++ = t;
		}
	}
}

/* Turns every texel of A over, or back. */
static void turn_over(void)
{
	vuint32 *at = bank(0);
	int i;

	for (i = 0; i < BANK_BLOCKS * BLOCK_WORDS; i++)
		at[i] = ~at[i];
}

/* Captures the screen into D with D's textures in bank k, A or C. */
static bool capture(int k)
{
	int tries;

	vramSetPrimaryBanks(
		k == 0 ? VRAM_A_TEXTURE_SLOT3 : VRAM_A_TEXTURE_SLOT0,
		VRAM_B_TEXTURE_SLOT1,
		k == 2 ? VRAM_C_TEXTURE_SLOT3 : VRAM_C_TEXTURE_SLOT2,
		VRAM_D_LCD);
	/* the engine starts a frame in the blank before it is shown */
	cothread_yield_irq(IRQ_VBLANK);
	REG_DISPCAPCNT = DCAP_ENABLE | DCAP_MODE(DCAP_MODE_A) |
			 DCAP_SRC_A(DCAP_SRC_A_COMPOSITED) |
			 DCAP_SIZE(DCAP_SIZE_256x192) | DCAP_OFFSET(0) |
			 DCAP_BANK(DCAP_BANK_VRAM_D);
	for (tries = 0; tries < 3; tries++) {
		cothread_yield_irq(IRQ_VBLANK);
		if (!(REG_DISPCAPCNT & DCAP_ENABLE))
			break;
	}
	banks_to_cpu();
	if (tries < 3)
		return true;
	REG_DISPCAPCNT = 0;
	return false;
}

/* Adds the shot in D, the first, second or last, to the picture. */
static void add_shot(int nth)
{
	const vuint16 *from = VRAM_D;
	int b, i;

	for (b = 0; b < SHOT_BLOCKS; b++) {
		uint16_t *to = (uint16_t *)shot[b];

		for (i = 0; i < BLOCK_WORDS * 2; i++) {
			uint16_t c = *from++ & ~NOT_A;

			if (!nth || (nth == 2 && to[i] & NOT_A))
				to[i] = c;
			else if (nth == 1 && to[i] == c)
				to[i] |= NOT_A;
		}
	}
}

void photo_vblank(void)
{
	uint16_t bright = REG_MASTER_BRIGHT;
	bool ok;

	if (!asked)
		return;
	asked = false;
	if (!get_blocks()) {
		drop_blocks();
		log_line("photo: no memory\n");
		chat_line(0, "No memory for a picture.");
		return;
	}
	/* a flash hides the wrong textures; the capture is without it */
	REG_MASTER_BRIGHT = WHITE_OUT;
	banks_to_cpu();
	lend(3, 2);
	ok = capture(2);
	add_shot(0);
	turn_over();
	ok &= capture(2);
	add_shot(1);
	turn_over();
	lend(2, 0);
	ok &= capture(0);
	add_shot(2);
	take_back(0);
	vramSetPrimaryBanks(VRAM_A_TEXTURE_SLOT0, VRAM_B_TEXTURE_SLOT1,
			    VRAM_C_TEXTURE_SLOT2, VRAM_D_TEXTURE_SLOT3);
	cothread_yield_irq(IRQ_VBLANK);
	REG_MASTER_BRIGHT = bright;
	if (ok)
		save();
	else
		chat_line(0, "The picture failed.");
	drop_blocks();
}
