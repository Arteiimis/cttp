#include "harness.h"

#include <stdio.h>
#include <string.h>

#include "cttp/cttp_h2.h"
#include "cttp/cttp_net.h"
#include "cttp/cttp_server.h"

static char g_big[4096];

enum {
  HUGE_BODY = 1024 * 1024
};

static char g_huge[HUGE_BODY];

/* Position dependent, so a shifted or duplicated chunk cannot pass unnoticed. */
static unsigned char huge_byte(size_t i) {
  return (unsigned char)((i * 2654435761ull) >> 24);
}

static bool huge_pattern_ok(size_t at, char const* data, size_t len) {
  for (size_t i = 0; i < len; i++) {
    if ((unsigned char)data[i] != huge_byte(at + i)) return false;
  }
  return true;
}

/* ------------------------------------------------------------- the handler */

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

static void app_open(void* user, struct cttp_conn* c) {
  (void)user;
  (void)c;
}

static void app_request(void* user, struct cttp_stream* s) {
  struct app* app = user;
  struct cttp_request const* req = cttp_stream_request(s);
  app->body_bytes = 0;
  app->alias_target = req->target.data;
  app->alias_body = nullptr;
  app->alias_len = 0;
  if (cttp_str_eq_cstr(req->path, "/alias")) return;

  if (cttp_str_eq_cstr(req->path, "/text")) {
    (void)cttp_stream_respond(s, 200, CTTP_SLIT("text/plain"), CTTP_SLIT("hello"));
    return;
  }
  if (cttp_str_eq_cstr(req->path, "/extra")) {
    struct cttp_header extra[] = {
      {.name = CTTP_SLIT("Set-Cookie"), .value = CTTP_SLIT("a=1")},
      {.name = CTTP_SLIT("X-Test"), .value = CTTP_SLIT("yes")},
    };
    (void)cttp_stream_respond_fields(
      s,
      200,
      CTTP_SLIT("text/plain"),
      CTTP_SLIT("ok"),
      extra,
      sizeof extra / sizeof extra[0]
    );
    return;
  }
  if (cttp_str_eq_cstr(req->path, "/big")) {
    (void)cttp_stream_respond(
      s,
      200,
      CTTP_SLIT("text/plain"),
      (struct cttp_str){.data = g_big, .len = sizeof g_big}
    );
    return;
  }
  if (cttp_str_eq_cstr(req->path, "/huge")) {
    (void)cttp_stream_respond(
      s,
      200,
      CTTP_SLIT("application/octet-stream"),
      (struct cttp_str){.data = g_huge, .len = sizeof g_huge}
    );
    return;
  }
  if (cttp_str_eq_cstr(req->path, "/echo")) return;    /* answered in app_end */
  if (cttp_str_eq_cstr(req->path, "/nothing")) return; /* answered by nobody */
  if (cttp_str_eq_cstr(req->path, "/manual")) {
    struct cttp_writer* w = cttp_stream_writer(s);
    bool keep = req->keep_alive;
    if (
      cttp_write_status_line(w, 200)
      && cttp_write_field_lit(w, "X-Manual", CTTP_SLIT("yes"))
      && cttp_write_connection(w, keep)
      && cttp_write_content_length(w, 6)
      && cttp_write_end_of_head(w)
      && cttp_write_lit(w, "manual")
    ) {
      (void)cttp_stream_send(s, keep);
    }
    return;
  }
  (void)cttp_stream_respond(s, 404, CTTP_SLIT("text/plain"), CTTP_SLIT("not found"));
}

/* The exchange is over: the response is on the wire, so a second answer must be
   refused and a borrowed payload may be released here. */
static void app_finish(void* user, struct cttp_stream* s) {
  struct app* app = user;
  app->finishes++;
  app->answered_after_finish =
    cttp_stream_respond(s, 200, CTTP_STR_EMPTY, CTTP_SLIT("late")) || app->answered_after_finish;
}

static void app_body(void* user, struct cttp_stream* s, struct cttp_str chunk) {
  (void)s;
  struct app* app = user;
  app->alias_body = chunk.data;
  app->alias_len = chunk.len;
  if (app->body_bytes + chunk.len <= sizeof app->body) {
    memcpy(app->body + app->body_bytes, chunk.data, chunk.len);
  }
  app->body_bytes += chunk.len;
}

