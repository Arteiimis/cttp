#include <openssl/ssl.h>
#include <stdio.h>
#include <string.h>

#include "../src/h2/cttp_h2_internal.h"
#include "cttp/cttp_h2.h"
#include "cttp/cttp_net.h"
#include "cttp/cttp_server.h"
#include "cttp/cttp_tls.h"
#include "harness.h"

SUITE("tls")

struct app {
  char body[1024];
  size_t body_len;
  int closes;
};

static void app_request(void* user, cttp_stream* s) {
  struct app* a = user;
  cttp_req const* req = cttp_stream_req(s);
  a->body_len = 0;
  if (cttp_eq(req->path, CTTP_LIT("/text"))) {
    cttp_reply ok =
      {.head = {.status = 200, .content_type = CTTP_LIT("text/plain")}, .body = CTTP_LIT("hello")};
    CHECK(cttp_stream_reply(s, &ok));
    return;
  }
  if (cttp_eq(req->path, CTTP_LIT("/echo"))) return; /* answered on the last span */
  cttp_reply missing =
    {.head = {.status = 404, .content_type = CTTP_LIT("text/plain")}, .body = CTTP_LIT("no")};
  CHECK(cttp_stream_reply(s, &missing));
}

static void app_close(void* user, cttp_conn* c) {
  (void)c;
  struct app* a = user;
  a->closes++;
}

static void app_body(void* user, cttp_stream* s, cttp_str span, bool last) {
  struct app* a = user;
  size_t room = sizeof a->body - a->body_len;
  size_t take = span.len < room ? span.len : room;
  if (take > 0) memcpy(a->body + a->body_len, span.data, take);
  a->body_len += take;
  if (!last) return;
  cttp_req const* req = cttp_stream_req(s);
  if (!cttp_eq(req->path, CTTP_LIT("/echo"))) return;
  cttp_reply r = {
    .head = {.status = 200, .content_type = CTTP_LIT("text/plain")},
    .body = {a->body, a->body_len},
  };
  CHECK(cttp_stream_reply(s, &r));
}

struct client {
  cttp_socket sock;
  SSL* ssl;
  char buf[16384];
  size_t len;
};

static SSL_CTX* g_client_ctx;
static char g_h2_payload[16384];
static char g_h2_arena[4096];
static char g_h2_table[4096];
static cttp_h2_hpack g_h2_hp;

static bool client_open(cttp_server* srv, struct client* cl) {
  memset(cl, 0, sizeof *cl);
  cl->sock.handle = -1;
  return cttp_net_connect(&cl->sock, (cttp_addr){"127.0.0.1", cttp_server_port(srv)}) == CTTP_OK;
}

/* one poll step */
static bool pump(cttp_server* srv) {
  return cttp_server_poll(srv, 5);
}

static bool tls_start_ctx(cttp_server* srv, struct client* cl, SSL_CTX* ctx, char const* alpn) {
  cl->ssl = SSL_new(ctx);
  if (!cl->ssl) return false;
  if (SSL_set_fd(cl->ssl, (int)cl->sock.handle) != 1) return false;
  if (alpn) {
    unsigned char proto[32];
    size_t n = strlen(alpn);
    proto[0] = (unsigned char)n;
    memcpy(proto + 1, alpn, n);
    if (SSL_set_alpn_protos(cl->ssl, proto, (unsigned)n + 1) != 0) return false;
  }
  for (int i = 0; i < 2000; i++) {
    int r = SSL_connect(cl->ssl);
    if (r == 1) return true;
    int err = SSL_get_error(cl->ssl, r);
    if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE) return false;
    if (!pump(srv)) return false;
  }
  return false;
}

static bool tls_start(cttp_server* srv, struct client* cl, char const* alpn) {
  return tls_start_ctx(srv, cl, g_client_ctx, alpn);
}

static bool tls_send(cttp_server* srv, struct client* cl, char const* data, size_t len) {
  size_t off = 0;
  while (off < len) {
    int r = SSL_write(cl->ssl, data + off, (int)(len - off));
    if (r > 0) {
      off += (size_t)r;
      continue;
    }
    int err = SSL_get_error(cl->ssl, r);
    if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE) return false;
    if (!pump(srv)) return false;
  }
  return true;
}

