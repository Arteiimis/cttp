#include <stdio.h>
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
  cttp_socket up;
  bool up_open;
  unsigned answered;
} raw_conn;

typedef struct raw {
  cttp_socket listener;
  raw_conn conns[RAW_CONNS];
  size_t n;
  char const* reply;
  size_t reply_len;
  bool close_after_reply;
  bool mute;
  bool relay;
  unsigned short upstream_port;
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
  int res_in_finish;
  char body[4096];
  char reason[160];
  size_t body_len;
  size_t reason_len;
  unsigned status;
  cttp_result result;
  bool last;
  bool cancel_on_body;
  bool send_on_cancel;
  int sent;
  cttp_client* cli;
  cttp_call* call;
} tcx;

static cttp_result flood_read(void* ctx, char* dst, size_t cap, size_t* written) {
  (void)ctx;
  memset(dst, 'f', cap);
  *written = cap;
  return CTTP_OK;
}

static cttp_result stall_read(void* ctx, char* dst, size_t cap, size_t* written) {
  (void)ctx;
  (void)dst;
  (void)cap;
  *written = 0;
  return CTTP_NEED_MORE;
}

typedef struct self_cancel {
  cttp_call* call;
  int cancelled;
} self_cancel;

static cttp_result self_cancel_read(void* ctx, char* dst, size_t cap, size_t* written) {
  self_cancel* s = ctx;
  (void)dst;
  (void)cap;
  *written = 0;
  if (!s->cancelled && s->call) {
    s->cancelled = 1;
    (void)cttp_call_cancel(s->call);
  }
  return CTTP_NEED_MORE;
}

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
    if (t->send_on_cancel) {
      t->send_on_cancel = false;
      cttp_call* next = CTTP_NULL;
      cttp_message msg = {
        .head = {
          .method = CTTP_M_GET,
          .target = CTTP_LIT("/after"),
          .authority = CTTP_LIT("example.com")
        },
      };
      if (cttp_client_send(t->cli, &msg, &next) == CTTP_OK) t->sent++;
    }
  }
}

static void on_finish(void* user, cttp_call* c) {
  tcx* t = user;
  cttp_str const why = cttp_call_reason(c);
  if (why.len > 0 && why.len < sizeof t->reason) {
    memcpy(t->reason, why.data, why.len);
    t->reason_len = why.len;
  }
  t->finishes++;
  t->result = cttp_call_result(c);
  cttp_res const* res = cttp_call_res(c);
  if (res) {
    t->res_in_finish++;
    t->status = res->status;
  }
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
  return cttp_net_listen(&r->listener, (cttp_addr){"127.0.0.1", 0}, 8) == CTTP_OK;
}

static void raw_close(raw* r) {
  for (size_t i = 0; i < r->n; i++) {
    if (r->conns[i].sock.handle >= 0) cttp_net_close(r->conns[i].sock);
  }
  if (r->listener.handle >= 0) cttp_net_close(r->listener);
}

static bool raw_dial(raw_conn* c, unsigned short port) {
  cttp_ip ip;
  if (cttp_net_ip(CTTP_LIT("127.0.0.1"), port, &ip) != CTTP_OK) return false;
  cttp_socket sock = {.handle = -1};
  cttp_result r = cttp_net_connect(&sock, ip);
  int64_t deadline = cttp_net_ms() + 2000;
  while (r == CTTP_NEED_MORE && cttp_net_ms() < deadline) {
    cttp_poll_fd fd = {.sock = sock, .events = CTTP_POLL_WRITE};
    (void)cttp_net_poll(&fd, 1, 5);
    r = cttp_net_connected(sock);
  }
  if (r != CTTP_OK) {
    cttp_net_close(sock);
    return false;
  }
  c->up = sock;
  c->up_open = true;
  return true;
}

static void raw_relay(raw_conn* c) {
  char buf[4096];
  cttp_socket sides[2] = {c->sock, c->up};
  for (size_t i = 0; i < 2; i++) {
    size_t got = 0;
    cttp_result r = cttp_net_recv(sides[i], buf, sizeof buf, &got);
    if (r != CTTP_OK || got == 0) continue;
    cttp_socket to = sides[1 - i];
    size_t off = 0;
    for (int spin = 0; off < got && spin < 100000; spin++) {
      cttp_str part = {.data = buf + off, .len = got - off};
      size_t sent = 0;
      cttp_result s = cttp_net_send(to, &part, 1, &sent);
      off += sent;
      if (s != CTTP_OK && s != CTTP_NEED_MORE) return;
    }
  }
}

