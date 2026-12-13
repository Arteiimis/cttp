/**
 * @file tls.h
 * @brief TLS on top of the socket layer, via OpenSSL.
 *
 * Nothing else in the library sees OpenSSL: this layer installs a transport table
 * and the socket code calls through it. TLS 1.2 or newer, ALPN optional. A context
 * (certificates, ALPN policy, verification) is separate from the transport, so a
 * QUIC backend can reuse the context half and replace the record layer.
 *
 * A context is policy and a connection is a name: a client context carries the
 * roots, the verification mode, the ALPN list and an optional client certificate,
 * while the peer name arrives per connection through cttp_net_wrap. One context
 * therefore serves every origin a client talks to. Certificate, key and trust
 * bundle are borrowed PEM bytes, never paths, so this layer opens no file.
 */
#ifndef CTTP_TLS_H
#define CTTP_TLS_H

#include <stdbool.h>
#include <stddef.h>

#include "cttp/core.h"

typedef struct cttp_tls cttp_tls;

typedef enum cttp_tls_role CTTP_ENUM_UCHAR {
  CTTP_TLS_SERVER = 0, /**< 0 keeps a zero-initialized config on the server path. */
  CTTP_TLS_CLIENT = 1
} cttp_tls_role;

typedef struct cttp_tls_config {
  uint32_t abi_version; /**< CTTP_ABI_VERSION: the layout this caller was compiled against. */
  cttp_str cert;        /**< PEM chain: required for a server, mTLS for a client. */
  cttp_str key;         /**< PEM private key, alongside @c cert. */
  cttp_str ca;          /**< PEM trust bundle: client certificates on a server, roots on a client. */
  cttp_str const* alpn; /**< Protocols to offer, e.g. {"h2", "http/1.1"}. */
  size_t alpn_count;
  bool verify_client;   /**< Require and verify a client certificate. */
  cttp_tls_role role;
  bool insecure;        /**< Client: accept a chain that does not verify. Never a server. */
  bool omit_sni;        /**< Client: verify the peer name without announcing it. Never a server. */
  void* reserved[4];    /**< Zero: where a later version puts a field without moving one. */
} cttp_tls_config;

/**
 * @brief Loads a context, from the PEM bytes the config borrows.
 *
 * A server needs @c cert and @c key and offers its ALPN list through a selector;
 * a client offers that list itself, verifies the peer unless @c insecure, and
 * uses @c ca when given or the platform's default paths otherwise.
 * @param out  Receives the context, to be released with cttp_tls_close.
 * @return CTTP_OK, CTTP_EINVAL for an unknown @c abi_version, a server context
 * without a certificate or a client with a key and no certificate, or
 * CTTP_EPROTO for PEM it could not read.
 */
[[nodiscard]] CTTP_TLS_API cttp_result cttp_tls_open(cttp_tls** out, cttp_tls_config const* cfg);

/**
 * @brief Releases a context; connections already using it are not touched.
 */
CTTP_TLS_API void cttp_tls_close(cttp_tls* tls);

/**
 * @brief Installs the transport table, once per process.
 *
 * Until this runs, a socket with a transport attached is a handshake that can
 * never proceed.
 */
CTTP_TLS_API void cttp_tls_attach(void);

#endif
