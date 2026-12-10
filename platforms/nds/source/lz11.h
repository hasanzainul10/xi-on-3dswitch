/* SPDX-License-Identifier: MIT */
#ifndef XINDS_LZ11_H
#define XINDS_LZ11_H

#include <stddef.h>
#include <stdint.h>

/*
 * The size LZ11 data decodes to, or 0 if it is not LZ11. The format is
 * described in tools/lz11.py.
 */
size_t lz11_size(const uint8_t *src, size_t len);

/* Decodes src into dst, which holds lz11_size() bytes. 0 on success. */
int lz11_decode(const uint8_t *src, size_t len, uint8_t *dst);

/*
 * Decodes src a piece at a time, so it needs no buffer for the whole.
 * next() gives where the next *len bytes go (*len may be 0), or NULL
 * to drop the rest. 0 on success.
 */
int lz11_decode_to(const uint8_t *src, size_t len,
		   uint8_t *(*next)(void *ctx, size_t *len), void *ctx);

#endif
