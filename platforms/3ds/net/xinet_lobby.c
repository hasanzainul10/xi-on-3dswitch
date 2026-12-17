/*
 * Signing in to a LandSandBoat server, as xiloader and the game's lobby do
 * together (host/signin/lsb_login.c does xiloader's part on the PC):
 *
 *   1. Auth (TLS, 54231): a JSON request with the name, the password and
 *      the loader version; the reply has the account id and the 16-byte
 *      session hash. A server that wants another loader version names it,
 *      and we sign in again with that.
 *   2. The data port (54230, TLS from loader 3): 0xFE and the hash, then
 *      the server's requests are answered as they come: 0x01 with 0xA1
 *      (the account, the server's address, the hash), 0x02 and 0x15 with
 *      0xA2 (the zone key).
 *   3. The view port (54001, TLS from loader 3): the game's lobby
 *      requests, the hash where the MD5 would be: 0x26 (version; the reply
 *      0x05 has the key), 0x1F (the characters, 0x20), 0x24 (the worlds,
 *      0x23), then 0x07 (the one picked; 0x0B says where its zone is).
 *
 * The zone key is md5(hash), then a counter. The client starts it at the
 * key in 0x05 plus one, steps it for each of some requests and replies
 * (LandSandBoat src/login/view_session.cpp stepsKeyOn*), and twice more
 * when it connects to the zone. The server counts the same.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"
#include "xinet.h"
#include "xinet_sock.h"

#define WAIT_MS 10000

static void wr32(uint8_t *p, uint32_t v)
{
	for (int i = 0; i < 4; ++i)
		p[i] = (uint8_t)(v >> (8 * i));
}

static void wr16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static uint32_t rd32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t rd16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

/*
 * The version a refusal asks for, x as 0. LandSandBoat names the client's
 * version first ("Unsupported xiloader version 2.0.0. This server requires
 * version 3.0.x."), so the number after "requires" wins. CatsEyeXI says
 * "Please update to version '2.0.x'".
 */
static int wanted_version(const char *msg, int out[3])
{
	const char *p = strstr(msg, "requires");
	int a, b;

	if (!p)
		p = strstr(msg, "version");

	if (!p)
		return 0;
	while (*p && (*p < '0' || *p > '9'))
		++p;
	if (sscanf(p, "%d.%d", &a, &b) != 2)
		return 0;
	out[0] = a;
	out[1] = b;
	out[2] = 0;
	return 1;
}

/* the whole reply of a connection that answers once and closes */
static long read_reply(struct xi_conn *c, char *out, size_t n)
{
	size_t have = 0;
	long r;

	while (have + 1 < n &&
	       (r = xi_conn_recv(c, out + have, n - 1 - have, WAIT_MS)) > 0) {
		have += r;
		out[have] = 0;
		if (strchr(out, '{') && strrchr(out, '}'))
			break;
	}
	out[have] = 0;
	return (long)have;
}

/* xi_connect's login request (command 16), its fields in order */
static void auth_request(char *out, size_t n, int command, const char *password,
			 const char *user, const int version[3])
{
	size_t o = 0;

	o += snprintf(out + o, n - o, "{\"command\":%d,", command);
	o += snprintf(out + o, n - o, "\"new_password\":\"\",\"otp\":\"\",");
	o += snprintf(out + o, n - o, "\"password\":%s,", password);
	o += snprintf(out + o, n - o, "\"trust_this_computer\":false,");
	o += snprintf(out + o, n - o, "\"trust_token\":\"\",");
	o += snprintf(out + o, n - o, "\"username\":%s,", user);
	snprintf(out + o, n - o, "\"version\":[%d,%d,%d]}", version[0],
		 version[1], version[2]);
}