static void raw_pump(raw* r) {
  if (r->n < RAW_CONNS) {
    cttp_poll_fd fd = {.sock = r->listener, .events = CTTP_POLL_READ};
    if (cttp_net_poll(&fd, 1, 0) > 0) {
      cttp_socket sock = {.handle = -1};
      if (cttp_net_accept(r->listener, &sock) == CTTP_OK) {
        r->conns[r->n].sock = sock;
        r->conns[r->n].up.handle = -1;
        r->conns[r->n].up_open = false;
        r->conns[r->n].answered = 0;
        r->n++;
        r->connections++;
      }
    }
  }
  for (size_t i = 0; i < r->n; i++) {
    raw_conn* c = &r->conns[i];
    if (c->sock.handle < 0) continue;
    if (r->relay && c->up_open) {
      raw_relay(c);
      continue;
    }
    if (r->mute) continue;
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
      if (r->relay && c->answered >= 1 && !c->up_open && !raw_dial(c, r->upstream_port)) {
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

static bool drive_two(cttp_client* cli, raw* a, raw* b, tcx* t, int want, int ms) {
  int64_t deadline = cttp_net_ms() + ms;
  while (t->finishes < want && cttp_net_ms() < deadline) {
    if (!cttp_client_poll(cli, 5)) return false;
    if (a) raw_pump(a);
    if (b) raw_pump(b);
  }
  return t->finishes >= want;
}

static bool drive_pair(cttp_client* cli, cttp_server* srv, raw* r, tcx* t, int want, int ms) {
  int64_t deadline = cttp_net_ms() + ms;
  while (t->finishes < want && cttp_net_ms() < deadline) {
    if (!cttp_client_poll(cli, 5)) return false;
    if (!cttp_server_poll(srv, 5)) return false;
    if (r) raw_pump(r);
  }
  return t->finishes >= want;
}

static void pump_for(cttp_client* cli, raw* a, raw* b, int ms) {
  int64_t deadline = cttp_net_ms() + ms;
  while (cttp_net_ms() < deadline) {
    (void)cttp_client_poll(cli, 5);
    if (a) raw_pump(a);
    if (b) raw_pump(b);
  }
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
    .abi_version = CTTP_ABI_VERSION,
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
    .head = {
      .method = CTTP_M_GET,
      .target = {.data = target, .len = strlen(target)},
      .authority = {.data = authority, .len = strlen(authority)}
    },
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
  cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION, .max_conns = 2};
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
  CHECK(t.res_in_finish == 1);

  CHECK_RESULT(get(cli, "example.com", "/two", &call), CTTP_OK);
  CHECK(drive(cli, &r, &t, 2, 5000));
  CHECK(t.finishes == 2);
  CHECK(t.result == CTTP_OK);
  CHECK(t.body_len == 10);
  CHECK_U64(cttp_client_conns(cli), 1);
  CHECK(r.connections == 1);
  CHECK(r.requests == 2);
  cttp_client_counters const counts = cttp_client_stats(cli);
  CHECK_U64(counts.dials, 1);
  CHECK_U64(counts.reuses, 1);
  CHECK_U64(counts.calls, 2);
  CHECK_U64(counts.expiries, 0);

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
  cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION, .max_conns = 8, .max_queue = 8};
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
  cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION, .max_conns = 2};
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
  cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION, .max_conns = 2};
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
  CHECK_U64(cttp_client_conns(cli), 0);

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
  cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION, .max_conns = 2};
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