static bool tls_expect(cttp_server* srv, struct client* cl, char const* needle) {
  for (int i = 0; i < 2000; i++) {
    if (cl->len > 0) {
      cl->buf[cl->len] = '\0';
      if (strstr(cl->buf, needle)) return true;
    }
    if (cl->len == sizeof cl->buf - 1) return false;
    int r = SSL_read(cl->ssl, cl->buf + cl->len, (int)(sizeof cl->buf - 1 - cl->len));
    if (r > 0) {
      cl->len += (size_t)r;
      continue;
    }
    int err = SSL_get_error(cl->ssl, r);
    if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE) return false;
    if (!pump(srv)) return false;
  }
  return false;
}

static bool tls_h2_frame(cttp_server* srv, struct client* cl, cttp_h2_frame* f) {
  for (int i = 0; i < 4000; i++) {
    size_t used = 0;
    if (cl->len > 0) {
      cttp_result r = cttp_h2_frame_next(cl->buf, cl->len, CTTP_H2_MAX_FRAME_DEFAULT, f, &used);
      if (r == CTTP_OK) {
        if (f->length > sizeof g_h2_payload) return false;
        memcpy(g_h2_payload, f->payload, f->length);
        f->payload = g_h2_payload;
        size_t left = cl->len - used;
        if (left > 0) memmove(cl->buf, cl->buf + used, left);
        cl->len = left;
        return true;
      }
      if (r != CTTP_NEED_MORE) return false;
    }
    int n = SSL_read(cl->ssl, cl->buf + cl->len, (int)(sizeof cl->buf - cl->len));
    if (n > 0) {
      cl->len += (size_t)n;
      continue;
    }
    int err = SSL_get_error(cl->ssl, n);
    if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE) return false;
    if (!pump(srv)) return false;
  }
  return false;
}

static void client_close(struct client* cl) {
  if (cl->ssl) {
    SSL_free(cl->ssl);
    cl->ssl = CTTP_NULL;
  }
  if (cl->sock.handle >= 0) cttp_net_close(cl->sock);
}

static cttp_server* start(cttp_tls* tls, struct app* app) {
  cttp_server_config cfg = {
    .handler = {.user = app, .on_request = app_request, .on_body = app_body, .on_close = app_close},
    .addr = {.host = "127.0.0.1", .port = 0},
    .max_conns = 4,
    .max_body = 2048,
    .idle_ms = 2000,
    .read_ms = 2000,
    .tls = tls,
    .http2 = true,
  };
  cttp_server* srv = CTTP_NULL;
  if (cttp_server_open(&srv, &cfg) != CTTP_OK) return CTTP_NULL;
  return srv;
}

