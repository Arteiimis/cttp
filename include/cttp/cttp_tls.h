#ifndef CTTP_TLS_H
#define CTTP_TLS_H

#include <stdbool.h>
#include <stddef.h>

#include "cttp/cttp.h"

/* TLS on top of the socket layer, via OpenSSL. Nothing else in the library sees
   OpenSSL: this layer installs a transport table and the socket code calls
   through it. TLS 1.2 or newer, ALPN optional.

   A context plus a record-layer transport. A QUIC backend can reuse the context
   half (certificates, ALPN policy, verification) while replacing the transport
   half, which is why the two are separate objects. */

typedef struct cttp_tls cttp_tls;

typedef struct cttp_tls_config {
  char const* cert;     /* PEM certificate chain, required */
  char const* key;      /* PEM private key, required */
  char const* ca;       /* for verify_client, null otherwise */
  cttp_str const* alpn; /* e.g. {"h2", "http/1.1"} */
  size_t alpn_count;
  bool verify_client;
} cttp_tls_config;

/* Loads a context and, when the ALPN list contains h2, offers it. */
[[nodiscard]] cttp_result cttp_tls_open(cttp_tls** out, cttp_tls_config const* cfg);
void cttp_tls_close(cttp_tls* tls);

/* Installs the transport table, once per process. Until this runs, a socket
   with a transport attached is a handshake that can never proceed. */
void cttp_tls_attach(void);

#endif
