#include <openssl/ssl.h>
#include <stdio.h>
#include <string.h>

#include "../src/h2/h2_internal.h"
#include "cttp/h2.h"
#include "cttp/net.h"
#include "cttp/server.h"
#include "cttp/tls.h"
#include "harness.h"
#include "support.h"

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
    cttp_message ok = {
      .head = {.status = 200, .content_type = CTTP_LIT("text/plain")},
      .body = CTTP_LIT("hello")
    };
    CHECK(cttp_stream_reply(s, &ok));
    return;
  }
  if (cttp_eq(req->path, CTTP_LIT("/echo"))) return;
  cttp_message missing = {
    .head = {.status = 404, .content_type = CTTP_LIT("text/plain")},
    .body = CTTP_LIT("no")
  };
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
  cttp_message r = {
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

static cttp_str pem_cert(void) {
  static cttp_str cached;
  if (cached.len == 0) cached = sup_file_env("CTTP_TEST_CERT", CTTP_TEST_CERT);
  return cached;
}

static cttp_str pem_key(void) {
  static cttp_str cached;
  if (cached.len == 0) cached = sup_file_env("CTTP_TEST_KEY", CTTP_TEST_KEY);
  return cached;
}

static cttp_str pem_other(void) {
  static cttp_str cached;
  if (cached.len == 0) cached = sup_file_env("CTTP_TEST_OTHER_CERT", CTTP_TEST_OTHER_CERT);
  return cached;
}

static cttp_str pem_other_key(void) {
  static cttp_str cached;
  if (cached.len == 0) cached = sup_file_env("CTTP_TEST_OTHER_KEY", CTTP_TEST_OTHER_KEY);
  return cached;
}

static SSL_CTX* g_client_ctx;
static char g_h2_payload[16384];
static char g_h2_arena[4096];
static char g_h2_table[4096];
static cttp_h2_hpack g_h2_hp;

static bool client_open(cttp_server* srv, struct client* cl) {
  memset(cl, 0, sizeof *cl);
  cl->sock.handle = -1;
  return sup_dial(&cl->sock, "127.0.0.1", cttp_server_port(srv));
}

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
    .abi_version = CTTP_ABI_VERSION,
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
    .abi_version = CTTP_ABI_VERSION,
    .cert = pem_cert(),
    .key = pem_key(),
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
    .abi_version = CTTP_ABI_VERSION,
    .cert = pem_cert(),
    .key = pem_key(),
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
  strcpy(preface, "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n");
  size_t settings_len =
    sup_h2_frame(preface + 24, sizeof preface - 24, CTTP_H2_SETTINGS, 0, 0, CTTP_NULL, 0);
  CHECK(settings_len > 0);
  CHECK(tls_send(srv, &cl, preface, 24 + settings_len));

  char block[256];
  cttp_writer bw;
  cttp_writer_init(&bw, block, sizeof block);
  CHECK(h2_encode_field(&bw, CTTP_LIT(":method"), CTTP_LIT("GET")));
  CHECK(h2_encode_field(&bw, CTTP_LIT(":scheme"), CTTP_LIT("https")));
  CHECK(h2_encode_field(&bw, CTTP_LIT(":path"), CTTP_LIT("/text")));
  CHECK(h2_encode_field(&bw, CTTP_LIT(":authority"), CTTP_LIT("localhost")));
  char frames[512];
  size_t frames_len = sup_h2_frame(
    frames,
    sizeof frames,
    CTTP_H2_HEADERS,
    (unsigned char)(CTTP_H2_FLAG_END_HEADERS | CTTP_H2_FLAG_END_STREAM),
    1,
    block,
    cttp_writer_len(&bw)
  );
  CHECK(frames_len > 0);
  CHECK(tls_send(srv, &cl, frames, frames_len));

  unsigned status = 0;
  char body[64];
  size_t body_len = 0;
  bool end = false;
  for (int i = 0; i < 40 && !end; i++) {
    cttp_h2_frame f = {};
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
    } else if ((f.type == CTTP_H2_DATA) && (body_len + f.length <= sizeof body)) {
      memcpy(body + body_len, f.payload, f.length);
      body_len += f.length;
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
  bool const cert_ok =
    SSL_CTX_use_certificate_chain_file(ctx, sup_env("CTTP_TEST_CERT", CTTP_TEST_CERT)) == 1;
  bool const key_ok =
    SSL_CTX_use_PrivateKey_file(ctx, sup_env("CTTP_TEST_KEY", CTTP_TEST_KEY), SSL_FILETYPE_PEM)
    == 1;
  if (!cert_ok || !key_ok) {
    SSL_CTX_free(ctx);
    return CTTP_NULL;
  }
  return ctx;
}

TEST(alpn, "tls,net") {
  char const* get = "GET /text HTTP/1.1\r\nHost: localhost\r\n\r\n";
  struct app app;
  struct client cl;

  cttp_tls_config none = {.abi_version = CTTP_ABI_VERSION, .cert = pem_cert(), .key = pem_key()};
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

  cttp_tls_config cfg = {
    .abi_version = CTTP_ABI_VERSION,
    .cert = pem_cert(),
    .key = pem_key(),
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

TEST(client_cert, "tls,net") {
  cttp_tls_config cfg = {
    .abi_version = CTTP_ABI_VERSION,
    .cert = pem_cert(),
    .key = pem_key(),
    .ca = pem_cert(),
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
  if (tls_start(srv, &cl, "http/1.1")) {
    char const* probe = "GET /text HTTP/1.1\r\nHost: localhost\r\n\r\n";
    (void)tls_send(srv, &cl, probe, strlen(probe));
    CHECK(!tls_expect(srv, &cl, "HTTP/1.1 200"));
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

TEST(close_notify, "tls,net") {
  cttp_tls_config cfg = {
    .abi_version = CTTP_ABI_VERSION,
    .cert = pem_cert(),
    .key = pem_key(),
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

  (void)SSL_shutdown(cl.ssl);
  for (int i = 0; i < 400 && cttp_server_conns(srv) > 0; i++) (void)cttp_server_poll(srv, 5);
  CHECK(cttp_server_conns(srv) == 0);
  CHECK(app.closes == 1);

  client_close(&cl);
  cttp_server_close(srv);
  cttp_tls_close(tls);
}

static bool
client_tls(cttp_server* srv, cttp_socket* sock, cttp_tls* ctx, cttp_str peer, cttp_str* proto) {
  sock->handle = -1;
  if (!sup_dial(sock, "127.0.0.1", cttp_server_port(srv))) return false;
  if (cttp_net_wrap(sock, ctx, peer) != CTTP_OK) return false;
  int64_t deadline = cttp_net_ms() + 5000;
  for (;;) {
    bool want = false;
    cttp_result r = cttp_net_handshake(*sock, &want);
    if (r == CTTP_OK) break;
    if (r != CTTP_NEED_MORE) return false;
    cttp_poll_fd fd = {.sock = *sock, .events = want ? CTTP_POLL_WRITE : CTTP_POLL_READ};
    if (cttp_net_poll(&fd, 1, 5) < 0) return false;
    if (!cttp_server_poll(srv, 5)) return false;
    if (cttp_net_ms() > deadline) return false;
  }
  if (proto) *proto = cttp_net_proto(*sock);
  return true;
}

TEST(client_verify, "tls,net") {
  cttp_tls_attach();
  cttp_tls_config server_cfg = {
    .abi_version = CTTP_ABI_VERSION,
    .cert = pem_cert(),
    .key = pem_key(),
    .alpn = (cttp_str[]){CTTP_LIT("http/1.1")},
    .alpn_count = 1,
  };
  cttp_tls* server_tls = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&server_tls, &server_cfg), CTTP_OK);
  cttp_tls_config client_cfg = {
    .abi_version = CTTP_ABI_VERSION,
    .ca = pem_cert(),
    .role = CTTP_TLS_CLIENT,
    .alpn = (cttp_str[]){CTTP_LIT("http/1.1")},
    .alpn_count = 1,
  };
  cttp_tls* client_ctx = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&client_ctx, &client_cfg), CTTP_OK);
  struct app app;
  memset(&app, 0, sizeof app);
  cttp_server* srv = server_tls ? start(server_tls, &app) : CTTP_NULL;
  CHECK(srv != CTTP_NULL);
  if (!srv || !client_ctx) {
    cttp_tls_close(server_tls);
    cttp_tls_close(client_ctx);
    return;
  }

  cttp_socket sock = {.handle = -1};
  cttp_str proto = CTTP_NIL;
  CHECK(client_tls(srv, &sock, client_ctx, CTTP_LIT("localhost"), &proto));
  CHECK_STR(proto, "http/1.1");
  cttp_net_close(sock);

  cttp_socket by_ip = {.handle = -1};
  proto = CTTP_NIL;
  CHECK(client_tls(srv, &by_ip, client_ctx, CTTP_LIT("127.0.0.1"), &proto));
  CHECK_STR(proto, "http/1.1");
  cttp_net_close(by_ip);

  cttp_socket chain_only = {.handle = -1};
  CHECK(client_tls(srv, &chain_only, client_ctx, CTTP_NIL, CTTP_NULL));
  cttp_net_close(chain_only);

  cttp_socket wrong_name = {.handle = -1};
  CHECK(!client_tls(srv, &wrong_name, client_ctx, CTTP_LIT("nope.example"), CTTP_NULL));
  cttp_net_close(wrong_name);

  cttp_server_close(srv);
  cttp_tls_close(client_ctx);
  cttp_tls_close(server_tls);
}

TEST(client_verify_fails, "tls,net") {
  cttp_tls_attach();
  cttp_tls_config server_cfg =
    {.abi_version = CTTP_ABI_VERSION, .cert = pem_cert(), .key = pem_key()};
  cttp_tls* server_tls = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&server_tls, &server_cfg), CTTP_OK);
  cttp_tls_config client_cfg = {.abi_version = CTTP_ABI_VERSION, .role = CTTP_TLS_CLIENT};
  cttp_tls* client_ctx = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&client_ctx, &client_cfg), CTTP_OK);
  struct app app;
  memset(&app, 0, sizeof app);
  cttp_server* srv = server_tls ? start(server_tls, &app) : CTTP_NULL;
  CHECK(srv != CTTP_NULL);
  if (!srv || !client_ctx) {
    cttp_tls_close(server_tls);
    cttp_tls_close(client_ctx);
    return;
  }

  cttp_socket sock = {.handle = -1};
  CHECK(!client_tls(srv, &sock, client_ctx, CTTP_LIT("localhost"), CTTP_NULL));
  cttp_net_close(sock);

  cttp_server_close(srv);
  cttp_tls_close(client_ctx);
  cttp_tls_close(server_tls);
}

