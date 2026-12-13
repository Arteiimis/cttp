#include "support.h"

#include <stdio.h>
#include <string.h>

#include "../src/h2/h2_internal.h"
#include "cttp/h2.h"
#include "cttp/net.h"
#include "cttp/server.h"

SUITE("server")

static char g_big[4096];

enum {
  HUGE_BODY = 1024 * 1024,
  TEST_OUT_CAP = 4096,
  TEST_IDLE_MS = 750,
  TEST_READ_MS = 750
};

static char g_huge[HUGE_BODY];

static unsigned char huge_byte(size_t i) {
  return (unsigned char)((i * 2654435761ULL) >> 24);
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
  int closes;
  bool answered_after_finish;
};

static struct app g_app;

static bool g_check_stream;

static uint64_t g_last_stream_id;

static void app_open(void* user, cttp_conn* c) {
  struct app* app = user;
  if (!g_check_stream) return;
  CHECK(cttp_conn_proto(c) == CTTP_PROTO_H1);
  CHECK(cttp_conn_user(c) == CTTP_NULL);
  cttp_conn_set_user(c, app);
  CHECK(cttp_conn_user(c) == app);
}

static void app_close(void* user, cttp_conn* c) {
  struct app* app = user;
  app->closes++;
  if (!g_check_stream) return;
  CHECK(cttp_conn_proto(c) == CTTP_PROTO_H1);
  CHECK(cttp_conn_user(c) == app);
}

static bool reply(cttp_stream* s, unsigned status, cttp_str type, cttp_str body, unsigned flags) {
  cttp_message r = {
    .head = {.status = status, .content_type = type},
    .body = body,
    .flags = flags,
  };
  return cttp_stream_reply(s, &r);
}

enum {
  STREAM_BODY = 40000
};

static size_t g_stream_left;

static cttp_result stream_read(void* ctx, char* dst, size_t cap, size_t* written) {
  (void)ctx;
  size_t n = g_stream_left < cap ? g_stream_left : cap;
  memset(dst, 's', n);
  g_stream_left -= n;
  *written = n;
  return n == 0 ? CTTP_EDONE : CTTP_OK;
}

static unsigned g_wait_stage;

static cttp_result wait_read(void* ctx, char* dst, size_t cap, size_t* written) {
  (void)ctx;
  *written = 0;
  unsigned stage = g_wait_stage++;
  if (stage < 2) return CTTP_OK;
  if (stage == 2) return CTTP_NEED_MORE;
  if (stage > 3) return CTTP_EDONE;
  size_t n = cap < 5 ? cap : 5;
  memset(dst, 'w', n);
  *written = n;
  return CTTP_OK;
}

static cttp_result fail_read(void* ctx, char* dst, size_t cap, size_t* written) {
  (void)ctx;
  (void)dst;
  (void)cap;
  *written = 0;
  return CTTP_EPROTO;
}