static int auth(struct xi_login *l, const char *user, const char *password,
		char *err, size_t errn)
{
	struct xi_server *s = &l->server;
	char u[200], p[200], req[700], reply[4096], msg[300];
	long long result = 0, account = 0;
	const char *h;

	json_string(u, sizeof(u), user);
	json_string(p, sizeof(p), password);
	for (int attempt = 0;; ++attempt) {
		struct xi_conn c;
		int want[3];

		auth_request(req, sizeof(req), 0x10, p, u, s->loader);
		if (!xi_conn_open(&c, s->ip, s->auth_port, !s->plain, err,
				  errn))
			return 0;
		if (!xi_conn_send(&c, req, strlen(req)) ||
		    read_reply(&c, reply, sizeof(reply)) <= 0) {
			xi_conn_close(&c);
			snprintf(err, errn, "the login server did not answer");
			return 0;
		}
		xi_conn_close(&c);
		memset(req, 0, sizeof(req));
		if (attempt < 3 &&
		    json_str(reply, "error_message", msg, sizeof(msg)) &&
		    wanted_version(msg, want) &&
		    (want[0] != s->loader[0] || want[1] != s->loader[1])) {
			memcpy(s->loader, want, sizeof(want));
			continue;
		}
		break;
	}
	memset(p, 0, sizeof(p));
	if (json_str(reply, "error_message", msg, sizeof(msg)) && msg[0]) {
		snprintf(err, errn, "the server says: %s", msg);
		return 0;
	}
	if (!json_int(reply, "result", &result) || result != 1) {
		snprintf(err, errn,
			 result == 2 ? "invalid name or password" :
				       "the login server answered %lld",
			 result);
		return 0;
	}
	if (!json_int(reply, "account_id", &account)) {
		snprintf(err, errn, "the login server sent no account id");
		return 0;
	}
	/* session_hash: 16 numbers, signed chars */
	h = json_find(reply, "session_hash");
	if (!h || *h != '[') {
		snprintf(err, errn, "the login server sent no session hash");
		return 0;
	}
	++h;
	for (int i = 0; i < 16; ++i) {
		char *end;
		long v = strtol(h, &end, 10);

		if (end == h) {
			snprintf(err, errn, "the session hash is short");
			return 0;
		}
		l->hash[i] = (uint8_t)v;
		h = end;
		while (*h == ',' || *h == ' ')
			++h;
	}
	l->account = (uint32_t)account;
	return 1;
}

/* the steps of the key counter (LandSandBoat view_session.cpp) */
static int steps_on_request(uint8_t cmd)
{
	return cmd == 0x07 || cmd == 0x14 || cmd == 0x1F || cmd == 0x21 ||
	       cmd == 0x22 || cmd == 0x24 || cmd == 0x28 || cmd == 0x2B;
}

static int steps_on_reply(uint8_t cmd)
{
	return cmd == 0x03 || cmd == 0x0B || cmd == 0x20 || cmd == 0x23;
}

static int view_send(struct xi_login *l, uint8_t cmd, uint8_t *p, size_t n)
{
	wr32(p, (uint32_t)n);
	memcpy(p + 4, "IXFF", 4);
	wr32(p + 8, cmd);
	memcpy(p + 12, l->hash, 16);
	if (steps_on_request(cmd))
		++l->counter;
	return xi_conn_send(l->view, p, n);
}

