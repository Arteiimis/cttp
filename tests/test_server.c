#include "harness.h"

#include <stdio.h>
#include <string.h>

#include "../src/h2/cttp_h2_internal.h"
#include "cttp/cttp_h2.h"
#include "cttp/cttp_net.h"
#include "cttp/cttp_server.h"

SUITE("server")

static char g_big[4096];

enum {
  HUGE_BODY = 1024 * 1024
};

static char g_huge[HUGE_BODY];

/* position dependent */
static unsigned char huge_byte(size_t i) {
  return (unsigned char)((i * 2654435761ull) >> 24);
}

static bool huge_pattern_ok(size_t at, char const* data, size_t len) {
  for (size_t i = 0; i < len; i++) {
    if ((unsigned char)data[i] != huge_byte(at + i)) return false;
  }
  return true;
}

struct app {
  size_t body_bytes;
  char body[512];
  char const* alias_target;
  char const* alias_body;
  size_t alias_len;
  int finishes;
  bool answered_after_finish;
};

static struct app g_app;

static void app_open(void* user, cttp_conn* c) {
  (void)user;
  (void)c;
}

static bool reply(cttp_stream* s, unsigned status, cttp_str type, cttp_str body, unsigned flags) {
  cttp_reply r = {
    .head = {.status = status, .content_type = type},
    .body = body,
    .flags = flags,
  };
  return cttp_stream_reply(s, &r);
}

/* A generated body: the handler owns the bytes as long as the connection needs
   them, and never learns how much of it is in flight. */
enum {
  STREAM_BODY = 40000
};

static size_t g_stream_left;

static size_t stream_read(void* ctx, char* dst, size_t cap) {
  (void)ctx;
  size_t n = g_stream_left < cap ? g_stream_left : cap;
  memset(dst, 's', n);
  g_stream_left -= n;
  return n;
}

static void app_request(void* user, cttp_stream* s) {
  struct app* app = user;
  cttp_req const* req = cttp_stream_req(s);
  app->body_bytes = 0;
  app->alias_target = req->target.data;
  app->alias_body = CTTP_NULL;
  app->alias_len = 0;
  if (cttp_eq(req->path, CTTP_LIT("/alias"))) return;

  if (cttp_eq(req->path, CTTP_LIT("/text"))) {
    (void)reply(s, 200, CTTP_LIT("text/plain"), CTTP_LIT("hello"), 0);
    return;
  }
  if (cttp_eq(req->path, CTTP_LIT("/text-copy"))) {
    /* a stack buffer: the copy form has to own the bytes before it returns */
    char scratch[32];
    int n = snprintf(scratch, sizeof scratch, "copied %d", 42);
    (void)reply(
      s,
      200,
      CTTP_LIT("text/plain"),
      (cttp_str){scratch, n > 0 ? (size_t)n : 0},
      CTTP_R_COPY
    );
    return;
  }
  if (cttp_eq(req->path, CTTP_LIT("/extra"))) {
    cttp_header extra[] = {
      {CTTP_LIT("Set-Cookie"), CTTP_LIT("a=1")},
      {CTTP_LIT("X-Test"), CTTP_LIT("yes")},
    };
    cttp_reply r = {
      .head =
        {.status = 200,
         .content_type = CTTP_LIT("text/plain"),
         .fields = extra,
         .field_count = sizeof extra / sizeof extra[0]},
      .body = CTTP_LIT("ok"),
    };
    (void)cttp_stream_reply(s, &r);
    return;
  }
  if (cttp_eq(req->path, CTTP_LIT("/big"))) {
    (void)reply(s, 200, CTTP_LIT("text/plain"), (cttp_str){g_big, sizeof g_big}, 0);
    return;
  }
  if (cttp_eq(req->path, CTTP_LIT("/huge"))) {
    (void)reply(s, 200, CTTP_LIT("application/octet-stream"), (cttp_str){g_huge, sizeof g_huge}, 0);
    return;
  }
  if (cttp_eq(req->path, CTTP_LIT("/stream"))) {
    g_stream_left = STREAM_BODY;
    cttp_reply r = {
      .head =
        {.status = 200, .content_type = CTTP_LIT("application/octet-stream"), .len = CTTP_LEN_NONE},
      .source = {.ctx = CTTP_NULL, .read = stream_read},
    };
    (void)cttp_stream_reply(s, &r);
    return;
  }
  if (cttp_eq(req->path, CTTP_LIT("/echo"))) return;    /* answered on the last span */
  if (cttp_eq(req->path, CTTP_LIT("/nothing"))) return; /* answered by nobody */
  (void)reply(s, 404, CTTP_LIT("text/plain"), CTTP_LIT("not found"), 0);
}