TEST(expect_continue, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  char const* reply = "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
  CHECK(raw_open(&r, reply, strlen(reply), false));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {
    .abi_version = CTTP_ABI_VERSION,
    .max_conns = 1,
    .expect_continue = true,
  };
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  cttp_message msg = {
    .head = {.method = CTTP_M_POST, .target = CTTP_LIT("/"), .authority = CTTP_LIT("example.com")},
    .body = CTTP_LIT("hello"),
  };
  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(cttp_client_send(cli, &msg, &call), CTTP_OK);
  CHECK(drive(cli, &r, &t, 1, 5000));
  CHECK(t.result == CTTP_OK);
  CHECK(t.status == 200);
  CHECK(sup_holds(r.request, r.request_len, "Expect: 100-continue"));
  CHECK(sup_holds(r.request, r.request_len, "hello"));

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(expect_refused, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  char const* reply = "HTTP/1.1 417 Expectation Failed\r\nContent-Length: 0\r\n\r\n";
  CHECK(raw_open(&r, reply, strlen(reply), false));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {
    .abi_version = CTTP_ABI_VERSION,
    .max_conns = 1,
    .expect_continue = true,
  };
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  cttp_message msg = {
    .head = {.method = CTTP_M_POST, .target = CTTP_LIT("/"), .authority = CTTP_LIT("example.com")},
    .body = CTTP_LIT("hello"),
  };
  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(cttp_client_send(cli, &msg, &call), CTTP_OK);
  CHECK(drive(cli, &r, &t, 1, 5000));
  CHECK(t.result == CTTP_OK);
  CHECK(t.status == 417);
  CHECK(!sup_holds(r.request, r.request_len, "hello"));

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(expect_ignored, "client,net,slow") {
  CHECK(cttp_net_init());
  raw r;
  char const* reply = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
  CHECK(raw_open(&r, reply, strlen(reply), false));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {
    .abi_version = CTTP_ABI_VERSION,
    .max_conns = 1,
    .expect_continue = true,
    .read_ms = 400,
  };
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  r.mute = true;
  cttp_message msg = {
    .head = {.method = CTTP_M_POST, .target = CTTP_LIT("/"), .authority = CTTP_LIT("example.com")},
    .body = CTTP_LIT("hello"),
  };
  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(cttp_client_send(cli, &msg, &call), CTTP_OK);
  int64_t quiet = cttp_net_ms() + 600;
  while (cttp_net_ms() < quiet) { CHECK(cttp_client_poll(cli, 5)); }
  r.mute = false;
  CHECK(drive(cli, &r, &t, 1, 5000));
  CHECK(t.result == CTTP_OK);
  CHECK(t.status == 200);
  CHECK(sup_holds(r.request, r.request_len, "hello"));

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
  cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION, .max_conns = 2};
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
  cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION, .max_conns = 1, .max_queue = 1};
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
  cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION, .max_conns = 2};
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
  cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION, .max_conns = 2, .read_ms = 60};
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
  cttp_client_counters const counts = cttp_client_stats(cli);
  CHECK_U64(counts.expiries, 1);
  CHECK_U64(counts.calls, 1);

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(connect_timeout, "client,net") {
  CHECK(cttp_net_init());
  tcx t;
  memset(&t, 0, sizeof t);
  resolv res = {.wait = true};
  cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION, .max_conns = 1, .connect_ms = 60};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) return;

  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(get(cli, "example.com", "/", &call), CTTP_OK);
  CHECK(drive(cli, CTTP_NULL, &t, 1, 5000));
  CHECK(t.finishes == 1);
  CHECK(t.result == CTTP_ETIMEDOUT);
  CHECK(res.calls >= 1);
  CHECK_U64(cttp_client_stats(cli).expiries, 0);

  cttp_client_close(cli);
}

TEST(source_upload, "client,net") {
  CHECK(cttp_net_init());
  g_source_stage = 0;
  raw r;
  char const* reply = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
  CHECK(raw_open(&r, reply, strlen(reply), false));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION, .max_conns = 2};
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
  int64_t const until = cttp_net_ms() + 2000;
  while (cttp_net_ms() < until && strstr(r.request, "0\r\n\r\n") == CTTP_NULL) {
    cttp_poll_fd quiet = {.sock = r.listener, .events = CTTP_POLL_READ};
    (void)cttp_net_poll(&quiet, 1, 5);
    raw_pump(&r);
  }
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
  cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION, .max_conns = 4};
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
  cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION, .max_conns = 2, .proxy = proxy};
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

