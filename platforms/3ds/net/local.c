/*
 * The offline server's side of the client (local.h). The server's own
 * functions are weak: a build without the xilocal library links, and
 * local_available() says so.
 */
#include "local.h"

#include "account.h"
#include "../datadir.h"

#include <3ds.h>

#include <stdio.h>
#include <string.h>

/* weak, so absent when the server is not linked */
#pragma weak xi_local_dialogue
#pragma weak xi_local_sql
#pragma weak xi_local_start
#pragma weak xi_local_state
#pragma weak xi_local_status

int local_available(void)
{
	bool n3ds = false;
	FILE *f;

	if (!xi_local_start)
		return 0;
	/* the server and the game together need a New 3DS's memory */
	APT_CheckNew3DS(&n3ds);
	if (!n3ds)
		return 0;
	f = fopen(LOCAL_DIR "/xi.bundle", "rb");
	if (!f)
		return 0;
	fclose(f);
	return 1;
}

static bool started;
/* the data set the servers were started for */
static char dialogue_set[16];

/*
 * A zone's dialogue file, for the server threads. It does not use
 * data_path(), whose set the game thread changes.
 */
static int dialogue_path(int zone, char *out, size_t n)
{
	FILE *f;

	if (dialogue_set[0]) {
		snprintf(out, n, DATA_DIR "/sets/%s/zones/%d.msg", dialogue_set,
			 zone);
		f = fopen(out, "rb");
		if (f) {
			fclose(f);
			return 1;
		}
	}
	snprintf(out, n, DATA_DIR "/zones/%d.msg", zone);
	return 1;
}

int local_start(const char *set, int match)
{
	if (!started) {
		snprintf(dialogue_set, sizeof(dialogue_set), "%s", set);
		if (match && xi_local_dialogue)
			xi_local_dialogue(dialogue_path);
	}
	if (!xi_local_start || !xi_local_start(LOCAL_DIR))
		return 0;
	started = true;
	return 1;
}

int local_sql(const char *sql, int (*row)(void *, int, char **, char **),
	      void *user)
{
	return xi_local_sql &&
	       xi_local_sql(LOCAL_DIR "/xi.sqlite", sql, row, user);
}

int local_started(void)
{
	return started;
}

int local_set_fits(const char *set)
{
	return !started || !strcmp(set, dialogue_set);
}

void local_quit(void)
{
	if (!started)
		return;
	/* tells HOME the program is closing */
	aptExit();
	svcExitProcess();
}

int local_state(void)
{
	int s = xi_local_state ? xi_local_state() : -1;

	return s == 2 ? 1 : s == 1 ? 0 : -1;
}

const char *local_status(void)
{
	return xi_local_status ? xi_local_status() : "not in this build";
}

void local_address(struct xi_server *s)
{
	s->ip = 0x7F000001;
	s->auth_port = 57231;
	s->data_port = 57230;
	s->view_port = 57001;
	s->plain = 1;
}

int local_account(const char *path, char *user, size_t usern, char *password,
		  size_t passwordn)
{
	static const char digits[] = "0123456789abcdef";
	u8 random[12];

	if (account_load(path, user, usern, password, passwordn))
		return 1;
	/* the first offline game: a name and a password no one types */
	snprintf(user, usern, "player");
	if (passwordn < 2 * sizeof(random) + 1)
		return 0;
	PS_GenerateRandomBytes(random, sizeof(random));
	for (size_t i = 0; i < sizeof(random); ++i) {
		password[2 * i] = digits[random[i] >> 4];
		password[2 * i + 1] = digits[random[i] & 15];
	}
	password[2 * sizeof(random)] = 0;
	return account_save(path, user, password);
}
