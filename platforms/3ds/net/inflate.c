/* The deflate unpacking of inflate.h, after RFC 1951 */
#include "inflate.h"

#include <string.h>

#define MAX_BITS 15
#define MAX_LENS 288
#define MAX_DISTS 30

struct state {
	inflate_get get;
	void *in;
	inflate_put put;
	void *out;
	unsigned char *window;
	unsigned int bitbuf, bitcnt;
	size_t pos; /* where the next byte goes in the window */
	long long total;
	int bad;
};

/*
 * A canonical Huffman code: how many codes there are of each length, and
 * the symbols in code order.
 */
struct huff {
	short count[MAX_BITS + 1];
	short symbol[MAX_LENS];
};

static unsigned int bits(struct state *s, unsigned int n)
{
	unsigned int v;

	while (s->bitcnt < n) {
		int b = s->get(s->in);

		if (b < 0) {
			s->bad = 1;
			return 0;
		}
		s->bitbuf |= (unsigned int)b << s->bitcnt;
		s->bitcnt += 8;
	}
	v = s->bitbuf & ((1u << n) - 1);
	s->bitbuf >>= n;
	s->bitcnt -= n;
	return v;
}

static int emit(struct state *s, unsigned char c)
{
	s->window[s->pos++] = c;
	++s->total;
	if (s->pos == INFLATE_WINDOW) {
		if (!s->put(s->out, s->window, INFLATE_WINDOW))
			return 0;
		s->pos = 0;
	}
	return 1;
}

/* the next symbol of code h, read a bit at a time; -1 when damaged */
static int decode(struct state *s, const struct huff *h)
{
	int code = 0, first = 0, index = 0;

	for (int len = 1; len <= MAX_BITS; ++len) {
		int count = h->count[len];

		code |= (int)bits(s, 1);
		if (s->bad)
			return -1;
		if (code - count < first)
			return h->symbol[index + (code - first)];
		index += count;
		first = (first + count) << 1;
		code <<= 1;
	}
	return -1;
}

/*
 * The code of the n lengths. 0 when it is complete, above 0 when it has
 * codes left over (allowed for one-code distance tables), -1 when it
 * holds too many.
 */
static int build(struct huff *h, const short *length, int n)
{
	short offs[MAX_BITS + 1];
	int left = 1;

	memset(h->count, 0, sizeof(h->count));
	for (int i = 0; i < n; ++i)
		h->count[length[i]]++;
	if (h->count[0] == n)
		return 0;
	for (int len = 1; len <= MAX_BITS; ++len) {
		left <<= 1;
		left -= h->count[len];
		if (left < 0)
			return -1;
	}
	offs[1] = 0;
	for (int len = 1; len < MAX_BITS; ++len)
		offs[len + 1] = offs[len] + h->count[len];
	for (int i = 0; i < n; ++i)
		if (length[i])
			h->symbol[offs[length[i]]++] = (short)i;
	return left;
}

static int stored(struct state *s)
{
	unsigned int len;

	s->bitbuf = 0;
	s->bitcnt = 0;
	len = bits(s, 16);
	if (bits(s, 16) != (~len & 0xffff) || s->bad)
		return 0;
	while (len--) {
		int b = s->get(s->in);

		if (b < 0 || !emit(s, (unsigned char)b))
			return 0;
	}
	return 1;
}

static int codes(struct state *s, const struct huff *lens,
		 const struct huff *dists)
{
	static const short base[29] = { 3,  4,  5,  6,	 7,   8,   9,	10,
					11, 13, 15, 17,	 19,  23,  27,	31,
					35, 43, 51, 59,	 67,  83,  99,	115,
					131, 163, 195, 227, 258 };
	static const short extra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1,
					 1, 1, 2, 2, 2, 2, 3, 3, 3, 3,
					 4, 4, 4, 4, 5, 5, 5, 5, 0 };
	static const short dbase[30] = {
		1,    2,    3,	  4,	5,    7,     9,	    13,	   17,	  25,
		33,   49,   65,	  97,	129,  193,   257,   385,   513,	  769,
		1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
	};
	static const short dextra[30] = {
		0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6,
		6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
	};

	for (;;) {
		int sym = decode(s, lens);
		unsigned int len, dist;

		if (sym < 0)
			return 0;
		if (sym < 256) {
			if (!emit(s, (unsigned char)sym))
				return 0;
			continue;
		}
		if (sym == 256)
			return 1;
		sym -= 257;
		if (sym >= 29)
			return 0;
		len = (unsigned int)base[sym] +
		      bits(s, (unsigned int)extra[sym]);
		sym = decode(s, dists);
		if (sym < 0 || sym >= MAX_DISTS)
			return 0;
		dist = (unsigned int)dbase[sym] +
		       bits(s, (unsigned int)dextra[sym]);
		if (s->bad || dist > s->total)
			return 0;
		while (len--) {
			size_t from = (s->pos - dist) & (INFLATE_WINDOW - 1);

			if (!emit(s, s->window[from]))
				return 0;
		}
	}
}