/* finished: a second answer must be refused */
static void app_finish(void* user, cttp_stream* s) {
  struct app* app = user;
  app->finishes++;
  app->answered_after_finish =
    reply(s, 200, CTTP_NIL, CTTP_LIT("late"), 0) || app->answered_after_finish;
}

static void app_body(void* user, cttp_stream* s, cttp_str span, bool last) {
  struct app* app = user;
  if (span.len > 0) {
    app->alias_body = span.data;
    app->alias_len = span.len;
    if (app->body_bytes + span.len <= sizeof app->body) {
      memcpy(app->body + app->body_bytes, span.data, span.len);
    }
    app->body_bytes += span.len;
  }
  if (!last) return;

  cttp_req const* req = cttp_stream_req(s);
  if (cttp_eq(req->path, CTTP_LIT("/alias"))) {
    (void)reply(s, 200, CTTP_LIT("text/plain"), CTTP_LIT("aliased"), 0);
    return;
  }
  if (!cttp_eq(req->path, CTTP_LIT("/echo"))) return;
  size_t len = app->body_bytes < sizeof app->body ? app->body_bytes : sizeof app->body;
  (void)reply(s, 200, CTTP_LIT("text/plain"), (cttp_str){app->body, len}, 0);
}
struct client {
  cttp_socket sock;
  char buf[16384];
  size_t len;
};

struct reply {
  unsigned status;
  bool has_date;
  bool has_cookie;
  bool has_xtest;
  bool keep_alive;
  size_t content_length;
  size_t body_len;
  char body[4096];
};

static cttp_server_config test_cfg(void) {
  return (cttp_server_config){
    .addr = {.host = "127.0.0.1", .port = 0},
    .max_conns = 4,
    .max_body = 2048,
    .idle_ms = 300,
    .read_ms = 300,
  };
}

static cttp_server* start_server(cttp_server_config cfg) {
  cfg.handler = (cttp_handler){
    .user = &g_app,
    .on_open = app_open,
    .on_request = app_request,
    .on_body = app_body,
    .on_finish = app_finish,
  };
  cttp_server* srv = CTTP_NULL;
  if (cttp_server_open(&srv, &cfg) != CTTP_OK) return CTTP_NULL;
  return srv;
}
static bool client_open(cttp_server* srv, struct client* cl) {
  memset(cl, 0, sizeof *cl);
  cl->sock.handle = -1;
  return cttp_net_connect(&cl->sock, (cttp_addr){"127.0.0.1", cttp_server_port(srv)}) == CTTP_OK;
}

static bool client_write(cttp_server* srv, struct client* cl, char const* data, size_t len) {
  int64_t deadline = cttp_net_ms() + 5000;
  size_t sent = 0;
  while (sent < len) {
    cttp_str part = {.data = data + sent, .len = len - sent};
    size_t n = 0;
    cttp_result r = cttp_net_send(cl->sock, &part, 1, &n);
    if (r == CTTP_OK) {
      sent += n;
      continue;
    }
    if (r != CTTP_NEED_MORE) return false;
    if (cttp_net_ms() > deadline) return false;
    (void)cttp_server_poll(srv, 5);
  }
  return true;
}

#define SEND(srv, cl, lit) client_write(srv, cl, lit, sizeof lit - 1)

