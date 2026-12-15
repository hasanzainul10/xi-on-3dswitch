/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>

#include <arpa/inet.h>
#include <dswifi9.h>
#include <nds.h>

#include "keys.h"
#include "page.h"
#include "wifi.h"

#define WHITE 0xFFFFFFFFu
#define GREY 0x9090A0FFu
#define GOLD 0xFFD870FFu
#define RED 0xFF7070FFu

/* frames to wait for a join: 20 seconds */
#define JOIN_FRAMES 1200
#define NETS_MAX 16
#define LIST_Y 3
#define LIST_ROWS 9
/* the longest key the library takes */
#define KEY_MAX 64

static const char *const saved_files[] = {
	"sd:/xinds/wifi.txt",
	"fat:/xinds/wifi.txt",
};

static bool started;

static bool start(void)
{
	if (started)
		return true;
	started = Wifi_InitDefault(INIT_ONLY | WIFI_ATTEMPT_DSI_MODE);
	return started;
}

/* Waits for the join that was asked for. */
static bool wait_joined(char *err, size_t errn)
{
	int i;

	for (i = 0; i < JOIN_FRAMES; i++) {
		int s = Wifi_AssocStatus();

		if (s == ASSOCSTATUS_ASSOCIATED)
			return true;
		if (s == ASSOCSTATUS_CANNOTCONNECT)
			break;
		cothread_yield_irq(IRQ_VBLANK);
	}
	snprintf(err, errn, "Could not join the Wi-Fi");
	return false;
}

static void trim(char *s)
{
	s[strcspn(s, "\r\n")] = 0;
}

/* the network and key the page saved; false if there are none */
static bool saved(char *ssid, size_t ssidn, char *key, size_t keyn)
{
	unsigned int i;

	for (i = 0; i < sizeof(saved_files) / sizeof(*saved_files); i++) {
		FILE *f = fopen(saved_files[i], "r");

		if (!f)
			continue;
		if (!fgets(ssid, (int)ssidn, f))
			ssid[0] = 0;
		if (!fgets(key, (int)keyn, f))
			key[0] = 0;
		fclose(f);
		trim(ssid);
		trim(key);
		return ssid[0];
	}
	return false;
}

static void save(const char *ssid, const char *key)
{
	unsigned int i;

	for (i = 0; i < sizeof(saved_files) / sizeof(*saved_files); i++) {
		FILE *f = fopen(saved_files[i], "w");

		if (!f)
			continue;
		fprintf(f, "%s\n%s\n", ssid, key);
		fclose(f);
		return;
	}
}

/* Asks for the join to the network ap and waits for it. */
static bool join(Wifi_AccessPoint *ap, const char *key, char *err, size_t errn)
{
	size_t n = strlen(key);

	if (Wifi_ConnectSecureAP(ap, n ? key : NULL, n) != 0) {
		snprintf(err, errn, "That key does not fit");
		return false;
	}
	return wait_joined(err, errn);
}

/* Asks for the saved network, or the console's own, without waiting. */
static void ask_join(void)
{
	char ssid[34], key[KEY_MAX + 2];
	Wifi_AccessPoint ap;
	size_t n;

	if (!saved(ssid, sizeof(ssid), key, sizeof(key))) {
		Wifi_AutoConnect();
		return;
	}
	memset(&ap, 0, sizeof(ap));
	ap.ssid_len = (u8)strlen(ssid);
	memcpy(ap.ssid, ssid, ap.ssid_len);
	n = strlen(key);
	Wifi_ConnectSecureAP(&ap, n ? key : NULL, n);
}

void wifi_rejoin(void)
{
	ask_join();
}

bool wifi_connect(char *err, size_t errn)
{
	char ssid[34], key[KEY_MAX + 2];
	Wifi_AccessPoint ap;

	if (!start()) {
		snprintf(err, errn, "No Wi-Fi hardware");
		return false;
	}
	if (Wifi_AssocStatus() == ASSOCSTATUS_ASSOCIATED)
		return true;
	if (saved(ssid, sizeof(ssid), key, sizeof(key))) {
		memset(&ap, 0, sizeof(ap));
		ap.ssid_len = (u8)strlen(ssid);
		memcpy(ap.ssid, ssid, ap.ssid_len);
		if (join(&ap, key, err, errn))
			return true;
	}
	Wifi_AutoConnect();
	return wait_joined(err, errn);
}

const char *wifi_address(void)
{
	struct in_addr gw, mask, dns[2];

	return inet_ntoa(Wifi_GetIPInfo(&gw, &mask, &dns[0], &dns[1]));
}

/* a network's strength, 0 to 100: the DS gives 0 to 255, the DSi dBm */
static int strength(int rssi)
{
	int s = rssi > 0 ? rssi * 100 / 255 : (rssi + 95) * 100 / 55;

	return s < 0 ? 0 : s > 100 ? 100 : s;
}