static void app_end(void* user, struct cttp_stream* s) {
  struct app* app = user;
  if (cttp_str_eq_cstr(cttp_stream_request(s)->path, "/alias")) {
    (void)cttp_stream_respond(s, 200, CTTP_SLIT("text/plain"), CTTP_SLIT("aliased"));
    return;
  }
  if (!cttp_str_eq_cstr(cttp_stream_request(s)->path, "/echo")) return;
  size_t len = app->body_bytes < sizeof app->body ? app->body_bytes : sizeof app->body;
  (void)cttp_stream_respond(
    s,
    200,
    CTTP_SLIT("text/plain"),
    (struct cttp_str){.data = app->body, .len = len}
  );
}

/* --------------------------------------------------------------- the client */

struct client {
  struct cttp_socket sock;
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

static struct cttp_server_config test_cfg(void) {
  return (struct cttp_server_config){
    .host = "127.0.0.1",
    .port = 0,
    .max_conns = 4,
    .max_body = 2048,
    .idle_timeout_ms = 300,
    .read_timeout_ms = 300,
  };
}

static struct cttp_server* start_server(struct cttp_server_config cfg) {
  struct cttp_server_handler handler = {
    .user = &g_app,
    .on_open = app_open,
    .on_request = app_request,
    .on_body = app_body,
    .on_end = app_end,
    .on_finish = app_finish,
  };
  return cttp_server_create(&cfg, &handler);
}

static bool client_open(struct cttp_server* srv, struct client* cl) {
  memset(cl, 0, sizeof *cl);
  cl->sock.handle = -1;
  return cttp_net_connect(&cl->sock, "127.0.0.1", cttp_server_port(srv)) == CTTP_OK;
}

static bool client_write(struct cttp_server* srv, struct client* cl, char const* data, size_t len) {
  int64_t deadline = cttp_net_monotonic_ms() + 5000;
  size_t sent = 0;
  while (sent < len) {
    struct cttp_slice part = {.data = data + sent, .len = len - sent};
    size_t n = 0;
    enum cttp_result r = cttp_net_sendv(cl->sock, &part, 1, &n);
    if (r == CTTP_OK) {
      sent += n;
      continue;
    }
    if (r != CTTP_NEED_MORE) return false;
    if (cttp_net_monotonic_ms() > deadline) return false;
    (void)cttp_server_poll(srv, 5);
  }
  return true;
}

#define SEND(srv, cl, lit) client_write(srv, cl, lit, sizeof lit - 1)

/* Reads one response; no_body is for HEAD, whose body never arrives. */
static bool
client_next_ex(struct cttp_server* srv, struct client* cl, struct reply* out, bool no_body) {
  int64_t deadline = cttp_net_monotonic_ms() + 5000;
  for (;;) {
    size_t head_len = 0;
    if (cl->len > 0 && cttp_head_scan(cl->buf, cl->len, &head_len) == CTTP_OK) {
      struct cttp_header fields[32];
      struct cttp_response res;
      if (cttp_response_parse(cl->buf, cl->len, &res, fields, 32) == CTTP_OK) {
        bool framed = cttp_status_has_body(res.status) && !no_body;
        size_t body_len = framed && res.body.kind == CTTP_BODY_LENGTH ? (size_t)res.body.length : 0;
        size_t need = head_len + body_len;
        if (cl->len >= need) {
          out->status = res.status;
          out->keep_alive = res.keep_alive;
          out->content_length = 0;
          size_t cursor = 0;
          struct cttp_str value;
          out->has_date =
            cttp_header_next(fields, res.header_count, CTTP_SLIT("date"), &cursor, &value);
          if (
            cttp_header_next(fields, res.header_count, CTTP_SLIT("content-length"), &cursor, &value)
          ) {
            uint64_t n = 0;
            if (cttp_str_to_u64(value, &n) == CTTP_OK) out->content_length = (size_t)n;
          }
          cursor = 0;
          out->has_cookie =
            cttp_header_next(fields, res.header_count, CTTP_SLIT("set-cookie"), &cursor, &value);
          cursor = 0;
          out->has_xtest =
            cttp_header_next(fields, res.header_count, CTTP_SLIT("x-test"), &cursor, &value);
          out->body_len = body_len < sizeof out->body ? body_len : sizeof out->body;
          if (out->body_len > 0) memcpy(out->body, cl->buf + head_len, out->body_len);
          size_t left = cl->len - need;
          if (left > 0) memmove(cl->buf, cl->buf + need, left);
          cl->len = left;
          return true;
        }
      }
    }
    if (cttp_net_monotonic_ms() > deadline) return false;
    size_t got = 0;
    enum cttp_result r = cttp_net_recv(cl->sock, cl->buf + cl->len, sizeof cl->buf - cl->len, &got);
    if (r == CTTP_OK) {
      cl->len += got;
      continue;
    }
    if (r != CTTP_NEED_MORE) return false;
    if (!cttp_server_poll(srv, 5)) return false;
  }
}

static bool client_next(struct cttp_server* srv, struct client* cl, struct reply* out) {
  return client_next_ex(srv, cl, out, false);
}

/* ------------------------------------------------------------------- tests */

static void test_get(void) {
  harness_case("get");
  struct cttp_server* srv = start_server(test_cfg());
  CHECK(srv != nullptr);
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
  CHECK(cttp_server_conn_count(srv) == 1);

  cttp_net_close(cl.sock);
  cttp_server_destroy(srv);
}

/* M0: the stream API answers with fields of its own and reports the end of an
   exchange, and a finished exchange cannot be answered again. */
static void test_finish_and_extra(void) {
  harness_case("finish_and_extra");
  memset(&g_app, 0, sizeof g_app);
  struct cttp_server* srv = start_server(test_cfg());
  CHECK(srv != nullptr);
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

  /* The connection is still usable and the edge fires once per exchange. */
  CHECK(SEND(srv, &cl, "GET /text HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200 && !r.has_cookie);
  CHECK(g_app.finishes == 2);

  cttp_net_close(cl.sock);
  cttp_server_destroy(srv);
}

static void test_keep_alive(void) {
  harness_case("keep_alive");
  struct cttp_server* srv = start_server(test_cfg());
  CHECK(srv != nullptr);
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
  cttp_server_destroy(srv);
}

static void test_pipelined(void) {
  harness_case("pipelined");
  struct cttp_server* srv = start_server(test_cfg());
  CHECK(srv != nullptr);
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
  cttp_server_destroy(srv);
}

static void test_post_body(void) {
  harness_case("post_body");
  struct cttp_server* srv = start_server(test_cfg());
  CHECK(srv != nullptr);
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
  cttp_server_destroy(srv);
}

static void test_chunked_body(void) {
  harness_case("chunked_body");
  struct cttp_server* srv = start_server(test_cfg());
  CHECK(srv != nullptr);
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
  cttp_server_destroy(srv);
}

static void test_continue(void) {
  harness_case("continue");
  struct cttp_server* srv = start_server(test_cfg());
  CHECK(srv != nullptr);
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
  cttp_server_destroy(srv);
}

static void test_head_request(void) {
  harness_case("head_request");
  struct cttp_server* srv = start_server(test_cfg());
  CHECK(srv != nullptr);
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
  cttp_server_destroy(srv);
}

static void test_manual_writer(void) {
  harness_case("manual_writer");
  struct cttp_server* srv = start_server(test_cfg());
  CHECK(srv != nullptr);
  if (!srv) return;

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /manual HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200);
  CHECK(r.body_len == 6 && memcmp(r.body, "manual", 6) == 0);

  cttp_net_close(cl.sock);
  cttp_server_destroy(srv);
}

static void test_not_found(void) {
  harness_case("not_found");
  struct cttp_server* srv = start_server(test_cfg());
  CHECK(srv != nullptr);
  if (!srv) return;

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /nope HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 404);

  cttp_net_close(cl.sock);
  cttp_server_destroy(srv);
}

/* The body span must sit inside the receive buffer, right after the head:
   any copy would land somewhere else and break this offset. */
static void test_body_aliases_buffer(void) {
  harness_case("body_aliases");
  struct cttp_server* srv = start_server(test_cfg());
  CHECK(srv != nullptr);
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
  CHECK(g_app.alias_body != nullptr);
  CHECK(g_app.alias_body == g_app.alias_target + (strlen(prefix) - strlen("POST ")));

  cttp_net_close(cl.sock);
  cttp_server_destroy(srv);
}

static void test_no_response_is_500(void) {
  harness_case("no_response");
  struct cttp_server* srv = start_server(test_cfg());
  CHECK(srv != nullptr);
  if (!srv) return;

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /nothing HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 500);

