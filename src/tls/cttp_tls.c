#include "cttp/cttp_tls.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/err.h>
#include <openssl/ssl.h>

#include "cttp/cttp_net.h"

struct cttp_tls {
  SSL_CTX* ctx;
  /* The ALPN list in wire form (length byte, protocol), the server's own
     preference order. */
  unsigned char alpn[96];
  size_t alpn_len;
};

struct cttp_tls_conn {
  SSL* ssl;
  bool done;
  bool h2;
};

static int clamp_int(size_t n) {
  return n > (size_t)INT_MAX ? INT_MAX : (int)n;
}

/* Serves the first configured protocol the client also offers. */
static int alpn_select(
  SSL* ssl,
  unsigned char const** out,
  unsigned char* outlen,
  unsigned char const* in,
  unsigned len,
  void* arg
) {
  (void)ssl;
  struct cttp_tls const* tls = arg;
  if (!tls || tls->alpn_len == 0) return SSL_TLSEXT_ERR_NOACK;

  unsigned char const* mine = tls->alpn;
  size_t mine_left = tls->alpn_len;
  while (mine_left >= 1 && mine_left >= (size_t)mine[0] + 1) {
    unsigned char const* theirs = in;
    size_t theirs_left = len;
    while (theirs_left >= 1 && theirs_left >= (size_t)theirs[0] + 1) {
      if (theirs[0] == mine[0] && memcmp(theirs + 1, mine + 1, mine[0]) == 0) {
        *out = mine + 1;
        *outlen = mine[0];
        return SSL_TLSEXT_ERR_OK;
      }
      theirs_left -= (size_t)theirs[0] + 1;
      theirs += (size_t)theirs[0] + 1;
    }
    mine_left -= (size_t)mine[0] + 1;
    mine += (size_t)mine[0] + 1;
  }
  return SSL_TLSEXT_ERR_NOACK;
}

/* Static, because the socket layer keeps the pointer: a compound literal would
   dangle as soon as the expression that made it ended. */
static void* conn_open(void* ctx, cttp_socket sock);
static cttp_result conn_handshake(void* conn, bool* want_write);
static bool conn_is_h2(void* conn);
static cttp_result conn_recv(void* conn, char* buf, size_t cap, size_t* got);
static cttp_result conn_send(void* conn, cttp_str const* parts, size_t count, size_t* sent);
static void conn_close(void* conn);

static cttp_transport const TRANSPORT = {
  .open = conn_open,
  .handshake = conn_handshake,
  .is_h2 = conn_is_h2,
  .recv = conn_recv,
  .send = conn_send,
  .close = conn_close,
};

void cttp_tls_attach(void) {
  cttp_net_set_transport(&TRANSPORT);
}

static bool init_once(void) {
  unsigned long const flags = OPENSSL_INIT_LOAD_SSL_STRINGS | OPENSSL_INIT_LOAD_CRYPTO_STRINGS;
  return OPENSSL_init_ssl(flags, CTTP_NULL) == 1;
}

cttp_result cttp_tls_open(cttp_tls** out, cttp_tls_config const* cfg) {
  if (!out || !cfg || !cfg->cert || !cfg->key) return CTTP_EINVAL;
  *out = CTTP_NULL;
  if (!init_once()) return CTTP_EPROTO;

  struct cttp_tls* tls = calloc(1, sizeof *tls);
  if (!tls) return CTTP_ENOSPC;
  tls->ctx = SSL_CTX_new(TLS_server_method());
  if (!tls->ctx) goto fail;

  SSL_CTX_set_min_proto_version(tls->ctx, TLS1_2_VERSION);
  SSL_CTX_set_options(tls->ctx, SSL_OP_NO_RENEGOTIATION);
  if (SSL_CTX_use_certificate_chain_file(tls->ctx, cfg->cert) != 1) goto fail;
  if (SSL_CTX_use_PrivateKey_file(tls->ctx, cfg->key, SSL_FILETYPE_PEM) != 1) goto fail;
  if (SSL_CTX_check_private_key(tls->ctx) != 1) goto fail;

  if (cfg->verify_client) {
    SSL_CTX_set_verify(tls->ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, CTTP_NULL);
    if (cfg->ca && SSL_CTX_load_verify_locations(tls->ctx, cfg->ca, CTTP_NULL) != 1) goto fail;
  }

  for (size_t i = 0; i < cfg->alpn_count; i++) {
    cttp_str p = cfg->alpn[i];
    if (p.len == 0 || p.len > 32) goto fail;
    if (tls->alpn_len + 1 + p.len > sizeof tls->alpn) goto fail;
    tls->alpn[tls->alpn_len++] = (unsigned char)p.len;
    memcpy(tls->alpn + tls->alpn_len, p.data, p.len);
    tls->alpn_len += p.len;
  }
  if (tls->alpn_len > 0) SSL_CTX_set_alpn_select_cb(tls->ctx, alpn_select, tls);

  *out = tls;
  return CTTP_OK;

fail:
  SSL_CTX_free(tls->ctx);
  free(tls);
  return CTTP_EPROTO;
}