TEST(tls_h1, "tls,net") {
  cttp_tls_attach();
  cttp_tls_config tcfg = {
    .cert = CTTP_TEST_CERT,
    .key = CTTP_TEST_KEY,
    .alpn = (cttp_str[]){CTTP_LIT("h2"), CTTP_LIT("http/1.1")},
    .alpn_count = 2,
  };
  cttp_tls* tls = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&tls, &tcfg), CTTP_OK);
  CHECK(tls != CTTP_NULL);
  if (!tls) return;

  struct app app;
  memset(&app, 0, sizeof app);
  cttp_server* srv = start(tls, &app);
  CHECK(srv != CTTP_NULL);
  if (!srv) {
    cttp_tls_close(tls);
    return;
  }

  struct client cl;
  CHECK(client_open(srv, &cl));
  CHECK(tls_start(srv, &cl, "http/1.1"));
  unsigned char const* proto = CTTP_NULL;
  unsigned proto_len = 0;
  SSL_get0_alpn_selected(cl.ssl, &proto, &proto_len);
  CHECK(proto_len == 8 && memcmp(proto, "http/1.1", 8) == 0);

  char const* get = "GET /text HTTP/1.1\r\nHost: localhost\r\n\r\n";
  CHECK(tls_send(srv, &cl, get, strlen(get)));
  CHECK(tls_expect(srv, &cl, "HTTP/1.1 200"));
  CHECK(tls_expect(srv, &cl, "hello"));
  client_close(&cl);
  for (int i = 0; i < 200 && cttp_server_conns(srv) > 0; i++) (void)cttp_server_poll(srv, 5);
  CHECK(cttp_server_conns(srv) == 0);

  /* A plain TCP client on the TLS port fails the handshake, and that is a
     dropped connection: asserting only "poll did not fail" is what let this
     path sit untested. */
  struct client bad;
  CHECK(client_open(srv, &bad));
  CHECK(cttp_server_poll(srv, 20));
  int closes_before = app.closes;
  char const* garbage = "GET / HTTP/1.1\r\nHost: x\r\n\r\n";
  size_t sent = 0;
  (void)cttp_net_send(bad.sock, &(cttp_str){.data = garbage, .len = strlen(garbage)}, 1, &sent);
  for (int i = 0; i < 400 && cttp_server_conns(srv) > 0; i++) (void)cttp_server_poll(srv, 5);
  CHECK(cttp_server_conns(srv) == 0);
  CHECK(app.closes == closes_before + 1);
  cttp_net_close(bad.sock);

  struct client again;
  CHECK(client_open(srv, &again));
  CHECK(tls_start(srv, &again, "http/1.1"));
  CHECK(tls_send(srv, &again, get, strlen(get)));
  CHECK(tls_expect(srv, &again, "HTTP/1.1 200"));
  client_close(&again);

  cttp_server_close(srv);
  cttp_tls_close(tls);
}

