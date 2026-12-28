/*
 * xinet's sockets and TLS: Winsock on the PC test build, libctru's BSD
 * sockets on the 3DS. Sockets block, and select() waits for them. TLS is
 * mbedtls, without checking the server's certificate: LandSandBoat servers
 * have their own, as xiloader does not check either. A visit to a friend's
 * world names its server's key, and then only that key is taken.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#define sock_close closesocket
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#define sock_close close
#endif

#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>

#include "xinet.h"
#include "xinet_sock.h"

#if defined(__3DS__)
#include <3ds.h>
#endif

uint64_t xi_ms(void)
{
#if defined(_WIN32)
	return GetTickCount64();
#elif defined(__3DS__)
	return osGetTime();
#else
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
#endif
}

void xi_sleep_ms(int ms)
{
#if defined(_WIN32)
	Sleep(ms);
#elif defined(__3DS__)
	svcSleepThread((int64_t)ms * 1000000);
#else
	usleep(ms * 1000);
#endif
}

static int started(void)
{
#if defined(_WIN32)
	static int done;

	if (!done) {
		WSADATA w;

		done = WSAStartup(MAKEWORD(2, 2), &w) == 0 ? 1 : -1;
	}
	return done == 1;
#else
	return 1;
#endif
}

int xi_resolve(const char *name, uint32_t *ip)
{
	struct addrinfo hints, *res = NULL;
	struct in_addr a;

	if (!started())
		return 0;
	if (inet_pton(AF_INET, name, &a) == 1) {
		*ip = ntohl(a.s_addr);
		return 1;
	}
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET;
	if (getaddrinfo(name, NULL, &hints, &res) || !res)
		return 0;
	*ip = ntohl(((struct sockaddr_in *)res->ai_addr)->sin_addr.s_addr);
	freeaddrinfo(res);
	return 1;
}

static void address(struct sockaddr_in *a, uint32_t ip, uint16_t port)
{
	memset(a, 0, sizeof(*a));
	a->sin_family = AF_INET;
	a->sin_port = htons(port);
	a->sin_addr.s_addr = htonl(ip);
}

/* whether fd has something to read within wait_ms */
static int readable(intptr_t fd, int wait_ms)
{
	fd_set r;
	struct timeval tv;

	FD_ZERO(&r);
	FD_SET((int)fd, &r);
	tv.tv_sec = wait_ms / 1000;
	tv.tv_usec = (wait_ms % 1000) * 1000;
	return select((int)fd + 1, &r, NULL, NULL, &tv) > 0;
}

static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
	struct xi_conn *c = ctx;
	int n = send((int)c->fd, (const char *)buf, (int)len, 0);

	return n >= 0 ? n : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
	struct xi_conn *c = ctx;
	int n;

	if (!readable(c->fd, 10000))
		return MBEDTLS_ERR_SSL_TIMEOUT;
	n = recv((int)c->fd, (char *)buf, (int)len, 0);
	if (n > 0)
		return n;
	return n == 0 ? MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY :
			MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

/* the key the next TLS connections must show (xi_tls_pin), or empty */
static char g_pin[64];

void xi_tls_pin(const char *pin)
{
	snprintf(g_pin, sizeof(g_pin), "%s", pin ? pin : "");
}

/*
 * Whether the server's key is the pinned one. The kit and xiloader 3 name
 * a key "SHA256:" and the base64, unpadded, of its SubjectPublicKeyInfo.
 */
