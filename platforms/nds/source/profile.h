/* SPDX-License-Identifier: MIT */
/*
 * Sign-in profiles, as the 3DS keeps them: each a name, a server, a
 * user, a password and the character it plays (its place in the
 * account's list). They are kept in the data folder's profiles.txt, one
 * profile a line: name|server|character|user|password. The password is
 * last so it may hold a "|", and it is empty when the player chose not
 * to keep it. With none in profiles.txt, login.txt's four lines
 * (server, user, password, character) are the first profile.
 */
#ifndef XINDS_PROFILE_H
#define XINDS_PROFILE_H

#include <stdbool.h>

#define PROFILES 8

struct profile {
	char name[24];
	char server[64];
	char user[32];
	char password[64];
	int character;
};

/* The profiles, no more than most: how many. */
int profiles_load(struct profile *p, int most);
/* Writes the profiles to profiles.txt. False if it can't. */
bool profiles_save(const struct profile *p, int n);

#endif
