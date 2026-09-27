/* TLS 1.3 client (RFC 8446): x25519 key exchange, AES-128-GCM or
 * ChaCha20-Poly1305. The server certificate is NOT verified yet: the
 * connection is encrypted but not authenticated. */
#ifndef _TLS_H
#define _TLS_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define TLS_E_CLOSED      -2000   /* connection closed during the handshake */
#define TLS_E_PROTOCOL    -2001   /* malformed or unexpected message */
#define TLS_E_DECRYPT     -2002   /* a record failed authentication */
#define TLS_E_VERSION     -2003   /* the server does not speak TLS 1.3 */
#define TLS_E_UNSUPPORTED -2004   /* no common cipher suite or key exchange */
#define TLS_E_FINISHED    -2005   /* the server's Finished message did not verify */
#define TLS_E_ALERT       -2100   /* TLS_E_ALERT - n: the server sent alert n */

struct tls;

/* Handshake over an already connected TCP socket; the socket belongs to the
 * returned connection. NULL on failure with *err set (negative). */
struct tls *tls_client(int fd, const char *host, int *err);
/* Resolves host, connects to port and runs the handshake. */
struct tls *tls_connect(const char *host, uint16_t port, int *err);
ssize_t tls_read(struct tls *t, void *buf, size_t n);          /* 0 = end of stream */
ssize_t tls_write(struct tls *t, const void *buf, size_t n);
void tls_close(struct tls *t);
const char *tls_cipher(const struct tls *t);
const char *tls_strerror(int err);

#endif