static int pin_matches(const mbedtls_ssl_context *ssl, const char *pin)
{
	static const char b64[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	const mbedtls_x509_crt *crt = mbedtls_ssl_get_peer_cert(ssl);
	unsigned char d[PSA_HASH_LENGTH(PSA_ALG_SHA_256)];
	char key[64] = "SHA256:";
	size_t n, at = 7;

	if (!crt ||
	    psa_hash_compute(PSA_ALG_SHA_256, crt->pk_raw.p, crt->pk_raw.len, d,
			     sizeof(d), &n) != PSA_SUCCESS)
		return 0;
	for (size_t i = 0; i < n; i += 3) {
		uint32_t v = (uint32_t)d[i] << 16 |
			     (i + 1 < n ? (uint32_t)d[i + 1] << 8 : 0) |
			     (i + 2 < n ? d[i + 2] : 0);
		int chars = i + 2 < n ? 4 : i + 1 < n ? 3 : 2;

		for (int k = 0; k < chars; ++k)
			key[at++] = b64[v >> (18 - 6 * k) & 63];
	}
	key[at] = 0;
	return !strcmp(key, pin);
}

/*
 * TLS over c's connected socket; 1, or 0 with a message. A pin other than
 * "" must match, or it is -1. name, when given, is the host name the
 * server is told.
 */
static int tls_start(struct xi_conn *c, uint16_t port, const char *pin,
		     const char *name, char *err, size_t errn)
{
	int r;

	c->tls = 1;
	mbedtls_ssl_init(&c->ssl);
	mbedtls_ssl_config_init(&c->conf);
	if (psa_crypto_init() != PSA_SUCCESS ||
	    mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT,
					MBEDTLS_SSL_TRANSPORT_STREAM,
					MBEDTLS_SSL_PRESET_DEFAULT)) {
		snprintf(err, errn, "TLS setup failed");
		xi_conn_close(c);
		return 0;
	}
	mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_NONE);
	if (mbedtls_ssl_setup(&c->ssl, &c->conf) ||
	    (name && mbedtls_ssl_set_hostname(&c->ssl, name))) {
		snprintf(err, errn, "TLS setup failed");
		xi_conn_close(c);
		return 0;
	}
	mbedtls_ssl_set_bio(&c->ssl, c, bio_send, bio_recv, NULL);
	while ((r = mbedtls_ssl_handshake(&c->ssl)) != 0)
		if (r != MBEDTLS_ERR_SSL_WANT_READ &&
		    r != MBEDTLS_ERR_SSL_WANT_WRITE) {
			snprintf(err, errn,
				 "TLS handshake on port %u failed (-0x%04x)",
				 port, (unsigned int)-r);
			xi_conn_close(c);
			return 0;
		}
	if (pin[0] && !pin_matches(&c->ssl, pin)) {
		snprintf(
			err, errn,
			"This server's key is not the one the visit was given.");
		xi_conn_close(c);
		return -1;
	}
	return 1;
}

int xi_conn_open(struct xi_conn *c, uint32_t ip, uint16_t port, int tls,
		 char *err, size_t errn)
{
	struct sockaddr_in a;

	memset(c, 0, sizeof(*c));
	c->fd = -1;
	if (!started()) {
		snprintf(err, errn, "no network");
		return 0;
	}
	c->fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	address(&a, ip, port);
	if (c->fd < 0 ||
	    connect((int)c->fd, (struct sockaddr *)&a, sizeof(a))) {
		snprintf(err, errn, "could not connect to port %u", port);
		xi_conn_close(c);
		return 0;
	}
	if (!tls)
		return 1;
	return tls_start(c, port, g_pin, NULL, err, errn) == 1;
}

#if defined(__3DS__)
/*
 * The 3DS's select() never reports a started connect as done, so this
 * asks connect() again until it says the socket is connected. Azahar on
 * Windows answers a connect still under way with EINVAL, as Winsock does.
 */
