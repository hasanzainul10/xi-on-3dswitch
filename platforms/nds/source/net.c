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

static char server[64], user[32], password[64];
static int which;
static struct xi_login login;
static struct xi_huffman huffman;
static struct xi_zone *zone;
/* the zone ended: why, and that it did */
static char ended[160];
static bool dead;
/* the sign-in page draws its own progress, so the start's lines are off */
static bool quiet;

void net_use(const struct profile *p, bool page)
{
	snprintf(server, sizeof(server), "%s", p->server);
	snprintf(user, sizeof(user), "%s", p->user);
	snprintf(password, sizeof(password), "%s", p->password);
	which = p->character;
	quiet = page;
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

/*
 * The server silent for over 2 s: a line a second with the link's state
 * and the socket's errors, and one when it speaks again. It tells a lost
 * link from a socket that stopped taking packets.
 */
static uint64_t heard;

static void watch_silence(void)
{
	static uint32_t received;
	static uint64_t said;
	uint64_t now = xi_ms();

	if (zone->received != received || !heard) {
		if (heard && now - heard > 2000)
			log_line("server back after %u ms\n",
				 (unsigned int)(now - heard));
		received = zone->received;
		heard = said = now;
		return;
	}
	if (now - heard < 2000 || now - said < 1000)
		return;
	said = now;
	log_line("quiet %u ms: assoc %d, in %lu, read errors %lu (%d), ",
		 (unsigned int)(now - heard), Wifi_AssocStatus(),
		 (unsigned long)zone->received,
		 (unsigned long)zone->recv_failed, zone->recv_error);
	log_line("ours #%u, theirs #%u, unsent %lu in a row (%d)\n", zone->sent,
		 zone->got, (unsigned long)zone->not_sent_in_a_row,
		 zone->send_error);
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
	watch_silence();
	return true;
}

unsigned int net_quiet_ms(void)
{
	return heard ? (unsigned int)(xi_ms() - heard) : 0;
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
