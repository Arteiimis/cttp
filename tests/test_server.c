#include <stdio.h>
#include <string.h>

#include "cttp/cttp_net.h"
#include "cttp/cttp_server.h"

static int g_checks;
static int g_failures;
static char const* g_case = "";

#define CHECK(cond)                                                      \
  do {                                                                   \
    g_checks++;                                                          \
    if (!(cond)) {                                                       \
      g_failures++;                                                      \
      printf("FAIL %s:%d [%s] %s\n", __FILE__, __LINE__, g_case, #cond); \
    }                                                                    \
  } while (0)

static char g_big[4096];

/* ------------------------------------------------------------- the handler */

struct app {
  size_t body_bytes;
  char body[512];
  char const* alias_target;
  char const* alias_body;
  size_t alias_len;
};

static struct app g_app;

static void app_open(void* user, struct cttp_conn* c) {
  (void)user;
  (void)c;
}

static void app_request(void* user, struct cttp_conn* c) {
  struct app* app = user;
  struct cttp_request const* req = cttp_conn_request(c);
  app->body_bytes = 0;
  app->alias_target = req->target.data;
  app->alias_body = nullptr;
  app->alias_len = 0;
  if (cttp_str_eq_cstr(req->path, "/alias")) return;

  if (cttp_str_eq_cstr(req->path, "/text")) {
    (void)cttp_conn_respond(c, 200, CTTP_SLIT("text/plain"), CTTP_SLIT("hello"));
    return;
  }
  if (cttp_str_eq_cstr(req->path, "/big")) {
    (void)cttp_conn_respond(
      c,
      200,
      CTTP_SLIT("text/plain"),
      (struct cttp_str){.data = g_big, .len = sizeof g_big}
    );
    return;
  }
  if (cttp_str_eq_cstr(req->path, "/echo")) return;    /* answered in app_end */
  if (cttp_str_eq_cstr(req->path, "/nothing")) return; /* answered by nobody */
  if (cttp_str_eq_cstr(req->path, "/manual")) {
    struct cttp_writer* w = cttp_conn_writer(c);
    bool keep = req->keep_alive;
    if (
      cttp_write_status_line(w, 200)
      && cttp_write_field_lit(w, "X-Manual", CTTP_SLIT("yes"))
      && cttp_write_connection(w, keep)
      && cttp_write_content_length(w, 6)
      && cttp_write_end_of_head(w)
      && cttp_write_lit(w, "manual")
    ) {
      (void)cttp_conn_send(c, keep);
    }
    return;
  }
  (void)cttp_conn_respond(c, 404, CTTP_SLIT("text/plain"), CTTP_SLIT("not found"));
}

static void app_body(void* user, struct cttp_conn* c, struct cttp_str chunk) {
  (void)c;
  struct app* app = user;
  app->alias_body = chunk.data;
  app->alias_len = chunk.len;
  if (app->body_bytes + chunk.len <= sizeof app->body) {
    memcpy(app->body + app->body_bytes, chunk.data, chunk.len);
  }
  app->body_bytes += chunk.len;
}

static void app_end(void* user, struct cttp_conn* c) {
  struct app* app = user;
  if (cttp_str_eq_cstr(cttp_conn_request(c)->path, "/alias")) {
    (void)cttp_conn_respond(c, 200, CTTP_SLIT("text/plain"), CTTP_SLIT("aliased"));
    return;
  }
  if (!cttp_str_eq_cstr(cttp_conn_request(c)->path, "/echo")) return;
  size_t len = app->body_bytes < sizeof app->body ? app->body_bytes : sizeof app->body;
  (void)cttp_conn_respond(
    c,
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
  g_case = "get";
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

static void test_keep_alive(void) {
  g_case = "keep_alive";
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
  g_case = "pipelined";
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
  g_case = "post_body";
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
  g_case = "chunked_body";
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
  g_case = "continue";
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
  g_case = "head_request";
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
  g_case = "manual_writer";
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
  g_case = "not_found";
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
  g_case = "body_aliases";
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
  g_case = "no_response";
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
  g_case = "missing_host";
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
  g_case = "http10";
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
  g_case = "bad_version";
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
  g_case = "oversized_head";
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
  g_case = "body_limit";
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
  g_case = "unsupported_coding";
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

static void test_idle_timeout(void) {
  g_case = "idle_timeout";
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
  g_case = "busy";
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

int main(void) {
  memset(g_big, 'x', sizeof g_big);

  test_get();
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

  if (g_failures == 0) {
    printf("ok: %d checks\n", g_checks);
    return 0;
  }
  printf("FAILED: %d of %d checks\n", g_failures, g_checks);
  return 1;
}