static int connected_within(int fd, const struct sockaddr_in *a, int wait_ms)
{
	uint64_t end = xi_ms() + (uint64_t)wait_ms;

	for (;;) {
		if (!connect(fd, (const struct sockaddr *)a, sizeof(*a)) ||
		    errno == EISCONN)
			return 1;
		if (errno != EINPROGRESS && errno != EALREADY &&
		    errno != EWOULDBLOCK && errno != EINVAL)
			return 0;
		if (xi_ms() >= end)
			return 0;
		xi_sleep_ms(10);
	}
}
#else
/* whether the socket's connect, started without blocking, finished */
static int connected_within(int fd, const struct sockaddr_in *a, int wait_ms)
{

	fd_set w, e;
	struct timeval tv;
	int error = -1;
	socklen_t n = sizeof(error);

	FD_ZERO(&w);
	FD_SET(fd, &w);
	FD_ZERO(&e);
	FD_SET(fd, &e);
	tv.tv_sec = wait_ms / 1000;
	tv.tv_usec = (wait_ms % 1000) * 1000;
	if (select(fd + 1, NULL, &w, &e, &tv) <= 0 || !FD_ISSET(fd, &w))
		return 0;
	(void)a;
	return !getsockopt(fd, SOL_SOCKET, SO_ERROR, (char *)&error, &n) &&
	       !error;
}
#endif

static void blocking(int fd, int on)
{
#if defined(_WIN32)
	u_long nb = !on;

	ioctlsocket(fd, FIONBIO, &nb);
#else
	int flags = fcntl(fd, F_GETFL, 0);

	fcntl(fd, F_SETFL, on ? flags & ~O_NONBLOCK : flags | O_NONBLOCK);
#endif
}

int xi_conn_try(struct xi_conn *c, uint32_t ip, uint16_t port, int wait_ms)
{
	struct sockaddr_in a;
	int fd;

	memset(c, 0, sizeof(*c));
	c->fd = -1;
	if (!started())
		return 0;
	fd = (int)socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (fd < 0)
		return 0;
	c->fd = fd;
	address(&a, ip, port);
	blocking(fd, 0);
	if (connect(fd, (struct sockaddr *)&a, sizeof(a)) &&
	    !connected_within(fd, &a, wait_ms)) {
		xi_conn_close(c);
		return 0;
	}
	blocking(fd, 1);
	return 1;
}

int xi_conn_send(struct xi_conn *c, const void *p, size_t n)
{
	const uint8_t *b = p;

	for (size_t done = 0; done < n;) {
		int r = c->tls ?
				mbedtls_ssl_write(&c->ssl, b + done, n - done) :
				send((int)c->fd, (const char *)b + done,
				     (int)(n - done), 0);

		if (r > 0)
			done += r;
		else if (!c->tls || (r != MBEDTLS_ERR_SSL_WANT_READ &&
				     r != MBEDTLS_ERR_SSL_WANT_WRITE))
			return 0;
	}
	return 1;
}

long xi_conn_recv(struct xi_conn *c, void *p, size_t n, int wait_ms)
{
	int r;

	if (c->fd < 0)
		return -1;
	if (c->tls && mbedtls_ssl_get_bytes_avail(&c->ssl) == 0 &&
	    !readable(c->fd, wait_ms))
		return 0;
	if (!c->tls) {
		if (!readable(c->fd, wait_ms))
			return 0;
		r = recv((int)c->fd, (char *)p, (int)n, 0);
		return r > 0 ? r : -1;
	}
	for (;;) {
		r = mbedtls_ssl_read(&c->ssl, p, n);
		if (r > 0)
			return r;
		/*
		 * an empty record (LandSandBoat answers the data port's 0xFE
		 * with one), or the wait for the record after it run out: no
		 * data yet. A close is an error code.
		 */
		if (r == 0 || r == MBEDTLS_ERR_SSL_TIMEOUT)
			return 0;
		if (r == MBEDTLS_ERR_SSL_WANT_READ ||
		    r == MBEDTLS_ERR_SSL_WANT_WRITE
#if defined(MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET)
		    || r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
#endif
		)
			continue;
		c->error = r;
		return -1;
	}
}

void xi_conn_close(struct xi_conn *c)
{
	if (c->tls) {
		mbedtls_ssl_free(&c->ssl);
		mbedtls_ssl_config_free(&c->conf);
		c->tls = 0;
	}
	if (c->fd >= 0)
		sock_close((int)c->fd);
	c->fd = -1;
}