TEST(client_insecure, "tls,net") {
  cttp_tls_attach();
  cttp_tls_config server_cfg =
    {.abi_version = CTTP_ABI_VERSION, .cert = pem_cert(), .key = pem_key()};
  cttp_tls* server_tls = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&server_tls, &server_cfg), CTTP_OK);
  cttp_tls_config client_cfg =
    {.abi_version = CTTP_ABI_VERSION, .role = CTTP_TLS_CLIENT, .insecure = true};
  cttp_tls* client_ctx = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&client_ctx, &client_cfg), CTTP_OK);
  struct app app;
  memset(&app, 0, sizeof app);
  cttp_server* srv = server_tls ? start(server_tls, &app) : CTTP_NULL;
  CHECK(srv != CTTP_NULL);
  if (!srv || !client_ctx) {
    cttp_tls_close(server_tls);
    cttp_tls_close(client_ctx);
    return;
  }

  cttp_socket sock = {.handle = -1};
  CHECK(client_tls(srv, &sock, client_ctx, CTTP_NIL, CTTP_NULL));
  cttp_net_close(sock);

  cttp_server_close(srv);
  cttp_tls_close(client_ctx);
  cttp_tls_close(server_tls);
}

TEST(client_cert_required, "tls,net") {
  cttp_tls_attach();
  cttp_tls_config server_cfg = {
    .abi_version = CTTP_ABI_VERSION,
    .cert = pem_cert(),
    .key = pem_key(),
    .ca = pem_cert(),
    .verify_client = true,
  };
  cttp_tls* server_tls = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&server_tls, &server_cfg), CTTP_OK);
  cttp_tls_config with_cert = {
    .abi_version = CTTP_ABI_VERSION,
    .role = CTTP_TLS_CLIENT,
    .ca = pem_cert(),
    .cert = pem_cert(),
    .key = pem_key()
  };
  cttp_tls* client_ctx = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&client_ctx, &with_cert), CTTP_OK);
  cttp_tls_config without =
    {.abi_version = CTTP_ABI_VERSION, .role = CTTP_TLS_CLIENT, .ca = pem_cert()};
  cttp_tls* bare_ctx = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&bare_ctx, &without), CTTP_OK);
  struct app app;
  memset(&app, 0, sizeof app);
  cttp_server* srv = server_tls ? start(server_tls, &app) : CTTP_NULL;
  CHECK(srv != CTTP_NULL);
  if (!srv || !client_ctx || !bare_ctx) {
    cttp_server_close(srv);
    cttp_tls_close(bare_ctx);
    cttp_tls_close(client_ctx);
    cttp_tls_close(server_tls);
    return;
  }

  cttp_socket sock = {.handle = -1};
  CHECK(client_tls(srv, &sock, client_ctx, CTTP_LIT("localhost"), CTTP_NULL));
  cttp_net_close(sock);

  cttp_socket bare = {.handle = -1};
  CHECK(client_tls(srv, &bare, bare_ctx, CTTP_LIT("localhost"), CTTP_NULL));
  char const* get = "GET /text HTTP/1.1\r\nHost: localhost\r\n\r\n";
  size_t sent = 0;
  (void)cttp_net_send(bare, &(cttp_str){.data = get, .len = strlen(get)}, 1, &sent);
  char reply[32];
  size_t got = 0;
  cttp_result r = CTTP_NEED_MORE;
  for (int i = 0; i < 200 && r == CTTP_NEED_MORE; i++) {
    r = cttp_net_recv(bare, reply, sizeof reply, &got);
    if (r == CTTP_NEED_MORE) (void)cttp_server_poll(srv, 5);
  }
  CHECK(r != CTTP_OK);
  cttp_net_close(bare);

  cttp_server_close(srv);
  cttp_tls_close(bare_ctx);
  cttp_tls_close(client_ctx);
  cttp_tls_close(server_tls);
}