/* no_body is for HEAD */
static bool client_next_ex(cttp_server* srv, struct client* cl, struct reply* out, bool no_body) {
  int64_t deadline = cttp_net_ms() + 5000;
  for (;;) {
    if (cl->len > 0) {
      cttp_header fields[32];
      cttp_res res;
      res.fields = fields;
      res.field_cap = 32;
      size_t head_len = 0;
      if (cttp_res_parse(&res, cl->buf, cl->len) == CTTP_OK) {
        head_len = res.head_len;
        bool framed = cttp_status_body(res.status) && !no_body;
        size_t body_len = framed && res.body.kind == CTTP_BODY_LENGTH ? (size_t)res.body.len : 0;
        size_t need = head_len + body_len;
        if (cl->len >= need) {
          out->status = res.status;
          out->keep_alive = (res.flags & CTTP_F_KEEP_ALIVE);
          out->content_length = 0;
          size_t cursor = 0;
          cttp_str value;
          out->has_date =
            cttp_field_next(fields, res.field_count, CTTP_LIT("date"), &cursor, &value);
          if (
            cttp_field_next(fields, res.field_count, CTTP_LIT("content-length"), &cursor, &value)
          ) {
            uint64_t n = 0;
            if (cttp_u64(value, &n) == CTTP_OK) out->content_length = (size_t)n;
          }
          cursor = 0;
          out->has_cookie =
            cttp_field_next(fields, res.field_count, CTTP_LIT("set-cookie"), &cursor, &value);
          cursor = 0;
          out->has_xtest =
            cttp_field_next(fields, res.field_count, CTTP_LIT("x-test"), &cursor, &value);
          out->body_len = body_len < sizeof out->body ? body_len : sizeof out->body;
          if (out->body_len > 0) memcpy(out->body, cl->buf + head_len, out->body_len);
          size_t left = cl->len - need;
          if (left > 0) memmove(cl->buf, cl->buf + need, left);
          cl->len = left;
          return true;
        }
      }
    }
    if (cttp_net_ms() > deadline) return false;
    size_t got = 0;
    cttp_result r = cttp_net_recv(cl->sock, cl->buf + cl->len, sizeof cl->buf - cl->len, &got);
    if (r == CTTP_OK) {
      cl->len += got;
      continue;
    }
    if (r != CTTP_NEED_MORE) return false;
    if (!cttp_server_poll(srv, 5)) return false;
  }
}

static bool client_next(cttp_server* srv, struct client* cl, struct reply* out) {
  return client_next_ex(srv, cl, out, false);
}