  cttp_net_close(cl.sock);
  cttp_server_destroy(srv);
}

static void test_missing_host(void) {
  harness_case("missing_host");
  struct cttp_server* srv = start_server(test_cfg());
  CHECK(srv != nullptr);
  if (!srv) return;

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /text HTTP/1.1\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 400);
  CHECK(!r.keep_alive);

  cttp_net_close(cl.sock);
  cttp_server_destroy(srv);
}

static void test_http10(void) {
  harness_case("http10");
  struct cttp_server* srv = start_server(test_cfg());
  CHECK(srv != nullptr);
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
  cttp_server_destroy(srv);
}

static void test_bad_version(void) {
  harness_case("bad_version");
  struct cttp_server* srv = start_server(test_cfg());
  CHECK(srv != nullptr);
  if (!srv) return;

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /text HTTP/2.0\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 505);

  cttp_net_close(cl.sock);
  cttp_server_destroy(srv);
}

static void test_oversized_head(void) {
  harness_case("oversized_head");
  struct cttp_server* srv = start_server(test_cfg());
  CHECK(srv != nullptr);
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
  cttp_server_destroy(srv);
}

static void test_body_limit(void) {
  harness_case("body_limit");
  struct cttp_server* srv = start_server(test_cfg());
  CHECK(srv != nullptr);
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
  cttp_server_destroy(srv);
}

