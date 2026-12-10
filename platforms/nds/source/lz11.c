// SPDX-License-Identifier: MIT
#include "lz11.h"

static size_t head_size(const uint8_t *src, size_t len, size_t *at)
{
	size_t n;

	if (len < 4 || src[0] != 0x11)
		return 0;
	n = src[1] | src[2] << 8 | src[3] << 16;
	*at = 4;
	if (n == 0) {
		if (len < 8)
			return 0;
		n = src[4] | src[5] << 8 | src[6] << 16 | (size_t)src[7] << 24;
		*at = 8;
	}
	return n;
}

size_t lz11_size(const uint8_t *src, size_t len)
{
	size_t at;

	return head_size(src, len, &at);
}

/* where decoded bytes go: one buffer, or pieces with a history ring */
struct sink {
	uint8_t *dst, *ring;
	size_t room;
	uint8_t *(*next)(void *ctx, size_t *len);
	void *ctx;
	int done;
};

/* The longest way back a copy looks */
#define WINDOW 4096

static uint8_t back(const struct sink *k, size_t out, size_t disp)
{
	return k->ring ? k->ring[(out - disp) & (WINDOW - 1)] :
			 k->dst[out - disp];
}

static void put(struct sink *k, size_t out, uint8_t b)
{
	if (!k->ring) {
		k->dst[out] = b;
		return;
	}
	k->ring[out & (WINDOW - 1)] = b;
	while (!k->room && !k->done) {
		k->dst = k->next(k->ctx, &k->room);
		k->done = !k->dst;
	}
	if (k->room) {
		*k->dst++ = b;
		k->room--;
	}
}

static int decode(const uint8_t *src, size_t len, struct sink *k)
{
	size_t at, out = 0;
	size_t n = head_size(src, len, &at);
	const uint8_t *p;

	while (out < n) {
		uint8_t flags;

		if (at >= len)
			return -1;
		flags = src[at++];
		for (int bit = 0; bit < 8 && out < n; bit++, flags <<= 1) {
			size_t count, disp;

			if (!(flags & 0x80)) {
				if (at >= len)
					return -1;
				put(k, out++, src[at++]);
				continue;
			}
			if (at + 2 > len)
				return -1;
			p = src + at;
			switch (p[0] >> 4) {
			case 0:
				if (at + 3 > len)
					return -1;
				count = ((p[0] & 0xF) << 4 | p[1] >> 4) + 17;
				disp = ((p[1] & 0xF) << 8 | p[2]) + 1;
				at += 3;
				break;
			case 1:
				if (at + 4 > len)
					return -1;
				count = (p[0] & 0xF) << 12 | p[1] << 4;
				count = (count | p[2] >> 4) + 273;
				disp = ((p[2] & 0xF) << 8 | p[3]) + 1;
				at += 4;
				break;
			default:
				count = (p[0] >> 4) + 1;
				disp = ((p[0] & 0xF) << 8 | p[1]) + 1;
				at += 2;
				break;
			}
			if (disp > out || out + count > n)
				return -1;
			for (size_t i = 0; i < count; i++, out++)
				put(k, out, back(k, out, disp));
		}
	}
	return 0;
}

int lz11_decode(const uint8_t *src, size_t len, uint8_t *dst)
{
	struct sink k = { .dst = dst };

	return decode(src, len, &k);
}

int lz11_decode_to(const uint8_t *src, size_t len,
		   uint8_t *(*next)(void *ctx, size_t *len), void *ctx)
{
	static uint8_t ring[WINDOW];
	struct sink k = { .ring = ring, .next = next, .ctx = ctx };

	return decode(src, len, &k);
}
