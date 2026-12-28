/* xinet's sockets and TLS (xinet_sock.c), for the lobby and the zone. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <mbedtls/ssl.h>

struct xi_conn {
	intptr_t fd; /* -1 when closed */
	int tls;
	int error; /* the last read's TLS error, for messages */
	mbedtls_ssl_context ssl;
	mbedtls_ssl_config conf;
};

/* A TCP connection, over TLS when tls; 1, or 0 with a message */
int xi_conn_open(struct xi_conn *c, uint32_t ip, uint16_t port, int tls,
		 char *err, size_t errn);
/* A TCP connection without TLS, given up after wait_ms; 1 or 0 */
int xi_conn_try(struct xi_conn *c, uint32_t ip, uint16_t port, int wait_ms);
int xi_conn_send(struct xi_conn *c, const void *p, size_t n);
/* Bytes read within wait_ms: > 0 some, 0 none yet, -1 closed */
long xi_conn_recv(struct xi_conn *c, void *p, size_t n, int wait_ms);
void xi_conn_close(struct xi_conn *c);
/*
 * The key ("SHA256:<base64>", as the kit and xiloader 3 name it) the
 * servers of TLS connections opened from now on must have; NULL or ""
 * takes any
 */
void xi_tls_pin(const char *pin);

/*
 * The same over an opaque handle, for the offline server's visits to open
 * worlds (coop_net.cpp), which is built without mbedTLS's headers. The
 * server must show the key named by pin before anything is sent. NULL, with
 * a message, when it cannot be reached. The message is "pin" when it shows
 * another key.
 */
void *xi_tls_dial(const char *host, uint16_t port, const char *pin, int wait_ms,
		  char *err, size_t errn);
/*
 * A TLS connection to host by name, which it is told (SNI), as web
 * servers need; its key is not checked. NULL, with a message, when it
 * cannot be reached.
 */
void *xi_https_dial(const char *host, uint16_t port, int wait_ms, char *err,
		    size_t errn);
int xi_tls_write(void *conn, const void *p, size_t n);
long xi_tls_read(void *conn, void *p, size_t n, int wait_ms);
void xi_tls_hangup(void *conn);

/*
 * A UDP socket sending to ip:port, from the local port given (0: any);
 * -1 when it fails
 */
intptr_t xi_udp_open(uint32_t ip, uint16_t port, uint16_t local);
/* The socket sending to ip:port from now on, from the same local port */
int xi_udp_retarget(intptr_t fd, uint32_t ip, uint16_t port);
/* The local port a socket sends from, or 0 */
uint16_t xi_udp_port(intptr_t fd);
int xi_udp_send(intptr_t fd, const void *p, size_t n);
/* A datagram within wait_ms: its size, 0 none, -1 broken */
long xi_udp_recv(intptr_t fd, void *p, size_t n, int wait_ms);
void xi_udp_close(intptr_t fd);

void xi_sleep_ms(int ms);
/* the last socket call's error */
int xi_sock_error(void);
