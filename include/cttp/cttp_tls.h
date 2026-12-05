/**
 * @file cttp_tls.h
 * @brief TLS on top of the socket layer, via OpenSSL.
 *
 * Nothing else in the library sees OpenSSL: this layer installs a transport table
 * and the socket code calls through it. TLS 1.2 or newer, ALPN optional. A context
 * (certificates, ALPN policy, verification) is separate from the transport, so a
 * QUIC backend can reuse the context half and replace the record layer.
 */
#ifndef CTTP_TLS_H
#define CTTP_TLS_H

#include <stdbool.h>
#include <stddef.h>

#include "cttp/cttp.h"

/**
 * @brief A loaded TLS context.
 */
typedef struct cttp_tls cttp_tls;

/**
 * @brief What a context is built from: a key pair, an optional client CA and the
 * ALPN list to offer.
 */
typedef struct cttp_tls_config {
  char const* cert;     /**< PEM certificate chain, required. */
  char const* key;      /**< PEM private key, required. */
  char const* ca;       /**< CA bundle for verify_client, null otherwise. */
  cttp_str const* alpn; /**< Protocols to offer, e.g. {"h2", "http/1.1"}. */
  size_t alpn_count;    /**< Entries in @c alpn. */
  bool verify_client;   /**< Require and verify a client certificate. */
} cttp_tls_config;

/**
 * @brief Loads a context and, when the ALPN list contains h2, offers it.
 * @param out  Receives the context, to be released with cttp_tls_close.
 * @return CTTP_OK or the OpenSSL failure the load hit.
 */
[[nodiscard]] cttp_result cttp_tls_open(cttp_tls** out, cttp_tls_config const* cfg);
/**
 * @brief Releases a context; connections already using it are not touched.
 */
void cttp_tls_close(cttp_tls* tls);

/**
 * @brief Installs the transport table, once per process.
 *
 * Until this runs, a socket with a transport attached is a handshake that can
 * never proceed.
 */
void cttp_tls_attach(void);

#endif