void cttp_tls_close(cttp_tls* tls) {
  if (!tls) return;
  SSL_CTX_free(tls->ctx);
  free(tls);
}

static void* conn_open(void* ctx, cttp_socket sock) {
  cttp_tls const* tls = ctx;
  if (!tls || sock.handle < 0) return CTTP_NULL;
  struct cttp_tls_conn* c = calloc(1, sizeof *c);
  if (!c) return CTTP_NULL;
  c->ssl = SSL_new(tls->ctx);
  if (!c->ssl) {
    free(c);
    return CTTP_NULL;
  }
  SSL_set_mode(c->ssl, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
  /* A winsock SOCKET is 64 bits wide but always fits in 32 on Windows, which is
     the width SSL_set_fd wants. */
  if (SSL_set_fd(c->ssl, (int)sock.handle) != 1) {
    SSL_free(c->ssl);
    free(c);
    return CTTP_NULL;
  }
  SSL_set_accept_state(c->ssl);
  return c;
}

static cttp_result conn_handshake(void* conn, bool* want_write) {
  struct cttp_tls_conn* c = conn;
  if (!c || !want_write) return CTTP_EINVAL;
  if (c->done) return CTTP_OK;

  ERR_clear_error();
  int r = SSL_do_handshake(c->ssl);
  if (r == 1) {
    unsigned char const* proto = CTTP_NULL;
    unsigned proto_len = 0;
    SSL_get0_alpn_selected(c->ssl, &proto, &proto_len);
    c->h2 = proto_len == 2 && proto[0] == 'h' && proto[1] == '2';
    c->done = true;
    return CTTP_OK;
  }

  int err = SSL_get_error(c->ssl, r);
  if (err == SSL_ERROR_WANT_READ) {
    *want_write = false;
    return CTTP_NEED_MORE;
  }
  if (err == SSL_ERROR_WANT_WRITE) {
    *want_write = true;
    return CTTP_NEED_MORE;
  }
  return CTTP_EPROTO;
}

static bool conn_is_h2(void* conn) {
  struct cttp_tls_conn const* c = conn;
  return c && c->h2;
}

static cttp_result conn_recv(void* conn, char* buf, size_t cap, size_t* got) {
  struct cttp_tls_conn* c = conn;
  if (!c || !buf || !got || cap == 0) return CTTP_EINVAL;
  *got = 0;

  ERR_clear_error();
  int r = SSL_read(c->ssl, buf, clamp_int(cap));
  if (r > 0) {
    *got = (size_t)r;
    return CTTP_OK;
  }
  switch (SSL_get_error(c->ssl, r)) {
    case SSL_ERROR_WANT_READ  :
    case SSL_ERROR_WANT_WRITE : return CTTP_NEED_MORE;
    case SSL_ERROR_ZERO_RETURN: return CTTP_ECLOSED;
    default                   : return CTTP_EPROTO;
  }
}

static cttp_result conn_send(void* conn, cttp_str const* parts, size_t count, size_t* sent) {
  struct cttp_tls_conn* c = conn;
  if (!c || !parts || !sent || count == 0) return CTTP_EINVAL;
  *sent = 0;

  for (size_t i = 0; i < count; i++) {
    size_t off = 0;
    while (off < parts[i].len) {
      ERR_clear_error();

      int r = SSL_write(c->ssl, parts[i].data + off, clamp_int(parts[i].len - off));
      if (r <= 0) {
        int err = SSL_get_error(c->ssl, r);
        bool retry = err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE;
        return retry && *sent > 0 ? CTTP_OK : CTTP_NEED_MORE;
      }
      off += (size_t)r;
      *sent += (size_t)r;
    }
  }
  return CTTP_OK;
}

static void conn_close(void* conn) {
  struct cttp_tls_conn* c = conn;
  if (!c) return;
  if (c->ssl) {
    (void)SSL_shutdown(c->ssl); /* best effort: one call, the socket goes away next */
    SSL_free(c->ssl);
  }
  free(c);
}
