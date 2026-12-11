/* SPDX-License-Identifier: MIT */
/*
 * The player's settings: the data folder's settings.txt, a key=value a
 * line. Keys this build does not know are kept as they are.
 */
#ifndef XINDS_SETTINGS_H
#define XINDS_SETTINGS_H

/* Key's value, or fallback when settings.txt does not set it. */
const char *settings_get(const char *key, const char *fallback);

/* Sets key to value and writes settings.txt again at once. */
void settings_set(const char *key, const char *value);

#endif
