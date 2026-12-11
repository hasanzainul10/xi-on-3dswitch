// SPDX-License-Identifier: MIT
#include <stdint.h>
#include <string.h>

#include <nds/ndstypes.h>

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

/*
 * The decoders run in ITCM as ARM code: a map chunk is 450 KB unpacked,
 * and decoding it is the slowest thing the client does.
 */

/* The longest way back a copy looks */
#define WINDOW 4096

/*
 * One copy's length and distance back, from its first bytes at p, and
 * how many bytes it took (0 if src ends first).
 */
static inline size_t ARM_CODE copy_of(const uint8_t *p, size_t left,
				      size_t *count, size_t *disp)
{
	if (left < 2)
		return 0;
	switch (p[0] >> 4) {
	case 0:
		if (left < 3)
			return 0;
		*count = ((p[0] & 0xF) << 4 | p[1] >> 4) + 17;
		*disp = ((p[1] & 0xF) << 8 | p[2]) + 1;
		return 3;
	case 1:
		if (left < 4)
			return 0;
		*count = ((p[0] & 0xF) << 12 | p[1] << 4 | p[2] >> 4) + 273;
		*disp = ((p[2] & 0xF) << 8 | p[3]) + 1;
		return 4;
	default:
		*count = (p[0] >> 4) + 1;
		*disp = ((p[0] & 0xF) << 8 | p[1]) + 1;
		return 2;
	}
}

int ARM_CODE ITCM_CODE lz11_decode(const uint8_t *src, size_t len, uint8_t *dst)
{
	size_t at, out = 0, n = head_size(src, len, &at);

	while (out < n) {
		unsigned int flags;
		int bit;

		if (at >= len)
			return -1;
		flags = src[at++];
		for (bit = 0; bit < 8 && out < n; bit++, flags <<= 1) {
			size_t count, disp, took;
			const uint8_t *from;

			if (!(flags & 0x80)) {
				if (at >= len)
					return -1;
				dst[out++] = src[at++];
				continue;
			}
			took = copy_of(src + at, len - at, &count, &disp);
			if (!took || disp > out || out + count > n)
				return -1;
			at += took;
			from = dst + out - disp;
			while (count--)
				dst[out++] = *from++;
		}
	}
	return 0;
}

/* the history of the one stream decoding */
static uint8_t ring[WINDOW];

int lz11_stream_start(struct lz11_stream *z, const uint8_t *src, size_t len,
		      uint8_t *(*next)(void *ctx, size_t *len), void *ctx)
{
	memset(z, 0, sizeof(*z));
	z->src = src;
	z->len = len;
	z->next = next;
	z->ctx = ctx;
	z->n = head_size(src, len, &z->at);
	return z->n ? 0 : -1;
}

/*
 * The next piece to decode into, when the last is full: *room bytes at
 * the result, or NULL when the rest is dropped (*drop).
 */
static uint8_t *refill(struct lz11_stream *z, size_t *room)
{
	uint8_t *d = NULL;

	while (!*room && !z->drop) {
		d = z->next(z->ctx, room);
		z->drop = !d;
	}
	return d;
}

int ARM_CODE ITCM_CODE lz11_stream_run(struct lz11_stream *z, size_t most)
{
	const uint8_t *src = z->src;
	size_t at = z->at, out = z->out, len = z->len, room = z->room;
	size_t count = z->count, disp = z->disp;
	size_t end = most < z->n - out ? out + most : z->n;
	unsigned int flags = z->flags;
	int bit = z->bit, bad = 0;
	uint8_t *d = z->d;

	while (out < end) {
		if (!count) {
			if (!bit) {
				if (at >= len) {
					bad = 1;
					break;
				}
				flags = src[at++];
				bit = 8;
			}
			bit--;
			disp = 0;
			count = 1;
			if (flags & 0x80) {
				size_t took = copy_of(src + at, len - at,
						      &count, &disp);

				if (!took || disp > out || out + count > z->n) {
					bad = 1;
					break;
				}
				at += took;
			} else if (at >= len) {
				bad = 1;
				break;
			}
			flags <<= 1;
		}
		while (count && out < end) {
			uint8_t b = disp ? ring[(out - disp) & (WINDOW - 1)] :
					   src[at++];

			count--;
			ring[out++ & (WINDOW - 1)] = b;
			if (!room)
				d = refill(z, &room);
			if (room) {
				*d++ = b;
				room--;
			}
		}
	}
	z->at = at;
	z->out = out;
	z->room = room;
	z->count = count;
	z->disp = disp;
	z->flags = flags;
	z->bit = bit;
	z->d = d;
	if (bad)
		return -1;
	return out == z->n;
}

int lz11_decode_to(const uint8_t *src, size_t len,
		   uint8_t *(*next)(void *ctx, size_t *len), void *ctx)
{
	struct lz11_stream z;

	if (lz11_stream_start(&z, src, len, next, ctx))
		return -1;
	return lz11_stream_run(&z, SIZE_MAX) == 1 ? 0 : -1;
}
