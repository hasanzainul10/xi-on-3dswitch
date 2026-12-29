/*
 * XI: Forever Offline's service for the 3DS (tools/forever_offline_menu.py
 * on the PC): the launcher's Squad and Hardcore pages. One JSON object a
 * line each way over TCP, each request carrying the account's name and
 * password.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#define XIFO_PORT 54290
/*
 * The service's version this app speaks. The service's hello names the
 * oldest app version it serves ("min"), so a kit that changed its
 * requests can tell an old app to be built again.
 */
#define XIFO_VERSION 1

/*
 * Whether the server at ip runs the service, asked within wait_ms: 1
 * when it does, 0 when it does not, -1 when it needs a newer app.
 */
int xifo_hello(uint32_t ip, int wait_ms);
/* whether the service that last answered hello lists the feature */
int xifo_has(const char *feature);
/* which step of the last request failed, for the log */
const char *xifo_why(void);
/*
 * One request: fields is the JSON object's inside past the sign-in, such
 * as "\"do\":\"squad\",\"char\":4". 1 with the answer in reply, or 0 with
 * the service's words (or why there was no answer) in err.
 */
int xifo_ask(uint32_t ip, const char *user, const char *password,
	     const char *fields, char *reply, size_t n, char *err, size_t errn);
/* xifo_ask's two halves, for a service asked another way (local_ask) */
void xifo_request(char *out, size_t n, const char *user, const char *password,
		  const char *fields);
int xifo_answer(const char *reply, char *err, size_t errn);
