/* SPDX-License-Identifier: MIT */
#include <string.h>

#include "motion.h"

/* each motion's name in the files: a held pose plays its middle part */
static const char names[MOTIONS][4] = {
	"idl", "wlk", "run", "btl", "ded", "cor", "ma1", "si1", "lg0", "lg1",
	"lg2", "at0", "at1", "at2", "rx0", "rx1", "rx2", "fh0", "fh1", "fh3",
	"fh4", "fh5", "fh6", "fh7", "fh9", "fha", "fhb", "fhc", "fhd",
};

int motion_find(const uint8_t *table, int count, int stride, int motion)
{
	int i;

	if (motion < 0 || motion >= MOTIONS)
		return -1;
	for (i = 0; i < count; i++) {
		if (!memcmp(table + i * stride, names[motion], 4))
			return i;
	}
	return -1;
}
