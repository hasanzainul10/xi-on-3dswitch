/* The Forever Offline service's client (xifo.h) */
#include <stdio.h>
#include <string.h>

#include "json.h"
#include "xifo.h"
#include "xinet_sock.h"

/*
 * A request's answer. Most only read the database, but a visit waits for
 * the friend's world: up to a minute to arrive, and more to come home.
 */
#define XIFO_WAIT_MS 120000
/* the service answered hello at sign-in, so it takes a connection fast */
#define XIFO_CONNECT_MS 3000

static const char *g_why = "";
static char g_hello[256]; /* the last answer to hello */

/* one line of answer into reply; 1 when it came whole */
static int read_line(struct xi_conn *c, char *reply, size_t n, int wait_ms)
{
	size_t got = 0;

	while (got + 1 < n) {
		long r = xi_conn_recv(c, reply + got, n - 1 - got, wait_ms);
		char *end;

		if (r <= 0)
			return 0;
		got += (size_t)r;
		reply[got] = 0;
		end = strchr(reply, '\n');
		if (end) {
			*end = 0;
			return 1;
		}
	}
	return 0;
}

static int ask(uint32_t ip, const char *request, char *reply, size_t n,
	       int wait_ms)
{
	struct xi_conn c;
	int ok;

	g_why = "no connection";
	if (!xi_conn_try(&c, ip, XIFO_PORT,
			 wait_ms < XIFO_CONNECT_MS ? wait_ms : XIFO_CONNECT_MS))
		return 0;
	g_why = "could not send";
	ok = xi_conn_send(&c, request, strlen(request));
	if (ok) {
		g_why = "no answer";
		ok = read_line(&c, reply, n, wait_ms);
	}
	xi_conn_close(&c);
	if (ok)
		g_why = "";
	return ok;
}

int xifo_hello(uint32_t ip, int wait_ms)
{
	long long min = 0;

	if (!ask(ip, "{\"do\":\"hello\"}\n", g_hello, sizeof(g_hello),
		 wait_ms)) {
		g_hello[0] = 0;
		return 0;
	}
	if (json_int(g_hello, "min", &min) && min > XIFO_VERSION) {
		g_why = "a service for a newer app";
		return -1;
	}
	if (json_true(g_hello, "ok"))
		return 1;
	g_why = "a refusal";
	return 0;
}

int xifo_has(const char *feature)
{
	char quoted[24];

	snprintf(quoted, sizeof(quoted), "\"%s\"", feature);
	return strstr(g_hello, quoted) != NULL;
}

const char *xifo_why(void)
{
	return g_why;
}

void xifo_request(char *out, size_t n, const char *user, const char *password,
		  const char *fields)
{
	char u[80], p[160];

	json_string(u, sizeof(u), user);
	json_string(p, sizeof(p), password);
	snprintf(out, n, "{\"v\":1,\"user\":%s,\"password\":%s,%s}\n", u, p,
		 fields);
	memset(p, 0, sizeof(p));
}

int xifo_answer(const char *reply, char *err, size_t errn)
{
	if (json_true(reply, "ok"))
		return 1;
	if (!json_str(reply, "error", err, errn))
		snprintf(err, errn, "The service refused.");
	return 0;
}

int xifo_ask(uint32_t ip, const char *user, const char *password,
	     const char *fields, char *reply, size_t n, char *err, size_t errn)
{
	char request[1024];
	int ok;

	xifo_request(request, sizeof(request), user, password, fields);
	ok = ask(ip, request, reply, n, XIFO_WAIT_MS);
	memset(request, 0, sizeof(request));
	if (!ok) {
		snprintf(err, errn,
			 "The Forever Offline service did not answer.");
		return 0;
	}
	return xifo_answer(reply, err, errn);
}
