#include <openssl/ssl.h>
#include <stdio.h>
#include <string.h>

#include "cttp/cttp_h2.h"
#include "cttp/cttp_server.h"
#include "cttp/cttp_tls.h"
#include "harness.h"

/* The TLS layer is driven from the server side, so the client half of these
   tests is written directly against OpenSSL. That also keeps the library's
   public surface honest: it only ever offers what a server needs. */

struct app {
  char body[1024];
  size_t body_len;
};

static void app_request(void* user, struct cttp_stream* s) {
  struct app* a = user;
  struct cttp_request const* req = cttp_stream_request(s);
  a->body_len = 0;
  if (cttp_str_eq_cstr(req->path, "/text")) {
    CHECK(cttp_stream_respond(s, 200, CTTP_SLIT("text/plain"), CTTP_SLIT("hello")));
    return;
  }
  if (cttp_str_eq_cstr(req->path, "/echo")) return; /* answered in on_end */
  CHECK(cttp_stream_respond(s, 404, CTTP_SLIT("text/plain"), CTTP_SLIT("no")));
}

static void app_body(void* user, struct cttp_stream* s, struct cttp_str span) {
  (void)s;
  struct app* a = user;
  size_t room = sizeof a->body - a->body_len;
  size_t take = span.len < room ? span.len : room;
  if (take > 0) memcpy(a->body + a->body_len, span.data, take);
  a->body_len += take;
}

static void app_end(void* user, struct cttp_stream* s) {
  struct app* a = user;
  struct cttp_request const* req = cttp_stream_request(s);
  if (!cttp_str_eq_cstr(req->path, "/echo")) return;
  CHECK(
    cttp_stream_respond(s, 200, CTTP_SLIT("text/plain"), (struct cttp_str){a->body, a->body_len})
  );
}

struct client {
  struct cttp_socket sock;
  SSL* ssl;
  char buf[16384];
  size_t len;
};

static SSL_CTX* g_client_ctx;
static char g_h2_payload[16384];
static char g_h2_arena[4096];
static char g_h2_table[4096];
static struct cttp_h2_hpack g_h2_hp;

static bool client_open(struct cttp_server* srv, struct client* cl) {
  memset(cl, 0, sizeof *cl);
  cl->sock.handle = -1;
  return cttp_net_connect(&cl->sock, "127.0.0.1", cttp_server_port(srv)) == CTTP_OK;
}

/* One poll step while waiting for the socket, so the server keeps running. */
static bool pump(struct cttp_server* srv) {
  return cttp_server_poll(srv, 5);
}

