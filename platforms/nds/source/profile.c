/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "data.h"
#include "profile.h"

static const char *const login_files[] = {
	"sd:/xinds/login.txt",
	"fat:/xinds/login.txt",
	"nitro:/login.txt",
};

static void line(FILE *f, char *out, size_t n)
{
	if (!fgets(out, (int)n, f))
		out[0] = 0;
	out[strcspn(out, "\r\n")] = 0;
}

static void profiles_path(char *path, size_t n)
{
	snprintf(path, n, "%s/profiles.txt", data_dir());
}

/* the next "|"-ended field of *at, which moves past it; NULL at the end */
static char *field(char **at)
{
	char *start = *at, *bar;

	if (!start)
		return NULL;
	bar = strchr(start, '|');
	if (bar)
		*bar++ = 0;
	*at = bar;
	return start;
}

/* login.txt as a profile: 1, or 0 when there is none */
static int from_login(struct profile *p)
{
	char number[8];
	unsigned int i;

	for (i = 0; i < sizeof(login_files) / sizeof(*login_files); i++) {
		FILE *f = fopen(login_files[i], "r");

		if (!f)
			continue;
		memset(p, 0, sizeof(*p));
		line(f, p->server, sizeof(p->server));
		line(f, p->user, sizeof(p->user));
		line(f, p->password, sizeof(p->password));
		line(f, number, sizeof(number));
		fclose(f);
		p->character = atoi(number);
		snprintf(p->name, sizeof(p->name), "%.23s",
			 strstr(p->server, "catseyexi") ? "CatsEyeXI" :
							  p->server);
		return p->server[0] && p->user[0];
	}
	return 0;
}

int profiles_load(struct profile *p, int most)
{
	char path[64], text[256];
	FILE *f;
	int n = 0;

	profiles_path(path, sizeof(path));
	f = fopen(path, "r");
	while (f && n < most && fgets(text, sizeof(text), f)) {
		char *at = text, *name, *server, *character, *user;

		text[strcspn(text, "\r\n")] = 0;
		name = field(&at);
		server = field(&at);
		character = field(&at);
		user = field(&at);
		if (!user || !server[0])
			continue;
		memset(&p[n], 0, sizeof(p[n]));
		snprintf(p[n].name, sizeof(p[n].name), "%.23s", name);
		snprintf(p[n].server, sizeof(p[n].server), "%.63s", server);
		snprintf(p[n].user, sizeof(p[n].user), "%.31s", user);
		/* the rest of the line, "|" and all */
		snprintf(p[n].password, sizeof(p[n].password), "%.63s",
			 at ? at : "");
		p[n].character = atoi(character);
		n++;
	}
	if (f)
		fclose(f);
	/* an empty profiles.txt (melonDS's folder sync makes one) is none */
	if (!n && most > 0)
		n = from_login(p);
	return n;
}

bool profiles_save(const struct profile *p, int n)
{
	char path[64];
	FILE *f;
	int i;

	profiles_path(path, sizeof(path));
	f = fopen(path, "w");
	if (!f)
		return false;
	for (i = 0; i < n; i++)
		fprintf(f, "%s|%s|%d|%s|%s\n", p[i].name, p[i].server,
			p[i].character, p[i].user, p[i].password);
	return fclose(f) == 0;
}
