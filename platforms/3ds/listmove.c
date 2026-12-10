/* SPDX-License-Identifier: MIT */
/*
 * The cursor of a page_list() list and the step of a count, kept apart
 * from the drawing so that the 3DS and DS clients share them.
 */
#include "page.h"

/*
 * A list's cursor moved by the D-pad, from the last row to the first
 * and back, or a page by L and R, with its top row kept so that the
 * cursor shows
 */
void list_move(u32 down, int n, int rows, int *at, int *top)
{
	if (n <= 0) {
		*at = *top = 0;
		return;
	}
	if (down & KEY_DUP)
		*at = *at > 0 ? *at - 1 : n - 1;
	if (down & KEY_DDOWN)
		*at = *at + 1 < n ? *at + 1 : 0;
	/* L and R a page up and down, stopping at the ends */
	if (down & KEY_L)
		*at = *at > rows ? *at - rows : 0;
	if (down & KEY_R)
		*at = *at + rows < n ? *at + rows : n - 1;
	if (*at >= n)
		*at = n - 1;
	if (*at < *top)
		*top = *at;
	if (*at >= *top + rows)
		*top = *at - rows + 1;
}

/* a count's step: 1 to 9 by one, then 10 to 90 by ten, and so on */
u32 count_step(u32 count, int up)
{
	u32 step = 1;

	while (step * 10 <= (up ? count : count - 1))
		step *= 10;
	return step;
}
