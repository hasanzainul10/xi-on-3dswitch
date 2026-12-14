/*
 * The search server (LandSandBoat's xi_search, over TCP), for the auction
 * house's lists: what is on sale in a category, and an item's last sales.
 * Each request has a connection of its own, as the server times out idle
 * ones.
 *
 * A packet is its size (16 bits) at 0, "IXFF" at 4 and its type at 0x0B,
 * then what it says, the MD5 of the bytes from 8 up to the MD5 itself,
 * and last a key word sent as it is. Blowfish runs over the words from 8
 * to the key word. Its key is the MD5 of base_key and the key word. The
 * answers' key adds the 4 bytes of the request just before its MD5.
 */
#include <stdio.h>
#include <string.h>

#include "xinet.h"
#include "xinet_sock.h"

#define TRAILER 0x14 /* the MD5 and the key word */
#define WAIT_MS 4000
#define UNITY_SHIFT 22 /* the Unity in /sea's second flags */

static const uint8_t base_key[16] = { 0x30, 0x73, 0x3D, 0x6D, 0x3C, 0x31,
				      0x49, 0x5A, 0x32, 0x7A, 0x42, 0x43,
				      0x63, 0x38, 0x7B, 0x7E };

/* the server's answer types */
enum { AH_ITEMS = 0x95, AH_SOLD = 0x85, PLAYERS = 0x80 };
/* /sea's fields, each led by its 5-bit kind (LandSandBoat's SearchType) */
enum {
	SEA_NAME,
	SEA_AREA,
	SEA_NATION,
	SEA_JOB,
	SEA_LEVEL,
	SEA_RACE,
	SEA_FLAGS1,
	SEA_MASTER,
	SEA_ID,
	SEA_RANKS = 0x0D,
	SEA_UNKNOWN,
	SEA_RANK = 0x10,
	SEA_COMMENT,
	SEA_FLAGS2 = 0x16,
	SEA_LANGUAGE,
};

static uint16_t rd16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t rd32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static void wr32(uint8_t *p, uint32_t v)
{
	for (int i = 0; i < 4; ++i)
		p[i] = (uint8_t)(v >> 8 * i);
}

static void run(uint8_t *p, size_t n, const uint8_t *key, size_t keyn,
		int encipher)
{
	/* 4 KB of tables: static, as the 3DS's stack is small */
	static struct xi_blowfish bf;
	uint8_t h[16];

	xi_md5(key, keyn, h);
	xi_blowfish_key(&bf, h, 16);
	xi_blowfish_run(&bf, p + 8, ((n - 12) / 4) & ~(size_t)1, encipher);
}

/*
 * One answer to take: 1 when it was the last, 0 when more come, -1 when
 * it is not one
 */
typedef int (*take_fn)(const uint8_t *p, size_t n, void *to);

/*
 * Sends the request p, n bytes laid out up to its trailer, and gives each
 * answer to take. 1, or 0 with err.
 */
static int ask(const struct xi_login *l, uint8_t *p, size_t n, take_fn take,
	       void *to, char *err, size_t errn)
{
	static uint8_t in[8192];
	struct xi_conn c;
	uint8_t key[24], sum[16];
	uint64_t until = xi_ms() + WAIT_MS;
	size_t have = 0;
	int done = 0;

	p[0] = (uint8_t)n;
	p[1] = (uint8_t)(n >> 8);
	memcpy(p + 4, "IXFF", 4);
	xi_md5(p + 8, n - 8 - TRAILER, p + n - TRAILER);
	memcpy(key, base_key, 16);
	wr32(key + 16, (uint32_t)xi_ms() | 1);
	memcpy(key + 20, p + n - TRAILER - 4, 4);
	memcpy(p + n - 4, key + 16, 4);
	run(p, n, key, 20, 1);
	if (!xi_conn_try(&c, l->server.ip, l->search_port, WAIT_MS)) {
		snprintf(err, errn, "could not reach the search server");
		return 0;
	}
	if (!xi_conn_send(&c, p, n)) {
		snprintf(err, errn, "the search server took nothing");
		xi_conn_close(&c);
		return 0;
	}
	while (!done && xi_ms() < until) {
		long got = xi_conn_recv(&c, in + have, sizeof(in) - have, 100);
		size_t size;

		if (got < 0)
			break;
		have += (size_t)got;
		while (!done && have >= 2 && (size = rd16(in)) <= have) {
			if (size < 0x18 + TRAILER || size > sizeof(in))
				goto bad;
			run(in, size, key, 24, 0);
			xi_md5(in + 8, size - 8 - TRAILER, sum);
			if (memcmp(sum, in + size - TRAILER, 16))
				goto bad;
			done = take(in, size, to);
			if (done < 0)
				goto bad;
			memmove(in, in + size, have - size);
			have -= size;
		}
		if (have == sizeof(in))
			goto bad;
	}
	xi_conn_close(&c);
	if (!done)
		snprintf(err, errn, "the search server did not answer");
	return done;
bad:
	xi_conn_close(&c);
	snprintf(err, errn, "the search server's answer did not read");
	return 0;
}

