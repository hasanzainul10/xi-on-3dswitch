/*
 * HTTPS GETs for the app's updates (update.c), over xinet_sock.c's TLS.
 * Servers are not checked: what is fetched is checked by its signature or
 * by a hash the signed file gives. Redirects are followed, a byte range
 * may be asked for, and the connection is kept for the next request to
 * the same host.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

/* where a body goes, a piece at a time; 0 stops the transfer */
typedef int (*https_sink)(void *ctx, const void *p, size_t n);

struct https {
	void *conn; /* xi_tls_dial's, or NULL */
	char host[256];
	int status; /* the last answer's HTTP status */
	uint64_t total; /* the whole file's size, when the server said */
	/* where the last GET was answered, after its redirects */
	char url[1024];
	/* bytes read past the headers, not yet given to a sink */
	unsigned char buf[4096];
	size_t have, at;
};

/*
 * GET url into sink. from and to (inclusive) ask for a range, which only
 * a partial answer (206) gives; to below from asks for all. The body's
 * size, or -1 with a message.
 */
long long https_get(struct https *h, const char *url, uint64_t from,
		    uint64_t to, https_sink sink, void *ctx, char *err,
		    size_t errn);
/* GET url into p, at most n bytes; its size, or -1 with a message */
long long https_get_buf(struct https *h, const char *url, void *p, size_t n,
			char *err, size_t errn);
void https_close(struct https *h);