TEST(bad_cert, "tls,net") {
  cttp_tls_attach();
  cttp_tls* tls = CTTP_NULL;

  cttp_tls_config missing =
    {.abi_version = CTTP_ABI_VERSION, .cert = CTTP_LIT("not a pem"), .key = pem_key()};
  CHECK_RESULT(cttp_tls_open(&tls, &missing), CTTP_EPROTO);
  CHECK(tls == CTTP_NULL);

  cttp_tls_config bad_key =
    {.abi_version = CTTP_ABI_VERSION, .cert = pem_cert(), .key = CTTP_LIT("not a pem")};
  CHECK_RESULT(cttp_tls_open(&tls, &bad_key), CTTP_EPROTO);
  CHECK(tls == CTTP_NULL);

  cttp_tls_config bad_ca = {
    .abi_version = CTTP_ABI_VERSION,
    .cert = pem_cert(),
    .key = pem_key(),
    .ca = CTTP_LIT("not a pem"),
    .verify_client = true,
  };
  CHECK_RESULT(cttp_tls_open(&tls, &bad_ca), CTTP_EPROTO);
  CHECK(tls == CTTP_NULL);

  CHECK_RESULT(cttp_tls_open(&tls, CTTP_NULL), CTTP_EINVAL);
  CHECK_RESULT(cttp_tls_open(CTTP_NULL, &bad_ca), CTTP_EINVAL);
  cttp_tls_config no_cert = {.abi_version = CTTP_ABI_VERSION, .key = pem_key(), .cert = CTTP_NIL};
  CHECK_RESULT(cttp_tls_open(&tls, &no_cert), CTTP_EINVAL);
  cttp_tls_config client_half =
    {.abi_version = CTTP_ABI_VERSION, .role = CTTP_TLS_CLIENT, .cert = pem_cert()};
  CHECK_RESULT(cttp_tls_open(&tls, &client_half), CTTP_EINVAL);
}