static void test_unsupported_coding(void) {
  harness_case("unsupported_coding");
  struct cttp_server* srv = start_server(test_cfg());
  CHECK(srv != nullptr);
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
  cttp_server_destroy(srv);
}

/* A reader that stalls mid-response must not make the server spin, duplicate
   bytes or drop the tail. 256 KiB does not fit any socket buffer, so the send
   goes partial and has to resume exactly where it stopped. */
static void test_slow_reader(void) {
  harness_case("slow_reader");
  struct cttp_server_config cfg = test_cfg();
  cfg.read_timeout_ms = 5000;
  cfg.idle_timeout_ms = 5000;
  struct cttp_server* srv = start_server(cfg);
  CHECK(srv != nullptr);
  if (!srv) return;

  struct client cl;
  CHECK(client_open(srv, &cl));
  char const req[] = "GET /huge HTTP/1.1\r\nHost: h\r\n\r\n";
  CHECK(client_write(srv, &cl, req, sizeof req - 1));

  /* Stall: the server has to park on write interest and keep its place. */
  int64_t stalled = cttp_net_monotonic_ms() + 300;
  while (cttp_net_monotonic_ms() < stalled) (void)cttp_server_poll(srv, 5);

  char head[1024];
  size_t head_len = 0;
  bool have_head = false;
  size_t body_got = 0;
  size_t content_length = 0;
  unsigned status = 0;
  bool pattern_ok = true;
  char scratch[8192];
  int64_t deadline = cttp_net_monotonic_ms() + 5000;

  while ((!have_head || body_got < HUGE_BODY) && cttp_net_monotonic_ms() < deadline) {
    size_t got = 0;
    enum cttp_result r = cttp_net_recv(cl.sock, scratch, sizeof scratch, &got);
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

      size_t hl = 0;
      if (cttp_head_scan(head, head_len, &hl) != CTTP_OK) continue;

      struct cttp_header fields[16];
      struct cttp_response res;
      if (cttp_response_parse(head, head_len, &res, fields, 16) != CTTP_OK) break;
      status = res.status;
      content_length = res.body.kind == CTTP_BODY_LENGTH ? (size_t)res.body.length : 0;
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

  /* Nothing queued past the last body byte: no duplicate and no second reply. */
  size_t extra = 0;
  enum cttp_result tail = cttp_net_recv(cl.sock, scratch, sizeof scratch, &extra);
  CHECK(tail == CTTP_NEED_MORE && extra == 0);
  /* A stalled reader must not turn into a syscall storm either. */
  CHECK(cttp_server_counters(srv).sendvs < 200);

  /* Still readable afterwards: a connection left parked on write interest
     never answers again, which is exactly the failure this guards. */
  struct reply r;
  CHECK(SEND(srv, &cl, "GET /text HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next_ex(srv, &cl, &r, false));
  CHECK(r.status == 200 && r.body_len == 5 && memcmp(r.body, "hello", 5) == 0);

  cttp_net_close(cl.sock);
  cttp_server_destroy(srv);
}

static void test_idle_timeout(void) {
  harness_case("idle_timeout");
  struct cttp_server* srv = start_server(test_cfg());
  CHECK(srv != nullptr);
  if (!srv) return;

  struct client cl;
  struct reply r;
  CHECK(client_open(srv, &cl));
  for (int i = 0; i < 100; i++) (void)cttp_server_poll(srv, 10);
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 408);

  cttp_net_close(cl.sock);
  cttp_server_destroy(srv);
}

static void test_busy(void) {
  harness_case("busy");
  struct cttp_server_config cfg = test_cfg();
  cfg.max_conns = 1;
  struct cttp_server* srv = start_server(cfg);
  CHECK(srv != nullptr);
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
  cttp_server_destroy(srv);
}

/* ---------------------------------------------------------------- http/2 */

/* A hand-rolled h2 client: the point is to exercise the real server over a real
   socket with frames this repository built, not to be a general client. */
static char g_h2_payload[16384];
static char g_h2_arena[4096];
static char g_h2_table[4096];
static struct cttp_h2_hpack g_h2_hp;

struct h2_reply {
  unsigned status;
  size_t body_len;
  char body[4096];
  bool end;
};

static bool h2_frame(struct cttp_server* srv, struct client* cl, struct cttp_h2_frame* f) {
  int64_t deadline = cttp_net_monotonic_ms() + 5000;
  for (;;) {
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
    if (cttp_net_monotonic_ms() > deadline) return false;
    size_t got = 0;
    enum cttp_result r = cttp_net_recv(cl->sock, cl->buf + cl->len, sizeof cl->buf - cl->len, &got);
    if (r == CTTP_OK) {
      cl->len += got;
      continue;
    }
    if (r != CTTP_NEED_MORE) return false;
    if (!cttp_server_poll(srv, 5)) return false;
  }
}

static bool h2_write_frame(
  struct cttp_server* srv,
  struct client* cl,
  unsigned char type,
  unsigned char flags,
  uint32_t stream_id,
  char const* payload,
  size_t len
) {
  char out[512];
  struct cttp_writer w;
  cttp_writer_init(&w, out, sizeof out);
  struct cttp_h2_frame_at at;
  if (!cttp_h2_frame_reserve(&w, &at, type, flags, stream_id)) return false;
  if (len > 0 && !cttp_write(&w, payload, len)) return false;
  if (!cttp_h2_frame_commit(&w, &at)) return false;
  return client_write(srv, cl, out, cttp_writer_len(&w));
}

static bool h2_open(struct cttp_server* srv, struct client* cl) {
  if (!client_open(srv, cl)) return false;
  cttp_h2_hpack_init(&g_h2_hp, g_h2_table, sizeof g_h2_table, 4096);
  char preface[32];
  memcpy(preface, "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n", 24);
  if (!client_write(srv, cl, preface, 24)) return false;
  return h2_write_frame(srv, cl, CTTP_H2_SETTINGS, 0, 0, nullptr, 0);
}

/* Reads until the response on want_stream ends, acking the server's SETTINGS on
   the way. */
static bool
h2_reply(struct cttp_server* srv, struct client* cl, uint32_t want_stream, struct h2_reply* out) {
  memset(out, 0, sizeof *out);
  for (;;) {
    struct cttp_h2_frame f;
    if (!h2_frame(srv, cl, &f)) return false;
    if (f.type == CTTP_H2_SETTINGS) {
      if ((f.flags & CTTP_H2_FLAG_ACK) == 0) {
        if (!h2_write_frame(srv, cl, CTTP_H2_SETTINGS, CTTP_H2_FLAG_ACK, 0, nullptr, 0))
          return false;
      }
      continue;
    }
    if (f.stream_id != want_stream) continue; /* another stream, or a control frame */
    if (f.type == CTTP_H2_HEADERS) {
      struct cttp_header fields[16];
      size_t count = 0;
      size_t arena_used = 0;
      if (
        cttp_h2_hpack_decode(
          &g_h2_hp,
          (struct cttp_str){.data = f.payload, .len = f.length},
          fields,
          16,
          &count,
          g_h2_arena,
          sizeof g_h2_arena,
          &arena_used
        )
        != CTTP_OK
      ) {
        return false;
      }
      for (size_t i = 0; i < count; i++) {
        uint64_t status = 0;
        if (!cttp_str_eq_cstr(fields[i].name, ":status")) continue;
        if (cttp_str_to_u64(fields[i].value, &status) == CTTP_OK) out->status = (unsigned)status;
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
  struct cttp_writer w;
  cttp_writer_init(&w, out, cap);
  if (!cttp_h2_hpack_field(&w, CTTP_SLIT(":method"), (struct cttp_str){method, strlen(method)})) {
    return 0;
  }
  if (!cttp_h2_hpack_field(&w, CTTP_SLIT(":scheme"), CTTP_SLIT("http"))) return 0;
  if (!cttp_h2_hpack_field(&w, CTTP_SLIT(":path"), (struct cttp_str){path, strlen(path)})) return 0;
  if (!cttp_h2_hpack_field(&w, CTTP_SLIT(":authority"), CTTP_SLIT("h"))) return 0;
  if (content_length) {
    if (!cttp_h2_hpack_field(
          &w,
          CTTP_SLIT("content-length"),
          (struct cttp_str){content_length, strlen(content_length)}
        )) {
      return 0;
    }
  }
  return cttp_writer_len(&w);
}

static void test_http2(void) {
  harness_case("http2");
  struct cttp_server_config cfg = test_cfg();
  cfg.http2 = true;
  struct cttp_server* srv = start_server(cfg);
  CHECK(srv != nullptr);
  if (!srv) return;

  struct client cl;
  CHECK(h2_open(srv, &cl));
  /* The preface fits in one send, so let the server accept before counting. */
  CHECK(cttp_server_poll(srv, 20));
  CHECK(cttp_server_conn_count(srv) == 1);

  /* Two exchanges multiplexed on the one connection. */
  char block[256];
  size_t block_len = h2_request_block(block, sizeof block, "GET", "/text", nullptr);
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
  block_len = h2_request_block(block, sizeof block, "GET", "/big", nullptr);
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

  /* A request with a body, and a 404 for a path nobody serves. */
  block_len = h2_request_block(block, sizeof block, "POST", "/echo", "5");
  CHECK(block_len > 0);
  CHECK(h2_write_frame(srv, &cl, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 5, block, block_len));
  CHECK(h2_write_frame(srv, &cl, CTTP_H2_DATA, CTTP_H2_FLAG_END_STREAM, 5, "hello", 5));
  CHECK(h2_reply(srv, &cl, 5, &r));
  CHECK(r.status == 200);
  CHECK(r.body_len == 5 && memcmp(r.body, "hello", 5) == 0);

  block_len = h2_request_block(block, sizeof block, "GET", "/nope", nullptr);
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
  CHECK(cttp_server_conn_count(srv) == 1);

  cttp_net_close(cl.sock);
  cttp_server_destroy(srv);
}

int main(void) {
  memset(g_big, 'x', sizeof g_big);
  for (size_t i = 0; i < HUGE_BODY; i++) g_huge[i] = (char)huge_byte(i);

  test_get();
  test_finish_and_extra();
  test_keep_alive();
  test_pipelined();
  test_post_body();
  test_chunked_body();
  test_continue();
  test_head_request();
  test_manual_writer();
  test_not_found();
  test_body_aliases_buffer();
  test_no_response_is_500();
  test_missing_host();
  test_http10();
  test_bad_version();
  test_oversized_head();
  test_body_limit();
  test_unsupported_coding();
  test_idle_timeout();
  test_busy();
  test_slow_reader();
  test_http2();

  return harness_report();
}