intptr_t xi_udp_open(uint32_t ip, uint16_t port, uint16_t local)
{
	struct sockaddr_in a, from;
	intptr_t fd;

	if (!started())
		return -1;
	fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	address(&a, ip, port);
	address(&from, 0, local);
	if (fd < 0 ||
	    (local && bind((int)fd, (struct sockaddr *)&from, sizeof(from))) ||
	    connect((int)fd, (struct sockaddr *)&a, sizeof(a))) {
		if (fd >= 0)
			sock_close((int)fd);
		return -1;
	}
	return fd;
}

int xi_udp_retarget(intptr_t fd, uint32_t ip, uint16_t port)
{
	struct sockaddr_in a;

	address(&a, ip, port);
	return !connect((int)fd, (struct sockaddr *)&a, sizeof(a));
}

uint16_t xi_udp_port(intptr_t fd)
{
	struct sockaddr_in a;
	socklen_t n = sizeof(a);

	if (getsockname((int)fd, (struct sockaddr *)&a, &n))
		return 0;
	return ntohs(a.sin_port);
}

int xi_udp_send(intptr_t fd, const void *p, size_t n)
{
	return send((int)fd, (const char *)p, (int)n, 0) == (int)n;
}

int xi_sock_error(void)
{
#if defined(_WIN32)
	return WSAGetLastError();
#else
	return errno;
#endif
}

long xi_udp_recv(intptr_t fd, void *p, size_t n, int wait_ms)
{
	int r;

	if (!readable(fd, wait_ms))
		return 0;
	r = recv((int)fd, (char *)p, (int)n, 0);
	return r >= 0 ? r : -1;
}

void xi_udp_close(intptr_t fd)
{
	if (fd >= 0)
		sock_close((int)fd);
}

void *xi_tls_dial(const char *host, uint16_t port, const char *pin, int wait_ms,
		  char *err, size_t errn)
{
	struct xi_conn *c = malloc(sizeof(*c));
	uint32_t ip;
	int r;

	if (!c) {
		snprintf(err, errn, "out of memory");
		return NULL;
	}
	if (!xi_resolve(host, &ip)) {
		snprintf(err, errn, "%s was not found", host);
		free(c);
		return NULL;
	}
	if (!xi_conn_try(c, ip, port, wait_ms)) {
		snprintf(err, errn, "no connection to port %u, error %d", port,
			 xi_sock_error());
		free(c);
		return NULL;
	}
	r = tls_start(c, port, pin ? pin : "", NULL, err, errn);
	if (r != 1) {
		if (r < 0)
			snprintf(err, errn, "pin");
		free(c);
		return NULL;
	}
	return c;
}

void *xi_https_dial(const char *host, uint16_t port, int wait_ms, char *err,
		    size_t errn)
{
	struct xi_conn *c = malloc(sizeof(*c));
	uint32_t ip;

	if (!c) {
		snprintf(err, errn, "out of memory");
		return NULL;
	}
	if (!xi_resolve(host, &ip)) {
		snprintf(err, errn, "%s was not found", host);
		free(c);
		return NULL;
	}
	if (!xi_conn_try(c, ip, port, wait_ms)) {
		snprintf(err, errn, "no connection to %s, error %d", host,
			 xi_sock_error());
		free(c);
		return NULL;
	}
	if (tls_start(c, port, "", host, err, errn) != 1) {
		free(c);
		return NULL;
	}
	return c;
}

int xi_tls_write(void *conn, const void *p, size_t n)
{
	return xi_conn_send(conn, p, n);
}

long xi_tls_read(void *conn, void *p, size_t n, int wait_ms)
{
	return xi_conn_recv(conn, p, n, wait_ms);
}

void xi_tls_hangup(void *conn)
{
	if (conn) {
		xi_conn_close(conn);
		free(conn);
	}
}
