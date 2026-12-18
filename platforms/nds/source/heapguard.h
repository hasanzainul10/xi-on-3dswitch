/* SPDX-License-Identifier: MIT */
/*
 * A debug build's watch on the heap: make HEAPGUARD=1. Every block gets
 * a guard before and after it, and freed blocks wait filled with a
 * pattern before they go back. heapguard_check() walks them once a frame
 * and names the first one broken, with the code that asked for it.
 */
#ifndef NDS_HEAPGUARD_H
#define NDS_HEAPGUARD_H

#include <stdbool.h>

#ifdef HEAPGUARD
#include <stddef.h>

/* the C library's own, which -Wl,--wrap renames for heapguard.c */
void *__real_malloc(size_t size);
void *__real_realloc(void *p, size_t size);
void __real_free(void *p);

/* false when a block was broken: its report is in the log */
bool heapguard_check(void);
#else
static inline bool heapguard_check(void)
{
	return true;
}
#endif

#endif