static int fixed(struct state *s)
{
	static struct huff lens, dists;
	static int made;

	if (!made) {
		short length[MAX_LENS];
		int i;

		for (i = 0; i < 144; ++i)
			length[i] = 8;
		for (; i < 256; ++i)
			length[i] = 9;
		for (; i < 280; ++i)
			length[i] = 7;
		for (; i < MAX_LENS; ++i)
			length[i] = 8;
		build(&lens, length, MAX_LENS);
		for (i = 0; i < MAX_DISTS; ++i)
			length[i] = 5;
		build(&dists, length, MAX_DISTS);
		made = 1;
	}
	return codes(s, &lens, &dists);
}

static int dynamic(struct state *s)
{
	/* the order the code length code's lengths come in */
	static const unsigned char order[19] = { 16, 17, 18, 0, 8,  7, 9,
						 6,  10, 5,  11, 4, 12, 3,
						 13, 2,	 14, 1,	 15 };
	short length[MAX_LENS + MAX_DISTS];
	struct huff lens, dists;
	int nlen, ndist, ncode, index = 0, left;

	nlen = (int)bits(s, 5) + 257;
	ndist = (int)bits(s, 5) + 1;
	ncode = (int)bits(s, 4) + 4;
	if (s->bad || nlen > MAX_LENS || ndist > MAX_DISTS)
		return 0;
	memset(length, 0, sizeof(length));
	for (int i = 0; i < ncode; ++i)
		length[order[i]] = (short)bits(s, 3);
	if (s->bad || build(&lens, length, 19) != 0)
		return 0;
	while (index < nlen + ndist) {
		int sym = decode(s, &lens), len = 0, n;

		if (sym < 0)
			return 0;
		if (sym < 16) {
			length[index++] = (short)sym;
			continue;
		}
		if (sym == 16) {
			if (!index)
				return 0;
			len = length[index - 1];
			n = 3 + (int)bits(s, 2);
		} else if (sym == 17) {
			n = 3 + (int)bits(s, 3);
		} else {
			n = 11 + (int)bits(s, 7);
		}
		if (s->bad || index + n > nlen + ndist)
			return 0;
		while (n--)
			length[index++] = (short)len;
	}
	/* a code without an end of block could never stop */
	if (!length[256])
		return 0;
	/* an incomplete code is allowed only when it is a single code */
	left = build(&lens, length, nlen);
	if (left < 0 || (left > 0 && nlen - lens.count[0] != 1))
		return 0;
	left = build(&dists, length + nlen, ndist);
	if (left < 0 || (left > 0 && ndist - dists.count[0] != 1))
		return 0;
	return codes(s, &lens, &dists);
}

long long inflate_raw(inflate_get get, void *in, inflate_put put, void *out,
		      unsigned char *window)
{
	struct state s = { .get = get,
			   .in = in,
			   .put = put,
			   .out = out,
			   .window = window };
	unsigned int last;

	do {
		unsigned int type;
		int ok;

		last = bits(&s, 1);
		type = bits(&s, 2);
		if (s.bad)
			return -1;
		if (type == 0)
			ok = stored(&s);
		else if (type == 1)
			ok = fixed(&s);
		else if (type == 2)
			ok = dynamic(&s);
		else
			ok = 0;
		if (!ok || s.bad)
			return -1;
	} while (!last);
	if (s.pos && !put(out, window, s.pos))
		return -1;
	return s.total;
}