/* the data port's requests answered (0x01, 0x02, 0x15), within wait_ms */
static int data_serve(struct xi_login *l, int wait_ms)
{
	uint8_t in[0x200], out[28];
	long n = xi_conn_recv(l->data, in, sizeof(in), wait_ms);

	if (n < 0)
		return 0;
	for (long at = 0; at < n;) {
		uint8_t type = in[at];

		memset(out, 0, sizeof(out));
		if (type == 0x01) {
			out[0] = 0xA1;
			wr32(out + 1, l->account);
			/* the server's address as the bytes of an in_addr */
			for (int i = 0; i < 4; ++i)
				out[5 + i] =
					(uint8_t)(l->server.ip >> (24 - 8 * i));
			memcpy(out + 12, l->hash, 16);
		} else if (type == 0x02 || type == 0x15) {
			/*
			 * the zone key: the counter once 0x0B has come and
			 * the zone is joined (an older server takes it as is)
			 */
			out[0] = 0xA2;
			xi_md5(l->hash, 16, out + 1);
			wr32(out + 17, l->counter + 3);
			/*
			 * An older server adds 6 to this byte once a
			 * character is made, steps our counter has already
			 * taken. A newer one follows the counter itself.
			 */
			if (l->made)
				out[17] -= 6;
		}
		at += type == 0x03 ? 0x148 : 5;
		if (out[0]) {
			if (!xi_conn_send(l->data, out, sizeof(out)))
				return 0;
			/* the server takes one reply a read (lsb_login.c) */
			xi_sleep_ms(100);
		}
	}
	return 1;
}

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif

/* a lobby error (0x04) in the game's words, else its number */
static void lobby_error(unsigned int code, char *err, size_t errn)
{
	static const struct {
		unsigned int code;
		const char *says;
	} known[] = {
		{ 201,
		  "Same character already logged in. Wait a few minutes." },
		{ 305, "Unable to connect to the world server." },
		{ 313, "That character name is unavailable. Choose another." },
		{ 314, "Failed to register with the name server." },
		{ 316, "Incorrect World Pass." },
		{ 317, "World Pass expired." },
		{ 321, "Character's parameters are incorrect." },
		{ 331, "The game's data has been updated." },
		{ 332, "Could not connect to lobby server." },
		{ 339, "A Gold World Pass is for the first character only." },
	};

	for (size_t k = 0; k < ARRAY_SIZE(known); ++k)
		if (known[k].code == code) {
			snprintf(err, errn, "%s", known[k].says);
			return;
		}
	snprintf(err, errn, "the lobby says error %u", code);
}

/*
 * The view port's reply to the last request, the data port served while
 * it comes; its command, 0 when none came, with the packet in p
 */
static int view_reply(struct xi_login *l, uint8_t *p, size_t cap, size_t *n,
		      char *err, size_t errn)
{
	uint64_t until = xi_ms() + WAIT_MS;
	size_t have = 0;

	while (xi_ms() < until) {
		long r;

		if (!data_serve(l, 20)) {
			const struct xi_conn *d = l->data;

			snprintf(err, errn,
				 "the login data connection closed (-0x%04X)",
				 (unsigned int)-d->error);
			return 0;
		}
		r = xi_conn_recv(l->view, p + have, cap - have, 20);
		if (r < 0) {
			snprintf(err, errn, "the lobby closed the connection");
			return 0;
		}
		have += r;
		if (have >= 28 && have >= rd32(p)) {
			uint8_t cmd = p[8];

			*n = rd32(p);
			if (cmd == 0x04) {
				lobby_error(rd16(p + 32), err, errn);
				return 0;
			}
			if (steps_on_reply(cmd))
				++l->counter;
			return cmd;
		}
	}
	snprintf(err, errn, "the lobby did not answer");
	return 0;
}

static void read_characters(struct xi_login *l, const uint8_t *p, size_t n)
{
	uint32_t count = rd32(p + 28);

	l->ncharacters = 0;
	for (uint32_t i = 0; i < count && l->ncharacters < 16; ++i) {
		const uint8_t *r = p + 32 + 140 * i, *m = r + 44;
		struct xi_character *c = &l->characters[l->ncharacters];

		if (r + 140 > p + n)
			break;
		if (r[12] == ' ' || r[12] == 0)
			continue;
		c->id = rd32(r);
		c->world_id = rd16(r + 4);
		memcpy(c->name, r + 12, 15);
		c->name[15] = 0;
		c->race = (uint8_t)rd16(m);
		for (int k = 0; k < 8; ++k)
			c->look[k] = rd16(m + 12 + 2 * k);
		c->look[8] = 0;
		c->zone = m[28] | (m[35] & 1) << 8;
		++l->ncharacters;
	}
}

