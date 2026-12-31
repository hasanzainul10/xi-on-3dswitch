/* SPDX-License-Identifier: MIT */
/* See fartable.h. */
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __NDS__
#include <fat.h>
#endif

#include "fartable.h"
#include "page.h"

#ifndef O_BINARY
#define O_BINARY 0
#endif

/* rows between two marks, read together: at most 16 bytes each */
#define FAR_STEP 32
#define ROW_MOST 16
/* a card in a DSi fails a read now and then, and gives it when asked again */
#define TRIES 3
/* the most memory for a file's place on the card, for quick seeks */
#define LOOKUP_MOST 1024

static u16 *marks;
static u32 marked;

u32 far_read(struct far_table *t, u32 at, void *out, u32 n)
{
	static int told;

	if (!t->open)
		return 0;
	for (int i = 0; i < TRIES; i++) {
		ssize_t got = lseek(t->f, at, SEEK_SET) == (off_t)at ?
				      read(t->f, out, n) :
				      -1;

		if (got >= 0)
			return (u32)got;
	}
	if (told++ < 8)
		log_line("far table: %lu bytes at %lu not read\n",
			 (unsigned long)n, (unsigned long)at);
	return 0;
}

int far_open(struct far_table *t, const char *path, void *head, u32 bytes)
{
	memset(t, 0, sizeof(*t));
	t->f = open(path, O_RDONLY | O_BINARY);
	if (t->f < 0)
		return 0;
	t->open = 1;
	t->at = bytes;
	if (far_read(t, 0, head, bytes) != bytes) {
		far_close(t);
		return 0;
	}
	memcpy(&t->n, (u8 *)head + 8, 4);
#ifdef __NDS__
	fatInitLookupCache(t->f, LOOKUP_MOST);
#endif
	return 1;
}

void far_close(struct far_table *t)
{
	if (t->open)
		close(t->f);
	memset(t, 0, sizeof(*t));
}

static u16 id_of(const u8 *row)
{
	return (u16)(row[0] | row[1] << 8);
}

/* id among the rows from lo up to hi, or -1; *first is lo's own id */
static int in_block(struct far_table *t, u32 lo, u32 hi, u16 id, void *row,
		    u16 *first)
{
	u8 block[FAR_STEP * ROW_MOST];
	u32 got = far_read(t, t->at + lo * t->row, block, (hi - lo) * t->row);

	*first = got >= t->row ? id_of(block) : 0;
	for (u32 k = 0; (k + 1) * t->row <= got; k++)
		if (id_of(block + k * t->row) == id) {
			memcpy(row, block + k * t->row, t->row);
			return (int)(lo + k);
		}
	return -1;
}

int far_row(struct far_table *t, u16 id, void *row)
{
	u32 lo = 0, hi = t->n;
	u16 first;
	int k;

	if (!t->open || !t->n || !t->row || t->row > ROW_MOST)
		return -1;
	if (marks && marked == t->n) {
		u32 a = 0, b = (t->n + FAR_STEP - 1) / FAR_STEP;

		while (b - a > 1) {
			u32 mid = (a + b) / 2;

			if (marks[mid] <= id)
				a = mid;
			else
				b = mid;
		}
		lo = a * FAR_STEP;
		hi = lo + FAR_STEP < t->n ? lo + FAR_STEP : t->n;
		k = in_block(t, lo, hi, id, row, &first);
		if (k >= 0 || first == marks[a])
			return k;
		lo = 0;
		hi = t->n;
	}
	while (hi - lo > FAR_STEP) {
		u32 mid = (lo + hi) / 2;
		u8 number[2];

		if (far_read(t, t->at + mid * t->row, number, 2) != 2)
			return -1;
		if (id_of(number) <= id)
			lo = mid;
		else
			hi = mid;
	}
	return in_block(t, lo, hi, id, row, &first);
}

void far_marks(struct far_table *t)
{
	const u32 rows = 1024;
	u32 count = (t->n + FAR_STEP - 1) / FAR_STEP;
	u8 *some;

	if (!t->open || !t->n || !t->row || marks)
		return;
	marks = malloc(count * sizeof(*marks));
	some = malloc(rows * t->row);
	for (u32 k = 0; marks && some && k < t->n; k += rows) {
		u32 n = t->n - k < rows ? t->n - k : rows;

		if (far_read(t, t->at + k * t->row, some, n * t->row) !=
		    n * t->row) {
			free(marks);
			marks = NULL;
			break;
		}
		for (u32 i = 0; i < n; i += FAR_STEP)
			marks[(k + i) / FAR_STEP] = id_of(some + i * t->row);
	}
	if (!some) {
		free(marks);
		marks = NULL;
	}
	free(some);
	marked = marks ? t->n : 0;
}
