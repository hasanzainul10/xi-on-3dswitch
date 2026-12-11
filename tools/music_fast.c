/* SPDX-License-Identifier: MIT */
/*
 * tools/music_nds.py's sample loops, built by tools/cbuild.py: the
 * game's PS2 ADPCM decoded, and IMA ADPCM encoded, as the Python does
 * them, a few hundred times faster.
 */
#include <stdint.h>

/* the PS2's ADPCM filters, as platforms/3ds/audio.c decodes them */
static const int C0[5] = { 0, 60, 115, 98, 122 };
static const int C1[5] = { 0, 0, -52, -55, -60 };

/*
 * Decodes frames of ADPCM, channels interleaved a frame at a time, each
 * channel's frame a byte of filter (high nibble) and shift (low), then
 * spf samples of 4 bits, low nibble first. out takes frames * spf
 * samples a channel, channels interleaved.
 */
void decode_ps2(const uint8_t *src, int frames, int channels, int spf,
		int16_t *out)
{
	int h1[2] = { 0, 0 }, h2[2] = { 0, 0 };
	int f, c, i;

	for (f = 0; f < frames; f++) {
		for (c = 0; c < channels; c++, src += 1 + spf / 2) {
			int filt = src[0] >> 4, shift = src[0] & 15;
			int c0 = filt < 5 ? C0[filt] : 0;
			int c1 = filt < 5 ? C1[filt] : 0;

			for (i = 0; i < spf; i++) {
				int nib = i & 1 ? src[1 + i / 2] >> 4 :
						  src[1 + i / 2] & 15;
				int s = ((int16_t)(nib << 12) >> shift) +
					((c0 * h1[c] + c1 * h2[c]) >> 6);

				h2[c] = h1[c];
				h1[c] = s;
				out[((long)f * spf + i) * channels + c] =
					(int16_t)s;
			}
		}
	}
}

static const int STEPS[89] = {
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
static const int MOVES[16] = { -1, -1, -1, -1, 2, 4, 6, 8,
			       -1, -1, -1, -1, 2, 4, 6, 8 };

/*
 * Encodes n samples of one channel (every stride-th of in) as IMA ADPCM
 * from the state *pred and *index: n / 2 bytes at out, low nibble
 * first, n even. The state is left as the DS's decoder will have it.
 */
void encode_ima(const int16_t *in, int n, int stride, int *pred, int *index,
		uint8_t *out)
{
	int p = *pred, k = *index, i;

	for (i = 0; i < n; i++) {
		int step = STEPS[k], diff = in[(long)i * stride] - p;
		int code = 0, delta = step >> 3;

		if (diff < 0) {
			code = 8;
			diff = -diff;
		}
		if (diff >= step) {
			code |= 4;
			diff -= step;
			delta += step;
		}
		if (diff >= step >> 1) {
			code |= 2;
			diff -= step >> 1;
			delta += step >> 1;
		}
		if (diff >= step >> 2) {
			code |= 1;
			delta += step >> 2;
		}
		p += code & 8 ? -delta : delta;
		p = p > 32767 ? 32767 : p < -32768 ? -32768 : p;
		k += MOVES[code];
		k = k < 0 ? 0 : k > 88 ? 88 : k;
		if (i & 1)
			out[i / 2] |= (uint8_t)(code << 4);
		else
			out[i / 2] = (uint8_t)code;
	}
	*pred = p;
	*index = k;
}