static void suite_setup(void) {
  cttp_tls_attach();
  g_client_ctx = SSL_CTX_new(TLS_client_method());
  CHECK(g_client_ctx != CTTP_NULL);
  if (g_client_ctx) SSL_CTX_set_verify(g_client_ctx, SSL_VERIFY_NONE, CTTP_NULL);
}

TEST(abi_version, "tls,net") {
  cttp_tls_config cfg = {
    .abi_version = CTTP_ABI_VERSION,
    .cert = pem_cert(),
    .key = pem_key(),
  };
  cttp_tls* tls = tls_context(&cfg);
  CHECK(tls != CTTP_NULL);
  cttp_tls_close(tls);

  tls = CTTP_NULL;
  cfg.abi_version = 0;
  CHECK_RESULT(cttp_tls_open(&tls, &cfg), CTTP_EINVAL);
  CHECK(tls == CTTP_NULL);

  cfg.abi_version = CTTP_ABI_VERSION + 1;
  CHECK_RESULT(cttp_tls_open(&tls, &cfg), CTTP_EINVAL);
  CHECK(tls == CTTP_NULL);
}

static void read_flight(cttp_socket from, char* out, size_t cap, size_t* len) {
  for (int i = 0; i < 100 && *len < cap; i++) {
    cttp_poll_fd fd = {.sock = from, .events = CTTP_POLL_READ};
    if (cttp_net_poll(&fd, 1, 50) <= 0) return;
    size_t got = 0;
    cttp_result r = cttp_net_recv(from, out + *len, cap - *len, &got);
    if (r == CTTP_NEED_MORE) continue;
    if (r != CTTP_OK || got == 0) return;
    *len += got;
  }
}

