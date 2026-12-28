/* The HTTPS GETs of https.h */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "https.h"
#include "xinet_sock.h"

#define WAIT_MS 15000
#define REDIRECTS 5

/* the answer's headers that matter */
struct answer {
	int status;
	int chunked;
	int close; /* the server closes the connection after the body */
	long long length; /* -1 when not given */
	uint64_t total;
	char location[1024];
};

/* url's host, port and path; 0 when it is not an https:// URL */
static int split_url(const char *url, char *host, size_t hn, uint16_t *port,
		     const char **path)
{
	const char *h, *end, *colon;
	size_t n;

	if (strncmp(url, "https://", 8))
		return 0;
	h = url + 8;
	end = strchr(h, '/');
	if (!end)
		end = h + strlen(h);
	colon = memchr(h, ':', (size_t)(end - h));
	n = (size_t)((colon ? colon : end) - h);
	if (!n || n >= hn)
		return 0;
	memcpy(host, h, n);
	host[n] = 0;
	*port = colon ? (uint16_t)atoi(colon + 1) : 443;
	*path = *end ? end : "/";
	return 1;
}

/* more bytes in h->buf; 0 when the server sent none in time or closed */
static int fill(struct https *h)
{
	long n = xi_tls_read(h->conn, h->buf, sizeof(h->buf), WAIT_MS);

	if (n <= 0)
		return 0;
	h->have = (size_t)n;
	h->at = 0;
	return 1;
}

static int next_byte(struct https *h)
{
	if (h->at == h->have && !fill(h))
		return -1;
	return h->buf[h->at++];
}

/* one line, without its CRLF; 0 when the connection broke */
static int read_line(struct https *h, char *line, size_t n)
{
	size_t o = 0;

	for (;;) {
		int c = next_byte(h);

		if (c < 0)
			return 0;
		if (c == '\n')
			break;
		if (c != '\r' && o + 1 < n)
			line[o++] = (char)c;
	}
	line[o] = 0;
	return 1;
}

static const char *header_value(const char *line, const char *name)
{
	size_t n = strlen(name);

	if (strncasecmp(line, name, n) || line[n] != ':')
		return NULL;
	line += n + 1;
	while (*line == ' ')
		++line;
	return line;
}

/* the status line and headers; 0 when the connection broke */
static int read_answer(struct https *h, struct answer *a)
{
	char line[1100];
	const char *v;

	memset(a, 0, sizeof(*a));
	a->length = -1;
	if (!read_line(h, line, sizeof(line)) || strncmp(line, "HTTP/1.", 7))
		return 0;
	a->status = atoi(line + 9);
	a->close = line[7] == '0';
	for (;;) {
		if (!read_line(h, line, sizeof(line)))
			return 0;
		if (!line[0])
			return 1;
		if ((v = header_value(line, "Content-Length")))
			a->length = strtoll(v, NULL, 10);
		else if ((v = header_value(line, "Transfer-Encoding")))
			a->chunked = !strncasecmp(v, "chunked", 7);
		else if ((v = header_value(line, "Connection")))
			a->close = !strncasecmp(v, "close", 5);
		else if ((v = header_value(line, "Location")))
			snprintf(a->location, sizeof(a->location), "%s", v);
		else if ((v = header_value(line, "Content-Range")) &&
			 (v = strchr(v, '/')))
			a->total = strtoull(v + 1, NULL, 10);
	}
}

/* n bytes of the body to sink, or dropped when sink is NULL */
static int pass(struct https *h, uint64_t n, https_sink sink, void *ctx,
		int *stopped)
{
	while (n) {
		size_t k;

		if (h->at == h->have && !fill(h))
			return 0;
		k = h->have - h->at;
		if (k > n)
			k = (size_t)n;
		if (sink && !*stopped && !sink(ctx, h->buf + h->at, k))
			*stopped = 1;
		h->at += k;
		n -= k;
	}
	return 1;
}

/*
 * The body to sink; its size, or -1 when the connection broke. A body
 * without a length runs to the connection's end.
 */
static long long read_body(struct https *h, const struct answer *a,
			   https_sink sink, void *ctx, int *stopped)
{
	char line[64];
	long long got = 0;

	if (a->chunked) {
		for (;;) {
			unsigned long long n;

			if (!read_line(h, line, sizeof(line)))
				return -1;
			n = strtoull(line, NULL, 16);
			if (!n)
				break;
			if (!pass(h, n, sink, ctx, stopped) ||
			    !read_line(h, line, sizeof(line)))
				return -1;
			got += (long long)n;
		}
		/* the trailers, up to an empty line */
		do {
			if (!read_line(h, line, sizeof(line)))
				return -1;
		} while (line[0]);
		return got;
	}
	if (a->length >= 0)
		return pass(h, (uint64_t)a->length, sink, ctx, stopped) ?
			       a->length :
			       -1;
	for (;;) {
		size_t k;

		if (h->at == h->have && !fill(h))
			return got;
		k = h->have - h->at;
		if (sink && !*stopped && !sink(ctx, h->buf + h->at, k))
			*stopped = 1;
		h->at = h->have;
		got += (long long)k;
	}
}