TEST(write_timeout, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  CHECK(raw_open(&r, CTTP_NULL, 0, false));
  r.mute = true;
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {
    .abi_version = CTTP_ABI_VERSION,
    .max_conns = 1,
    .out_cap = 4096,
    .write_ms = 60,
    .read_ms = 5000
  };
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  cttp_message msg = {
    .head =
      {.method = CTTP_M_POST, .target = CTTP_LIT("/"), .authority = CTTP_LIT("flood.example")},
    .source = {.ctx = CTTP_NULL, .read = flood_read},
  };
  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(cttp_client_send(cli, &msg, &call), CTTP_OK);
  CHECK(drive(cli, &r, &t, 1, 8000));
  CHECK(t.finishes == 1);
  CHECK(t.result == CTTP_ETIMEDOUT);
  CHECK(r.connections == 1);

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(source_stall, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  CHECK(raw_open(&r, CTTP_NULL, 0, false));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg =
    {.abi_version = CTTP_ABI_VERSION, .max_conns = 1, .write_ms = 60, .read_ms = 5000};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  cttp_message msg = {
    .head =
      {.method = CTTP_M_POST, .target = CTTP_LIT("/"), .authority = CTTP_LIT("stall.example")},
    .source = {.ctx = CTTP_NULL, .read = stall_read},
  };
  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(cttp_client_send(cli, &msg, &call), CTTP_OK);
  CHECK(drive(cli, &r, &t, 1, 5000));
  CHECK(t.finishes == 1);
  CHECK(t.result == CTTP_ETIMEDOUT);

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(proxy_reject, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  char const* reply = "HTTP/1.1 407 Proxy Authentication Required\r\nContent-Length: 0\r\n\r\n";
  CHECK(raw_open(&r, reply, strlen(reply), false));
  cttp_ip proxy;
  CHECK_RESULT(cttp_net_ip(CTTP_LIT("127.0.0.1"), cttp_net_port(r.listener), &proxy), CTTP_OK);
  resolv res = {.port = 1};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg =
    {.abi_version = CTTP_ABI_VERSION, .max_conns = 1, .proxy = proxy, .read_ms = 2000};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(get(cli, "origin.example", "/", &call), CTTP_OK);
  CHECK(drive(cli, &r, &t, 1, 5000));
  CHECK(t.finishes == 1);
  CHECK(t.result == CTTP_EPROTO);
  CHECK(res.calls == 0);
  CHECK(r.request_len > 8 && memcmp(r.request, "CONNECT ", 8) == 0);

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(proxy_switch, "client,net") {
  CHECK(cttp_net_init());
  raw first;
  raw second;
  CHECK(raw_open(&first, CTTP_NULL, 0, false));
  char const* reply =
    "HTTP/1.1 200 Connection Established\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
  CHECK(raw_open(&second, reply, strlen(reply), false));
  cttp_ip proxy;
  CHECK_RESULT(cttp_net_ip(CTTP_LIT("127.0.0.1"), cttp_net_port(first.listener), &proxy), CTTP_OK);
  resolv res = {.port = 1};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg =
    {.abi_version = CTTP_ABI_VERSION, .max_conns = 2, .proxy = proxy, .read_ms = 4000};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&first);
    raw_close(&second);
    return;
  }

  cttp_call* stalled = CTTP_NULL;
  CHECK_RESULT(get(cli, "first.example", "/", &stalled), CTTP_OK);
  pump_for(cli, &first, CTTP_NULL, 300);
  CHECK(first.requests > 0);
  CHECK(first.connections == 1);

  cttp_ip next;
  CHECK_RESULT(cttp_net_ip(CTTP_LIT("127.0.0.1"), cttp_net_port(second.listener), &next), CTTP_OK);
  cttp_client_set_proxy(cli, next);

  cttp_call* moved = CTTP_NULL;
  CHECK_RESULT(get(cli, "first.example", "/", &moved), CTTP_OK);
  CHECK(drive_two(cli, &first, &second, &t, 1, 8000));
  CHECK(t.finishes == 1);
  CHECK(t.result == CTTP_OK);
  CHECK(t.status == 200);
  CHECK(t.body_len == 2 && memcmp(t.body, "ok", 2) == 0);
  CHECK(second.connections == 1);
  CHECK(first.connections == 1);
  CHECK(res.calls == 0);

  CHECK(cttp_call_cancel(stalled));
  CHECK(t.finishes == 2);
  CHECK(t.result == CTTP_ECLOSED);

  cttp_client_close(cli);
  raw_close(&first);
  raw_close(&second);
}

TEST(tunnel_tls, "client,net") {
  CHECK(cttp_net_init());
  cttp_tls_attach();
  cttp_str cert = sup_file_env("CTTP_TEST_CERT", CTTP_TEST_CERT);
  cttp_str key = sup_file_env("CTTP_TEST_KEY", CTTP_TEST_KEY);
  CHECK(cert.len > 0 && key.len > 0);
  cttp_tls_config server_cfg = {
    .abi_version = CTTP_ABI_VERSION,
    .cert = cert,
    .key = key,
    .alpn = (cttp_str[]){CTTP_LIT("http/1.1")},
    .alpn_count = 1,
  };
  cttp_tls* server_tls = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&server_tls, &server_cfg), CTTP_OK);
  cttp_tls_config client_cfg = {
    .abi_version = CTTP_ABI_VERSION,
    .role = CTTP_TLS_CLIENT,
    .ca = cert,
    .alpn = (cttp_str[]){CTTP_LIT("http/1.1")},
    .alpn_count = 1,
  };
  cttp_tls* client_ctx = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&client_ctx, &client_cfg), CTTP_OK);
  cttp_server* srv = server_tls ? tls_server(server_tls) : CTTP_NULL;
  CHECK(srv != CTTP_NULL);
  raw r;
  char const* established = "HTTP/1.1 200 Connection Established\r\n\r\n";
  CHECK(raw_open(&r, established, strlen(established), false));
  if (!srv || !client_ctx || r.listener.handle < 0) {
    raw_close(&r);
    cttp_server_close(srv);
    cttp_tls_close(client_ctx);
    cttp_tls_close(server_tls);
    return;
  }
  r.relay = true;
  r.upstream_port = cttp_server_port(srv);

  cttp_ip proxy;
  CHECK_RESULT(cttp_net_ip(CTTP_LIT("127.0.0.1"), cttp_net_port(r.listener), &proxy), CTTP_OK);
  resolv res = {.port = 1};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {
    .abi_version = CTTP_ABI_VERSION,
    .max_conns = 1,
    .tls = client_ctx,
    .proxy = proxy,
    .connect_ms = 5000,
    .read_ms = 5000,
  };
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    cttp_server_close(srv);
    cttp_tls_close(client_ctx);
    cttp_tls_close(server_tls);
    return;
  }

  char authority[64];
  (void)snprintf(authority, sizeof authority, "localhost:%u", (unsigned)cttp_server_port(srv));
  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(get(cli, authority, "/", &call), CTTP_OK);
  CHECK(drive_pair(cli, srv, &r, &t, 1, 15000));
  CHECK(t.finishes == 1);
  CHECK(t.result == CTTP_OK);
  CHECK(t.status == 200);
  CHECK(t.body_len == 3 && memcmp(t.body, "tls", 3) == 0);
  CHECK(res.calls == 0);

  cttp_client_close(cli);
  raw_close(&r);
  cttp_server_close(srv);
  cttp_tls_close(client_ctx);
  cttp_tls_close(server_tls);
}