/*
 * n bits from bit *at of p, which moves on past them: each byte's bits
 * from its top, and a value's highest bit first, as LandSandBoat's
 * search server packs them
 */
static uint32_t bits(const uint8_t *p, size_t *at, int n)
{
	uint32_t v = 0;

	for (int i = 0; i < n; ++i, ++*at)
		v = v << 1 | (p[*at / 8] >> (7 - *at % 8) & 1);
	return v;
}

static void put_bits(uint8_t *p, size_t *at, uint32_t v, int n)
{
	for (int i = n - 1; i >= 0; --i, ++*at)
		if (v >> i & 1)
			p[*at / 8] |= (uint8_t)(0x80 >> (*at % 8));
}

struct seek_to {
	struct xi_seek *out;
	int max, n, total;
};

/* one player's fields, from bit at to bit end of p */
static void take_player(const uint8_t *p, size_t at, size_t end,
			struct xi_seek *s)
{
	static const uint8_t width[32] = {
		[SEA_AREA] = 10,     [SEA_NATION] = 2,	 [SEA_JOB] = 10,
		[SEA_LEVEL] = 16,    [SEA_RACE] = 4,	 [SEA_FLAGS1] = 16,
		[SEA_MASTER] = 16,   [SEA_ID] = 20,	 [SEA_UNKNOWN] = 32,
		[SEA_RANK] = 8,	     [SEA_COMMENT] = 32, [SEA_FLAGS2] = 32,
		[SEA_LANGUAGE] = 16,
	};

	memset(s, 0, sizeof(*s));
	while (at + 5 <= end) {
		int kind = (int)bits(p, &at, 5), n;
		size_t was = at;

		/* the zero bits that pad an entry to a byte read as a name */
		if (kind == SEA_NAME) {
			if (at + 4 > end)
				return;
			n = (int)bits(p, &at, 4);
			if (at + 7 * (size_t)n > end)
				return;
			for (int i = 0; i < n && i < 15; ++i)
				s->name[i] = (char)bits(p, &at, 7);
			continue;
		}
		if (kind == SEA_RANKS) {
			at += 3 * 8 + 3 * 32;
			continue;
		}
		if (!width[kind])
			return;
		if (at + width[kind] > end)
			return;
		switch (kind) {
		case SEA_AREA:
			s->zone = (uint16_t)bits(p, &at, 10);
			break;
		case SEA_NATION:
			s->nation = (uint8_t)bits(p, &at, 2);
			break;
		case SEA_JOB:
			s->job = (uint8_t)bits(p, &at, 5);
			s->sub_job = (uint8_t)bits(p, &at, 5);
			break;
		case SEA_LEVEL:
			s->level = (uint8_t)bits(p, &at, 8);
			s->sub_level = (uint8_t)bits(p, &at, 8);
			break;
		case SEA_RACE:
			s->race = (uint8_t)bits(p, &at, 4);
			break;
		case SEA_RANK:
			s->rank = (uint8_t)bits(p, &at, 8);
			break;
		case SEA_FLAGS1:
			s->flags = (uint16_t)bits(p, &at, 16);
			break;
		case SEA_ID:
			s->id = bits(p, &at, 20);
			break;
		}
		at = was + width[kind];
	}
}

/*
 * 0x80: how many the server found +0x0E, where the players end +8, the
 * last packet's 0x80 at +0x0A; from 0x18 each player is a byte of its
 * size, then its fields
 */
static int take_players(const uint8_t *p, size_t n, void *to)
{
	struct seek_to *t = to;
	size_t end = rd16(p + 8);

	if (p[0x0B] != PLAYERS || end > n - TRAILER)
		return -1;
	t->total = rd16(p + 0x0E);
	for (size_t at = 0x18; at < end && t->n < t->max; at += 1 + p[at])
		take_player(p, 8 * (at + 1), 8 * (at + 1 + p[at]),
			    &t->out[t->n++]);
	return !!(p[0x0A] & 0x80);
}

/*
 * /sea (type 3): how many bytes of fields +0x10, then the fields from
 * +0x11: each its kind, a sort bit and a bit that it is set, then its
 * value. The second flags (SEA_FLAGS2) have neither bit: 32 bits, the
 * Unity's leader in bits 22 to 27 (LandSandBoat's unityMask).
 */