static bool tls_start(struct cttp_server* srv, struct client* cl, char const* alpn) {
  cl->ssl = SSL_new(g_client_ctx);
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

static bool tls_send(struct cttp_server* srv, struct client* cl, char const* data, size_t len) {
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

/* Reads until `needle` shows up in the accumulated bytes. */
static bool tls_expect(struct cttp_server* srv, struct client* cl, char const* needle) {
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

static bool tls_h2_frame(struct cttp_server* srv, struct client* cl, struct cttp_h2_frame* f) {
  for (int i = 0; i < 4000; i++) {
    size_t used = 0;
    if (cl->len > 0) {
      enum cttp_result r =
        cttp_h2_frame_next(cl->buf, cl->len, CTTP_H2_MAX_FRAME_DEFAULT, f, &used);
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
    cl->ssl = nullptr;
  }
  if (cl->sock.handle >= 0) cttp_net_close(cl->sock);
}

static struct cttp_server* start(struct cttp_tls* tls, struct app* app) {
  struct cttp_server_handler handler = {
    .user = app,
    .on_request = app_request,
    .on_body = app_body,
    .on_end = app_end,
  };
  struct cttp_server_config cfg = {
    .host = "127.0.0.1",
    .port = 0,
    .max_conns = 4,
    .max_body = 2048,
    .idle_timeout_ms = 2000,
    .read_timeout_ms = 2000,
    .tls = tls,
    .http2 = true,
  };
  return cttp_server_create(&cfg, &handler);
}

static void test_tls_h1(void) {
  harness_case("tls_h1");
  struct cttp_tls* tls = cttp_tls_create(CTTP_TEST_CERT, CTTP_TEST_KEY, true);
  CHECK(tls != nullptr);
  if (!tls) return;

  struct app app;
  struct cttp_server* srv = start(tls, &app);
  CHECK(srv != nullptr);
  if (!srv) {
    cttp_tls_destroy(tls);
    return;
  }

  struct client cl;
  CHECK(client_open(srv, &cl));
  CHECK(tls_start(srv, &cl, "http/1.1"));
  unsigned char const* proto = nullptr;
  unsigned proto_len = 0;
  SSL_get0_alpn_selected(cl.ssl, &proto, &proto_len);
  CHECK(proto_len == 8 && memcmp(proto, "http/1.1", 8) == 0);

  char const* get = "GET /text HTTP/1.1\r\nHost: localhost\r\n\r\n";
  CHECK(tls_send(srv, &cl, get, strlen(get)));
  CHECK(tls_expect(srv, &cl, "HTTP/1.1 200"));
  CHECK(tls_expect(srv, &cl, "hello"));
  client_close(&cl);

  /* A plain TCP client on the TLS port must not take the server down. */
  struct client bad;
  CHECK(client_open(srv, &bad));
  char const* garbage = "GET / HTTP/1.1\r\nHost: x\r\n\r\n";
  size_t sent = 0;
  CHECK_RESULT(
    cttp_net_sendv(
      bad.sock,
      &(struct cttp_slice){.data = garbage, .len = strlen(garbage)},
      1,
      &sent
    ),
    CTTP_OK
  );
  for (int i = 0; i < 20; i++) CHECK(cttp_server_poll(srv, 2));
  cttp_net_close(bad.sock);

  struct client again;
  CHECK(client_open(srv, &again));
  CHECK(tls_start(srv, &again, "http/1.1"));
  CHECK(tls_send(srv, &again, get, strlen(get)));
  CHECK(tls_expect(srv, &again, "HTTP/1.1 200"));
  client_close(&again);

  cttp_server_destroy(srv);
  cttp_tls_destroy(tls);
}

static void test_tls_h2(void) {
  harness_case("tls_h2");
  struct cttp_tls* tls = cttp_tls_create(CTTP_TEST_CERT, CTTP_TEST_KEY, true);
  CHECK(tls != nullptr);
  if (!tls) return;

  struct app app;
  struct cttp_server* srv = start(tls, &app);
  CHECK(srv != nullptr);
  if (!srv) {
    cttp_tls_destroy(tls);
    return;
  }

  struct client cl;
  CHECK(client_open(srv, &cl));
  CHECK(tls_start(srv, &cl, "h2"));
  unsigned char const* proto = nullptr;
  unsigned proto_len = 0;
  SSL_get0_alpn_selected(cl.ssl, &proto, &proto_len);
  CHECK(proto_len == 2 && memcmp(proto, "h2", 2) == 0);

  cttp_h2_hpack_init(&g_h2_hp, g_h2_table, sizeof g_h2_table, 4096);
  char preface[64];
  memcpy(preface, "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n", 24);
  struct cttp_writer w;
  cttp_writer_init(&w, preface + 24, sizeof preface - 24);
  struct cttp_h2_frame_at at;
  CHECK(cttp_h2_frame_reserve(&w, &at, CTTP_H2_SETTINGS, 0, 0));
  CHECK(cttp_h2_frame_commit(&w, &at));
  size_t preface_len = 24 + cttp_writer_len(&w);
  CHECK(tls_send(srv, &cl, preface, preface_len));

  char block[256];
  struct cttp_writer bw;
  cttp_writer_init(&bw, block, sizeof block);
  CHECK(cttp_h2_hpack_field(&bw, CTTP_SLIT(":method"), CTTP_SLIT("GET")));
  CHECK(cttp_h2_hpack_field(&bw, CTTP_SLIT(":scheme"), CTTP_SLIT("https")));
  CHECK(cttp_h2_hpack_field(&bw, CTTP_SLIT(":path"), CTTP_SLIT("/text")));
  CHECK(cttp_h2_hpack_field(&bw, CTTP_SLIT(":authority"), CTTP_SLIT("localhost")));
  char frames[512];
  struct cttp_writer fw;
  cttp_writer_init(&fw, frames, sizeof frames);
  CHECK(cttp_h2_frame_reserve(
    &fw,
    &at,
    CTTP_H2_HEADERS,
    CTTP_H2_FLAG_END_HEADERS | CTTP_H2_FLAG_END_STREAM,
    1
  ));
  CHECK(cttp_write(&fw, block, cttp_writer_len(&bw)));
  CHECK(cttp_h2_frame_commit(&fw, &at));
  CHECK(tls_send(srv, &cl, frames, cttp_writer_len(&fw)));

  unsigned status = 0;
  char body[64];
  size_t body_len = 0;
  bool end = false;
  for (int i = 0; i < 40 && !end; i++) {
    struct cttp_h2_frame f;
    CHECK(tls_h2_frame(srv, &cl, &f));
    if (f.type == CTTP_H2_SETTINGS) {
      if ((f.flags & CTTP_H2_FLAG_ACK) != 0) continue;
      char ack[16];
      struct cttp_writer aw;
      cttp_writer_init(&aw, ack, sizeof ack);
      CHECK(cttp_h2_write_settings_ack(&aw));
      CHECK(tls_send(srv, &cl, ack, cttp_writer_len(&aw)));
      continue;
    }
    if (f.stream_id != 1) continue;
    if (f.type == CTTP_H2_HEADERS) {
      struct cttp_header fields[16];
      size_t count = 0;
      size_t arena_used = 0;
      CHECK_RESULT(
        cttp_h2_hpack_decode(
          &g_h2_hp,
          (struct cttp_str){.data = f.payload, .len = f.length},
          fields,
          16,
          &count,
          g_h2_arena,
          sizeof g_h2_arena,
          &arena_used
        ),
        CTTP_OK
      );
      for (size_t k = 0; k < count; k++) {
        uint64_t v = 0;
        if (!cttp_str_eq_cstr(fields[k].name, ":status")) continue;
        if (cttp_str_to_u64(fields[k].value, &v) == CTTP_OK) status = (unsigned)v;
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
  cttp_server_destroy(srv);
  cttp_tls_destroy(tls);
}

int main(void) {
  CHECK(cttp_tls_init());
  g_client_ctx = SSL_CTX_new(TLS_client_method());
  CHECK(g_client_ctx != nullptr);
  if (g_client_ctx) SSL_CTX_set_verify(g_client_ctx, SSL_VERIFY_NONE, nullptr);

  test_tls_h1();
  test_tls_h2();

  if (g_client_ctx) SSL_CTX_free(g_client_ctx);
  cttp_tls_shutdown();
  return harness_report();
}
