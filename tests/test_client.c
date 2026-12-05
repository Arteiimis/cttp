#include <stdlib.h>
#include <string.h>

#include "cttp/client.h"
#include "cttp/net.h"
#include "cttp/server.h"
#include "cttp/tls.h"
#include "harness.h"
#include "support.h"

SUITE("client")

enum {
  RAW_CONNS = 8,
  RAW_REPLIES = 8
};

typedef struct raw_conn {
  cttp_socket sock;
  unsigned answered;
} raw_conn;

typedef struct raw {
  cttp_socket listener;
  raw_conn conns[RAW_CONNS];
  size_t n;
  char const* reply;
  size_t reply_len;
  bool close_after_reply;
  unsigned requests;
  unsigned connections;
  char request[4096];
  size_t request_len;
} raw;

typedef struct resolv {
  unsigned short port;
  int calls;
  bool wait;
} resolv;

typedef struct tcx {
  int responses;
  int bodies;
  int finishes;
  char body[4096];
  size_t body_len;
  unsigned status;
  cttp_result result;
  bool last;
  bool cancel_on_body;
  cttp_call* call;
} tcx;

static cttp_result
lookup(void* ctx, cttp_str host, unsigned short port, cttp_ip* out, size_t cap, size_t* count) {
  resolv* r = ctx;
  (void)host;
  (void)port;
  r->calls++;
  if (r->wait) return CTTP_NEED_MORE;
  if (cap == 0) return CTTP_ELIMIT;
  if (cttp_net_ip(CTTP_LIT("127.0.0.1"), r->port, &out[0]) != CTTP_OK) return CTTP_EINVAL;
  *count = 1;
  return CTTP_OK;
}

static unsigned g_source_stage;

static cttp_result source_read(void* ctx, char* dst, size_t cap, size_t* written) {
  (void)ctx;
  *written = 0;
  unsigned stage = g_source_stage++;
  if (stage == 0) return CTTP_NEED_MORE;
  if (stage > 1) return CTTP_EDONE;
  size_t n = cap < 5 ? cap : 5;
  memcpy(dst, "hello", n);
  *written = n;
  return CTTP_OK;
}

static void on_response(void* user, cttp_call* c) {
  tcx* t = user;
  t->responses++;
  t->call = c;
  cttp_res const* res = cttp_call_res(c);
  t->status = res ? res->status : 0;
}

static void on_body(void* user, cttp_call* c, cttp_str span, bool last) {
  tcx* t = user;
  t->bodies++;
  t->last = last;
  if (span.len > 0 && t->body_len + span.len <= sizeof t->body) {
    memcpy(t->body + t->body_len, span.data, span.len);
    t->body_len += span.len;
  }
  if (t->cancel_on_body) {
    t->cancel_on_body = false;
    (void)cttp_call_cancel(c);
  }
}

static void on_finish(void* user, cttp_call* c) {
  tcx* t = user;
  t->finishes++;
  t->result = cttp_call_result(c);
}

static cttp_client_handler handler(tcx* t) {
  return (cttp_client_handler){
    .user = t,
    .on_response = on_response,
    .on_body = on_body,
    .on_finish = on_finish,
  };
}

static bool raw_open(raw* r, char const* reply, size_t reply_len, bool close_after) {
  memset(r, 0, sizeof *r);
  r->listener.handle = -1;
  r->reply = reply;
  r->reply_len = reply_len;
  r->close_after_reply = close_after;
  if (cttp_net_listen(&r->listener, (cttp_addr){"127.0.0.1", 0}, 8) != CTTP_OK) return false;
  return true;
}

static void raw_close(raw* r) {
  for (size_t i = 0; i < r->n; i++) {
    if (r->conns[i].sock.handle >= 0) cttp_net_close(r->conns[i].sock);
  }
  if (r->listener.handle >= 0) cttp_net_close(r->listener);
}

