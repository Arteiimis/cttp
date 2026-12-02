#ifndef CTTP_TLS_H
#define CTTP_TLS_H

#include <stdbool.h>
#include <stddef.h>

#include "cttp/cttp_net.h"

/* TLS on top of the socket layer, via OpenSSL. Nothing else in the library sees
   OpenSSL: this layer installs a transport table and the socket code calls
   through it. TLS 1.2 or newer, ALPN optional. */
struct cttp_tls;

/* One-time process init; cttp_tls_create calls it too. */
bool cttp_tls_init(void);
void cttp_tls_shutdown(void);

/* Loads a PEM certificate chain and key. alpn_h2 offers h2 and http/1.1 in
   ALPN, so a client that asks for h2 gets h2 and everything else falls back to
   h1. Also installs the transport hooks, once per process. */
[[nodiscard]] struct cttp_tls*
cttp_tls_create(char const* cert_file, char const* key_file, bool alpn_h2);
void cttp_tls_destroy(struct cttp_tls* tls);

/* A connection that has not handshaken yet: the server drives the handshake
   through the transport table, so nothing here blocks. */
[[nodiscard]] void* cttp_tls_open(void* ctx, struct cttp_socket sock);
[[nodiscard]] enum cttp_result cttp_tls_handshake(void* conn, bool* want_write);
[[nodiscard]] bool cttp_tls_is_h2(void* conn);
[[nodiscard]] enum cttp_result cttp_tls_recv(void* conn, char* buf, size_t cap, size_t* got);
[[nodiscard]] enum cttp_result
cttp_tls_sendv(void* conn, struct cttp_slice const* parts, size_t count, size_t* sent);
void cttp_tls_close(void* conn);

#endif