int xi_search_players(const struct xi_login *l, const char *name, int zone,
		      int unity, struct xi_seek *out, int max, int *total,
		      char *err, size_t errn)
{
	uint8_t p[0x40 + TRAILER] = { 0 };
	struct seek_to t = { out, max, 0, 0 };
	size_t at = 0, n = name ? strlen(name) : 0;

	if (n > 15)
		n = 15;
	p[0x0B] = 3;
	if (n) {
		put_bits(p + 0x11, &at, SEA_NAME, 5);
		put_bits(p + 0x11, &at, 0, 1);
		put_bits(p + 0x11, &at, 1, 1);
		put_bits(p + 0x11, &at, (uint32_t)n, 5);
		for (size_t i = 0; i < n; ++i)
			put_bits(p + 0x11, &at, (uint8_t)name[i] & 0x7F, 7);
	}
	if (zone >= 0) {
		put_bits(p + 0x11, &at, SEA_AREA, 5);
		put_bits(p + 0x11, &at, 0, 1);
		put_bits(p + 0x11, &at, 1, 1);
		put_bits(p + 0x11, &at, (uint32_t)zone, 10);
	}
	if (unity > 0) {
		put_bits(p + 0x11, &at, SEA_FLAGS2, 5);
		put_bits(p + 0x11, &at, ((uint32_t)unity & 0x3F) << UNITY_SHIFT,
			 32);
	}
	p[0x10] = (uint8_t)((at + 7) / 8);
	if (!ask(l, p, sizeof(p), take_players, &t, err, errn))
		return -1;
	*total = t.total;
	return t.n;
}

struct items_to {
	struct xi_ah_item *out;
	int max, n;
};

/*
 * 0x95: the category's items from 0x18, 20 at the most a packet, 10
 * bytes each (the item, then how many single ones and stacks are on
 * sale); 0x08 is where they end, and 0x0A has 0x80 on the last packet
 */
static int take_items(const uint8_t *p, size_t n, void *to)
{
	struct items_to *t = to;
	size_t end = rd16(p + 8);

	if (p[0x0B] != AH_ITEMS || end > n - TRAILER)
		return -1;
	for (size_t at = 0x18; at + 10 <= end && t->n < t->max; at += 10) {
		struct xi_ah_item *it = &t->out[t->n++];

		it->item = rd16(p + at);
		it->singles = rd32(p + at + 2);
		it->stacks = rd32(p + at + 6);
	}
	return !!(p[0x0A] & 0x80);
}

int xi_search_ah_items(const struct xi_login *l, int category,
		       struct xi_ah_item *out, int max, char *err, size_t errn)
{
	uint8_t p[0x18 + 4 + TRAILER] = { 0 };
	struct items_to t = { out, max, 0 };

	/* no sort keys (+0x12), the category at +0x16 */
	p[0x0B] = 0x15;
	p[0x16] = (uint8_t)category;
	return ask(l, p, sizeof(p), take_items, &t, err, errn) ? t.n : -1;
}

struct sold_to {
	struct xi_ah_sold *out;
	int max, n;
};

/*
 * 0x85: an item's last sales from 0x20, 40 bytes each: the price, the
 * time (Unix seconds), the seller's name at +8 and the buyer's at +0x18
 */
static int take_sold(const uint8_t *p, size_t n, void *to)
{
	struct sold_to *t = to;
	size_t end = rd16(p + 8);

	if (p[0x0B] != AH_SOLD || end > n - TRAILER)
		return -1;
	for (size_t at = 0x20; at + 40 <= end && t->n < t->max; at += 40) {
		struct xi_ah_sold *s = &t->out[t->n++];

		s->price = rd32(p + at);
		s->date = rd32(p + at + 4);
		memcpy(s->seller, p + at + 8, 15);
		s->seller[15] = 0;
		memcpy(s->buyer, p + at + 0x18, 15);
		s->buyer[15] = 0;
	}
	return 1;
}

int xi_search_ah_sold(const struct xi_login *l, uint16_t item, int stack,
		      struct xi_ah_sold *out, int max, char *err, size_t errn)
{
	uint8_t p[0x18 + 4 + TRAILER] = { 0 };
	struct sold_to t = { out, max, 0 };

	/* the item at +0x12, a stack's or one's sales by +0x15 */
	p[0x0B] = stack ? 0x06 : 0x05;
	p[0x12] = (uint8_t)item;
	p[0x13] = (uint8_t)(item >> 8);
	p[0x15] = (uint8_t)!!stack;
	return ask(l, p, sizeof(p), take_sold, &t, err, errn) ? t.n : -1;
}