TEST(tls_h2, "tls,net") {
  cttp_tls_attach();
  cttp_tls_config tcfg = {
    .cert = CTTP_TEST_CERT,
    .key = CTTP_TEST_KEY,
    .alpn = (cttp_str[]){CTTP_LIT("h2"), CTTP_LIT("http/1.1")},
    .alpn_count = 2,
  };
  cttp_tls* tls = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&tls, &tcfg), CTTP_OK);
  CHECK(tls != CTTP_NULL);
  if (!tls) return;

  struct app app;
  memset(&app, 0, sizeof app);
  cttp_server* srv = start(tls, &app);
  CHECK(srv != CTTP_NULL);
  if (!srv) {
    cttp_tls_close(tls);
    return;
  }

  struct client cl;
  CHECK(client_open(srv, &cl));
  CHECK(tls_start(srv, &cl, "h2"));
  unsigned char const* proto = CTTP_NULL;
  unsigned proto_len = 0;
  SSL_get0_alpn_selected(cl.ssl, &proto, &proto_len);
  CHECK(proto_len == 2 && memcmp(proto, "h2", 2) == 0);

  cttp_h2_hpack_init(&g_h2_hp, g_h2_table, sizeof g_h2_table);
  char preface[64];
  memcpy(preface, "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n", 24);
  cttp_writer w;
  cttp_writer_init(&w, preface + 24, sizeof preface - 24);
  cttp_h2_frame settings_frame = {.type = CTTP_H2_SETTINGS};
  CHECK(cttp_h2_frame_reserve(&w, &settings_frame));
  CHECK(cttp_h2_frame_commit(&w, &settings_frame));
  size_t preface_len = 24 + cttp_writer_len(&w);
  CHECK(tls_send(srv, &cl, preface, preface_len));

  char block[256];
  cttp_writer bw;
  cttp_writer_init(&bw, block, sizeof block);
  CHECK(h2_encode_field(&bw, CTTP_LIT(":method"), CTTP_LIT("GET")));
  CHECK(h2_encode_field(&bw, CTTP_LIT(":scheme"), CTTP_LIT("https")));
  CHECK(h2_encode_field(&bw, CTTP_LIT(":path"), CTTP_LIT("/text")));
  CHECK(h2_encode_field(&bw, CTTP_LIT(":authority"), CTTP_LIT("localhost")));
  char frames[512];
  cttp_writer fw;
  cttp_writer_init(&fw, frames, sizeof frames);
  cttp_h2_frame headers_frame = {
    .type = CTTP_H2_HEADERS,
    .flags = (unsigned char)(CTTP_H2_FLAG_END_HEADERS | CTTP_H2_FLAG_END_STREAM),
    .stream_id = 1,
  };
  CHECK(cttp_h2_frame_reserve(&fw, &headers_frame));
  CHECK(cttp_put(&fw, block, cttp_writer_len(&bw)));
  CHECK(cttp_h2_frame_commit(&fw, &headers_frame));
  CHECK(tls_send(srv, &cl, frames, cttp_writer_len(&fw)));

  unsigned status = 0;
  char body[64];
  size_t body_len = 0;
  bool end = false;
  for (int i = 0; i < 40 && !end; i++) {
    cttp_h2_frame f;
    CHECK(tls_h2_frame(srv, &cl, &f));
    if (f.type == CTTP_H2_SETTINGS) {
      if ((f.flags & CTTP_H2_FLAG_ACK) != 0) continue;
      char ack[16];
      cttp_writer aw;
      cttp_writer_init(&aw, ack, sizeof ack);
      cttp_h2_ctl ack_ctl = {.type = CTTP_H2_SETTINGS, .flags = CTTP_H2_FLAG_ACK};
      CHECK(cttp_h2_put_ctl(&aw, &ack_ctl));
      CHECK(tls_send(srv, &cl, ack, cttp_writer_len(&aw)));
      continue;
    }
    if (f.stream_id != 1) continue;
    if (f.type == CTTP_H2_HEADERS) {
      cttp_header fields[16];
      cttp_h2_hpack_ctx ctx = {
        .hp = &g_h2_hp,
        .block = {.data = f.payload, .len = f.length},
        .fields = fields,
        .field_cap = 16,
        .arena = g_h2_arena,
        .arena_cap = sizeof g_h2_arena,
      };
      CHECK_RESULT(cttp_h2_hpack_get(&ctx), CTTP_OK);
      size_t count = ctx.field_count;
      for (size_t k = 0; k < count; k++) {
        uint64_t v = 0;
        if (!cttp_eq(fields[k].name, CTTP_LIT(":status"))) continue;
        if (cttp_u64(fields[k].value, &v) == CTTP_OK) status = (unsigned)v;
      }
    } else if (f.type == CTTP_H2_DATA) {
      if (body_len + f.length <= sizeof body) {
        memcpy(body + body_len, f.payload, f.length);
        body_len += f.length;
      }
    }
    if ((f.flags & CTTP_H2_FLAG_END_STREAM) != 0) end = true;
  }
  CHECK(status == 200);
  CHECK(end);
  CHECK(body_len == 5 && memcmp(body, "hello", 5) == 0);

  client_close(&cl);
  cttp_server_close(srv);
  cttp_tls_close(tls);
}

/* A context from the config, or null: the tests never keep a failed one. */
static cttp_tls* tls_context(cttp_tls_config const* cfg) {
  cttp_tls_attach();
  cttp_tls* tls = CTTP_NULL;
  if (cttp_tls_open(&tls, cfg) != CTTP_OK) return CTTP_NULL;
  return tls;
}

static SSL_CTX* client_ctx_with_cert(void) {
  SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
  if (!ctx) return CTTP_NULL;
  SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, CTTP_NULL);
  if (
    SSL_CTX_use_certificate_chain_file(ctx, CTTP_TEST_CERT) != 1
    || SSL_CTX_use_PrivateKey_file(ctx, CTTP_TEST_KEY, SSL_FILETYPE_PEM) != 1
  ) {
    SSL_CTX_free(ctx);
    return CTTP_NULL;
  }
  return ctx;
}

/* Both ALPN edges: no configured list, and a client that shares nothing with
   it. Neither is an error, and in both cases the connection is h1. */
