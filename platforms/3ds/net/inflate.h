/*
 * Raw deflate (RFC 1951) unpacking, for the files the app takes out of an
 * offline card's zip (card.c). The packed bytes are pulled a byte at a
 * time and the unpacked ones pushed out in pieces of up to 32 KB, so a
 * file of any size needs only the 32 KB window.
 */
#pragma once

#include <stddef.h>

/* the next packed byte, or -1 when there are none */
typedef int (*inflate_get)(void *ctx);
/* where unpacked bytes go; 0 stops */
typedef int (*inflate_put)(void *ctx, const void *p, size_t n);

#define INFLATE_WINDOW 32768

/*
 * The deflate stream read from get, unpacked into put, with window a
 * buffer of INFLATE_WINDOW bytes. The bytes unpacked, or -1 when the
 * stream is damaged, ends early or put stopped.
 */
long long inflate_raw(inflate_get get, void *in, inflate_put put, void *out,
		      unsigned char *window);
