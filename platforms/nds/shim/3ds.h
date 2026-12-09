/* SPDX-License-Identifier: MIT */
/*
 * What the 3DS client's portable files (source/shared) take from
 * libctru's <3ds.h>, on the DS.
 */
#ifndef XINDS_SHIM_3DS_H
#define XINDS_SHIM_3DS_H

#include <stdint.h>

#include <nds/ndstypes.h>

uint64_t xi_ms(void);
#define osGetTime xi_ms

#endif
