/* SPDX-License-Identifier: MIT */
/*
 * The music (music.h). An .xmu is a head, then the intro's blocks and
 * the loop's, each block a channel at a time: the IMA ADPCM decoder's
 * state, then 4-bit samples (tools/music_nds.py). A block is read from
 * the card and decoded into a ring of samples in the main loop. The
 * vblank interrupt updates maxmod's stream from the ring, so a long
 * frame does not make the stream repeat its small buffer. A ring the
 * card or the map keeps empty leaves a short gap.
 */
#include <math.h>
#include <sys/param.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <maxmod9.h>
#include <nds.h>

#include "../../3ds/target.h"
#include "data.h"
#include "music.h"
#include "page.h"
#include "sound.h"

#define HEAD 24
#define MOST_CHANNELS 2
#define MOST_BLOCK 4096
/* the stream's buffer, and the ring of decoded frames (a power of 2) */
#define STREAM_SAMPLES 2048
#define RING (16 * 1024)
/* the blocks a frame may read and decode at most */
#define BLOCKS_A_FRAME 2
/* a Vana'diel hour, in Earth seconds; day is 6:00 to 18:00 */
#define HOUR_SECONDS 144.0

static bool started;
static volatile bool opened;
static FILE *file;
static int playing, channels, block, part;
static uint32_t rate, lengths[2], starts[2], done_in_part;
/* the ring: frames, channels interleaved; read and write counts */
static int16_t *ring;
static int ring_channels;
/* the track last asked for that is not on the card: not asked again */
static int missing;
static uint32_t ring_read, ring_write;
/* frames the stream wanted and the ring did not have, for the log */
static uint32_t short_frames;
static uint8_t packed[MOST_CHANNELS * (4 + MOST_BLOCK / 2)];

static const int16_t STEPS[89] = {
	7,     8,     9,     10,    11,	   12,	  13,	 14,	16,    17,
	19,    21,    23,    25,    28,	   31,	  34,	 37,	41,    45,
	50,    55,    60,    66,    73,	   80,	  88,	 97,	107,   118,
	130,   143,   157,   173,   190,   209,	  230,	 253,	279,   307,
	337,   371,   408,   449,   494,   544,	  598,	 658,	724,   796,
	876,   963,   1060,  1166,  1282,  1411,  1552,	 1707,	1878,  2066,
	2272,  2499,  2749,  3024,  3327,  3660,  4026,	 4428,	4871,  5358,
	5894,  6484,  7132,  7845,  8630,  9493,  10442, 11487, 12635, 13899,
	15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};
static const int8_t MOVES[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };

static uint32_t u32_at(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static bool next_block(void);

/* The stream's request: frames from the ring, silence past its end. */
static mm_word fill(mm_word length, mm_addr dest, mm_stream_formats format)
{
	int16_t *out = dest;
	mm_word i;
	int c;

	(void)format;
	for (i = 0; i < length; i++) {
		bool have = ring_read != ring_write;
		const int16_t *from =
			ring + (ring_read & (RING - 1)) * channels;

		for (c = 0; c < channels; c++)
			*out++ = have ? from[c] : 0;
		if (have)
			ring_read++;
		else
			short_frames++;
	}
	return length;
}

static void open_stream(void)
{
	mm_stream s = {
		.sampling_rate = rate,
		.buffer_length = STREAM_SAMPLES,
		.callback = fill,
		.format = channels == 2 ? MM_STREAM_16BIT_STEREO :
					  MM_STREAM_16BIT_MONO,
		.timer = MM_TIMER0,
		.manual = true,
	};

	mmStreamOpen(&s);
	opened = true;
}

static void stop(void)
{
	if (opened) {
		opened = false;
		mmStreamClose();
	}
	if (file)
		fclose(file);
	file = NULL;
	playing = 0;
}

void music_init(void)
{
	mm_ds_system sys = { .fifo_channel = FIFO_MAXMOD };

	if (started)
		return;
	started = true;
	sound_init(&sys);
	mmInit(&sys);
}

void music_play(int n)
{
	char path[96];
	uint8_t head[HEAD];
	uint32_t blocks;

	if (n == playing || (n && n == missing))
		return;
	stop();
	if (!n || !started)
		return;
	snprintf(path, sizeof(path), "%s/%s/%d.xmu", data_dir(),
		 isDSiMode() ? "music" : "music_ds", n);
	file = fopen(path, "rb");
	if (!file || fread(head, HEAD, 1, file) != 1 ||
	    memcmp(head, "XMU1", 4)) {
		log_line("music %d: not on the card\n", n);
		stop();
		missing = n;
		return;
	}
	rate = u32_at(head + 4);
	channels = head[8];
	block = (int)u32_at(head + 12);
	lengths[0] = u32_at(head + 16);
	lengths[1] = u32_at(head + 20);
	if (channels < 1 || channels > MOST_CHANNELS || block < 2 ||
	    block > MOST_BLOCK || block & 1 || !lengths[1] || !rate) {
		stop();
		return;
	}
	blocks = (lengths[0] + block - 1) / block;
	starts[0] = HEAD;
	starts[1] = HEAD + blocks * channels * (4 + block / 2);
	part = lengths[0] ? 0 : 1;
	done_in_part = 0;
	/* the ring for the set's channels, made once: a DS's is mono */
	if (!ring_channels) {
		ring = malloc(RING * channels * sizeof(*ring));
		ring_channels = ring ? channels : 0;
	}
	if (channels != ring_channels) {
		stop();
		return;
	}
	ring_read = ring_write = 0;
	playing = n;
	if (fseek(file, starts[part], SEEK_SET)) {
		stop();
		return;
	}
	open_stream();
	log_line("music %d: %lu Hz, %d channels\n", n, (unsigned long)rate,
		 channels);
	/* a full ring to start with, as a zone's first view holds the loop */
	while (RING - (ring_write - ring_read) >= (uint32_t)block) {
		if (!next_block()) {
			stop();
			return;
		}
	}
}

uint32_t music_short(void)
{
	uint32_t n = short_frames;

	short_frames = 0;
	return n;
}

/* Decodes one channel of a block into the ring, keep samples of it. */
static void decode(const uint8_t *p, int c, int keep)
{
	int pred = (int16_t)(p[0] | p[1] << 8), index = p[2], i;
	const uint8_t *nib = p + 4;

	for (i = 0; i < keep; i++) {
		int code = i & 1 ? nib[i / 2] >> 4 : nib[i / 2] & 15;
		int step = STEPS[index], delta = step >> 3;

		if (code & 4)
			delta += step;
		if (code & 2)
			delta += step >> 1;
		if (code & 1)
			delta += step >> 2;
		pred += code & 8 ? -delta : delta;
		pred = pred > 32767 ? 32767 : pred < -32768 ? -32768 : pred;
		index += MOVES[code & 7];
		index = index < 0 ? 0 : index > 88 ? 88 : index;
		ring[((ring_write + i) & (RING - 1)) * channels + c] =
			(int16_t)pred;
	}
}

/* Reads and decodes the next block. False when the file fails. */
static bool next_block(void)
{
	size_t bytes = channels * (4 + block / 2);
	int keep = MIN((uint32_t)block, lengths[part] - done_in_part), c;

	if (fread(packed, 1, bytes, file) != bytes)
		return false;
	for (c = 0; c < channels; c++)
		decode(packed + c * (4 + block / 2), c, keep);
	ring_write += keep;
	done_in_part += keep;
	if (done_in_part >= lengths[part]) {
		/* after the intro, and after each loop, the loop again */
		part = 1;
		done_in_part = 0;
		if (fseek(file, starts[1], SEEK_SET))
			return false;
	}
	return true;
}

void music_frame(void)
{
	int n;

	if (!playing)
		return;
	for (n = 0; n < BLOCKS_A_FRAME &&
		    RING - (ring_write - ring_read) >= (uint32_t)block;
	     n++) {
		if (!next_block()) {
			stop();
			return;
		}
	}
}

void music_irq(void)
{
	if (opened)
		mmStreamUpdate();
}

void music_pick(const struct xi_zone *z, bool dead)
{
	double seconds = z->vana_seconds + (xi_ms() - z->vana_ms) / 1000.0;
	double hour = fmod(seconds / HOUR_SECONDS, 24.0);
	int slot = dead				? XI_MUSIC_DEATH :
		   g_engaged && z->nmembers > 1 ? XI_MUSIC_PARTY_BATTLE :
		   g_engaged			? XI_MUSIC_SOLO_BATTLE :
		   hour >= 6.0 && hour < 18.0	? XI_MUSIC_DAY :
						  XI_MUSIC_NIGHT;

	music_play(z->music[slot] ? z->music[slot] : z->music[XI_MUSIC_DAY]);
}