TEST(cancel_from_body, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  char const* reply = "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n0123456789";
  CHECK(raw_open(&r, reply, strlen(reply), false));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION, .max_conns = 2};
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

TEST(cancel_from_source, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  CHECK(raw_open(&r, CTTP_NULL, 0, false));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION, .max_conns = 1, .read_ms = 3000};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  self_cancel s = {};
  cttp_message msg = {
    .head =
      {.method = CTTP_M_POST, .target = CTTP_LIT("/"), .authority = CTTP_LIT("source.example")},
    .source = {.ctx = &s, .read = self_cancel_read},
  };
  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(cttp_client_send(cli, &msg, &call), CTTP_OK);
  s.call = call;
  CHECK(drive(cli, &r, &t, 1, 5000));
  CHECK(t.finishes == 1);
  CHECK(t.result == CTTP_ECLOSED);

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(cancel_and_send, "client,net") {
  CHECK(cttp_net_init());
  raw r;
  char const* reply = "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n0123456789";
  CHECK(raw_open(&r, reply, strlen(reply), false));
  resolv res = {.port = cttp_net_port(r.listener)};
  tcx t;
  memset(&t, 0, sizeof t);
  cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION, .max_conns = 1, .read_ms = 3000};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }
  t.cli = cli;
  t.cancel_on_body = true;
  t.send_on_cancel = true;

  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(get(cli, "example.com", "/", &call), CTTP_OK);
  CHECK(drive(cli, &r, &t, 2, 8000));
  CHECK(t.finishes == 2);
  CHECK(t.sent == 1);
  CHECK(t.result == CTTP_OK);
  CHECK(t.status == 200);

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
  cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION, .max_conns = 1, .max_queue = 2};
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
  cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION, .max_conns = 2};
  cttp_client* cli = open_client(&t, &res, &cfg);
  if (!cli) {
    raw_close(&r);
    return;
  }

  cttp_call* call = CTTP_NULL;
  CHECK_RESULT(get(cli, "example.com", "/", &call), CTTP_OK);
  CHECK(drive(cli, &r, &t, 1, 5000));
  CHECK(t.finishes == 1);
  CHECK(t.result == CTTP_ECLOSED);
  CHECK(r.connections == 1);

  cttp_client_close(cli);
  raw_close(&r);
}

