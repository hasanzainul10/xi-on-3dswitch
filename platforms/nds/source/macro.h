/* SPDX-License-Identifier: MIT */
/*
 * Macros on the DS: a cross bar slot's macro (hotbar.c's) runs its lines
 * one after another, each after the last's wait, and a command typed in
 * chat runs as one line. The DS does the commands it has the means for:
 * magic, abilities, weapon skills, items, chat, /wait, /target,
 * /attack, /equip, /recast, /check, /assist, /heal, the emotes and
 * /targetnpc. The others say so. A sub-target (<st>, <stpc>...) is the
 * target, or us with none, as the DS has no picker.
 */
#ifndef XINDS_MACRO_H
#define XINDS_MACRO_H

struct hotbar;
struct xi_zone;

/* macro m of h run, from its first line */
void macro_start(const struct hotbar *h, int m);
/* each frame: the running macro's lines that are due */
void macro_tick(struct xi_zone *z);
/* one line done at once, as a typed command */
void macro_line_now(struct xi_zone *z, const char *text);
/* mount k's name: 0 to 63, as xi_zone's mounts has them */
const char *mount_name(int k);

#endif