TEST(alpn, "tls,net") {
  char const* get = "GET /text HTTP/1.1\r\nHost: localhost\r\n\r\n";
  struct app app;
  struct client cl;

  /* (a) nothing configured: the offer is simply not answered */
  cttp_tls_config none = {.cert = CTTP_TEST_CERT, .key = CTTP_TEST_KEY};
  cttp_tls* tls = tls_context(&none);
  CHECK(tls != CTTP_NULL);
  if (!tls) return;
  memset(&app, 0, sizeof app);
  cttp_server* srv = start(tls, &app);
  CHECK(srv != CTTP_NULL);
  if (srv) {
    CHECK(client_open(srv, &cl));
    CHECK(tls_start(srv, &cl, "h2"));
    unsigned char const* proto = CTTP_NULL;
    unsigned proto_len = 0;
    SSL_get0_alpn_selected(cl.ssl, &proto, &proto_len);
    CHECK(proto_len == 0);
    CHECK(tls_send(srv, &cl, get, strlen(get)));
    CHECK(tls_expect(srv, &cl, "HTTP/1.1 200"));
    client_close(&cl);
    cttp_server_close(srv);
  }
  cttp_tls_close(tls);

  /* (b) a client whose only protocol is unknown: same answer */
  cttp_tls_config cfg = {
    .cert = CTTP_TEST_CERT,
    .key = CTTP_TEST_KEY,
    .alpn = (cttp_str[]){CTTP_LIT("h2"), CTTP_LIT("http/1.1")},
    .alpn_count = 2,
  };
  tls = tls_context(&cfg);
  CHECK(tls != CTTP_NULL);
  if (!tls) return;
  memset(&app, 0, sizeof app);
  srv = start(tls, &app);
  CHECK(srv != CTTP_NULL);
  if (srv) {
    CHECK(client_open(srv, &cl));
    CHECK(tls_start(srv, &cl, "spdy/9"));
    unsigned char const* proto = CTTP_NULL;
    unsigned proto_len = 0;
    SSL_get0_alpn_selected(cl.ssl, &proto, &proto_len);
    CHECK(proto_len == 0);
    CHECK(tls_send(srv, &cl, get, strlen(get)));
    CHECK(tls_expect(srv, &cl, "HTTP/1.1 200"));
    client_close(&cl);
    cttp_server_close(srv);
  }
  cttp_tls_close(tls);
}

/* verify_client: a peer without a certificate is refused, a peer that presents
   the configured one is served. */
TEST(client_cert, "tls,net") {
  cttp_tls_config cfg = {
    .cert = CTTP_TEST_CERT,
    .key = CTTP_TEST_KEY,
    .ca = CTTP_TEST_CERT,
    .verify_client = true,
  };
  cttp_tls* tls = tls_context(&cfg);
  CHECK(tls != CTTP_NULL);
  if (!tls) return;

  struct app app;
  memset(&app, 0, sizeof app);
  cttp_server* srv = start(tls, &app);
  CHECK(srv != CTTP_NULL);
  if (!srv) {
    cttp_tls_close(tls);
    return;
  }

  struct client cl;
  int closes_before = app.closes;
  CHECK(client_open(srv, &cl));
  /* TLS 1.3 lets the client finish its side before the server's alert arrives,
     so the refusal may show up on the first read rather than on the handshake. */
  if (tls_start(srv, &cl, "http/1.1")) {
    char const* probe = "GET /text HTTP/1.1\r\nHost: localhost\r\n\r\n";
    (void)tls_send(srv, &cl, probe, strlen(probe));
    CHECK(!tls_expect(srv, &cl, "HTTP/1.1 200")); /* no client certificate */
  }
  client_close(&cl);
  for (int i = 0; i < 200 && cttp_server_conns(srv) > 0; i++) (void)cttp_server_poll(srv, 5);
  CHECK(cttp_server_conns(srv) == 0);
  CHECK(app.closes == closes_before + 1);

  SSL_CTX* with_cert = client_ctx_with_cert();
  CHECK(with_cert != CTTP_NULL);
  if (with_cert) {
    struct client ok;
    CHECK(client_open(srv, &ok));
    CHECK(tls_start_ctx(srv, &ok, with_cert, "http/1.1"));
    char const* get = "GET /text HTTP/1.1\r\nHost: localhost\r\n\r\n";
    CHECK(tls_send(srv, &ok, get, strlen(get)));
    CHECK(tls_expect(srv, &ok, "HTTP/1.1 200"));
    CHECK(tls_expect(srv, &ok, "hello"));
    client_close(&ok);
    SSL_CTX_free(with_cert);
  }

  cttp_server_close(srv);
  cttp_tls_close(tls);
}

