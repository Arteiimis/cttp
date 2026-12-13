#include "cttp/tls.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include "cttp/net.h"

struct cttp_tls {
  SSL_CTX* ctx;
  cttp_tls_role role;
  bool omit_sni;
  unsigned char alpn[128];
  size_t alpn_len;
};

struct cttp_tls_conn {
  SSL* ssl;
  bool done;
  cttp_str proto;
  char reason[160];
};

static int clamp_int(size_t n) {
  return n > (size_t)INT_MAX ? INT_MAX : (int)n;
}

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

static bool load_cert(SSL_CTX* ctx, cttp_str pem) {
  BIO* bio = BIO_new_mem_buf(pem.data, clamp_int(pem.len));
  if (!bio) return false;
  X509* leaf = PEM_read_bio_X509_AUX(bio, CTTP_NULL, CTTP_NULL, CTTP_NULL);
  if (!leaf) {
    BIO_free(bio);
    return false;
  }
  bool ok = SSL_CTX_use_certificate(ctx, leaf) == 1;
  X509_free(leaf);
  while (ok) {
    X509* extra = PEM_read_bio_X509(bio, CTTP_NULL, CTTP_NULL, CTTP_NULL);
    if (!extra) break;
    ok = SSL_CTX_add_extra_chain_cert(ctx, extra) == 1;
    if (!ok) X509_free(extra);
  }
  BIO_free(bio);
  return ok;
}

static bool load_key(SSL_CTX* ctx, cttp_str pem) {
  BIO* bio = BIO_new_mem_buf(pem.data, clamp_int(pem.len));
  if (!bio) return false;
  EVP_PKEY* key = PEM_read_bio_PrivateKey(bio, CTTP_NULL, CTTP_NULL, CTTP_NULL);
  BIO_free(bio);
  if (!key) return false;
  bool ok = SSL_CTX_use_PrivateKey(ctx, key) == 1;
  EVP_PKEY_free(key);
  return ok;
}

static bool load_ca(SSL_CTX* ctx, cttp_str pem) {
  BIO* bio = BIO_new_mem_buf(pem.data, clamp_int(pem.len));
  if (!bio) return false;
  X509_STORE* store = SSL_CTX_get_cert_store(ctx);
  size_t count = 0;
  bool ok = true;
  for (;;) {
    X509* cert = PEM_read_bio_X509_AUX(bio, CTTP_NULL, CTTP_NULL, CTTP_NULL);
    if (!cert) break;
    count++;
    if (X509_STORE_add_cert(store, cert) != 1) ok = false;
    X509_free(cert);
  }
  BIO_free(bio);
  return ok && count > 0;
}

static cttp_result conn_open(void* ctx, cttp_socket sock, cttp_str peer, void** out);
static cttp_result conn_handshake(void* conn, bool* want_write);
static cttp_str conn_proto(void* conn);
static cttp_result conn_recv(void* conn, char* buf, size_t cap, size_t* got);
static cttp_result conn_send(void* conn, cttp_str const* parts, size_t count, size_t* sent);
static void conn_close(void* conn);
static cttp_str conn_reason(void* conn);

static cttp_transport const TRANSPORT = {
  .abi_version = CTTP_ABI_VERSION,
  .open = conn_open,
  .handshake = conn_handshake,
  .proto = conn_proto,
  .recv = conn_recv,
  .send = conn_send,
  .close = conn_close,
  .reason = conn_reason,
};

void cttp_tls_attach(void) {
  (void)cttp_net_set_transport(&TRANSPORT);
}

static bool init_once(void) {
  unsigned long const flags = OPENSSL_INIT_LOAD_SSL_STRINGS | OPENSSL_INIT_LOAD_CRYPTO_STRINGS;
  return OPENSSL_init_ssl(flags, CTTP_NULL) == 1;
}

