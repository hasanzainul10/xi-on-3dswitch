/* SPDX-License-Identifier: MIT */
/*
 * What the 3DS client's portable files (source/shared) take from
 * libctru's <3ds.h>, on the DS.
 */
#ifndef XINDS_SHIM_3DS_H
#define XINDS_SHIM_3DS_H

#include <stdint.h>

#include <nds/ndstypes.h>
#include <nds/input.h>

uint64_t xi_ms(void);
#define osGetTime xi_ms

/* the 3DS's names for the DS's buttons */
#define KEY_DUP KEY_UP
#define KEY_DDOWN KEY_DOWN
#define KEY_DLEFT KEY_LEFT
#define KEY_DRIGHT KEY_RIGHT
/*
 * The DS has no ZL or ZR. Its input layer sets these bits itself, for
 * L and R held past a tap (see main.c), so they never clash with
 * libnds's own keys.
 */
#define KEY_ZL BIT(16)
#define KEY_ZR BIT(17)

#endif
