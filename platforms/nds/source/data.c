/* SPDX-License-Identifier: MIT */
#include <stddef.h>
#include <stdio.h>
#include <sys/stat.h>

#include <fat.h>

#include "data.h"

const char *data_dir(void)
{
	static const char *const dirs[] = { "sd:/xinds", "fat:/xinds" };
	static const char *dir;
	char path[32];
	struct stat st;
	size_t i;

	if (dir)
		return dir;
	dir = "nitro:";
	if (!fatInitDefault())
		return dir;
	for (i = 0; i < sizeof(dirs) / sizeof(*dirs); i++) {
		snprintf(path, sizeof(path), "%s/maps", dirs[i]);
		if (!stat(path, &st) && S_ISDIR(st.st_mode)) {
			dir = dirs[i];
			break;
		}
	}
	return dir;
}