static const char *lock(const Wifi_AccessPoint *ap)
{
	switch (ap->security_type) {
	case AP_SECURITY_OPEN:
		return "open";
	case AP_SECURITY_WEP:
		return "WEP";
	case AP_SECURITY_WPA:
		return "WPA";
	default:
		return "WPA2";
	}
}

/* The networks in range, each name once, the strongest first. */
static int scan(Wifi_AccessPoint *nets)
{
	int total = Wifi_GetNumAP(), n = 0, i, j;

	for (i = 0; i < total && n < NETS_MAX; i++) {
		Wifi_AccessPoint ap;

		Wifi_GetAPData(i, &ap);
		if (!ap.ssid_len || ap.flags & WFLAG_APDATA_NINTENDO_TAG)
			continue;
		for (j = 0; j < n; j++)
			if (!strcmp(nets[j].ssid, ap.ssid))
				break;
		if (j == n)
			nets[n++] = ap;
		else if (strength(ap.rssi) > strength(nets[j].rssi))
			nets[j] = ap;
	}
	for (i = 1; i < n; i++)
		for (j = i; j > 0 && strength(nets[j].rssi) >
					     strength(nets[j - 1].rssi);
		     j--) {
			Wifi_AccessPoint t = nets[j];

			nets[j] = nets[j - 1];
			nets[j - 1] = t;
		}
	return n;
}

static void draw(const Wifi_AccessPoint *nets, int n, int sel, int top,
		 const char *message)
{
	int i;

	page_clear(0, 24);
	page_text(1, 1, "Wi-Fi", GOLD);
	if (!n)
		page_text(LIST_Y, 2, "Looking...", GREY);
	for (i = top; i < n && i < top + LIST_ROWS; i++) {
		char name[22], bars[8];
		int y = LIST_Y + (i - top) * 2;

		snprintf(name, sizeof(name), "%s", nets[i].ssid);
		snprintf(bars, sizeof(bars), "%3d%%", strength(nets[i].rssi));
		page_frame(1, y, 30, 1, i == sel);
		page_text(y, 3, name, WHITE);
		page_text(y, 20, lock(&nets[i]), GREY);
		page_text(y, 26, bars, GREY);
	}
	page_text(LIST_Y + LIST_ROWS * 2, 1, "A joins  B back", GREY);
	page_wrap(LIST_Y + LIST_ROWS * 2 + 1, 2, 0, message, RED);
}

/* Joins the network chosen, asking for its key. */
static bool choose(Wifi_AccessPoint *ap, char *message, size_t messagen)
{
	char key[KEY_MAX + 1] = "";

	if (ap->security_type != AP_SECURITY_OPEN &&
	    !keys_type("Wi-Fi key", key, sizeof(key)))
		return false;
	page_clear(0, 24);
	page_text(10, 6, "Joining...", WHITE);
	if (!join(ap, key, message, messagen))
		return false;
	save(ap->ssid, key);
	return true;
}

bool wifi_page(void)
{
	Wifi_AccessPoint nets[NETS_MAX];
	char message[80] = "", sel_name[34] = "";
	int n = 0, sel = 0, top = 0, frame = 0;
	bool dirty = true;

	if (!start())
		return false;
	Wifi_ScanMode();
	for (;;) {
		uint32_t down;
		touchPosition touch = { 0 };
		int hit = -1;

		cothread_yield_irq(IRQ_VBLANK);
		scanKeys();
		down = keysDown();
		if (down & KEY_TOUCH) {
			touchRead(&touch);
			if (touch.py / 8 >= LIST_Y)
				hit = top + (touch.py / 8 - LIST_Y) / 2;
		}
		if (down & KEY_B)
			return false;
		if (frame++ % 60 == 0) {
			int i;

			n = scan(nets);
			for (i = 0; i < n; i++)
				if (!strcmp(nets[i].ssid, sel_name))
					sel = i;
			dirty = true;
		}
		if (down & KEY_UP && sel > 0)
			sel--, dirty = true;
		if (down & KEY_DOWN && sel + 1 < n)
			sel++, dirty = true;
		if (hit >= 0 && hit < n)
			sel = hit;
		if (n && (down & KEY_A || (hit >= 0 && hit < n))) {
			message[0] = 0;
			if (choose(&nets[sel], message, sizeof(message)))
				return true;
			Wifi_ScanMode();
			dirty = true;
		}
		if (sel < top)
			top = sel;
		if (sel >= top + LIST_ROWS)
			top = sel - LIST_ROWS + 1;
		if (n)
			snprintf(sel_name, sizeof(sel_name), "%s",
				 nets[sel].ssid);
		if (dirty) {
			draw(nets, n, sel, top, message);
			dirty = false;
		}
	}
}