TEST(tls_exchange, "client,net") {
  CHECK(cttp_net_init());
  cttp_tls_attach();
  cttp_str cert = sup_file_env("CTTP_TEST_CERT", CTTP_TEST_CERT);
  cttp_str key = sup_file_env("CTTP_TEST_KEY", CTTP_TEST_KEY);
  CHECK(cert.len > 0 && key.len > 0);
  cttp_tls_config server_cfg = {.abi_version = CTTP_ABI_VERSION, .cert = cert, .key = key};
  cttp_tls* server_tls = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&server_tls, &server_cfg), CTTP_OK);
  cttp_tls_config client_cfg =
    {.abi_version = CTTP_ABI_VERSION, .role = CTTP_TLS_CLIENT, .insecure = true};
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
  cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION, .max_conns = 2, .tls = client_ctx};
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

TEST(tls_failure_reason, "client,net") {
  CHECK(cttp_net_init());
  cttp_tls_attach();
  char const* const wanted[2] = {"expired", "mismatch"};
  cttp_str pairs[2][2];
  pairs[0][0] = sup_file_env("CTTP_TEST_EXPIRED_CERT", CTTP_TEST_EXPIRED_CERT);
  pairs[0][1] = sup_file_env("CTTP_TEST_EXPIRED_KEY", CTTP_TEST_EXPIRED_KEY);
  pairs[1][0] = sup_file_env("CTTP_TEST_OTHER_CERT", CTTP_TEST_OTHER_CERT);
  pairs[1][1] = sup_file_env("CTTP_TEST_OTHER_KEY", CTTP_TEST_OTHER_KEY);

  for (size_t i = 0; i < 2; i++) {
    cttp_tls_config server_cfg = {
      .abi_version = CTTP_ABI_VERSION,
      .cert = pairs[i][0],
      .key = pairs[i][1],
    };
    cttp_tls* server_tls = CTTP_NULL;
    CHECK_RESULT(cttp_tls_open(&server_tls, &server_cfg), CTTP_OK);
    cttp_tls_config client_cfg = {
      .abi_version = CTTP_ABI_VERSION,
      .role = CTTP_TLS_CLIENT,
      .ca = pairs[i][0],
    };
    cttp_tls* client_ctx = CTTP_NULL;
    CHECK_RESULT(cttp_tls_open(&client_ctx, &client_cfg), CTTP_OK);
    cttp_server* srv = server_tls ? tls_server(server_tls) : CTTP_NULL;
    CHECK(srv != CTTP_NULL);
    if (srv && client_ctx) {
      tcx t;
      memset(&t, 0, sizeof t);
      resolv res = {.port = cttp_server_port(srv)};
      cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION, .max_conns = 1, .tls = client_ctx};
      cttp_client* cli = open_client(&t, &res, &cfg);
      if (cli) {
        char authority[64];
        (void)
          snprintf(authority, sizeof authority, "localhost:%u", (unsigned)cttp_server_port(srv));
        cttp_call* call = CTTP_NULL;
        CHECK_RESULT(get(cli, authority, "/", &call), CTTP_OK);
        CHECK(drive_tls(cli, srv, &t, 1, 8000));
        CHECK(t.finishes == 1);
        CHECK(t.result != CTTP_OK);
        CHECK(t.reason_len > 0);
        CHECK(sup_holds(t.reason, t.reason_len, wanted[i]));
        cttp_client_close(cli);
      }
    }
    cttp_server_close(srv);
    cttp_tls_close(client_ctx);
    cttp_tls_close(server_tls);
  }
}

