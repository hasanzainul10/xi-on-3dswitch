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
#include <fcntl.h>
#include <math.h>
#include <sys/param.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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
/* read from the card at once: whole sectors, so that it is one transfer */
#define READ_BYTES 8192
/* the blocks a frame may read and decode at most */
#define BLOCKS_A_FRAME 2
/* a Vana'diel hour, in Earth seconds; day is 6:00 to 18:00 */
#define HOUR_SECONDS 144.0

static bool started;
static volatile bool opened;
static int file = -1;
/* the part of the file held, and where the next read is from */
static uint8_t held[READ_BYTES] ALIGN(32);
static uint32_t held_from, held_bytes, read_at;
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
/* what reading and decoding took, in timer ticks, for the log */
static uint32_t read_ticks, decode_ticks;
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

/*
 * What each code does at each step, for decode(): how far the sample
 * moves, and above it where the next step's eight begin
 */
static uint32_t moves[89 * 8] ITCM_BSS;

static void make_moves(void)
{
	int index, code;

	for (index = 0; index < 89; index++)
		for (code = 0; code < 8; code++) {
			int step = STEPS[index], next = index + MOVES[code];
			uint32_t delta = step >> 3;

			if (code & 4)
				delta += step;
			if (code & 2)
				delta += step >> 1;
			if (code & 1)
				delta += step >> 2;
			next = next < 0 ? 0 : next > 88 ? 88 : next;
			moves[index * 8 + code] = delta | (uint32_t)next << 19;
		}
}

static uint32_t u32_at(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static bool next_block(void);

/* The stream's request: frames from the ring, silence past its end. */
static mm_word fill(mm_word length, mm_addr dest, mm_stream_formats format)
{
	size_t frame = channels * sizeof(*ring);
	uint8_t *out = dest;
	mm_word left = length;

	(void)format;
	while (left && ring_read != ring_write) {
		uint32_t from = ring_read & (RING - 1);
		uint32_t n = MIN(ring_write - ring_read, RING - from);

		n = MIN(n, left);
		memcpy(out, ring + from * channels, n * frame);
		out += n * frame;
		ring_read += n;
		left -= n;
	}
	memset(out, 0, left * frame);
	short_frames += left;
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
	if (file >= 0)
		close(file);
	file = -1;
	held_bytes = 0;
	playing = 0;
}

void music_init(void)
{
	mm_ds_system sys = { .fifo_channel = FIFO_MAXMOD };

	if (started)
		return;
	started = true;
	make_moves();
	sound_init(&sys);
	mmInit(&sys);
}

/* The file's next bytes. False when it has no more. */
static bool take(uint8_t *out, size_t bytes)
{
	while (bytes) {
		uint32_t at = read_at - held_from, n;

		if (read_at < held_from || at >= held_bytes) {
			ssize_t got;

			held_from = read_at & ~(READ_BYTES - 1);
			held_bytes = 0;
			if (lseek(file, held_from, SEEK_SET) < 0)
				return false;
			got = read(file, held, READ_BYTES);
			at = read_at - held_from;
			if (got <= (ssize_t)at)
				return false;
			held_bytes = got;
		}
		n = MIN(bytes, held_bytes - at);
		memcpy(out, held + at, n);
		out += n;
		read_at += n;
		bytes -= n;
	}
	return true;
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
	file = open(path, O_RDONLY);
	read_at = 0;
	if (file < 0 || !take(head, HEAD) || memcmp(head, "XMU1", 4)) {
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
	read_at = starts[part];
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

void music_took(uint32_t *reading, uint32_t *decoding)
{
	*reading = read_ticks;
	*decoding = decode_ticks;
	read_ticks = decode_ticks = 0;
}

uint32_t music_short(void)
{
	uint32_t n = short_frames;

	short_frames = 0;
	return n;
}

/*
 * Decodes one channel of a block into the ring, keep samples of it. Its
 * loop runs 44,000 times a second, so it is ARM code in ITCM.
 */
static void ARM_CODE ITCM_CODE decode(const uint8_t *p, int c, int keep)
{
	int pred = (int16_t)(p[0] | p[1] << 8), i;
	const uint32_t *at = moves + p[2] * 8;
	const int16_t *end = ring + RING * channels;
	int16_t *out = ring + (ring_write & (RING - 1)) * channels + c;
	const int across = channels;
	const uint8_t *nib = p + 4;
	int code = 0;

	for (i = 0; i < keep; i++) {
		uint32_t move;

		code = i & 1 ? code >> 4 : *nib++;
		move = at[code & 7];
		at = moves + (move >> 16);
		move &= 0xFFFF;
		pred = code & 8 ? pred - (int)move : pred + (int)move;
		if (pred != (int16_t)pred)
			pred = pred < 0 ? -32768 : 32767;
		*out = (int16_t)pred;
		out += across;
		if (out >= end)
			out -= RING * across;
	}
}

/* Reads and decodes the next block. False when the file fails. */
static bool next_block(void)
{
	size_t bytes = channels * (4 + block / 2);
	int keep = MIN((uint32_t)block, lengths[part] - done_in_part), c;

	uint64_t began = systemCounterGetTicks(), got;

	if (!take(packed, bytes))
		return false;
	got = systemCounterGetTicks();
	read_ticks += (uint32_t)(got - began);
	for (c = 0; c < channels; c++)
		decode(packed + c * (4 + block / 2), c, keep);
	decode_ticks += (uint32_t)(systemCounterGetTicks() - got);
	ring_write += keep;
	done_in_part += keep;
	if (done_in_part >= lengths[part]) {
		/* after the intro, and after each loop, the loop again */
		part = 1;
		done_in_part = 0;
		read_at = starts[1];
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