static bool build_alpn(struct cttp_tls* tls, cttp_tls_config const* cfg) {
  for (size_t i = 0; i < cfg->alpn_count; i++) {
    cttp_str p = cfg->alpn[i];
    if (p.len == 0 || p.len > 32 || !p.data) return false;
    if (tls->alpn_len + 1 + p.len > sizeof tls->alpn) return false;
    tls->alpn[tls->alpn_len++] = (unsigned char)p.len;
    memcpy(tls->alpn + tls->alpn_len, p.data, p.len);
    tls->alpn_len += p.len;
  }
  return true;
}

static bool open_server(struct cttp_tls* tls, cttp_tls_config const* cfg) {
  tls->ctx = SSL_CTX_new(TLS_server_method());
  if (!tls->ctx) return false;
  if (SSL_CTX_set_min_proto_version(tls->ctx, TLS1_2_VERSION) != 1) return false;
  if (!load_cert(tls->ctx, cfg->cert) || !load_key(tls->ctx, cfg->key)) return false;
  if (SSL_CTX_check_private_key(tls->ctx) != 1) return false;

  if (cfg->verify_client) {
    SSL_CTX_set_verify(tls->ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, CTTP_NULL);
    if (cfg->ca.len > 0 && !load_ca(tls->ctx, cfg->ca)) return false;
  }
  return true;
}

static bool open_client(struct cttp_tls* tls, cttp_tls_config const* cfg) {
  tls->ctx = SSL_CTX_new(TLS_client_method());
  if (!tls->ctx) return false;
  if (SSL_CTX_set_min_proto_version(tls->ctx, TLS1_2_VERSION) != 1) return false;

  if (cfg->insecure) {
    SSL_CTX_set_verify(tls->ctx, SSL_VERIFY_NONE, CTTP_NULL);
  } else {
    SSL_CTX_set_verify(tls->ctx, SSL_VERIFY_PEER, CTTP_NULL);
    if (cfg->ca.len > 0) {
      if (!load_ca(tls->ctx, cfg->ca)) return false;
    } else if (SSL_CTX_set_default_verify_paths(tls->ctx) != 1) {
      return false;
    }
  }

  if (cfg->cert.len > 0) {
    if (!load_cert(tls->ctx, cfg->cert) || !load_key(tls->ctx, cfg->key)) return false;
    if (SSL_CTX_check_private_key(tls->ctx) != 1) return false;
  }
  return true;
}

static cttp_result validate(cttp_tls_config const* cfg) {
  if (cfg->role == CTTP_TLS_CLIENT)
    return (cfg->cert.len == 0 && cfg->key.len == 0) || (cfg->cert.len > 0 && cfg->key.len > 0)
      ? CTTP_OK
      : CTTP_EINVAL;
  return cfg->cert.len > 0 && cfg->key.len > 0 ? CTTP_OK : CTTP_EINVAL;
}

cttp_result cttp_tls_open(cttp_tls** out, cttp_tls_config const* cfg) {
  if (!out || !cfg) return CTTP_EINVAL;
  *out = CTTP_NULL;
  if (cfg->abi_version == 0 || cfg->abi_version > CTTP_ABI_VERSION) return CTTP_EINVAL;
  cttp_result check = validate(cfg);
  if (check != CTTP_OK) return check;
  if (!init_once()) return CTTP_EPROTO;

  struct cttp_tls* tls = calloc(1, sizeof *tls);
  if (!tls) return CTTP_ENOSPC;
  tls->role = cfg->role;
  tls->omit_sni = cfg->omit_sni;

  bool built = cfg->role == CTTP_TLS_CLIENT ? open_client(tls, cfg) : open_server(tls, cfg);
  if (!built) {
    SSL_CTX_free(tls->ctx);
    free(tls);
    return CTTP_EPROTO;
  }
  if (!build_alpn(tls, cfg)) {
    SSL_CTX_free(tls->ctx);
    free(tls);
    return CTTP_EPROTO;
  }

  if (tls->alpn_len > 0) {
    if (cfg->role == CTTP_TLS_CLIENT) {
      if (SSL_CTX_set_alpn_protos(tls->ctx, tls->alpn, (unsigned)tls->alpn_len) != 0) {
        SSL_CTX_free(tls->ctx);
        free(tls);
        return CTTP_EPROTO;
      }
    } else {
      SSL_CTX_set_alpn_select_cb(tls->ctx, alpn_select, tls);
    }
  }

  *out = tls;
  return CTTP_OK;
}

