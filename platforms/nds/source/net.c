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

struct xi_zone *net_start(void)
{
	struct in_addr gw, mask, dns[2];
	char err[160];
	uint32_t ip;

	if (!load_huffman()) {
		page_say("No compress.dat in %s", data_dir());
		return NULL;
	}
	page_say("Wi-Fi...");
	if (!Wifi_InitDefault(WFC_CONNECT | WIFI_ATTEMPT_DSI_MODE)) {
		page_say("No Wi-Fi connection");
		return NULL;
	}
	page_say("IP %s",
	       inet_ntoa(Wifi_GetIPInfo(&gw, &mask, &dns[0], &dns[1])));
	if (!xi_resolve(server, &ip)) {
		page_say("Can't find %s", server);
		return NULL;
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
	page_say("Signing in as %s...", user);
	if (!xi_signin(&login, user, password, err, sizeof(err))) {
		page_say("%s", err);
		return NULL;
	}
	if (which >= login.ncharacters) {
		page_say("No character %d", which);
		return NULL;
	}
	page_say("%s", login.characters[which].name);
	if (!xi_select(&login, which, err, sizeof(err))) {
		page_say("%s", err);
		return NULL;
	}
	zone = calloc(1, sizeof(*zone));
	if (!zone) {
		page_say("No memory for the zone (%u bytes)",
		       (unsigned int)sizeof(*zone));
		return NULL;
	}
	if (!xi_zone_start(zone, &login, &huffman)) {
		page_say("%s", zone->err);
		return NULL;
	}
	zone->unity_chat_on = strcmp(settings_get("unity_chat", "1"), "0") != 0;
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
		Wifi_AutoConnect();
	}
}

bool net_poll(void)
{
	if (!zone)
		return false;
	keep_link();
	if (!xi_zone_poll(zone, 0)) {
		page_say("%s", zone->err);
		zone = NULL;
		return false;
	}
	return true;
}

int net_race(void)
{
	return login.characters[which].race;
}
