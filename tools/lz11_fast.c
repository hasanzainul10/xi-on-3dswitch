/* SPDX-License-Identifier: MIT */
/*
 * LZ11 for tools/lz11.py, many times faster than its Python and
 * smaller: lz11.py builds it as a shared library through
 * tools/cbuild.py, and uses its own when it cannot.
 *
 * Earlier places with the same three bytes are kept as chains through
 * a hash of them, and the longest match within the window is found at
 * every place. Then the cheapest way through is taken from the end
 * back: at each place a byte as it is, or a copy of any length up to
 * the longest there, each costing its bits.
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
/* copies longer than this are only taken whole */
#define EVERY 280

static uint32_t key_at(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16;
}

static uint32_t hash_of(uint32_t key)
{
	return (key * 2654435761u) >> (32 - HASH_BITS);
}

/* an item's bits: its flag and its bytes */
static long cost_of(long count)
{
	if (count < 3)
		return 9;
	if (count <= 16)
		return 17;
	return count <= 272 ? 25 : 33;
}

/* The longest match at each place, and how far back it is. */
static int find_matches(const uint8_t *data, long n, int32_t *longest,
			int32_t *back)
{
	int32_t *head = malloc(sizeof(*head) << HASH_BITS);
	int32_t *prev = malloc(sizeof(*prev) * (n > 0 ? n : 1));
	long at;

	if (!head || !prev) {
		free(head);
		free(prev);
		return -1;
	}
	memset(head, 0xFF, sizeof(*head) << HASH_BITS);
	for (at = 0; at < n; at++) {
		long best = 0, best_back = 0;

		/*
		 * inside a long copy, the same copy goes on: searching there
		 * would compare the whole run at every place
		 */
		if (at > 0 && longest[at - 1] > EVERY) {
			best = longest[at - 1] - 1;
			best_back = back[at - 1];
		}
		if (at + 3 <= n) {
			uint32_t key = key_at(data + at);
			uint32_t h = hash_of(key);
			long limit = n - at < MOST ? n - at : MOST;
			int tried = best ? TRIES : 0;
			int32_t p;

			for (p = head[h]; p >= 0 && tried < TRIES;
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
					best_back = at - p;
					if (k == limit || k > EVERY)
						break;
				}
			}
			prev[at] = head[h];
			head[h] = (int32_t)at;
		}
		longest[at] = (int32_t)best;
		back[at] = (int32_t)best_back;
	}
	free(head);
	free(prev);
	return 0;
}

/* Picks each item's length, cheapest overall, into take. */
static void choose(long n, const int32_t *longest, int32_t *take)
{
	int64_t *cost = malloc(sizeof(*cost) * (n + 1));
	long at;

	if (!cost) {
		/* the longest copy at each place, without memory to choose */
		for (at = 0; at < n; at++)
			take[at] = longest[at] >= 3 ? longest[at] : 1;
		return;
	}
	cost[n] = 0;
	for (at = n - 1; at >= 0; at--) {
		long most = longest[at], k, top;

		cost[at] = 9 + cost[at + 1];
		take[at] = 1;
		top = most < EVERY ? most : EVERY;
		for (k = 3; k <= top; k++) {
			if (cost_of(k) + cost[at + k] <= cost[at]) {
				cost[at] = cost_of(k) + cost[at + k];
				take[at] = (int32_t)k;
			}
		}
		if (most > EVERY &&
		    cost_of(most) + cost[at + most] <= cost[at]) {
			cost[at] = cost_of(most) + cost[at + most];
			take[at] = (int32_t)most;
		}
	}
	free(cost);
}

/*
 * Compresses n bytes of data into out, which holds at least
 * lz11_bound(n) bytes. Returns how many it wrote, or -1 without memory.
 */
EXPORT long lz11_compress(const uint8_t *data, long n, uint8_t *out)
{
	int32_t *longest = malloc(sizeof(*longest) * (n > 0 ? n : 1));
	int32_t *back = malloc(sizeof(*back) * (n > 0 ? n : 1));
	int32_t *take = malloc(sizeof(*take) * (n > 0 ? n : 1));
	long at = 0, len = 0, flag_at = -1;
	int bit = 0, flags = 0;

	if (!longest || !back || !take ||
	    find_matches(data, n, longest, back)) {
		free(longest);
		free(back);
		free(take);
		return -1;
	}
	choose(n, longest, take);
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
		long count = take[at];

		if (bit == 0) {
			if (flag_at >= 0)
				out[flag_at] = flags;
			flag_at = len;
			flags = 0;
			out[len++] = 0;
		}
		if (count >= 3) {
			long d = back[at] - 1;

			flags |= 0x80 >> bit;
			if (count <= 16) {
				out[len++] = (count - 1) << 4 | d >> 8;
				out[len++] = d & 0xFF;
			} else if (count <= 272) {
				long c = count - 17;

				out[len++] = c >> 4;
				out[len++] = (c & 0xF) << 4 | d >> 8;
				out[len++] = d & 0xFF;
			} else {
				long c = count - 273;

				out[len++] = 0x10 | c >> 12;
				out[len++] = c >> 4 & 0xFF;
				out[len++] = (c & 0xF) << 4 | d >> 8;
				out[len++] = d & 0xFF;
			}
		} else {
			count = 1;
			out[len++] = data[at];
		}
		at += count;
		bit = (bit + 1) & 7;
	}
	if (flag_at >= 0)
		out[flag_at] = flags;
	free(longest);
	free(back);
	free(take);
	return len;
}

/* The most bytes lz11_compress writes for n. */
EXPORT long lz11_bound(long n)
{
	return n + n / 8 + 16;
}
