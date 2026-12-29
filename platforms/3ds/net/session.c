/* The 3DS's sign-in and zone, shared by xinet.3dsx and the zone viewer. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <3ds.h>

#include "account.h"
#include "local.h"
#include "session.h"
#include "xifo.h"
#include "xinet_sock.h"

static const char NO_SIGNIN[] = "no sign-in given";
/*
 * the last sign-in, kept while the app runs for the Forever Offline
 * service's requests, which each carry it
 */
static char g_user[64], g_password[64];
static const char CATSEYE[] = "play.catseyexi.com";
/* the loader version CatsEyeXI signs in with */
static const int CATSEYE_LOADER[3] = { 2, 0, 0 };

/* text from the keyboard; 0 when cancelled */
static int type_in(const char *hint, int secret, char *out, size_t n)
{
	SwkbdState k;

	swkbdInit(&k, SWKBD_TYPE_NORMAL, 2, (int)n - 1);
	swkbdSetHintText(&k, hint);
	swkbdSetInitialText(&k, out);
	if (secret)
		swkbdSetPasswordMode(&k, SWKBD_PASSWORD_HIDE_DELAY);
	swkbdSetValidation(&k, SWKBD_NOTEMPTY_NOTBLANK, 0, 0);
	return swkbdInputText(&k, out, n) == SWKBD_BUTTON_CONFIRM;
}

/* a yes or no on the keyboard's two buttons, nothing typed */
static int ask_remember(void)
{
	SwkbdState k;
	char none[2];

	swkbdInit(&k, SWKBD_TYPE_NORMAL, 2, 1);
	swkbdSetHintText(&k, "Remember the sign-in on this console?");
	swkbdSetButton(&k, SWKBD_BUTTON_LEFT, "No", false);
	swkbdSetButton(&k, SWKBD_BUTTON_RIGHT, "Yes", true);
	return swkbdInputText(&k, none, sizeof(none)) == SWKBD_BUTTON_RIGHT;
}

void net_settings(struct net_settings *s)
{
	FILE *f;
	char line[200];

	mkdir(NET_DIR, 0777);
	f = fopen(NET_DIR "/net.txt", "r");
	snprintf(s->server, sizeof(s->server), "%s", CATSEYE);
	snprintf(s->version, sizeof(s->version), "30251227_0");
	memcpy(s->loader, CATSEYE_LOADER, sizeof(s->loader));
	if (!f) {
		f = fopen(NET_DIR "/net.txt", "w");
		if (f) {
			fprintf(f, "server=%s\nversion=%s\nloader=2.0.0\n",
				s->server, s->version);
			fclose(f);
		}
		return;
	}
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (!strncmp(line, "server=", 7))
			snprintf(s->server, sizeof(s->server), "%.127s",
				 line + 7);
		else if (!strncmp(line, "version=", 8))
			snprintf(s->version, sizeof(s->version), "%.15s",
				 line + 8);
		else if (!strncmp(line, "loader=", 7))
			sscanf(line + 7, "%d.%d.%d", &s->loader[0],
			       &s->loader[1], &s->loader[2]);
	}
	fclose(f);
}

int net_server(struct xi_server *server, const struct net_settings *s)
{
	if (!xi_resolve(s->server, &server->ip))
		return 0;
	server->auth_port = 54231;
	server->data_port = 54230;
	server->view_port = 54001;
	memcpy(server->loader, s->loader, sizeof(s->loader));
	snprintf(server->client_version, sizeof(server->client_version), "%s",
		 s->version);
	return 1;
}

int net_huffman(struct xi_huffman *h)
{
	static uint8_t table[2048];
	FILE *f = fopen(NET_DIR "/compress.dat", "rb");
	int ok;

	if (!f)
		return 0;
	ok = fread(table, 1, sizeof(table), f) == sizeof(table) &&
	     xi_huffman_init(h, table);
	fclose(f);
	return ok;
}

void net_account_path(int k, char *path, size_t n)
{
	if (k)
		snprintf(path, n, NET_DIR "/account%d.bin", k);
	else
		snprintf(path, n, NET_DIR "/account.bin");
}

/*
 * a profile for server, its versions net.txt's (CatsEyeXI's loader its
 * own): 1
 */