/* the account's characters (0x1F), into l */
static int list_characters(struct xi_login *l, char *err, size_t errn)
{
	static uint8_t p[0x1000];
	size_t n = 0;
	int cmd;

	memset(p, 0, 0x2C);
	if (!view_send(l, 0x1F, p, 0x2C)) {
		snprintf(err, errn, "the lobby connection failed");
		return 0;
	}
	cmd = view_reply(l, p, sizeof(p), &n, err, errn);
	if (cmd != 0x20) {
		if (cmd)
			snprintf(err, errn,
				 "the lobby sent 0x%02X, not the characters",
				 cmd);
		return 0;
	}
	read_characters(l, p, n);
	return 1;
}

int xi_create_account(const struct xi_server *s, const char *user,
		      const char *password, char *err, size_t errn)
{
	char u[200], p[200], req[700], reply[512], msg[300];
	struct xi_conn c;
	long long result = 0;

	json_string(u, sizeof(u), user);
	json_string(p, sizeof(p), password);
	auth_request(req, sizeof(req), 0x20, p, u, s->loader);
	memset(p, 0, sizeof(p));
	if (!xi_conn_open(&c, s->ip, s->auth_port, !s->plain, err, errn)) {
		memset(req, 0, sizeof(req));
		return 0;
	}
	if (!xi_conn_send(&c, req, strlen(req)) ||
	    read_reply(&c, reply, sizeof(reply)) <= 0) {
		xi_conn_close(&c);
		memset(req, 0, sizeof(req));
		snprintf(err, errn, "the login server did not answer");
		return 0;
	}
	xi_conn_close(&c);
	memset(req, 0, sizeof(req));
	if (json_str(reply, "error_message", msg, sizeof(msg)) && msg[0]) {
		snprintf(err, errn, "the server says: %s", msg);
		return 0;
	}
	/* 3: made; 4: the name is taken */
	if (!json_int(reply, "result", &result) || result != 3) {
		snprintf(err, errn,
			 result == 4 ? "taken" :
				       "the login server answered %lld",
			 result);
		return 0;
	}
	return 1;
}

int xi_signin(struct xi_login *l, const char *user, const char *password,
	      char *err, size_t errn)
{
	static struct xi_conn data, view;
	static int opened;
	uint8_t p[0x1000];
	size_t n = 0;
	int tls;

	/* a sign-in again: the last one's connections closed first */
	if (opened) {
		xi_conn_close(&data);
		xi_conn_close(&view);
	}
	opened = 1;
	if (!auth(l, user, password, err, errn))
		return 0;
	tls = l->server.loader[0] >= 3 && !l->server.plain;
	if (!xi_conn_open(&data, l->server.ip, l->server.data_port, tls, err,
			  errn))
		return 0;
	memset(p, 0, 28);
	p[0] = 0xFE;
	memcpy(p + 12, l->hash, 16);
	if (!xi_conn_send(&data, p, 28)) {
		snprintf(err, errn, "the login data connection failed");
		return 0;
	}
	l->data = &data;
	if (!xi_conn_open(&view, l->server.ip, l->server.view_port, tls, err,
			  errn))
		return 0;
	l->view = &view;

	memset(p, 0, 0x98);
	memcpy(p + 0x74, l->server.client_version, 15);
	wr32(p + 0x84, 0xFFFF); /* the expansions installed */
	if (!view_send(l, 0x26, p, 0x98) ||
	    view_reply(l, p, sizeof(p), &n, err, errn) != 0x05)
		return 0;
	/* the client starts over from the key, and steps for the reply */
	l->counter = rd32(p + 0x1C) + 1;

	if (!list_characters(l, err, errn))
		return 0;
	memset(p, 0, 0x2C);
	if (!view_send(l, 0x24, p, 0x2C) ||
	    view_reply(l, p, sizeof(p), &n, err, errn) != 0x23)
		return 0;
	return 1;
}