TEST(tls_refuses_h2, "client,net") {
  CHECK(cttp_net_init());
  cttp_tls_attach();
  cttp_str cert = sup_file_env("CTTP_TEST_CERT", CTTP_TEST_CERT);
  cttp_str key = sup_file_env("CTTP_TEST_KEY", CTTP_TEST_KEY);
  cttp_tls_config h2_alpn = {
    .abi_version = CTTP_ABI_VERSION,
    .cert = cert,
    .key = key,
    .alpn = (cttp_str[]){CTTP_LIT("h2"), CTTP_LIT("http/1.1")},
    .alpn_count = 2,
  };
  cttp_tls* server_tls = CTTP_NULL;
  CHECK_RESULT(cttp_tls_open(&server_tls, &h2_alpn), CTTP_OK);
  cttp_tls_config want_h2 = {
    .abi_version = CTTP_ABI_VERSION,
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
  cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION, .max_conns = 2, .tls = client_ctx};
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
  cttp_client_config cfg = {.abi_version = CTTP_ABI_VERSION};
  CHECK_RESULT(cttp_client_open(&cli, CTTP_NULL), CTTP_EINVAL);
  CHECK_RESULT(cttp_client_open(CTTP_NULL, &cfg), CTTP_EINVAL);
  CHECK_RESULT(cttp_client_open(&cli, &cfg), CTTP_EINVAL);

  tcx t;
  memset(&t, 0, sizeof t);
  resolv res = {.port = 1};
  cttp_client_config good = {.abi_version = CTTP_ABI_VERSION, .max_conns = 1, .max_queue = 1};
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

TEST(abi_version, "client,net") {
  CHECK(cttp_net_init());
  tcx t;
  memset(&t, 0, sizeof t);
  resolv res = {.port = 1};
  cttp_client_config cfg = {
    .abi_version = CTTP_ABI_VERSION,
    .handler = handler(&t),
    .resolve = {.ctx = &res, .lookup = lookup},
    .max_conns = 1,
  };

  cttp_client* cli = CTTP_NULL;
  CHECK_RESULT(cttp_client_open(&cli, &cfg), CTTP_OK);
  CHECK(cli != CTTP_NULL);
  cttp_client_close(cli);

  cli = CTTP_NULL;
  cfg.abi_version = 0;
  CHECK_RESULT(cttp_client_open(&cli, &cfg), CTTP_EINVAL);
  CHECK(cli == CTTP_NULL);

  cfg.abi_version = CTTP_ABI_VERSION + 1;
  CHECK_RESULT(cttp_client_open(&cli, &cfg), CTTP_EINVAL);
  CHECK(cli == CTTP_NULL);

  uint32_t* only = malloc(sizeof *only);
  CHECK(only != CTTP_NULL);
  if (only) {
    cli = CTTP_NULL;
    *only = CTTP_ABI_VERSION + 1;
    CHECK_RESULT(cttp_client_open(&cli, (cttp_client_config const*)only), CTTP_EINVAL);
    CHECK(cli == CTTP_NULL);
    *only = 0;
    CHECK_RESULT(cttp_client_open(&cli, (cttp_client_config const*)only), CTTP_EINVAL);
    free(only);
  }
}
