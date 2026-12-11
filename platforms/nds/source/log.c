/* SPDX-License-Identifier: MIT */
/*
 * log_line() of page.h: lines to log.txt in the data folder, with the
 * run before's kept as log_prev.txt. Nothing is written when the data
 * is in NitroFS, which cannot be written.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "data.h"
#include "page.h"

/* a write to the card stalls, so lines wait a second in the buffer */
#define FLUSH_MS 1000
#define START_LINES 100

void log_line(const char *fmt, ...)
{
	static FILE *log;
	static bool tried;
	static uint64_t flushed;
	static int lines;
	char path[64], prev[64];
	va_list ap;

	if (!tried) {
		tried = true;
		if (strncmp(data_dir(), "nitro:", 6)) {
			snprintf(path, sizeof(path), "%s/log.txt", data_dir());
			snprintf(prev, sizeof(prev), "%s/log_prev.txt",
				 data_dir());
			remove(prev);
			rename(path, prev);
			log = fopen(path, "w");
		}
	}
	if (!log)
		return;
	va_start(ap, fmt);
	vfprintf(log, fmt, ap);
	va_end(ap);
	/* the start's lines reach the card at once: a hang there is seen */
	if (++lines <= START_LINES || xi_ms() - flushed >= FLUSH_MS) {
		/* the file's size reaches the card's FAT only with a sync */
		fflush(log);
		fsync(fileno(log));
		flushed = xi_ms();
	}
}
