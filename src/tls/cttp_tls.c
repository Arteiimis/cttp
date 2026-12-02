#include "cttp/cttp_tls.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/err.h>
#include <openssl/ssl.h>

struct cttp_tls {
  SSL_CTX* ctx;
};

struct cttp_tls_conn {
  SSL* ssl;
  bool done;
  bool h2;
};

/* Prefers h2 when the client offers it, then http/1.1. A client that offers
   neither gets no ALPN answer and lands on the h1 path anyway. */
static int alpn_select(
  SSL* ssl,
  unsigned char const** out,
  unsigned char* outlen,
  unsigned char const* in,
  unsigned len,
  void* arg
) {
  (void)ssl;
  (void)arg;
  static unsigned char const H2[] = {'h', '2'};
  static unsigned char const H1[] = {'h', 't', 't', 'p', '/', '1', '.', '1'};

  unsigned char const* p = in;
  size_t left = len;
  for (int pass = 0; pass < 2; pass++) {
    unsigned char const* want = pass == 0 ? H2 : H1;
    size_t want_len = pass == 0 ? sizeof H2 : sizeof H1;
    p = in;
    left = len;
    while (left >= 1 && left >= (size_t)p[0] + 1) {
      if (p[0] == want_len && memcmp(p + 1, want, want_len) == 0) {
        *out = want;
        *outlen = (unsigned char)want_len;
        return SSL_TLSEXT_ERR_OK;
      }
      left -= (size_t)p[0] + 1;
      p += (size_t)p[0] + 1;
    }
  }
  return SSL_TLSEXT_ERR_NOACK;
}

static int clamp_int(size_t n) {
  return n > (size_t)INT_MAX ? INT_MAX : (int)n;
}

/* Static, because the socket layer keeps the pointer: a compound literal would
   dangle as soon as this expression ended. */
static struct cttp_net_tls const TLS_OPS = {
  .open = cttp_tls_open,
  .handshake = cttp_tls_handshake,
  .is_h2 = cttp_tls_is_h2,
  .recv = cttp_tls_recv,
  .sendv = cttp_tls_sendv,
  .close = cttp_tls_close,
};

bool cttp_tls_init(void) {
  unsigned long const flags = OPENSSL_INIT_LOAD_SSL_STRINGS | OPENSSL_INIT_LOAD_CRYPTO_STRINGS;
  return OPENSSL_init_ssl(flags, nullptr) == 1;
}

void cttp_tls_shutdown(void) { }

struct cttp_tls* cttp_tls_create(char const* cert_file, char const* key_file, bool alpn_h2) {
  if (!cert_file || !key_file || !cttp_tls_init()) return nullptr;
  struct cttp_tls* tls = calloc(1, sizeof *tls);
  if (!tls) return nullptr;
  tls->ctx = SSL_CTX_new(TLS_server_method());
  if (!tls->ctx) {
    free(tls);
    return nullptr;
  }
  SSL_CTX_set_min_proto_version(tls->ctx, TLS1_2_VERSION);
  SSL_CTX_set_options(tls->ctx, SSL_OP_NO_RENEGOTIATION);
  if (SSL_CTX_use_certificate_chain_file(tls->ctx, cert_file) != 1) goto fail;
  if (SSL_CTX_use_PrivateKey_file(tls->ctx, key_file, SSL_FILETYPE_PEM) != 1) goto fail;
  if (SSL_CTX_check_private_key(tls->ctx) != 1) goto fail;
  if (alpn_h2) SSL_CTX_set_alpn_select_cb(tls->ctx, alpn_select, nullptr);
  cttp_net_set_tls(&TLS_OPS);
  return tls;

fail:
  SSL_CTX_free(tls->ctx);
  free(tls);
  return nullptr;
}

void cttp_tls_destroy(struct cttp_tls* tls) {
  if (!tls) return;
  SSL_CTX_free(tls->ctx);
  free(tls);
}

void* cttp_tls_open(void* ctx, struct cttp_socket sock) {
  struct cttp_tls const* tls = ctx;
  if (!tls || sock.handle < 0) return nullptr;
  struct cttp_tls_conn* c = calloc(1, sizeof *c);
  if (!c) return nullptr;
  c->ssl = SSL_new(tls->ctx);
  if (!c->ssl) {
    free(c);
    return nullptr;
  }
  SSL_set_mode(c->ssl, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
  /* A winsock SOCKET is 64 bits wide but always fits in 32 on Windows, which is
     the width SSL_set_fd wants. */
  if (SSL_set_fd(c->ssl, (int)sock.handle) != 1) {
    SSL_free(c->ssl);
    free(c);
    return nullptr;
  }
  SSL_set_accept_state(c->ssl);
  return c;
}

enum cttp_result cttp_tls_handshake(void* conn, bool* want_write) {
  struct cttp_tls_conn* c = conn;
  if (!c || !want_write) return CTTP_EINVAL;
  if (c->done) return CTTP_OK;

  ERR_clear_error();
  int r = SSL_do_handshake(c->ssl);
  if (r == 1) {
    unsigned char const* proto = nullptr;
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

bool cttp_tls_is_h2(void* conn) {
  struct cttp_tls_conn const* c = conn;
  return c && c->h2;
}

enum cttp_result cttp_tls_recv(void* conn, char* buf, size_t cap, size_t* got) {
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
    case SSL_ERROR_ZERO_RETURN: return CTTP_EDONE;
    default                   : return CTTP_EPROTO;
  }
}

enum cttp_result
cttp_tls_sendv(void* conn, struct cttp_slice const* parts, size_t count, size_t* sent) {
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

void cttp_tls_close(void* conn) {
  struct cttp_tls_conn* c = conn;
  if (!c) return;
  if (c->ssl) {
    (void)SSL_shutdown(c->ssl); /* best effort: one call, the socket goes away next */
    SSL_free(c->ssl);
  }
  free(c);
}
