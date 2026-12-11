/* SPDX-License-Identifier: MIT */
#include <stdlib.h>

#include "reserve.h"

static void *block;

void reserve_keep(bool keep)
{
	if (keep && !block)
		block = malloc(RESERVE);
	if (!keep) {
		free(block);
		block = NULL;
	}
}

void *reserve_block(void)
{
	return block;
}