static void raw_pump(raw* r) {
  if (r->n < RAW_CONNS) {
    cttp_poll_fd fd = {.sock = r->listener, .events = CTTP_POLL_READ};
    if (cttp_net_poll(&fd, 1, 0) > 0) {
      cttp_socket sock = {.handle = -1};
      if (cttp_net_accept(r->listener, &sock) == CTTP_OK) {
        r->conns[r->n].sock = sock;
        r->conns[r->n].answered = 0;
        r->n++;
        r->connections++;
      }
    }
  }
  for (size_t i = 0; i < r->n; i++) {
    raw_conn* c = &r->conns[i];
    if (c->sock.handle < 0) continue;
    char junk[1024];
    size_t got = 0;
    cttp_result rr = cttp_net_recv(c->sock, junk, sizeof junk, &got);
    if (rr == CTTP_OK && got > 0) {
      r->requests++;
      if (r->request_len + got <= sizeof r->request) {
        memcpy(r->request + r->request_len, junk, got);
        r->request_len += got;
      }
      if (c->answered < RAW_REPLIES && r->reply_len > 0) {
        cttp_str part = {.data = r->reply, .len = r->reply_len};
        size_t sent = 0;
        (void)cttp_net_send(c->sock, &part, 1, &sent);
        c->answered++;
      }
      if (r->close_after_reply) {
        cttp_net_close(c->sock);
        c->sock.handle = -1;
      }
      continue;
    }
    if (rr != CTTP_OK && rr != CTTP_NEED_MORE) {
      cttp_net_close(c->sock);
      c->sock.handle = -1;
    }
  }
}

static cttp_client* open_client(tcx* t, resolv* r, cttp_client_config* cfg) {
  cttp_client_config base = *cfg;
  base.handler = handler(t);
  base.resolve.ctx = r;
  base.resolve.lookup = lookup;
  cttp_client* cli = CTTP_NULL;
  cttp_result rc = cttp_client_open(&cli, &base);
  CHECK_RESULT(rc, CTTP_OK);
  return cli;
}

static bool drive(cttp_client* cli, raw* r, tcx* t, int want, int ms) {
  int64_t deadline = cttp_net_ms() + ms;
  while (t->finishes < want && cttp_net_ms() < deadline) {
    if (!cttp_client_poll(cli, 5)) return false;
    if (r) raw_pump(r);
  }
  return t->finishes >= want;
}

static void srv_request(void* user, cttp_stream* s) {
  (void)user;
  cttp_message r = {
    .head = {.status = 200, .content_type = CTTP_LIT("text/plain")},
    .body = CTTP_LIT("tls"),
  };
  (void)cttp_stream_reply(s, &r);
}

static cttp_server* tls_server(cttp_tls* tls) {
  cttp_server_config cfg = {
    .handler = {.on_request = srv_request},
    .addr = {.host = "127.0.0.1", .port = 0},
    .max_conns = 4,
    .idle_ms = 2000,
    .read_ms = 2000,
    .tls = tls,
  };
  cttp_server* srv = CTTP_NULL;
  if (cttp_server_open(&srv, &cfg) != CTTP_OK) return CTTP_NULL;
  return srv;
}

static bool drive_tls(cttp_client* cli, cttp_server* srv, tcx* t, int want, int ms) {
  int64_t deadline = cttp_net_ms() + ms;
  while (t->finishes < want && cttp_net_ms() < deadline) {
    if (!cttp_client_poll(cli, 5)) return false;
    if (!cttp_server_poll(srv, 5)) return false;
  }
  return t->finishes >= want;
}

static cttp_result
get(cttp_client* cli, char const* authority, char const* target, cttp_call** out) {
  cttp_message msg = {
    .head =
      {.method = CTTP_M_GET,
       .target = {.data = target, .len = strlen(target)},
       .authority = {.data = authority, .len = strlen(authority)}},
  };
  return cttp_client_send(cli, &msg, out);
}