static int default_profile(struct net_profile *p, const struct net_settings *st,
			   const char *server)
{
	memset(p, 0, sizeof(*p));
	snprintf(p->label, sizeof(p->label), "%.31s",
		 strcmp(server, CATSEYE) ? server : "CatsEyeXI");
	snprintf(p->server, sizeof(p->server), "%s", server);
	snprintf(p->version, sizeof(p->version), "%s", st->version);
	memcpy(p->loader, strcmp(server, CATSEYE) ? st->loader : CATSEYE_LOADER,
	       sizeof(p->loader));
	return 1;
}

int net_profiles(struct net_profile *p, int most)
{
	FILE *f = fopen(NET_DIR "/profiles.txt", "r");
	char line[512];
	int n = 0;

	while (f && n < most && fgets(line, sizeof(line), f)) {
		char *server, *character, *version, *loader, *set;

		line[strcspn(line, "\r\n")] = 0;
		server = strchr(line, '|');
		character = server ? strchr(server + 1, '|') : NULL;
		if (!character)
			continue;
		*server++ = 0;
		*character++ = 0;
		memset(&p[n], 0, sizeof(p[n]));
		snprintf(p[n].label, sizeof(p[n].label), "%.31s", line);
		snprintf(p[n].server, sizeof(p[n].server), "%.127s", server);
		p[n].character = atoi(character);
		/* the versions came later, then the set: old lines lack them */
		version = strchr(character, '|');
		loader = version ? strchr(version + 1, '|') : NULL;
		set = loader ? strchr(loader + 1, '|') : NULL;
		if (set) {
			char *pin = strchr(set + 1, '|');

			if (pin) {
				char *home = strchr(pin + 1, '|');

				if (home) {
					*home++ = 0;
					snprintf(p[n].home, sizeof(p[n].home),
						 "%.127s", home);
				}
				*pin++ = 0;
				snprintf(p[n].pin, sizeof(p[n].pin), "%.63s",
					 pin);
			}
			snprintf(p[n].set, sizeof(p[n].set), "%.15s", set + 1);
		}
		if (version && loader) {
			*loader++ = 0;
			snprintf(p[n].version, sizeof(p[n].version), "%.15s",
				 version + 1);
			if (sscanf(loader, "%d.%d.%d", &p[n].loader[0],
				   &p[n].loader[1], &p[n].loader[2]) != 3)
				memset(p[n].loader, 0, sizeof(p[n].loader));
		}
		++n;
	}
	if (f)
		fclose(f);
	/*
	 * the first: net.txt's server and the sign-in already kept; then
	 * CatsEyeXI's, not signed in, when net.txt names another
	 */
	if (!n && most > 0) {
		struct net_settings st;

		net_settings(&st);
		n = default_profile(&p[0], &st, st.server);
		if (strcmp(st.server, CATSEYE) && most > 1)
			n += default_profile(&p[1], &st, CATSEYE);
		net_profiles_save(p, n);
	}
	return n;
}

void net_profiles_save(const struct net_profile *p, int n)
{
	FILE *f;

	mkdir(NET_DIR, 0777);
	f = fopen(NET_DIR "/profiles.txt", "w");
	if (!f)
		return;
	for (int i = 0; i < n; ++i)
		fprintf(f, "%s|%s|%d|%s|%d.%d.%d|%s%s%s%s%s\n", p[i].label,
			p[i].server, p[i].character, p[i].version,
			p[i].loader[0], p[i].loader[1], p[i].loader[2],
			p[i].set, p[i].pin[0] || p[i].home[0] ? "|" : "",
			p[i].pin, p[i].home[0] ? "|" : "", p[i].home);
	fclose(f);
}

int net_profile_new(struct net_profile *p)
{
	struct net_settings st;

	net_settings(&st);
	memset(p, 0, sizeof(*p));
	if (!type_in("Profile name", 0, p->label, sizeof(p->label)))
		return 0;
	snprintf(p->server, sizeof(p->server), "%s", st.server);
	if (!type_in("Server", 0, p->server, sizeof(p->server)))
		return 0;
	snprintf(p->version, sizeof(p->version), "%s", st.version);
	memcpy(p->loader, st.loader, sizeof(p->loader));
	net_profile_versions(p);
	return 1;
}