/* An orderly TLS shutdown is an orderly connection close: EOF on the transport,
   the connection dropped, on_close exactly once. */
TEST(close_notify, "tls,net") {
  cttp_tls_config cfg = {
    .cert = CTTP_TEST_CERT,
    .key = CTTP_TEST_KEY,
    .alpn = (cttp_str[]){CTTP_LIT("http/1.1")},
    .alpn_count = 1,
  };
  cttp_tls* tls = tls_context(&cfg);
  CHECK(tls != CTTP_NULL);
  if (!tls) return;

  struct app app;
  memset(&app, 0, sizeof app);
  cttp_server* srv = start(tls, &app);
  CHECK(srv != CTTP_NULL);
  if (!srv) {
    cttp_tls_close(tls);
    return;
  }

  struct client cl;
  CHECK(client_open(srv, &cl));
  CHECK(tls_start(srv, &cl, "http/1.1"));
  char const* get = "GET /text HTTP/1.1\r\nHost: localhost\r\n\r\n";
  CHECK(tls_send(srv, &cl, get, strlen(get)));
  CHECK(tls_expect(srv, &cl, "HTTP/1.1 200"));
  CHECK(app.closes == 0);

  (void)SSL_shutdown(cl.ssl); /* sends close_notify */
  for (int i = 0; i < 400 && cttp_server_conns(srv) > 0; i++) (void)cttp_server_poll(srv, 5);
  CHECK(cttp_server_conns(srv) == 0);
  CHECK(app.closes == 1);

  client_close(&cl);
  cttp_server_close(srv);
  cttp_tls_close(tls);
}

/* A context that cannot be built reports the failure and hands back nothing to
   free: a caller must not have to guess. */
TEST(bad_cert, "tls,net") {
  cttp_tls_attach();
  cttp_tls* tls = CTTP_NULL;

  cttp_tls_config missing = {.cert = "no-such-cert.pem", .key = CTTP_TEST_KEY};
  CHECK_RESULT(cttp_tls_open(&tls, &missing), CTTP_EPROTO);
  CHECK(tls == CTTP_NULL);

  /* the key must match the certificate */
  cttp_tls_config bad_key = {.cert = CTTP_TEST_CERT, .key = "no-such-key.pem"};
  CHECK_RESULT(cttp_tls_open(&tls, &bad_key), CTTP_EPROTO);
  CHECK(tls == CTTP_NULL);

  /* a verification store that does not exist is refused while opening */
  cttp_tls_config bad_ca = {
    .cert = CTTP_TEST_CERT,
    .key = CTTP_TEST_KEY,
    .ca = "no-such-ca.pem",
    .verify_client = true,
  };
  CHECK_RESULT(cttp_tls_open(&tls, &bad_ca), CTTP_EPROTO);
  CHECK(tls == CTTP_NULL);

  /* and the arguments the contract calls invalid */
  CHECK_RESULT(cttp_tls_open(&tls, CTTP_NULL), CTTP_EINVAL);
  CHECK_RESULT(cttp_tls_open(CTTP_NULL, &bad_ca), CTTP_EINVAL);
  cttp_tls_config no_cert = {.key = CTTP_TEST_KEY};
  CHECK_RESULT(cttp_tls_open(&tls, &no_cert), CTTP_EINVAL);
}

/* opened only when a TLS test is selected */
static void suite_setup(void) {
  cttp_tls_attach();
  g_client_ctx = SSL_CTX_new(TLS_client_method());
  CHECK(g_client_ctx != CTTP_NULL);
  if (g_client_ctx) SSL_CTX_set_verify(g_client_ctx, SSL_VERIFY_NONE, CTTP_NULL);
}

static void suite_teardown(void) {
  if (g_client_ctx) SSL_CTX_free(g_client_ctx);
}

SETUP(suite_setup)
TEARDOWN(suite_teardown)