static bool accept_one(cttp_socket listener, cttp_socket* out) {
  for (int i = 0; i < 200; i++) {
    if (cttp_net_accept(listener, out) == CTTP_OK) return true;
    cttp_poll_fd fd = {.sock = listener, .events = CTTP_POLL_READ};
    (void)cttp_net_poll(&fd, 1, 10);
  }
  return false;
}

static bool first_flight(cttp_tls* ctx, cttp_str peer, char* out, size_t cap, size_t* len) {
  *len = 0;
  if (!cttp_net_init()) return false;
  cttp_socket listener = {.handle = -1};
  cttp_addr const addr = {.host = "127.0.0.1", .port = 0};
  if (cttp_net_listen(&listener, addr, 1) != CTTP_OK) return false;

  cttp_socket client = {.handle = -1};
  bool const dialed = sup_dial(&client, "127.0.0.1", cttp_net_port(listener));
  cttp_socket server = {.handle = -1};
  bool const accepted = dialed && accept_one(listener, &server);
  bool const wrapped = accepted && cttp_net_wrap(&client, ctx, peer) == CTTP_OK;
  if (wrapped) {
    bool want_write = false;
    (void)cttp_net_handshake(client, &want_write);
    read_flight(server, out, cap, len);
  }
  cttp_net_close(client);
  if (server.handle >= 0) cttp_net_close(server);
  cttp_net_close(listener);
  return *len > 0;
}

