/* SPDX-License-Identifier: MIT */
/*
 * A sorted table left on the card and kept open. A head holds its count
 * of rows at byte 8, then come the rows, each led by its id (u16), then
 * what the rows point to. It is opened without stdio, whose locks run
 * out at some 30 files on a DS.
 */
#pragma once

#include <3ds.h>

struct far_table {
	int f;
	u8 open;
	/* the rows, where they start and the bytes of each */
	u32 n, at, row;
};

/* opens path and gives its head's first bytes; the caller sets row */
int far_open(struct far_table *t, const char *path, void *head, u32 bytes);
void far_close(struct far_table *t);
/* up to n bytes from at on: how many were read */
u32 far_read(struct far_table *t, u32 at, void *out, u32 n);
/* id's row, and which one it is (-1 for none), read in one go or a few */
int far_row(struct far_table *t, u16 id, void *row);
/*
 * Keeps an id of every FAR_STEP in memory. Any table with as many rows is
 * then taken to have the same ids, as the items' tables do, and is halved
 * on the card only if it turns out not to.
 */
void far_marks(struct far_table *t);