TEST(get, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /text HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200);
  CHECK(r.has_date);
  CHECK(r.keep_alive);
  CHECK(r.content_length == 5);
  CHECK(r.body_len == 5 && memcmp(r.body, "hello", 5) == 0);
  CHECK(cttp_server_conns(srv) == 1);

  CHECK(SEND(srv, &cl, "GET /text-copy HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200);
  CHECK(r.content_length == 9);
  CHECK(r.body_len == 9 && memcmp(r.body, "copied 42", 9) == 0);
  CHECK(r.keep_alive);

  cttp_net_close(cl.sock);
  cttp_server_close(srv);
}

TEST(finish_and_extra, "server,net") {
  memset(&g_app, 0, sizeof g_app);
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /extra HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200);
  CHECK(r.has_cookie);
  CHECK(r.has_xtest);
  CHECK(r.body_len == 2 && memcmp(r.body, "ok", 2) == 0);
  CHECK(g_app.finishes == 1);
  CHECK(!g_app.answered_after_finish);

  CHECK(SEND(srv, &cl, "GET /text HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200 && !r.has_cookie);
  CHECK(g_app.finishes == 2);

  cttp_net_close(cl.sock);
  cttp_server_close(srv);
}

TEST(keep_alive, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /text HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200 && r.keep_alive);
  CHECK(SEND(srv, &cl, "GET /text HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200 && r.keep_alive);

  cttp_net_close(cl.sock);
  cttp_server_close(srv);
}

TEST(pipelined, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  CHECK(
    SEND(srv, &cl, "GET /text HTTP/1.1\r\nHost: h\r\n\r\nGET /big HTTP/1.1\r\nHost: h\r\n\r\n")
  );
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200 && r.body_len == 5);
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200 && r.content_length == sizeof g_big);
  CHECK(r.body_len == sizeof g_big && memcmp(r.body, g_big, 16) == 0);

  cttp_net_close(cl.sock);
  cttp_server_close(srv);
}

TEST(post_body, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  CHECK(SEND(srv, &cl, "POST /echo HTTP/1.1\r\nHost: h\r\nContent-Length: 5\r\n\r\nhello"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200);
  CHECK(r.body_len == 5 && memcmp(r.body, "hello", 5) == 0);
  CHECK(g_app.body_bytes == 5);

  cttp_net_close(cl.sock);
  cttp_server_close(srv);
}

TEST(chunked_body, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  CHECK(SEND(
    srv,
    &cl,
    "POST /echo HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: chunked\r\n\r\n"
    "3\r\nabc\r\n2\r\nde\r\n0\r\n\r\n"
  ));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200);
  CHECK(r.body_len == 5 && memcmp(r.body, "abcde", 5) == 0);

  cttp_net_close(cl.sock);
  cttp_server_close(srv);
}

TEST(continue, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  CHECK(SEND(
    srv,
    &cl,
    "POST /echo HTTP/1.1\r\nHost: h\r\nContent-Length: 5\r\nExpect: 100-continue\r\n\r\n"
  ));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 100);
  CHECK(SEND(srv, &cl, "hello"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200);
  CHECK(r.body_len == 5 && memcmp(r.body, "hello", 5) == 0);

  cttp_net_close(cl.sock);
  cttp_server_close(srv);
}

TEST(head_request, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  CHECK(SEND(srv, &cl, "HEAD /text HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next_ex(srv, &cl, &r, true));
  CHECK(r.status == 200);
  CHECK(r.content_length == 5);
  CHECK(r.body_len == 0);
  CHECK(r.keep_alive);

  /* the connection is still in sync: no body bytes were sent */
  CHECK(SEND(srv, &cl, "GET /text HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200 && r.body_len == 5);

  cttp_net_close(cl.sock);
  cttp_server_close(srv);
}

/* A generated body larger than the output buffer: chunked on h1, streamed over
   as many poll iterations as it takes, in constant memory. */
TEST(stream_source, "server,net,slow") {
  cttp_server_config cfg = test_cfg();
  cfg.read_ms = 5000;
  cfg.idle_ms = 5000;
  cttp_server* srv = start_server(cfg);
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  struct client cl;
  CHECK(client_open(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /stream HTTP/1.1\r\nHost: h\r\n\r\n"));

  static char got[65536];
  size_t len = 0;
  bool finished = false;
  int64_t deadline = cttp_net_ms() + 10000;
  while (!finished && cttp_net_ms() < deadline) {
    size_t want = sizeof got - len;
    if (want == 0) break;
    size_t n = 0;
    cttp_result r = cttp_net_recv(cl.sock, got + len, want, &n);
    if (r == CTTP_OK) {
      len += n;
      /* the body ends with the last chunk */
      if (len >= 5 && memcmp(got + len - 5, "0\r\n\r\n", 5) == 0) finished = true;
      continue;
    }
    if (r != CTTP_NEED_MORE) break;
    if (!cttp_server_poll(srv, 5)) break;
  }
  CHECK(finished);

  cttp_header fields[16];
  cttp_res res;
  res.fields = fields;
  res.field_cap = 16;
  CHECK_RESULT(cttp_res_parse(&res, got, len), CTTP_OK);
  CHECK(res.status == 200);
  CHECK(res.body.kind == CTTP_BODY_CHUNKED);
  CHECK(res.body.len == 0); /* no declared length */

  cttp_body_decoder dec;
  cttp_body_init(&dec, &res.body);
  size_t at = res.head_len;
  size_t total = 0;
  bool pattern_ok = true;
  for (;;) {
    cttp_str span;
    size_t used = 0;
    cttp_result r = cttp_body_next(&dec, got + at, len - at, &used, &span);
    at += used;
    if (r == CTTP_OK) {
      for (size_t i = 0; i < span.len; i++) {
        if (span.data[i] != 's') pattern_ok = false;
      }
      total += span.len;
      continue;
    }
    if (r == CTTP_NEED_MORE) break;
    if (r == CTTP_EDONE) break;
    break;
  }
  CHECK(total == STREAM_BODY);
  CHECK(pattern_ok);

  /* the connection is still usable afterwards */
  struct reply r;
  CHECK(SEND(srv, &cl, "GET /text HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200 && r.body_len == 5);

  cttp_net_close(cl.sock);
  cttp_server_close(srv);
}
TEST(not_found, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /nope HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 404);

  cttp_net_close(cl.sock);
  cttp_server_close(srv);
}

/* a copy would break this offset */
TEST(body_aliases_buffer, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  char const* prefix = "POST /alias HTTP/1.1\r\nHost: h\r\nContent-Length: 5\r\n\r\n";
  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  CHECK(client_write(srv, &cl, prefix, strlen(prefix)));
  CHECK(SEND(srv, &cl, "hello"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200);
  CHECK(g_app.alias_len == 5);
  CHECK(g_app.alias_body != CTTP_NULL);
  CHECK(g_app.alias_body == g_app.alias_target + (strlen(prefix) - strlen("POST ")));

  cttp_net_close(cl.sock);
  cttp_server_close(srv);
}

TEST(no_response_is_500, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /nothing HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 500);

  cttp_net_close(cl.sock);
  cttp_server_close(srv);
}

TEST(missing_host, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /text HTTP/1.1\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 400);
  CHECK(!r.keep_alive);

  cttp_net_close(cl.sock);
  cttp_server_close(srv);
}

TEST(http10, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /text HTTP/1.0\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200);
  CHECK(!r.keep_alive);
  CHECK(r.body_len == 5);

  cttp_net_close(cl.sock);
  cttp_server_close(srv);
}

TEST(bad_version, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /text HTTP/2.0\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 505);

  cttp_net_close(cl.sock);
  cttp_server_close(srv);
}

TEST(oversized_head, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  char big[20000];
  size_t n = 0;
  int prefix = snprintf(big, sizeof big, "GET /text HTTP/1.1\r\nHost: h\r\nX-Pad: ");
  CHECK(prefix > 0);
  n = (size_t)prefix;
  while (n < sizeof big - 4) big[n++] = 'p';
  big[n++] = '\r';
  big[n++] = '\n';
  big[n++] = '\r';
  big[n++] = '\n';

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  (void)client_write(srv, &cl, big, n); /* the server may close before the tail lands */
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 431);

  cttp_net_close(cl.sock);
  cttp_server_close(srv);
}

TEST(body_limit, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  char big[4096];
  memset(big, 'b', sizeof big);
  char head[128];
  int head_len = snprintf(
    head,
    sizeof head,
    "POST /echo HTTP/1.1\r\nHost: h\r\nContent-Length: %d\r\n\r\n",
    (int)sizeof big
  );
  CHECK(head_len > 0);

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  CHECK(client_write(srv, &cl, head, (size_t)head_len));
  (void)client_write(srv, &cl, big, sizeof big);
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 413);

  cttp_net_close(cl.sock);
  cttp_server_close(srv);
}

TEST(unsupported_coding, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  CHECK(SEND(
    srv,
    &cl,
    "POST /echo HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: gzip, chunked\r\n\r\n0\r\n\r\n"
  ));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 501);

  cttp_net_close(cl.sock);
  cttp_server_close(srv);
}

/* 256 KiB does not fit a socket buffer, so the send goes partial */
TEST(slow_reader, "server,net,slow") {
  cttp_server_config cfg = test_cfg();
  cfg.read_ms = 5000;
  cfg.idle_ms = 5000;
  cttp_server* srv = start_server(cfg);
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  struct client cl;
  CHECK(client_open(srv, &cl));
  char const req[] = "GET /huge HTTP/1.1\r\nHost: h\r\n\r\n";
  CHECK(client_write(srv, &cl, req, sizeof req - 1));

  int64_t stalled = cttp_net_ms() + 300;
  while (cttp_net_ms() < stalled) (void)cttp_server_poll(srv, 5);

  char head[1024];
  size_t head_len = 0;
  bool have_head = false;
  size_t body_got = 0;
  size_t content_length = 0;
  unsigned status = 0;
  bool pattern_ok = true;
  char scratch[8192];
  int64_t deadline = cttp_net_ms() + 5000;

  while ((!have_head || body_got < HUGE_BODY) && cttp_net_ms() < deadline) {
    size_t got = 0;
    cttp_result r = cttp_net_recv(cl.sock, scratch, sizeof scratch, &got);
    if (r == CTTP_NEED_MORE) {
      (void)cttp_server_poll(srv, 2);
      continue;
    }
    if (r != CTTP_OK) break;

    char const* data = scratch;
    size_t len = got;
    if (!have_head) {
      size_t room = sizeof head - head_len;
      size_t take = len < room ? len : room;
      memcpy(head + head_len, data, take);
      head_len += take;
      data += take;
      len -= take;

      cttp_header fields[16];
      cttp_res res;
      res.fields = fields;
      res.field_cap = 16;
      if (cttp_res_parse(&res, head, head_len) != CTTP_OK) continue;
      size_t hl = res.head_len;
      status = res.status;
      content_length = res.body.kind == CTTP_BODY_LENGTH ? (size_t)res.body.len : 0;
      have_head = true;

      size_t already = head_len - hl;
      if (!huge_pattern_ok(0, head + hl, already)) pattern_ok = false;
      body_got += already;
    }
    size_t use = len;
    if (use > HUGE_BODY - body_got) use = HUGE_BODY - body_got;
    if (!huge_pattern_ok(body_got, data, use)) pattern_ok = false;
    body_got += use;
  }

  CHECK(have_head);
  CHECK(status == 200);
  CHECK(content_length == HUGE_BODY);
  CHECK(body_got == HUGE_BODY);
  CHECK(pattern_ok);

  /* nothing queued past the last byte */
  size_t extra = 0;
  cttp_result tail = cttp_net_recv(cl.sock, scratch, sizeof scratch, &extra);
  CHECK(tail == CTTP_NEED_MORE && extra == 0);

  CHECK(cttp_server_stats(srv).sends < 200);

  struct reply r;
  CHECK(SEND(srv, &cl, "GET /text HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next_ex(srv, &cl, &r, false));
  CHECK(r.status == 200 && r.body_len == 5 && memcmp(r.body, "hello", 5) == 0);

  cttp_net_close(cl.sock);
  cttp_server_close(srv);
}

TEST(idle_timeout, "server,net,slow") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  for (int i = 0; i < 100; i++) (void)cttp_server_poll(srv, 10);
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 408);

  cttp_net_close(cl.sock);
  cttp_server_close(srv);
}

TEST(busy, "server,net") {
  cttp_server_config cfg = test_cfg();
  cfg.max_conns = 1;
  cttp_server* srv = start_server(cfg);
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  struct client a;
  struct client b;
  struct reply r;
  CHECK(client_open(srv, &a));
  (void)cttp_server_poll(srv, 20); /* accept a, so the only slot is taken */
  CHECK(client_open(srv, &b));
  CHECK(client_next(srv, &b, &r));
  CHECK(r.status == 503);

  cttp_net_close(a.sock);
  cttp_net_close(b.sock);
  cttp_server_close(srv);
}

static char g_h2_payload[16384];
static char g_h2_arena[4096];
static char g_h2_table[4096];
static cttp_h2_hpack g_h2_hp;

struct h2_reply {
  unsigned status;
  size_t body_len;
  char body[4096];
  bool end;
};

static bool h2_frame(cttp_server* srv, struct client* cl, cttp_h2_frame* f) {
  int64_t deadline = cttp_net_ms() + 5000;
  for (;;) {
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
    if (cttp_net_ms() > deadline) return false;
    size_t got = 0;
    cttp_result r = cttp_net_recv(cl->sock, cl->buf + cl->len, sizeof cl->buf - cl->len, &got);
    if (r == CTTP_OK) {
      cl->len += got;
      continue;
    }
    if (r != CTTP_NEED_MORE) return false;
    if (!cttp_server_poll(srv, 5)) return false;
  }
}

static bool h2_write_frame(
  cttp_server* srv,
  struct client* cl,
  unsigned char type,
  unsigned char flags,
  uint32_t stream_id,
  char const* payload,
  size_t len
) {
  char out[512];
  cttp_writer w;
  cttp_writer_init(&w, out, sizeof out);
  cttp_h2_frame f = {.type = type, .flags = flags, .stream_id = stream_id};
  if (!cttp_h2_frame_reserve(&w, &f)) return false;
  if (len > 0 && !cttp_put(&w, payload, len)) return false;
  if (!cttp_h2_frame_commit(&w, &f)) return false;
  return client_write(srv, cl, out, cttp_writer_len(&w));
}

static bool h2_open(cttp_server* srv, struct client* cl) {
  if (!client_open(srv, cl)) return false;
  cttp_h2_hpack_init(&g_h2_hp, g_h2_table, sizeof g_h2_table);
  char preface[32];
  memcpy(preface, "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n", 24);
  if (!client_write(srv, cl, preface, 24)) return false;
  return h2_write_frame(srv, cl, CTTP_H2_SETTINGS, 0, 0, CTTP_NULL, 0);
}

static bool
h2_reply(cttp_server* srv, struct client* cl, uint32_t want_stream, struct h2_reply* out) {
  memset(out, 0, sizeof *out);
  for (;;) {
    cttp_h2_frame f;
    if (!h2_frame(srv, cl, &f)) return false;
    if (f.type == CTTP_H2_SETTINGS) {
      if ((f.flags & CTTP_H2_FLAG_ACK) == 0) {
        if (!h2_write_frame(srv, cl, CTTP_H2_SETTINGS, CTTP_H2_FLAG_ACK, 0, CTTP_NULL, 0))
          return false;
      }
      continue;
    }
    if (f.stream_id != want_stream) continue; /* another stream, or a control frame */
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
      if (cttp_h2_hpack_get(&ctx) != CTTP_OK) return false;
      size_t count = ctx.field_count;
      for (size_t i = 0; i < count; i++) {
        uint64_t status = 0;
        if (!cttp_eq(fields[i].name, CTTP_LIT(":status"))) continue;
        if (cttp_u64(fields[i].value, &status) == CTTP_OK) out->status = (unsigned)status;
      }
    } else if (f.type == CTTP_H2_DATA) {
      if (out->body_len + f.length > sizeof out->body) return false;
      memcpy(out->body + out->body_len, f.payload, f.length);
      out->body_len += f.length;
    } else if (f.type == CTTP_H2_RST_STREAM || f.type == CTTP_H2_GOAWAY) {
      return false;
    }
    if ((f.flags & CTTP_H2_FLAG_END_STREAM) != 0) {
      out->end = true;
      return true;
    }
  }
}

static size_t h2_request_block(
  char* out,
  size_t cap,
  char const* method,
  char const* path,
  char const* content_length
) {
  cttp_writer w;
  cttp_writer_init(&w, out, cap);
  if (!h2_encode_field(&w, CTTP_LIT(":method"), (cttp_str){method, strlen(method)})) { return 0; }
  if (!h2_encode_field(&w, CTTP_LIT(":scheme"), CTTP_LIT("http"))) return 0;
  if (!h2_encode_field(&w, CTTP_LIT(":path"), (cttp_str){path, strlen(path)})) return 0;
  if (!h2_encode_field(&w, CTTP_LIT(":authority"), CTTP_LIT("h"))) return 0;
  if (content_length) {
    if (!h2_encode_field(
          &w,
          CTTP_LIT("content-length"),
          (cttp_str){content_length, strlen(content_length)}
        )) {
      return 0;
    }
  }
  return cttp_writer_len(&w);
}

TEST(http2, "server,net,slow") {
  cttp_server_config cfg = test_cfg();
  cfg.http2 = true;
  cttp_server* srv = start_server(cfg);
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  struct client cl;
  CHECK(h2_open(srv, &cl));
  /* let the server accept before counting */
  CHECK(cttp_server_poll(srv, 20));
  CHECK(cttp_server_conns(srv) == 1);

  char block[256];
  size_t block_len = h2_request_block(block, sizeof block, "GET", "/text", CTTP_NULL);
  CHECK(block_len > 0);
  CHECK(h2_write_frame(
    srv,
    &cl,
    CTTP_H2_HEADERS,
    (unsigned char)(CTTP_H2_FLAG_END_HEADERS | CTTP_H2_FLAG_END_STREAM),
    1,
    block,
    block_len
  ));
  block_len = h2_request_block(block, sizeof block, "GET", "/big", CTTP_NULL);
  CHECK(block_len > 0);
  CHECK(h2_write_frame(
    srv,
    &cl,
    CTTP_H2_HEADERS,
    (unsigned char)(CTTP_H2_FLAG_END_HEADERS | CTTP_H2_FLAG_END_STREAM),
    3,
    block,
    block_len
  ));

  struct h2_reply r;
  CHECK(h2_reply(srv, &cl, 1, &r));
  CHECK(r.status == 200);
  CHECK(r.end);
  CHECK(r.body_len == 5 && memcmp(r.body, "hello", 5) == 0);

  CHECK(h2_reply(srv, &cl, 3, &r));
  CHECK(r.status == 200);
  CHECK(r.body_len == sizeof g_big);

  block_len = h2_request_block(block, sizeof block, "POST", "/echo", "5");
  CHECK(block_len > 0);
  CHECK(h2_write_frame(srv, &cl, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 5, block, block_len));
  CHECK(h2_write_frame(srv, &cl, CTTP_H2_DATA, CTTP_H2_FLAG_END_STREAM, 5, "hello", 5));
  CHECK(h2_reply(srv, &cl, 5, &r));
  CHECK(r.status == 200);
  CHECK(r.body_len == 5 && memcmp(r.body, "hello", 5) == 0);

  block_len = h2_request_block(block, sizeof block, "GET", "/nope", CTTP_NULL);
  CHECK(block_len > 0);
  CHECK(h2_write_frame(
    srv,
    &cl,
    CTTP_H2_HEADERS,
    (unsigned char)(CTTP_H2_FLAG_END_HEADERS | CTTP_H2_FLAG_END_STREAM),
    7,
    block,
    block_len
  ));
  CHECK(h2_reply(srv, &cl, 7, &r));
  CHECK(r.status == 404);

  /* the regression this API exists for: a generated body on h2 */
  block_len = h2_request_block(block, sizeof block, "GET", "/text-copy", CTTP_NULL);
  CHECK(block_len > 0);
  CHECK(h2_write_frame(
    srv,
    &cl,
    CTTP_H2_HEADERS,
    (unsigned char)(CTTP_H2_FLAG_END_HEADERS | CTTP_H2_FLAG_END_STREAM),
    9,
    block,
    block_len
  ));
  CHECK(h2_reply(srv, &cl, 9, &r));
  CHECK(r.status == 200);
  CHECK(r.end);
  CHECK(r.body_len == 9 && memcmp(r.body, "copied 42", 9) == 0);

  /* a handler that sets a capitalised field name must not need an h2 branch */
  block_len = h2_request_block(block, sizeof block, "GET", "/extra", CTTP_NULL);
  CHECK(block_len > 0);
  CHECK(h2_write_frame(
    srv,
    &cl,
    CTTP_H2_HEADERS,
    (unsigned char)(CTTP_H2_FLAG_END_HEADERS | CTTP_H2_FLAG_END_STREAM),
    11,
    block,
    block_len
  ));
  CHECK(h2_reply(srv, &cl, 11, &r));
  CHECK(r.status == 200);
  CHECK(r.end);
  CHECK(r.body_len == 2 && memcmp(r.body, "ok", 2) == 0);

  CHECK(cttp_server_conns(srv) == 1);

  cttp_net_close(cl.sock);
  cttp_server_close(srv);
}

static void suite_setup(void) {
  memset(g_big, 'x', sizeof g_big);
  for (size_t i = 0; i < HUGE_BODY; i++) g_huge[i] = (char)huge_byte(i);
}

SETUP(suite_setup)