TEST(keep_alive, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  char const* reply = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello";
  CHECK(raw_open(&r, reply, strlen(reply), false));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {.max_conns = 2};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(get(cli, "example.com", "/one", &call), CTTP_OK);
  CHECK(call != CTTP_NULL);
  CHECK(drive(cli, &r, &t, 1, 5000));
  CHECK(t.result == CTTP_OK);
  CHECK(t.status == 200);
  CHECK(t.responses == 1);
  CHECK(t.body_len == 5 && memcmp(t.body, "hello", 5) == 0);
  CHECK(t.bodies == 2);
  CHECK(t.last);

  CHECK_RESULT(get(cli, "example.com", "/two", &call), CTTP_OK);
  CHECK(drive(cli, &r, &t, 2, 5000));
  CHECK(t.finishes == 2);
  CHECK(t.result == CTTP_OK);
  CHECK(t.body_len == 10);
  CHECK_U64(cttp_client_conns(cli), 1);
  CHECK(r.connections == 1);
  CHECK(r.requests == 2);

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(concurrent, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  char const* reply = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
  CHECK(raw_open(&r, reply, strlen(reply), false));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {.max_conns = 8, .max_queue = 8};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  for (int i = 0; i < 8; i++) {
    cttp_call* call = CTTP_NULL;
    CHECK_RESULT(get(cli, "example.com", "/", &call), CTTP_OK);
  }
  CHECK(drive(cli, &r, &t, 8, 8000));
  CHECK(t.finishes == 8);
  CHECK_U64(cttp_client_conns(cli), 8);
  CHECK(r.connections == 8);

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(chunked_body, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  char const* reply =
    "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n";
  CHECK(raw_open(&r, reply, strlen(reply), false));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {.max_conns = 2};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(get(cli, "example.com", "/", &call), CTTP_OK);
  CHECK(drive(cli, &r, &t, 1, 5000));
  CHECK(t.result == CTTP_OK);
  CHECK(t.body_len == 11 && memcmp(t.body, "hello world", 11) == 0);

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(eof_body, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  char const* reply = "HTTP/1.1 200 OK\r\n\r\nuntil-eof";
  CHECK(raw_open(&r, reply, strlen(reply), true));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {.max_conns = 2};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(get(cli, "example.com", "/", &call), CTTP_OK);
  CHECK(drive(cli, &r, &t, 1, 5000));
  CHECK(t.result == CTTP_OK);
  CHECK(t.body_len == 9 && memcmp(t.body, "until-eof", 9) == 0);

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(informational, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  char const* reply = "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
  CHECK(raw_open(&r, reply, strlen(reply), false));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {.max_conns = 2};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(get(cli, "example.com", "/", &call), CTTP_OK);
  CHECK(drive(cli, &r, &t, 1, 5000));
  CHECK(t.result == CTTP_OK);
  CHECK(t.responses == 1);
  CHECK(t.status == 200);
  CHECK(t.body_len == 2);

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(head_response, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  char const* reply = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\n";
  CHECK(raw_open(&r, reply, strlen(reply), false));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {.max_conns = 2};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  cttp_message msg = {
    .head = {.method = CTTP_M_HEAD, .target = CTTP_LIT("/"), .authority = CTTP_LIT("example.com")},
  };
  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(cttp_client_send(cli, &msg, &call), CTTP_OK);
  CHECK(drive(cli, &r, &t, 1, 5000));
  CHECK(t.result == CTTP_OK);
  CHECK(t.status == 200);
  CHECK(t.body_len == 0);

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(queue_limit, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  char const* reply = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
  CHECK(raw_open(&r, reply, strlen(reply), false));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {.max_conns = 1, .max_queue = 1};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  cttp_call* first = CTTP_NULL;
  cttp_call* second = CTTP_NULL;
  cttp_call* third = CTTP_NULL;
  CHECK_RESULT(get(cli, "example.com", "/1", &first), CTTP_OK);
  CHECK_RESULT(get(cli, "example.com", "/2", &second), CTTP_OK);
  CHECK_RESULT(get(cli, "example.com", "/3", &third), CTTP_ELIMIT);
  CHECK(third == CTTP_NULL);

  CHECK(cttp_call_cancel(second));
  CHECK(t.finishes == 1);
  CHECK(t.result == CTTP_ECLOSED);

  CHECK(drive(cli, &r, &t, 2, 5000));
  CHECK(t.finishes == 2);
  CHECK(t.result == CTTP_OK);

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(retry_reused, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  char const* reply = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
  CHECK(raw_open(&r, reply, strlen(reply), true));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {.max_conns = 2};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(get(cli, "example.com", "/1", &call), CTTP_OK);
  CHECK(drive(cli, &r, &t, 1, 5000));
  CHECK(t.result == CTTP_OK);

  raw_conn* idle = &r.conns[0];
  if (idle->sock.handle >= 0) {
    cttp_net_close(idle->sock);
    idle->sock.handle = -1;
  }

  CHECK_RESULT(get(cli, "example.com", "/2", &call), CTTP_OK);
  CHECK(drive(cli, &r, &t, 2, 8000));
  CHECK(t.finishes == 2);
  CHECK(t.result == CTTP_OK);
  CHECK(r.connections == 2);

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(read_timeout, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  CHECK(raw_open(&r, CTTP_NULL, 0, false));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {.max_conns = 2, .read_ms = 60};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(get(cli, "example.com", "/", &call), CTTP_OK);
  CHECK(drive(cli, &r, &t, 1, 5000));
  CHECK(t.finishes == 1);
  CHECK(t.result == CTTP_ETIMEDOUT);

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(connect_timeout, "client,net") {
  CHECK(cttp_net_init());
  tcx t;
  memset(&t, 0, sizeof t);
  resolv res = {.wait = true};
  cttp_client_config cfg = {.max_conns = 1, .connect_ms = 60};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) return;

  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(get(cli, "example.com", "/", &call), CTTP_OK);
  CHECK(drive(cli, CTTP_NULL, &t, 1, 5000));
  CHECK(t.finishes == 1);
  CHECK(t.result == CTTP_ETIMEDOUT);
  CHECK(res.calls >= 1);

  cttp_client_close(cli);
}

TEST(source_upload, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  char const* reply = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
  CHECK(raw_open(&r, reply, strlen(reply), false));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {.max_conns = 2};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  cttp_message msg = {
    .head =
      {.method = CTTP_M_POST, .target = CTTP_LIT("/up"), .authority = CTTP_LIT("example.com")},
    .source = {.ctx = CTTP_NULL, .read = source_read},
  };
  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(cttp_client_send(cli, &msg, &call), CTTP_OK);
  CHECK(drive(cli, &r, &t, 1, 5000));
  CHECK(t.result == CTTP_OK);
  CHECK(r.request_len > 0);
  for (int i = 0; i < 100 && strstr(r.request, "0\r\n\r\n") == CTTP_NULL; i++) raw_pump(&r);
  CHECK(strstr(r.request, "Transfer-Encoding: chunked\r\n") != CTTP_NULL);
  CHECK(strstr(r.request, "5\r\nhello\r\n") != CTTP_NULL);
  CHECK(strstr(r.request, "0\r\n\r\n") != CTTP_NULL);

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(two_authorities, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  char const* reply = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
  CHECK(raw_open(&r, reply, strlen(reply), false));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {.max_conns = 4};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  cttp_call* a = CTTP_NULL;
  cttp_call* b = CTTP_NULL;
  CHECK_RESULT(get(cli, "a.example", "/", &a), CTTP_OK);
  CHECK_RESULT(get(cli, "b.example", "/", &b), CTTP_OK);
  CHECK(drive(cli, &r, &t, 2, 8000));
  CHECK(t.finishes == 2);
  CHECK(t.result == CTTP_OK);
  CHECK_U64(cttp_client_conns(cli), 2);

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(proxy_tunnel, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  char const* reply =
    "HTTP/1.1 200 Connection Established\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello";
  CHECK(raw_open(&r, reply, strlen(reply), false));
  cttp_ip proxy;
  CHECK_RESULT(cttp_net_ip(CTTP_LIT("127.0.0.1"), cttp_net_port(r.listener), &proxy), CTTP_OK);
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {.max_conns = 2, .proxy = proxy};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(get(cli, "origin.example:80", "/", &call), CTTP_OK);
  CHECK(drive(cli, &r, &t, 1, 5000));
  CHECK(t.result == CTTP_OK);
  CHECK(t.status == 200);
  CHECK(t.body_len == 5 && memcmp(t.body, "hello", 5) == 0);
  CHECK(strstr(r.request, "CONNECT origin.example:80 HTTP/1.1\r\n") != CTTP_NULL);
  CHECK(res.calls == 0);

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(cancel_from_body, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  char const* reply = "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n0123456789";
  CHECK(raw_open(&r, reply, strlen(reply), false));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {.max_conns = 2};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(get(cli, "example.com", "/", &call), CTTP_OK);
  t.cancel_on_body = true;
  CHECK(drive(cli, &r, &t, 1, 5000));
  CHECK(t.finishes == 1);
  CHECK(t.result == CTTP_ECLOSED);

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(close_in_flight, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  CHECK(raw_open(&r, CTTP_NULL, 0, false));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {.max_conns = 1, .max_queue = 2};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  cttp_call* first = CTTP_NULL;
  cttp_call* second = CTTP_NULL;
  CHECK_RESULT(get(cli, "example.com", "/1", &first), CTTP_OK);
  CHECK_RESULT(get(cli, "example.com", "/2", &second), CTTP_OK);
  (void)cttp_client_poll(cli, 0);
  cttp_client_close(cli);
  CHECK(t.finishes == 2);
  CHECK(t.result == CTTP_ECLOSED);

  raw_close(&r);
}

TEST(no_retry_after_bytes, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  char const* reply = "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nabc";
  CHECK(raw_open(&r, reply, strlen(reply), true));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {.max_conns = 2};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(get(cli, "example.com", "/", &call), CTTP_OK);
  CHECK(drive(cli, &r, &t, 1, 5000));
  CHECK(t.finishes == 1);
  CHECK(t.result != CTTP_OK);
  CHECK(r.connections == 1);

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(tls_exchange, "client,net") {
  CHECK(cttp_net_init());
  cttp_tls_attach();
  cttp_str cert = sup_file(CTTP_TEST_CERT);
  cttp_str key = sup_file(CTTP_TEST_KEY);
  CHECK(cert.len > 0 && key.len > 0);
  cttp_tls_config server_cfg = {.cert = cert, .key = key};
  cttp_tls* server_tls = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&server_tls, &server_cfg), CTTP_OK);
  cttp_tls_config client_cfg = {.role = CTTP_TLS_CLIENT, .insecure = true};
  cttp_tls* client_ctx = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&client_ctx, &client_cfg), CTTP_OK);
  cttp_server* srv = server_tls ? tls_server(server_tls) : CTTP_NULL;
  CHECK(srv != CTTP_NULL);
  if (!srv || !client_ctx) {
    cttp_server_close(srv);
    cttp_tls_close(client_ctx);
    cttp_tls_close(server_tls);
    return;
  }

  tcx t;
  memset(&t, 0, sizeof t);
  resolv res = {.port = cttp_server_port(srv)};
  cttp_client_config cfg = {.max_conns = 2, .tls = client_ctx};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    cttp_server_close(srv);
    cttp_tls_close(client_ctx);
    cttp_tls_close(server_tls);
    return;
  }

  cttp_call* one = CTTP_NULL;
  cttp_call* two = CTTP_NULL;
  CHECK_RESULT(get(cli, "localhost:443", "/", &one), CTTP_OK);
  CHECK(drive_tls(cli, srv, &t, 1, 8000));
  CHECK(t.result == CTTP_OK);
  CHECK_RESULT(get(cli, "localhost", "/", &two), CTTP_OK);
  CHECK(drive_tls(cli, srv, &t, 2, 8000));
  CHECK(t.finishes == 2);
  CHECK(t.result == CTTP_OK);
  CHECK(t.status == 200);
  CHECK(t.body_len == 6);
  CHECK_U64(cttp_client_conns(cli), 1);

  cttp_client_close(cli);
  cttp_server_close(srv);
  cttp_tls_close(client_ctx);
  cttp_tls_close(server_tls);
}

TEST(tls_refuses_h2, "client,net") {
  CHECK(cttp_net_init());
  cttp_tls_attach();
  cttp_str cert = sup_file(CTTP_TEST_CERT);
  cttp_str key = sup_file(CTTP_TEST_KEY);
  cttp_tls_config h2_alpn = {
    .cert = cert,
    .key = key,
    .alpn = (cttp_str[]){CTTP_LIT("h2"), CTTP_LIT("http/1.1")},
    .alpn_count = 2,
  };
  cttp_tls* server_tls = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&server_tls, &h2_alpn), CTTP_OK);
  cttp_tls_config want_h2 = {
    .role = CTTP_TLS_CLIENT,
    .insecure = true,
    .alpn = (cttp_str[]){CTTP_LIT("h2")},
    .alpn_count = 1,
  };
  cttp_tls* client_ctx = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&client_ctx, &want_h2), CTTP_OK);
  cttp_server* srv = server_tls ? tls_server(server_tls) : CTTP_NULL;
  CHECK(srv != CTTP_NULL);
  if (!srv || !client_ctx) {
    cttp_server_close(srv);
    cttp_tls_close(client_ctx);
    cttp_tls_close(server_tls);
    return;
  }

  tcx t;
  memset(&t, 0, sizeof t);
  resolv res = {.port = cttp_server_port(srv)};
  cttp_client_config cfg = {.max_conns = 2, .tls = client_ctx};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    cttp_server_close(srv);
    cttp_tls_close(client_ctx);
    cttp_tls_close(server_tls);
    return;
  }

  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(get(cli, "localhost", "/", &call), CTTP_OK);
  CHECK(drive_tls(cli, srv, &t, 1, 8000));
  CHECK(t.finishes == 1);
  CHECK(t.result == CTTP_EUNSUPPORTED);

  cttp_client_close(cli);
  cttp_server_close(srv);
  cttp_tls_close(client_ctx);
  cttp_tls_close(server_tls);
}

TEST(api_errors, "client,net") {
  CHECK(cttp_net_init());
  cttp_client* cli = CTTP_NULL;
  cttp_client_config cfg = {};
  CHECK_RESULT(cttp_client_open(&cli, CTTP_NULL), CTTP_EINVAL);
  CHECK_RESULT(cttp_client_open(CTTP_NULL, &cfg), CTTP_EINVAL);
  CHECK_RESULT(cttp_client_open(&cli, &cfg), CTTP_EINVAL);

  tcx t;
  memset(&t, 0, sizeof t);
  resolv res = {.port = 1};
  cttp_client_config good = {.max_conns = 1, .max_queue = 1};
  cli = open_client(&t, &res, &good);
  if (!cli) return;

  cttp_message bad = {.head = {.status = 200, .target = CTTP_LIT("/"), .authority = CTTP_LIT("h")}};
  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(cttp_client_send(cli, &bad, &call), CTTP_EINVAL);
  cttp_message no_authority = {.head = {.method = CTTP_M_GET, .target = CTTP_LIT("/")}};
  CHECK_RESULT(cttp_client_send(cli, &no_authority, &call), CTTP_EINVAL);
  cttp_message bad_port = {
    .head = {.method = CTTP_M_GET, .target = CTTP_LIT("/"), .authority = CTTP_LIT("h:99999")}
  };
  CHECK_RESULT(cttp_client_send(cli, &bad_port, &call), CTTP_EINVAL);
  CHECK_RESULT(cttp_client_send(cli, CTTP_NULL, &call), CTTP_EINVAL);
  CHECK_RESULT(cttp_client_send(cli, &bad, CTTP_NULL), CTTP_EINVAL);
  CHECK(cttp_call_result(CTTP_NULL) == CTTP_EINVAL);
  CHECK(cttp_call_res(CTTP_NULL) == CTTP_NULL);
  CHECK(cttp_call_user(CTTP_NULL) == CTTP_NULL);
  CHECK(!cttp_call_cancel(CTTP_NULL));
  CHECK_U64(cttp_client_conns(CTTP_NULL), 0);
  cttp_client_set_proxy(CTTP_NULL, (cttp_ip){});
  cttp_call_set_user(CTTP_NULL, CTTP_NULL);
  cttp_call_set_timeout(CTTP_NULL, 1, 1);

  cttp_client_close(cli);
  cttp_client_close(CTTP_NULL);
}