/*
 * A request the lobby answers with its plain "done" (0x03), as it does
 * 0x22, 0x21 and 0x14
 */
static int lobby_done(struct xi_login *l, uint8_t cmd, uint8_t *p, size_t n,
		      char *err, size_t errn)
{
	uint8_t in[0x100];
	size_t got = 0;
	int reply;

	if (!l->view) {
		snprintf(err, errn, "sign in again first");
		return 0;
	}
	if (!view_send(l, cmd, p, n)) {
		snprintf(err, errn, "the lobby connection failed");
		return 0;
	}
	reply = view_reply(l, in, sizeof(in), &got, err, errn);
	if (reply && reply != 0x03) {
		snprintf(err, errn, "the lobby sent 0x%02X, not done", reply);
		return 0;
	}
	return reply == 0x03;
}

/*
 * The name is checked (0x22), then the character made (0x21) with the
 * game's own fields (XiPackets lobby C2S_0x0021): race, job, face,
 * nation, hair and size, and the model word the client puts first in
 * its look, which is what LandSandBoat reads the face from.
 */
int xi_char_create(struct xi_login *l, const struct xi_new_character *c,
		   char *err, size_t errn)
{
	uint8_t p[0x90], *info = p + 48;

	memset(p, 0, 0x60);
	memcpy(p + 32, c->name, strnlen(c->name, 15));
	if (!lobby_done(l, 0x22, p, 0x60, err, errn))
		return 0;
	memset(p, 0, sizeof(p));
	wr16(info, c->race);
	info[2] = c->job;
	wr16(info + 4, c->face);
	info[6] = c->nation;
	info[8] = c->hair;
	info[9] = c->size;
	wr16(info + 12, (uint16_t)(c->hair | 2 * (c->face | c->race << 7)));
	info[29] = 1;
	if (!lobby_done(l, 0x21, p, sizeof(p), err, errn))
		return 0;
	l->made = 1;
	return list_characters(l, err, errn);
}

int xi_char_delete(struct xi_login *l, int which, char *err, size_t errn)
{
	uint8_t p[0x34];

	if (which < 0 || which >= l->ncharacters) {
		snprintf(err, errn, "no character %d", which);
		return 0;
	}
	memset(p, 0, sizeof(p));
	wr32(p + 28, l->characters[which].id);
	wr32(p + 32, l->characters[which].world_id);
	if (!lobby_done(l, 0x14, p, sizeof(p), err, errn))
		return 0;
	return list_characters(l, err, errn);
}

int xi_select(struct xi_login *l, int which, char *err, size_t errn)
{
	const struct xi_character *c;
	uint8_t p[0x200], v[16];
	size_t n = 0;

	if (which < 0 || which >= l->ncharacters) {
		snprintf(err, errn, "no character %d", which);
		return 0;
	}
	c = &l->characters[which];
	memset(p, 0, 0x58);
	wr32(p + 28, c->id);
	wr32(p + 32, c->world_id);
	memcpy(p + 36, c->name, 16);
	if (!view_send(l, 0x07, p, 0x58) ||
	    view_reply(l, p, sizeof(p), &n, err, errn) != 0x0B)
		return 0;
	l->character = c->id;
	/* the zone server's address as the bytes of an in_addr */
	l->zone_ip = (uint32_t)p[56] << 24 | p[57] << 16 | p[58] << 8 | p[59];
	l->zone_port = (uint16_t)rd32(p + 60);
	/* the search server is at the address we gave the data port */
	l->search_port = (uint16_t)rd32(p + 68);
	if (!l->search_port)
		l->search_port = 54002;
	xi_md5(l->hash, 16, v);
	memcpy(l->zone_key, v, 16);
	wr32(l->zone_key + 16, l->counter + 2);
	xi_conn_close(l->view);
	l->view = NULL;
	return 1;
}
