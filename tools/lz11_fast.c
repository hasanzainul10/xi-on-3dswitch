/* SPDX-License-Identifier: MIT */
/*
 * tools/lz11.py's compress(), in C: the same bytes out, many times
 * faster. lz11.py builds it as a shared library when a C compiler is
 * there, and uses its own when not.
 *
 * Earlier places with the same three bytes are kept as chains through
 * a hash of them. A chain is walked newest first, other bytes in it
 * skipped, so the places tried are the Python's: the TRIES newest
 * within the window.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT
#endif

#define WINDOW 4096
#define MOST 65808
#define TRIES 32
#define HASH_BITS 16

static uint32_t key_at(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16;
}

static uint32_t hash_of(uint32_t key)
{
	return (key * 2654435761u) >> (32 - HASH_BITS);
}

/*
 * Compresses n bytes of data into out, which holds at least
 * lz11_bound(n) bytes. Returns how many it wrote, or -1 without memory.
 */
EXPORT long lz11_compress(const uint8_t *data, long n, uint8_t *out)
{
	int32_t *head = malloc(sizeof(*head) << HASH_BITS);
	int32_t *prev = malloc(sizeof(*prev) * (n > 0 ? n : 1));
	long at = 0, len = 0, flag_at = -1;
	int bit = 0, flags = 0;

	if (!head || !prev) {
		free(head);
		free(prev);
		return -1;
	}
	memset(head, 0xFF, sizeof(*head) << HASH_BITS);
	out[len++] = 0x11;
	if (n < 1L << 24) {
		out[len++] = n & 0xFF;
		out[len++] = n >> 8 & 0xFF;
		out[len++] = n >> 16 & 0xFF;
	} else {
		out[len++] = 0;
		out[len++] = 0;
		out[len++] = 0;
		for (int i = 0; i < 4; i++)
			out[len++] = n >> (8 * i) & 0xFF;
	}
	while (at < n) {
		long best = 0, best_disp = 0, step, q, end;

		if (bit == 0) {
			if (flag_at >= 0)
				out[flag_at] = flags;
			flag_at = len;
			flags = 0;
			out[len++] = 0;
		}
		if (at + 3 <= n) {
			uint32_t key = key_at(data + at);
			long limit = n - at < MOST ? n - at : MOST;
			int tried = 0;
			int32_t p;

			for (p = head[hash_of(key)]; p >= 0 && tried < TRIES;
			     p = prev[p]) {
				long k = 3;

				if (at - p > WINDOW)
					break;
				if (key_at(data + p) != key)
					continue;
				tried++;
				while (k < limit && data[p + k] == data[at + k])
					k++;
				if (k > best) {
					best = k;
					best_disp = at - p;
					if (k == limit)
						break;
				}
			}
		}
		step = best >= 3 ? best : 1;
		end = at + step < n - 2 ? at + step : n - 2;
		for (q = at; q < end; q++) {
			uint32_t h = hash_of(key_at(data + q));

			prev[q] = head[h];
			head[h] = (int32_t)q;
		}
		if (best >= 3) {
			long d = best_disp - 1;

			flags |= 0x80 >> bit;
			if (best <= 16) {
				out[len++] = (best - 1) << 4 | d >> 8;
				out[len++] = d & 0xFF;
			} else if (best <= 272) {
				long c = best - 17;

				out[len++] = c >> 4;
				out[len++] = (c & 0xF) << 4 | d >> 8;
				out[len++] = d & 0xFF;
			} else {
				long c = best - 273;

				out[len++] = 0x10 | c >> 12;
				out[len++] = c >> 4 & 0xFF;
				out[len++] = (c & 0xF) << 4 | d >> 8;
				out[len++] = d & 0xFF;
			}
		} else {
			out[len++] = data[at];
		}
		at += step;
		bit = (bit + 1) & 7;
	}
	if (flag_at >= 0)
		out[flag_at] = flags;
	free(head);
	free(prev);
	return len;
}

/* The most bytes lz11_compress writes for n. */
EXPORT long lz11_bound(long n)
{
	return n + n / 8 + 16;
}