TEST(sni_off, "tls,net") {
  cttp_tls_attach();
  cttp_tls_config client_cfg = {
    .abi_version = CTTP_ABI_VERSION,
    .ca = pem_cert(),
    .role = CTTP_TLS_CLIENT,
  };
  cttp_tls* announced = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&announced, &client_cfg), CTTP_OK);
  client_cfg.omit_sni = true;
  cttp_tls* omitted = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&omitted, &client_cfg), CTTP_OK);
  if (announced && omitted) {
    char flight[4096];
    size_t len = 0;
    CHECK(first_flight(announced, CTTP_LIT("localhost"), flight, sizeof flight, &len));
    CHECK(sup_holds(flight, len, "localhost"));
    len = 0;
    CHECK(first_flight(omitted, CTTP_LIT("localhost"), flight, sizeof flight, &len));
    CHECK(!sup_holds(flight, len, "localhost"));
  }
  cttp_tls_close(announced);
  cttp_tls_close(omitted);

  cttp_tls_config server_cfg = {
    .abi_version = CTTP_ABI_VERSION,
    .cert = pem_cert(),
    .key = pem_key(),
    .alpn = (cttp_str[]){CTTP_LIT("http/1.1")},
    .alpn_count = 1,
    .omit_sni = true,
  };
  cttp_tls* server_tls = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&server_tls, &server_cfg), CTTP_OK);
  cttp_tls_config verified = {
    .abi_version = CTTP_ABI_VERSION,
    .ca = pem_cert(),
    .role = CTTP_TLS_CLIENT,
    .alpn = (cttp_str[]){CTTP_LIT("http/1.1")},
    .alpn_count = 1,
    .omit_sni = true,
  };
  cttp_tls* verified_ctx = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&verified_ctx, &verified), CTTP_OK);

  struct app app;
  memset(&app, 0, sizeof app);
  cttp_server* srv = server_tls ? start(server_tls, &app) : CTTP_NULL;
  CHECK(srv != CTTP_NULL);
  if (srv && verified_ctx) {
    cttp_socket good = {.handle = -1};
    cttp_str proto = CTTP_NIL;
    CHECK(client_tls(srv, &good, verified_ctx, CTTP_LIT("localhost"), &proto));
    CHECK_STR(proto, "http/1.1");
    cttp_net_close(good);

    cttp_socket wrong = {.handle = -1};
    CHECK(!client_tls(srv, &wrong, verified_ctx, CTTP_LIT("nope.example"), CTTP_NULL));
    cttp_net_close(wrong);
  }
  if (srv) cttp_server_close(srv);
  cttp_tls_close(verified_ctx);
  cttp_tls_close(server_tls);

  cttp_tls_config other_cfg = {
    .abi_version = CTTP_ABI_VERSION,
    .cert = pem_other(),
    .key = pem_other_key(),
    .alpn = (cttp_str[]){CTTP_LIT("http/1.1")},
    .alpn_count = 1,
  };
  cttp_tls* other_tls = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&other_tls, &other_cfg), CTTP_OK);
  cttp_tls_config trusting = {
    .abi_version = CTTP_ABI_VERSION,
    .ca = pem_other(),
    .role = CTTP_TLS_CLIENT,
    .alpn = (cttp_str[]){CTTP_LIT("http/1.1")},
    .alpn_count = 1,
    .omit_sni = true,
  };
  cttp_tls* trusting_ctx = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&trusting_ctx, &trusting), CTTP_OK);
  memset(&app, 0, sizeof app);
  cttp_server* other_srv = other_tls ? start(other_tls, &app) : CTTP_NULL;
  CHECK(other_srv != CTTP_NULL);
  if (other_srv && trusting_ctx) {
    cttp_socket other = {.handle = -1};
    CHECK(!client_tls(other_srv, &other, trusting_ctx, CTTP_LIT("localhost"), CTTP_NULL));
    cttp_net_close(other);
  }
  if (other_srv) cttp_server_close(other_srv);
  cttp_tls_close(trusting_ctx);
  cttp_tls_close(other_tls);
}

static void suite_teardown(void) {
  if (g_client_ctx) SSL_CTX_free(g_client_ctx);
}

SETUP(suite_setup)
TEARDOWN(suite_teardown)