int net_profile_from_code(const char *text, struct net_profile *p, char *user,
			  size_t usern, char *password, size_t passwordn)
{
	const char *f[8];
	size_t len[8];
	int n = 0, last, set;

	if (!strncmp(text, "XI3DS1|", 7))
		last = 6;
	else if (!strncmp(text, "XI3DS2|", 7))
		last = 7;
	else
		return 0;
	/* XI3DS2 has the set before the name */
	set = last == 7 ? 5 : 0;
	f[0] = text;
	for (const char *c = text; *c && n < last; ++c)
		if (*c == '|')
			f[++n] = c + 1;
	if (n != last)
		return 0;
	for (int i = 0; i < last; ++i)
		len[i] = (size_t)(f[i + 1] - f[i] - 1);
	len[last] = strlen(f[last]);
	if (!len[2] || len[1] >= sizeof(p->label) ||
	    len[2] >= sizeof(p->server) || len[3] >= sizeof(p->version) ||
	    (set && len[set] >= sizeof(p->set)) || len[last - 1] >= usern ||
	    len[last] >= passwordn)
		return 0;
	memset(p, 0, sizeof(*p));
	memcpy(p->label, f[1], len[1]);
	memcpy(p->server, f[2], len[2]);
	memcpy(p->version, f[3], len[3]);
	if (set)
		memcpy(p->set, f[set], len[set]);
	if (sscanf(f[4], "%d.%d.%d", &p->loader[0], &p->loader[1],
		   &p->loader[2]) != 3)
		return 0;
	memcpy(user, f[last - 1], len[last - 1]);
	user[len[last - 1]] = 0;
	memcpy(password, f[last], len[last]);
	password[len[last]] = 0;
	return 1;
}

int net_profile_versions(struct net_profile *p)
{
	struct net_settings st;
	char version[16], loader[16], set[16];
	int v[3];

	net_settings(&st);
	snprintf(version, sizeof(version), "%s",
		 p->version[0] ? p->version : st.version);
	if (!p->loader[0])
		memcpy(p->loader, st.loader, sizeof(p->loader));
	snprintf(loader, sizeof(loader), "%d.%d.%d", p->loader[0], p->loader[1],
		 p->loader[2]);
	snprintf(set, sizeof(set), "%s", p->set);
	if (!type_in("Game version, as 30251227_0", 0, version,
		     sizeof(version)) ||
	    !type_in("Loader version, as 2.0.0", 0, loader, sizeof(loader)) ||
	    !type_in("Data set, empty for the main one", 0, set, sizeof(set)))
		return 0;
	if (sscanf(loader, "%d.%d.%d", &v[0], &v[1], &v[2]) != 3)
		return 0;
	snprintf(p->version, sizeof(p->version), "%s", version);
	memcpy(p->loader, v, sizeof(v));
	snprintf(p->set, sizeof(p->set), "%s", set);
	return 1;
}

/*
 * Signs in to the offline server inside this app (local.h) with the local
 * account, made on the server the first time
 */
static int local_signin(struct xi_login *l, const struct net_settings *s,
			const char *path, char *err, size_t errn)
{
	char user[64] = { 0 }, password[64] = { 0 };
	struct xi_server server;
	int ok;

	if (!local_account(path, user, sizeof(user), password,
			   sizeof(password))) {
		snprintf(err, errn, "the offline account cannot be kept");
		return 0;
	}
	memset(&server, 0, sizeof(server));
	local_address(&server);
	memcpy(server.loader, s->loader, sizeof(server.loader));
	snprintf(server.client_version, sizeof(server.client_version), "%s",
		 s->version);

	memset(l, 0, sizeof(*l));
	l->server = server;
	ok = xi_signin(l, user, password, err, errn);
	if (!ok && strstr(err, "invalid name or password")) {
		int made =
			xi_create_account(&server, user, password, err, errn);

		/*
		 * The database keeps an account whose password this console
		 * lost. Start a new one beside it and leave the old save.
		 */
		for (int n = 0; !made && n < 4 && strstr(err, "taken"); ++n) {
			u8 r[2];

			PS_GenerateRandomBytes(r, sizeof(r));
			snprintf(user, sizeof(user), "player%02x%02x", r[0],
				 r[1]);
			made = xi_create_account(&server, user, password, err,
						 errn) &&
			       account_save(path, user, password);
		}
		if (made) {
			memset(l, 0, sizeof(*l));
			l->server = server;
			ok = xi_signin(l, user, password, err, errn);
		}
	}
	memset(g_password, 0, sizeof(g_password));
	if (ok) {
		snprintf(g_user, sizeof(g_user), "%s", user);
		snprintf(g_password, sizeof(g_password), "%s", password);
	}
	memset(password, 0, sizeof(password));
	return ok;
}