void cttp_tls_close(cttp_tls* tls) {
  if (!tls) return;
  SSL_CTX_free(tls->ctx);
  free(tls);
}

static bool announce_name(SSL* ssl, char* name, bool omit) {
  return omit || SSL_set_tlsext_host_name(ssl, name) == 1;
}

static bool verify_name(SSL* ssl, char* name) {
  return X509_VERIFY_PARAM_set1_host(SSL_get0_param(ssl), name, 0) == 1;
}

static bool set_peer_name(SSL* ssl, cttp_str peer, bool omit_sni) {
  if (peer.len == 0) return true;
  if (peer.len >= 256) return false;

  char buf[256];
  memcpy(buf, peer.data, peer.len);
  buf[peer.len] = '\0';

  cttp_ip ip;
  if (cttp_net_ip(peer, 0, &ip) == CTTP_OK) {
    return X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), buf) == 1;
  }
  return announce_name(ssl, buf, omit_sni) && verify_name(ssl, buf);
}

static cttp_result conn_open(void* ctx, cttp_socket sock, cttp_str peer, void** out) {
  cttp_tls const* tls = ctx;
  if (!tls || sock.handle < 0 || !out) return CTTP_EINVAL;
  *out = CTTP_NULL;
  struct cttp_tls_conn* c = calloc(1, sizeof *c);
  if (!c) return CTTP_ENOSPC;
  c->ssl = SSL_new(tls->ctx);
  if (!c->ssl) {
    free(c);
    return CTTP_ENOSPC;
  }
  SSL_set_mode(c->ssl, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
  if (SSL_set_fd(c->ssl, (int)sock.handle) != 1) {
    SSL_free(c->ssl);
    free(c);
    return CTTP_EPROTO;
  }

  if (tls->role == CTTP_TLS_CLIENT) {
    SSL_set_connect_state(c->ssl);
    if (!set_peer_name(c->ssl, peer, tls->omit_sni)) {
      SSL_free(c->ssl);
      free(c);
      return CTTP_EINVAL;
    }
  } else {
    SSL_set_accept_state(c->ssl);
  }
  *out = c;
  return CTTP_OK;
}

static void note_reason(struct cttp_tls_conn* c) {
  long const verify = SSL_get_verify_result(c->ssl);
  char const* text = verify != X509_V_OK ? X509_verify_cert_error_string(verify) : CTTP_NULL;
  if (!text) {
    unsigned long const queued = ERR_peek_last_error();
    text = queued != 0 ? ERR_reason_error_string(queued) : CTTP_NULL;
  }
  if (!text) return;
  size_t n = strlen(text);
  if (n > sizeof c->reason - 1) n = sizeof c->reason - 1;
  memcpy(c->reason, text, n);
  c->reason[n] = '\0';
}

static cttp_str conn_reason(void* conn) {
  struct cttp_tls_conn const* c = conn;
  if (!c) return CTTP_NIL;
  return (cttp_str){.data = c->reason, .len = strlen(c->reason)};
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
    if (proto_len > 0) c->proto = (cttp_str){.data = (char const*)proto, .len = proto_len};
    c->done = true;
    return CTTP_OK;
  }

  int err = SSL_get_error(c->ssl, r);
  if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE) note_reason(c);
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

static cttp_str conn_proto(void* conn) {
  struct cttp_tls_conn const* c = conn;
  return c ? c->proto : CTTP_NIL;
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
    (void)SSL_shutdown(c->ssl);
    SSL_free(c->ssl);
  }
  free(c);
}