static int send_request(struct https *h, const char *path, uint64_t from,
			uint64_t to)
{
	char req[2048], range[64] = "";
	int n;

	if (to >= from)
		snprintf(range, sizeof(range), "Range: bytes=%llu-%llu\r\n",
			 (unsigned long long)from, (unsigned long long)to);
	n = snprintf(req, sizeof(req),
		     "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: xi3ds\r\n"
		     "Accept: */*\r\n%s\r\n",
		     path, h->host, range);
	if (n <= 0 || (size_t)n >= sizeof(req))
		return 0;
	return xi_tls_write(h->conn, req, (size_t)n);
}

void https_close(struct https *h)
{
	xi_tls_hangup(h->conn);
	h->conn = NULL;
	h->host[0] = 0;
	h->have = h->at = 0;
}

/*
 * One request and its answer's headers, on the open connection when it
 * is to the same host. A kept connection the server has since closed is
 * opened again, once.
 */
static int ask(struct https *h, const char *url, uint64_t from, uint64_t to,
	       struct answer *a, char *err, size_t errn)
{
	char host[256];
	const char *path;
	uint16_t port;

	if (!split_url(url, host, sizeof(host), &port, &path)) {
		snprintf(err, errn, "not an https:// address");
		return 0;
	}
	for (int fresh = 0; fresh < 2; ++fresh) {
		int kept = h->conn && !strcmp(h->host, host);

		if (!kept) {
			https_close(h);
			h->conn = xi_https_dial(host, port, WAIT_MS, err, errn);
			if (!h->conn)
				return 0;
			snprintf(h->host, sizeof(h->host), "%s", host);
		}
		if (send_request(h, path, from, to) && read_answer(h, a))
			return 1;
		https_close(h);
		if (!kept)
			break;
	}
	snprintf(err, errn, "%s did not answer", host);
	return 0;
}

long long https_get(struct https *h, const char *url, uint64_t from,
		    uint64_t to, https_sink sink, void *ctx, char *err,
		    size_t errn)
{
	char where[1024];
	struct answer a;

	snprintf(where, sizeof(where), "%s", url);
	for (int hop = 0; hop <= REDIRECTS; ++hop) {
		int stopped = 0, ok, redirect;
		long long got;

		if (!ask(h, where, from, to, &a, err, errn))
			return -1;
		h->status = a.status;
		ok = to >= from ? a.status == 206 : a.status == 200;
		redirect = a.status >= 300 && a.status < 400 && a.location[0];
		got = read_body(h, &a, ok ? sink : NULL, ctx, &stopped);
		if (got < 0 || a.close || stopped || (!ok && !redirect))
			https_close(h);
		if (got < 0) {
			snprintf(err, errn, "the download broke off");
			return -1;
		}
		if (stopped) {
			snprintf(err, errn, "the download was stopped");
			return -1;
		}
		if (ok) {
			snprintf(h->url, sizeof(h->url), "%s", where);
			h->total = a.total ? a.total : (uint64_t)got;
			return got;
		}
		if (!redirect) {
			snprintf(err, errn, "the server answered %d", a.status);
			return -1;
		}
		if (a.location[0] == '/') {
			char host[256];
			const char *path;
			uint16_t port;
			int n;

			split_url(where, host, sizeof(host), &port, &path);
			n = snprintf(where, sizeof(where), "https://%s:%u",
				     host, port);
			if (n < 0 || (size_t)n + strlen(a.location) >=
					     sizeof(where)) {
				snprintf(err, errn, "the redirect is too long");
				return -1;
			}
			strcpy(where + n, a.location);
		} else {
			snprintf(where, sizeof(where), "%s", a.location);
		}
	}
	snprintf(err, errn, "too many redirects");
	return -1;
}

struct into {
	unsigned char *p;
	size_t n, got;
	int over;
};

static int into_buf(void *ctx, const void *p, size_t n)
{
	struct into *b = ctx;

	if (n > b->n - b->got) {
		b->over = 1;
		return 0;
	}
	memcpy(b->p + b->got, p, n);
	b->got += n;
	return 1;
}

long long https_get_buf(struct https *h, const char *url, void *p, size_t n,
			char *err, size_t errn)
{
	struct into b = { p, n, 0, 0 };
	long long got = https_get(h, url, 1, 0, into_buf, &b, err, errn);

	if (b.over)
		snprintf(err, errn, "the file is larger than %u bytes",
			 (unsigned int)n);
	return got;
}
