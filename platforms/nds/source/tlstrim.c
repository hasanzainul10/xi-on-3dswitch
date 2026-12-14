/*
 * Stands in for the parts of the prebuilt mbedTLS a client never runs:
 * the server side of the handshake, and ciphers and hashes no login
 * server picks. The Makefile points their names here, so the linker
 * leaves the real code out and the heap gets the room.
 */

#include <mbedtls/error.h>

int tls_absent(void);

int tls_absent(void)
{
	return MBEDTLS_ERR_PLATFORM_FEATURE_UNSUPPORTED;
}