int net_signin(struct xi_login *l, const struct net_profile *p, int k,
	       char *err, size_t errn)
{
	struct net_settings s;
	char path[64], user[64] = { 0 }, password[64] = { 0 };
	int ok, typed;

	net_settings(&s);
	if (p->server[0])
		snprintf(s.server, sizeof(s.server), "%s", p->server);
	if (p->version[0])
		snprintf(s.version, sizeof(s.version), "%s", p->version);
	if (p->loader[0])
		memcpy(s.loader, p->loader, sizeof(s.loader));
	xi_tls_pin(p->pin);
	net_account_path(k, path, sizeof(path));
	if (!strcmp(s.server, LOCAL_SERVER))
		return local_signin(l, &s, path, err, errn);
	/* none here, or sealed to another console (an emulator's): ask */
	typed = !account_load(path, user, sizeof(user), password,
			      sizeof(password));
	if (typed && (!type_in("Name", 0, user, sizeof(user)) ||
		      !type_in("Password", 1, password, sizeof(password)))) {
		memset(password, 0, sizeof(password));
		snprintf(err, errn, "%s", NO_SIGNIN);
		return 0;
	}
	memset(l, 0, sizeof(*l));
	if (!net_server(&l->server, &s)) {
		memset(password, 0, sizeof(password));
		snprintf(err, errn, "%s does not resolve", s.server);
		return 0;
	}
	ok = xi_signin(l, user, password, err, errn);
	if (ok && typed && ask_remember())
		account_save(path, user, password);
	memset(g_password, 0, sizeof(g_password));
	if (ok) {
		snprintf(g_user, sizeof(g_user), "%s", user);
		snprintf(g_password, sizeof(g_password), "%s", password);
	}
	memset(password, 0, sizeof(password));
	return ok;
}

int net_signin_again(struct xi_login *l, char *err, size_t errn)
{
	struct xi_server server = l->server;

	memset(l, 0, sizeof(*l));
	l->server = server;
	return xi_signin(l, g_user, g_password, err, errn);
}

int net_xifo_up(const struct xi_login *l)
{
	/* a server without it drops or refuses the port: a short wait */
	return xifo_hello(l->server.ip, 3000);
}

int net_xifo_has(const char *feature)
{
	return xifo_has(feature);
}

const char *net_xifo_why(void)
{
	return xifo_why();
}

int net_xifo(const struct xi_login *l, const char *fields, char *reply,
	     size_t n, char *err, size_t errn)
{
	return xifo_ask(l->server.ip, g_user, g_password, fields, reply, n, err,
			errn);
}

int net_xifo_home_up(const char *home, uint32_t *ip)
{
	if (!xi_resolve(home, ip))
		return 0;
	return xifo_hello(*ip, 3000);
}

int net_xifo_at(uint32_t ip, const char *user, const char *password,
		const char *fields, char *reply, size_t n, char *err,
		size_t errn)
{
	return xifo_ask(ip, user, password, fields, reply, n, err, errn);
}

int net_enter(struct xi_login *l, struct xi_zone *z, const struct xi_huffman *h,
	      int which, char *err, size_t errn)
{
	if (which < 0 || which >= l->ncharacters)
		which = 0;
	if (!xi_select(l, which, err, errn))
		return 0;
	if (!xi_zone_start(z, l, h)) {
		snprintf(err, errn, "%s", z->err);
		return 0;
	}
	return 1;
}

int net_join(struct xi_login *l, struct xi_zone *z, const struct xi_huffman *h,
	     char *err, size_t errn)
{
	struct net_profile p;

	if (!net_profiles(&p, 1) || !net_signin(l, &p, 0, err, errn))
		return 0;
	return net_enter(l, z, h, p.character, err, errn);
}