static void app_request(void* user, cttp_stream* s) {
  struct app* app = user;
  cttp_req const* req = cttp_stream_req(s);
  g_last_stream_id = cttp_stream_id(s);
  app->body_bytes = 0;
  app->alias_target = req->target.data;
  app->alias_body = CTTP_NULL;
  app->alias_len = 0;

  if (g_check_stream) {
    CHECK(cttp_stream_id(s) == 0);
    CHECK(cttp_stream_proto(s) == CTTP_PROTO_H1);
    CHECK(cttp_stream_user(s) == CTTP_NULL);
    cttp_stream_set_user(s, app);
    CHECK(cttp_stream_user(s) == app);
    size_t space = cttp_stream_space(s);
    CHECK(space > 0 && space <= TEST_OUT_CAP);
  }

  if (cttp_eq(req->path, CTTP_LIT("/alias"))) return;

  if (cttp_eq(req->path, CTTP_LIT("/rollback"))) {
    static char big[4000];
    size_t before = cttp_stream_space(s);
    (void)reply(s, 200, CTTP_LIT("text/plain"), (cttp_str){big, sizeof big}, CTTP_M_COPY);
    CHECK_U64(cttp_stream_space(s), before);
    CHECK(reply(s, 200, CTTP_LIT("text/plain"), CTTP_LIT("fits"), CTTP_M_COPY));
    size_t after = cttp_stream_space(s);
    CHECK(after < before);
    CHECK(before - after > 4 && before - after <= before);
    return;
  }

  if (cttp_eq(req->path, CTTP_LIT("/text"))) {
    (void)reply(s, 200, CTTP_LIT("text/plain"), CTTP_LIT("hello"), 0);
    return;
  }
  if (cttp_eq(req->path, CTTP_LIT("/text-copy"))) {
    char scratch[32];
    int n = snprintf(scratch, sizeof scratch, "copied %d", 42);
    (void)reply(
      s,
      200,
      CTTP_LIT("text/plain"),
      (cttp_str){scratch, n > 0 ? (size_t)n : 0},
      CTTP_M_COPY
    );
    return;
  }
  if (cttp_eq(req->path, CTTP_LIT("/extra"))) {
    cttp_header extra[] = {
      {CTTP_LIT("Set-Cookie"), CTTP_LIT("a=1")},
      {CTTP_LIT("X-Test"), CTTP_LIT("yes")},
    };
    cttp_message r = {
      .head = {
        .status = 200,
        .content_type = CTTP_LIT("text/plain"),
        .fields = extra,
        .field_count = sizeof extra / sizeof extra[0]
      },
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
    cttp_message r = {
      .head =
        {.status = 200, .content_type = CTTP_LIT("application/octet-stream"), .len = CTTP_LEN_NONE},
      .source = {.ctx = CTTP_NULL, .read = stream_read},
    };
    (void)cttp_stream_reply(s, &r);
    return;
  }
  if (cttp_eq(req->path, CTTP_LIT("/wait"))) {
    g_wait_stage = 0;
    cttp_message r = {
      .head =
        {.status = 200, .content_type = CTTP_LIT("application/octet-stream"), .len = CTTP_LEN_NONE},
      .source = {.ctx = CTTP_NULL, .read = wait_read},
    };
    (void)cttp_stream_reply(s, &r);
    return;
  }
  if (cttp_eq(req->path, CTTP_LIT("/fail"))) {
    cttp_message r = {
      .head = {.status = 200, .len = CTTP_LEN_NONE},
      .source = {.ctx = CTTP_NULL, .read = fail_read},
    };
    (void)cttp_stream_reply(s, &r);
    return;
  }
  if (cttp_eq(req->path, CTTP_LIT("/echo"))) return;
  if (cttp_eq(req->path, CTTP_LIT("/nothing"))) return;
  if (cttp_eq(req->path, CTTP_LIT("/mismatch"))) {
    cttp_message bad = {
      .head = {.status = 200, .len = 9},
      .body = CTTP_LIT("short"),
    };
    CHECK(!cttp_stream_reply(s, &bad));
    (void)reply(s, 200, CTTP_LIT("text/plain"), CTTP_LIT("ok"), CTTP_M_COPY);
    return;
  }
  (void)reply(s, 404, CTTP_LIT("text/plain"), CTTP_LIT("not found"), 0);
}

static void app_finish(void* user, cttp_stream* s) {
  struct app* app = user;
  app->finishes++;
  if (g_check_stream) CHECK(cttp_stream_user(s) == app);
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
static cttp_server_config test_cfg(void) {
  return (cttp_server_config){
    .abi_version = CTTP_ABI_VERSION,
    .addr = {.host = "127.0.0.1", .port = 0},
    .max_conns = 4,
    .max_body = 2048,
    .out_cap = TEST_OUT_CAP,
    .idle_ms = TEST_IDLE_MS,
    .read_ms = TEST_READ_MS,
  };
}

static cttp_server* start_server(cttp_server_config cfg) {
  cfg.handler = (cttp_handler){
    .user = &g_app,
    .on_open = app_open,
    .on_request = app_request,
    .on_body = app_body,
    .on_finish = app_finish,
    .on_close = app_close,
  };
  cttp_server* srv = CTTP_NULL;
  if (cttp_server_open(&srv, &cfg) != CTTP_OK) return CTTP_NULL;
  return srv;
}

#define SEND(srv, cl, lit) sup_send(srv, cl, lit, sizeof(lit) - 1)

static bool client_next_ex(cttp_server* srv, sup_client* cl, sup_reply* out, bool no_body) {
  return sup_next(srv, cl, out, no_body);
}

static bool client_next(cttp_server* srv, sup_client* cl, sup_reply* out) {
  return sup_next_reply(srv, cl, out);
}

static void send_may_close(cttp_server* srv, sup_client* cl, char const* data, size_t len) {
  size_t sent = sup_write(srv, cl, data, len);
  if (sent == len) return;
  char probe[64];
  size_t got = 0;
  cttp_result r = cttp_net_recv(cl->sock, probe, sizeof probe, &got);
  CHECK(r == CTTP_ECLOSED || (r == CTTP_OK && got > 0));
}
TEST(get, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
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

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(finish_and_extra, "server,net") {
  memset(&g_app, 0, sizeof g_app);
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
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

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(pipelined, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  CHECK(
    SEND(srv, &cl, "GET /text HTTP/1.1\r\nHost: h\r\n\r\nGET /big HTTP/1.1\r\nHost: h\r\n\r\n")
  );
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200 && r.body_len == 5);
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200 && r.content_length == sizeof g_big);
  CHECK(r.body_len == sizeof g_big && memcmp(r.body, g_big, 16) == 0);

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(post_body, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  CHECK(SEND(srv, &cl, "POST /echo HTTP/1.1\r\nHost: h\r\nContent-Length: 5\r\n\r\nhello"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200);
  CHECK(r.body_len == 5 && memcmp(r.body, "hello", 5) == 0);
  CHECK(g_app.body_bytes == 5);

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(chunked_body, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  CHECK(SEND(
    srv,
    &cl,
    "POST /echo HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: chunked\r\n\r\n"
    "3\r\nabc\r\n2\r\nde\r\n0\r\n\r\n"
  ));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200);
  CHECK(r.body_len == 5 && memcmp(r.body, "abcde", 5) == 0);

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(chunked_keep_alive, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  CHECK(SEND(
    srv,
    &cl,
    "POST /echo HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: chunked\r\n\r\n"
    "3\r\nabc\r\n2\r\nde"
  ));
  CHECK(SEND(srv, &cl, "\r\n0\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200);
  CHECK(r.body_len == 5 && memcmp(r.body, "abcde", 5) == 0);

  CHECK(SEND(srv, &cl, "GET /text HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200);
  CHECK(r.body_len == 5 && memcmp(r.body, "hello", 5) == 0);

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(continue, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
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

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(head_request, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  CHECK(SEND(srv, &cl, "HEAD /text HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next_ex(srv, &cl, &r, true));
  CHECK(r.status == 200);
  CHECK(r.content_length == 5);
  CHECK(r.body_len == 0);
  CHECK(r.keep_alive);

  CHECK(SEND(srv, &cl, "GET /text HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200 && r.body_len == 5);

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(stream_source, "server,net,slow") {
  cttp_server_config cfg = test_cfg();
  cfg.read_ms = 5000;
  cfg.idle_ms = 5000;
  cttp_server* srv = start_server(cfg);
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  CHECK(sup_connect(srv, &cl));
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
  CHECK(res.body.len == 0);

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

  sup_reply r;
  CHECK(SEND(srv, &cl, "GET /text HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200 && r.body_len == 5);

  sup_close(&cl);
  cttp_server_close(srv);
}
TEST(source_waiting, "server,net") {
  cttp_server_config cfg = test_cfg();
  cfg.read_ms = 5000;
  cttp_server* srv = start_server(cfg);
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /wait HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(sup_next_reply(srv, &cl, &r));
  CHECK(r.status == 200);
  CHECK(r.body_len == 5);
  CHECK(memcmp(r.body, "wwwww", 5) == 0);
  CHECK(g_wait_stage >= 5);
  CHECK(cttp_server_conns(srv) == 1);

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(source_failure, "server,net") {
  cttp_server_config cfg = test_cfg();
  cfg.read_ms = 5000;
  cttp_server* srv = start_server(cfg);
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /fail HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(!sup_next_reply(srv, &cl, &r));

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(reply_length_mismatch, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /mismatch HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200);
  CHECK(r.content_length == 2);
  CHECK(r.body_len == 2 && memcmp(r.body, "ok", 2) == 0);

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(not_found, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /nope HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 404);

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(body_aliases_buffer, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  char const* prefix = "POST /alias HTTP/1.1\r\nHost: h\r\nContent-Length: 5\r\n\r\n";
  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  CHECK(sup_send(srv, &cl, prefix, strlen(prefix)));
  CHECK(SEND(srv, &cl, "hello"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200);
  CHECK(g_app.alias_len == 5);
  CHECK(g_app.alias_body != CTTP_NULL);
  CHECK(g_app.alias_body == g_app.alias_target + (strlen(prefix) - strlen("POST ")));

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(no_response_is_500, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /nothing HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 500);

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(missing_host, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /text HTTP/1.1\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 400);
  CHECK(!r.keep_alive);

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(http10, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /text HTTP/1.0\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200);
  CHECK(!r.keep_alive);
  CHECK(r.body_len == 5);

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(bad_version, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /text HTTP/2.0\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 505);

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(oversized_head, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  char big[20000];
  int prefix = snprintf(big, sizeof big, "GET /text HTTP/1.1\r\nHost: h\r\nX-Pad: ");
  CHECK(prefix > 0 && (size_t)prefix < sizeof big);
  size_t n = (size_t)prefix;
  while (n + 4 < sizeof big) big[n++] = 'p';
  if (n + 4 > sizeof big) n = sizeof big - 4;
  big[n++] = '\r';
  big[n++] = '\n';
  big[n++] = '\r';
  big[n++] = '\n';

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  send_may_close(srv, &cl, big, n);
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 431);

  sup_close(&cl);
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

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  CHECK(sup_send(srv, &cl, head, (size_t)head_len));
  send_may_close(srv, &cl, big, sizeof big);
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 413);

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(unsupported_coding, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  CHECK(SEND(
    srv,
    &cl,
    "POST /echo HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: gzip, chunked\r\n\r\n0\r\n\r\n"
  ));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 501);

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(slow_reader, "server,net,slow") {
  cttp_server_config cfg = test_cfg();
  cfg.read_ms = 5000;
  cfg.idle_ms = 5000;
  cttp_server* srv = start_server(cfg);
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  CHECK(sup_connect(srv, &cl));
  char const req[] = "GET /huge HTTP/1.1\r\nHost: h\r\n\r\n";
  CHECK(sup_send(srv, &cl, req, sizeof req - 1));

  int64_t stalled = cttp_net_ms() + (TEST_READ_MS / 2);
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

  size_t extra = 0;
  cttp_result tail = cttp_net_recv(cl.sock, scratch, sizeof scratch, &extra);
  CHECK(tail == CTTP_NEED_MORE && extra == 0);

  CHECK(cttp_server_stats(srv).sends <= (HUGE_BODY / (TEST_OUT_CAP / 2)) + 8);

  sup_reply r;
  CHECK(SEND(srv, &cl, "GET /text HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next_ex(srv, &cl, &r, false));
  CHECK(r.status == 200 && r.body_len == 5 && memcmp(r.body, "hello", 5) == 0);

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(idle_timeout, "server,net,slow") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 408);

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(busy, "server,net") {
  cttp_server_config cfg = test_cfg();
  cfg.max_conns = 1;
  cttp_server* srv = start_server(cfg);
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client a;
  sup_client b;
  sup_reply r;
  CHECK(sup_connect(srv, &a));
  (void)cttp_server_poll(srv, 20);
  CHECK(sup_connect(srv, &b));
  CHECK(client_next(srv, &b, &r));
  CHECK(r.status == 503);

  sup_close(&a);
  sup_close(&b);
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

static bool h2_frame(cttp_server* srv, sup_client* cl, cttp_h2_frame* f) {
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
  sup_client* cl,
  unsigned char type,
  unsigned char flags,
  uint32_t stream_id,
  char const* payload,
  size_t len
) {
  char out[1200];
  size_t n = sup_h2_frame(out, sizeof out, type, flags, stream_id, payload, len);
  return n > 0 && sup_send(srv, cl, out, n);
}

static bool h2_open(cttp_server* srv, sup_client* cl) {
  if (!sup_connect(srv, cl)) return false;
  cttp_h2_hpack_init(&g_h2_hp, g_h2_table, sizeof g_h2_table);
  char preface[32];
  strcpy(preface, "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n");
  if (!sup_send(srv, cl, preface, 24)) return false;
  return h2_write_frame(srv, cl, CTTP_H2_SETTINGS, 0, 0, CTTP_NULL, 0);
}

static uint32_t be32(char const* p) {
  return ((uint32_t)(unsigned char)p[0] << 24)
    | ((uint32_t)(unsigned char)p[1] << 16)
    | ((uint32_t)(unsigned char)p[2] << 8)
    | (uint32_t)(unsigned char)p[3];
}

static bool h2_expect_ctl(
  cttp_server* srv,
  sup_client* cl,
  unsigned char type,
  uint32_t want_stream,
  uint32_t want_error
) {
  for (;;) {
    cttp_h2_frame f;
    if (!h2_frame(srv, cl, &f)) return false;
    if (f.type == CTTP_H2_SETTINGS) {
      bool const acknowledged = (f.flags & CTTP_H2_FLAG_ACK) != 0;
      bool const ack_sent = acknowledged
        || h2_write_frame(srv, cl, CTTP_H2_SETTINGS, CTTP_H2_FLAG_ACK, 0, CTTP_NULL, 0);
      if (!ack_sent) return false;
      continue;
    }
    if (f.type != type || f.stream_id != want_stream) continue;
    if (type == CTTP_H2_GOAWAY) {
      if (f.length < 8) return false;
      uint32_t last = be32(f.payload) & 0x7FFFFFFFU;
      return be32(f.payload + 4) == want_error && last == 19;
    }
    return f.length == 4 && be32(f.payload) == want_error;
  }
}

static bool h2_reply(cttp_server* srv, sup_client* cl, uint32_t want_stream, struct h2_reply* out) {
  memset(out, 0, sizeof *out);
  for (;;) {
    cttp_h2_frame f;
    if (!h2_frame(srv, cl, &f)) return false;
    if (f.type == CTTP_H2_SETTINGS) {
      bool const acknowledged = (f.flags & CTTP_H2_FLAG_ACK) != 0;
      bool const ack_sent = acknowledged
        || h2_write_frame(srv, cl, CTTP_H2_SETTINGS, CTTP_H2_FLAG_ACK, 0, CTTP_NULL, 0);
      if (!ack_sent) return false;
      continue;
    }
    if (f.stream_id != want_stream) continue;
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
  return sup_h2_block(out, cap, method, path, "h", content_length);
}

TEST(http2, "server,net,slow") {
  cttp_server_config cfg = test_cfg();
  cfg.http2 = true;
  cfg.max_streams = 2;
  cfg.max_header = 512;
  cttp_server* srv = start_server(cfg);
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  CHECK(h2_open(srv, &cl));
  CHECK(cttp_server_poll(srv, 20));
  CHECK(cttp_server_conns(srv) == 1);

  char block[256];
  size_t block_len = h2_request_block(block, sizeof block, "GET", "/text", CTTP_NULL);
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
  CHECK(h2_write_frame(srv, &cl, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 5, block, block_len));
  CHECK(h2_write_frame(srv, &cl, CTTP_H2_DATA, CTTP_H2_FLAG_END_STREAM, 5, "hello", 5));
  CHECK(h2_reply(srv, &cl, 5, &r));
  CHECK(r.status == 200);
  CHECK(r.body_len == 5 && memcmp(r.body, "hello", 5) == 0);

  block_len = h2_request_block(block, sizeof block, "GET", "/nope", CTTP_NULL);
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

  block_len = h2_request_block(block, sizeof block, "GET", "/text-copy", CTTP_NULL);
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

  block_len = h2_request_block(block, sizeof block, "GET", "/extra", CTTP_NULL);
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

  block_len = h2_request_block(block, sizeof block, "POST", "/alias", "5");
  CHECK(h2_write_frame(srv, &cl, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 13, block, block_len));
  CHECK(h2_write_frame(srv, &cl, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 15, block, block_len));
  CHECK(h2_write_frame(srv, &cl, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 17, block, block_len));
  CHECK(h2_expect_ctl(srv, &cl, CTTP_H2_RST_STREAM, 17, CTTP_H2_REFUSED_STREAM));
  CHECK(h2_write_frame(srv, &cl, CTTP_H2_DATA, CTTP_H2_FLAG_END_STREAM, 13, "hello", 5));
  CHECK(h2_write_frame(srv, &cl, CTTP_H2_DATA, CTTP_H2_FLAG_END_STREAM, 15, "hello", 5));
  CHECK(h2_reply(srv, &cl, 13, &r));
  CHECK(r.status == 200 && r.body_len == 7 && memcmp(r.body, "aliased", 7) == 0);
  CHECK(h2_reply(srv, &cl, 15, &r));
  CHECK(r.status == 200 && r.body_len == 7);

  static char big_block[1024];
  block_len = h2_request_block(big_block, sizeof big_block, "GET", "/text", CTTP_NULL);
  static char pad[600];
  cttp_writer big;
  cttp_writer_init(&big, big_block + block_len, sizeof big_block - block_len);
  CHECK(h2_encode_field(&big, CTTP_LIT("x-pad"), (cttp_str){pad, sizeof pad}));
  block_len += cttp_writer_len(&big);
  CHECK(block_len > 512);
  CHECK(h2_write_frame(srv, &cl, CTTP_H2_HEADERS, 0, 19, big_block, block_len));
  CHECK(h2_expect_ctl(srv, &cl, CTTP_H2_GOAWAY, 0, CTTP_H2_ENHANCE_YOUR_CALM));
  for (int i = 0; i < 200 && cttp_server_conns(srv) > 0; i++) (void)cttp_server_poll(srv, 5);
  CHECK(cttp_server_conns(srv) == 0);

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(stream_state, "server,net") {
  memset(&g_app, 0, sizeof g_app);
  g_check_stream = true;
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) {
    g_check_stream = false;
    return;
  }

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /text HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200 && r.body_len == 5);
  CHECK(g_app.finishes == 1);
  CHECK(g_app.closes == 0);

  sup_close(&cl);
  for (int i = 0; i < 200 && cttp_server_conns(srv) > 0; i++) (void)cttp_server_poll(srv, 5);
  CHECK(cttp_server_conns(srv) == 0);
  CHECK(g_app.closes == 1);

  g_check_stream = false;
  cttp_server_close(srv);
}

TEST(framing_errors, "server,net") {
  sup_reply r;

  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;
  sup_client cl;
  CHECK(sup_connect(srv, &cl));
  CHECK(
    SEND(srv, &cl, "POST /echo HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\n")
  );
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 400);
  sup_close(&cl);
  cttp_server_close(srv);

  srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;
  CHECK(sup_connect(srv, &cl));
  CHECK(SEND(
    srv,
    &cl,
    "POST /echo HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: chunked\r\n\r\nfffffffffffffffff\r\n"
  ));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 413);
  sup_close(&cl);
  cttp_server_close(srv);

  srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;
  CHECK(sup_connect(srv, &cl));
  CHECK(SEND(srv, &cl, "POST /echo HTTP/1.1\r\nHost: h\r\nContent-Length: 100000\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 413);
  sup_close(&cl);
  cttp_server_close(srv);

  srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;
  CHECK(sup_connect(srv, &cl));
  CHECK(SEND(srv, &cl, "POST /echo HTTP/1.1\r\nHost: h\r\nContent-Length: 2049\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 413);
  sup_close(&cl);
  cttp_server_close(srv);

  srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;
  CHECK(sup_connect(srv, &cl));
  CHECK(SEND(srv, &cl, "POST /nothing HTTP/1.1\r\nHost: h\r\nContent-Length: 2\r\n\r\nhi"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 500);
  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(copy_rollback, "server,net") {
  cttp_server_config cfg = test_cfg();
  cfg.out_cap = 512;
  cttp_server* srv = start_server(cfg);
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /rollback HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200);
  CHECK(r.body_len == 4 && memcmp(r.body, "fits", 4) == 0);
  CHECK_U64(cttp_server_stats(srv).copied, 1);

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(pipeline_batch, "server,net") {
  cttp_server* srv = start_server(test_cfg());
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  char const one[] = "GET /text HTTP/1.1\r\nHost: h\r\n\r\n";
  char batch[sizeof one * 20];
  size_t len = 0;
  for (int i = 0; i < 20; i++) {
    memcpy(batch + len, one, sizeof one - 1);
    len += sizeof one - 1;
  }

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  CHECK(sup_send(srv, &cl, batch, len));
  for (int i = 0; i < 20; i++) {
    CHECK(client_next(srv, &cl, &r));
    CHECK(r.status == 200 && r.body_len == 5 && memcmp(r.body, "hello", 5) == 0);
  }
  CHECK(cttp_server_stats(srv).sends <= 4);

  CHECK(SEND(srv, &cl, "GET /text HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200);

  sup_close(&cl);
  cttp_server_close(srv);
}

TEST(h2c_h1, "server,net") {
  cttp_server_config cfg = test_cfg();
  cfg.http2 = true;
  cttp_server* srv = start_server(cfg);
  CHECK(srv != CTTP_NULL);
  if (!srv) return;

  sup_client cl;
  sup_reply r;
  CHECK(sup_connect(srv, &cl));
  CHECK(SEND(srv, &cl, "GET /text HTTP/1.1\r\nHost: h\r\n\r\n"));
  CHECK(client_next(srv, &cl, &r));
  CHECK(r.status == 200 && r.body_len == 5 && memcmp(r.body, "hello", 5) == 0);
  CHECK_U64(g_last_stream_id, 0);
  sup_close(&cl);

  sup_client h2;
  CHECK(h2_open(srv, &h2));
  CHECK(cttp_server_poll(srv, 20));
  char block[256];
  size_t block_len = h2_request_block(block, sizeof block, "GET", "/text", CTTP_NULL);
  CHECK(h2_write_frame(
    srv,
    &h2,
    CTTP_H2_HEADERS,
    (unsigned char)(CTTP_H2_FLAG_END_HEADERS | CTTP_H2_FLAG_END_STREAM),
    1,
    block,
    block_len
  ));
  struct h2_reply hr;
  CHECK(h2_reply(srv, &h2, 1, &hr));
  CHECK(hr.status == 200);
  CHECK(hr.body_len == 5 && memcmp(hr.body, "hello", 5) == 0);
  CHECK_U64(g_last_stream_id, 1);

  sup_close(&h2);
  cttp_server_close(srv);
}

TEST(abi_version, "server,net") {
  cttp_server_config cfg = test_cfg();
  cttp_server* srv = start_server(cfg);
  CHECK(srv != CTTP_NULL);
  if (srv) cttp_server_close(srv);

  cttp_server* refused = CTTP_NULL;
  cfg.abi_version = 0;
  CHECK_RESULT(cttp_server_open(&refused, &cfg), CTTP_EINVAL);
  CHECK(refused == CTTP_NULL);

  cfg.abi_version = CTTP_ABI_VERSION + 1;
  CHECK_RESULT(cttp_server_open(&refused, &cfg), CTTP_EINVAL);
  CHECK(refused == CTTP_NULL);
}

static void suite_setup(void) {
  memset(g_big, 'x', sizeof g_big);
  for (size_t i = 0; i < HUGE_BODY; i++) g_huge[i] = (char)huge_byte(i);
}

SETUP(suite_setup)
