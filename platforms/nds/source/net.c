// SPDX-License-Identifier: MIT
/*
 * Playing on a server: DSWiFi's connection, then the 3DS client's xinet
 * for the sign-in and the zone. The zone's Huffman table, compress.dat,
 * comes from the data folder (data.h) like the maps.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <arpa/inet.h>
#include <dswifi9.h>
#include <nds.h>

#include "data.h"
#include "net.h"
#include "page.h"
#include "settings.h"
#include "wifi.h"

#define VERSION "30251227_0"

static const char *const login_files[] = {
	"sd:/xinds/login.txt",
	"fat:/xinds/login.txt",
	"nitro:/login.txt",
};

static char server[64], user[32], password[64];
static int which;
static struct xi_login login;
static struct xi_huffman huffman;
static struct xi_zone *zone;
/* the zone ended: why, and that it did */
static char ended[160];
static bool dead;

static void line(FILE *f, char *out, size_t n)
{
	size_t len;

	if (!fgets(out, (int)n, f))
		out[0] = 0;
	len = strcspn(out, "\r\n");
	out[len] = 0;
}

bool net_configured(void)
{
	char number[8];
	unsigned int i;

	for (i = 0; i < sizeof(login_files) / sizeof(*login_files); i++) {
		FILE *f = fopen(login_files[i], "r");

		if (!f)
			continue;
		line(f, server, sizeof(server));
		line(f, user, sizeof(user));
		line(f, password, sizeof(password));
		line(f, number, sizeof(number));
		fclose(f);
		which = atoi(number);
		return server[0] && user[0];
	}
	return false;
}

static bool load_huffman(void)
{
	static uint8_t table[2048];
	char path[64];
	FILE *f;
	bool ok;

	snprintf(path, sizeof(path), "%s/compress.dat", data_dir());
	f = fopen(path, "rb");
	/* the ROM's own NitroFS has one too */
	if (!f)
		f = fopen("nitro:/compress.dat", "rb");
	if (!f)
		return false;
	ok = fread(table, 1, sizeof(table), f) == sizeof(table);
	fclose(f);
	return ok && xi_huffman_init(&huffman, table);
}

/* the sign-in page draws its own progress, so the start's lines are off */
static bool quiet;

static void say(const char *fmt, const char *arg)
{
	if (!quiet)
		page_say(fmt, arg);
}

bool net_signin(char *err, size_t errn)
{
	uint32_t ip;

	if (!load_huffman()) {
		snprintf(err, errn, "No compress.dat in %s", data_dir());
		return false;
	}
	if (!wifi_connect(err, errn))
		return false;
	say("IP %s", wifi_address());
	if (!xi_resolve(server, &ip)) {
		snprintf(err, errn, "Can't find %s", server);
		return false;
	}
	memset(&login, 0, sizeof(login));
	login.server.ip = ip;
	login.server.auth_port = 54231;
	login.server.data_port = 54230;
	login.server.view_port = 54001;
	login.server.loader[0] = 2;
	login.server.loader[1] = 2;
	snprintf(login.server.client_version,
		 sizeof(login.server.client_version), "%s", VERSION);
	say("Signing in as %s...", user);
	return xi_signin(&login, user, password, err, errn);
}

int net_characters(void)
{
	return login.ncharacters;
}

const char *net_character(int i, int *race)
{
	*race = login.characters[i].race;
	return login.characters[i].name;
}

bool net_enter(int pick, char *err, size_t errn)
{
	if (pick < 0 || pick >= login.ncharacters) {
		snprintf(err, errn, "No character %d", pick);
		return false;
	}
	which = pick;
	say("%s", login.characters[which].name);
	if (!xi_select(&login, which, err, errn))
		return false;
	/*
	 * The same memory again after a lost zone: the rest of the client
	 * keeps its pointer to it.
	 */
	if (zone)
		memset(zone, 0, sizeof(*zone));
	else
		zone = calloc(1, sizeof(*zone));
	dead = false;
	if (!zone) {
		snprintf(err, errn, "No memory for the zone (%u bytes)",
			 (unsigned int)sizeof(*zone));
		return false;
	}
	if (!xi_zone_start(zone, &login, &huffman)) {
		snprintf(err, errn, "%s", zone->err);
		dead = true;
		return false;
	}
	zone->unity_chat_on = strcmp(settings_get("unity_chat", "1"), "0") != 0;
	return true;
}

struct xi_zone *net_start(void)
{
	char err[160];

	if (!net_signin(err, sizeof(err)) ||
	    !net_enter(which, err, sizeof(err))) {
		page_say("%s", err);
		return NULL;
	}
	return zone;
}

struct xi_zone *net_zone(void)
{
	return zone;
}

char *net_field(int i, size_t *size)
{
	quiet = true;
	switch (i) {
	case 0:
		*size = sizeof(server);
		return server;
	case 1:
		*size = sizeof(user);
		return user;
	default:
		*size = sizeof(password);
		return password;
	}
}

bool net_save(void)
{
	unsigned int i;

	for (i = 0; i < sizeof(login_files) / sizeof(*login_files) - 1; i++) {
		FILE *f = fopen(login_files[i], "w");

		if (!f)
			continue;
		fprintf(f, "%s\n%s\n%s\n%d\n", server, user, password, which);
		return fclose(f) == 0;
	}
	return false;
}

/*
 * A link the hotspot dropped is joined again, from the connections the
 * console keeps, while the zone waits for it (XI_SILENCE_MS)
 */
static void keep_link(void)
{
	static uint64_t asked;
	static bool lost;
	int s = Wifi_AssocStatus();

	if (s == ASSOCSTATUS_ASSOCIATED) {
		if (lost)
			log_line("Wi-Fi back\n");
		lost = false;
		return;
	}
	if (s != ASSOCSTATUS_DISCONNECTED && s != ASSOCSTATUS_CANNOTCONNECT)
		return;
	if (!lost) {
		log_line("Wi-Fi lost (%d), joining again\n", s);
		chat_line(0, "Wi-Fi lost: joining again...");
	}
	lost = true;
	if (xi_ms() - asked >= 5000) {
		asked = xi_ms();
		wifi_rejoin();
	}
}

bool net_poll(void)
{
	if (!zone || dead)
		return false;
	keep_link();
	if (!xi_zone_poll(zone, 0)) {
		snprintf(ended, sizeof(ended), "%s", zone->err);
		log_line("zone ended: %s\n", ended);
		xi_zone_stop(zone);
		dead = true;
		return false;
	}
	return true;
}

void net_leave(void)
{
	if (!zone || dead)
		return;
	zone->logged_out = 1;
	xi_zone_stop(zone);
	dead = true;
}

const char *net_error(void)
{
	return ended;
}

int net_race(void)
{
	return login.characters[which].race;
}
