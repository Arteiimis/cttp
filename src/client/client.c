#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "cttp/client.h"
#include "cttp/net.h"

enum {
  CT_ADDRS = 8,
  CT_TUNNEL_MAX = 2048,
  CT_SOURCE_CHUNK = 2048,
  CT_REASON_MAX = 160
};

enum conn_state {
  CT_CONN_FREE = 0,
  CT_CONN_CONNECT,
  CT_CONN_TUNNEL,
  CT_CONN_HANDSHAKE,
  CT_CONN_HEAD,
  CT_CONN_WAIT,
  CT_CONN_BODY,
  CT_CONN_IDLE
};

typedef struct ct_conn ct_conn;

struct cttp_call {
  cttp_client* cli;
  cttp_message msg;
  char* body_copy;
  cttp_header* head_fields;
  ct_conn* conn;
  void* user;
  char host[256];
  char reason[CT_REASON_MAX];
  size_t host_len;
  size_t reason_len;
  unsigned short port;
  int read_ms;
  int write_ms;
  cttp_result result;
  bool done;
  bool flushed;
  bool saw_response;
  bool retried;
};

struct ct_conn {
  cttp_client* cli;
  cttp_socket sock;
  unsigned state;
  bool want_write;
  bool waiting;
  bool dialing;
  bool reused;
  bool keep;
  bool head_written;
  bool request_done;
  bool awaiting_continue;
  bool saw_continue;
  bool eof;
  bool polled;
  unsigned gen;
  cttp_ip addrs[CT_ADDRS];
  size_t addr_count;
  size_t addr_at;
  char host[256];
  size_t host_len;
  unsigned short port;
  char* buf;
  size_t cap;
  size_t have;
  size_t start;
  size_t body_at;
  char* out;
  size_t out_cap;
  size_t out_len;
  size_t out_sent;
  size_t body_pos;
  cttp_header* fields;
  cttp_res res;
  cttp_body_decoder dec;
  cttp_call* call;
  int64_t deadline;
};

struct cttp_client {
  cttp_client_config cfg;
  cttp_client_counters counters;
  ct_conn* conns;
  size_t max_conns;
  size_t nconns;
  cttp_poll_fd* pfds;
  size_t* slots;
  cttp_call** queue;
  size_t queue_cap;
  size_t queue_len;
  char* proxy_auth;
  size_t proxy_auth_len;
  cttp_ip proxy;
  unsigned generation;
};

static void conn_fail(cttp_client* cli, ct_conn* c, cttp_result result);
static bool conn_advance(cttp_client* cli, ct_conn* c);
static bool conn_wait(cttp_client* cli, ct_conn* c);
static bool conn_head(cttp_client* cli, ct_conn* c);

static cttp_str view(char const* data, size_t len) {
  return (cttp_str){.data = data, .len = len};
}

static bool waits_for_verdict(cttp_client_config const* cfg, cttp_message const* msg) {
  if (!cfg->expect_continue) return false;
  return msg->source.read != CTTP_NULL || msg->body.len > 0;
}

static bool expect_attach(cttp_client* cli, cttp_call* call) {
  if (!waits_for_verdict(&cli->cfg, &call->msg)) return true;
  size_t const n = call->msg.head.field_count;
  cttp_header* slots = malloc((n + 1) * sizeof *slots);
  if (!slots) return false;
  if (n > 0 && call->msg.head.fields) { memcpy(slots, call->msg.head.fields, n * sizeof *slots); }
  slots[n] = (cttp_header){.name = CTTP_LIT("Expect"), .value = CTTP_LIT("100-continue")};
  call->head_fields = slots;
  call->msg.head.fields = slots;
  call->msg.head.field_count = n + 1;
  return true;
}

static void queue_remove_at(cttp_client* cli, size_t at) {
  size_t left = cli->queue_len - at - 1;
  if (left > 0) memmove(&cli->queue[at], &cli->queue[at + 1], left * sizeof cli->queue[0]);
  cli->queue_len--;
}

static void queue_remove(cttp_client* cli, cttp_call* call) {
  for (size_t i = 0; i < cli->queue_len; i++) {
    if (cli->queue[i] != call) continue;
    queue_remove_at(cli, i);
    return;
  }
}

static bool queue_push(cttp_client* cli, cttp_call* call) {
  if (cli->queue_len >= cli->queue_cap) return false;
  cli->queue[cli->queue_len++] = call;
  return true;
}

static bool authority_host(cttp_str authority, char* host, size_t* host_len, size_t* at) {
  size_t n = 0;
  if (authority.data[0] == '[') {
    size_t i = 1;
    while (i < authority.len && authority.data[i] != ']') { host[n++] = authority.data[i++]; }
    if (i >= authority.len) return false;
    *host_len = n;
    *at = i + 1;
    return true;
  }
  size_t colon = authority.len;
  for (size_t i = 0; i < authority.len; i++) {
    if (authority.data[i] == ':') colon = i;
  }
  if (colon == 0) return false;
  for (size_t i = 0; i < colon; i++) host[n++] = authority.data[i];
  *host_len = n;
  *at = colon;
  return true;
}

static bool authority_port(cttp_str authority, size_t at, unsigned short* port) {
  if (at == authority.len) return true;
  if (authority.data[at] != ':') return false;
  at++;
  if (at == authority.len) return false;
  unsigned value = 0;
  for (size_t i = at; i < authority.len; i++) {
    char ch = authority.data[i];
    if (ch < '0' || ch > '9') return false;
    value = (value * 10U) + (unsigned)(ch - '0');
    if (value > 65535U) return false;
  }
  *port = (unsigned short)value;
  return true;
}

static bool split_authority(
  cttp_str authority,
  char* host,
  size_t cap,
  size_t* host_len,
  unsigned short* port,
  unsigned short fallback
) {
  if (authority.len == 0 || authority.len >= cap) return false;
  size_t at = 0;
  if (!authority_host(authority, host, host_len, &at)) return false;
  *port = fallback;
  return authority_port(authority, at, port);
}

static void conn_close(cttp_client* cli, ct_conn* c);

static void conn_done(cttp_client* cli, ct_conn* c, bool reusable) {
  if (c->state == CT_CONN_FREE) return;
  if (!reusable || c->have != c->start) {
    conn_close(cli, c);
    return;
  }
  c->state = CT_CONN_IDLE;
  c->want_write = false;
  c->waiting = false;
  c->dialing = false;
  c->reused = false;
  c->keep = false;
  c->head_written = false;
  c->request_done = false;
  c->awaiting_continue = false;
  c->saw_continue = false;
  c->body_pos = 0;
  c->eof = false;
  c->out_len = 0;
  c->out_sent = 0;
  c->have = 0;
  c->start = 0;
  c->body_at = 0;
  c->deadline = cttp_net_ms() + cli->cfg.idle_ms;
}

static void call_report(cttp_client* cli, cttp_call* call, cttp_result result) {
  cli->counters.calls++;
  call->done = true;
  call->result = result;
  if (cli->cfg.handler.on_finish) cli->cfg.handler.on_finish(cli->cfg.handler.user, call);
  call->conn = CTTP_NULL;
  free(call->body_copy);
  free(call->head_fields);
  free(call);
}

static void call_finish(cttp_client* cli, cttp_call* call, cttp_result result) {
  if (!call || call->done) return;
  ct_conn* c = call->conn;
  if (c) c->call = CTTP_NULL;
  call_report(cli, call, result);
  if (c) conn_done(cli, c, result == CTTP_OK && c->keep);
}

static void conn_close(cttp_client* cli, ct_conn* c) {
  if (c->state == CT_CONN_FREE) return;
  c->gen = ++cli->generation;
  cttp_call* call = c->call;
  c->call = CTTP_NULL;
  c->state = CT_CONN_FREE;
  if (c->sock.handle >= 0) cttp_net_close(c->sock);
  c->sock = (cttp_socket){.handle = -1};
  c->want_write = false;
  c->waiting = false;
  c->dialing = false;
  c->reused = false;
  c->keep = false;
  c->head_written = false;
  c->request_done = false;
  c->awaiting_continue = false;
  c->saw_continue = false;
  cli->nconns--;
  if (call && !call->done) { call_report(cli, call, CTTP_ECLOSED); }
}

static void conn_fail(cttp_client* cli, ct_conn* c, cttp_result result) {
  cttp_call* call = c->call;
  if (call) {
    c->call = CTTP_NULL;
    call_finish(cli, call, result);
    if (c->state == CT_CONN_FREE) return;
  }
  conn_close(cli, c);
}

static ct_conn* conn_alloc(cttp_client* cli) {
  if (cli->nconns >= cli->max_conns) return CTTP_NULL;
  for (size_t i = 0; i < cli->max_conns; i++) {
    ct_conn* c = &cli->conns[i];
    if (c->state != CT_CONN_FREE) continue;
    char* buf = c->buf;
    char* out = c->out;
    cttp_header* fields = c->fields;
    size_t cap = c->cap;
    size_t out_cap = c->out_cap;
    *c = (ct_conn){
      .cli = cli,
      .sock = {.handle = -1},
      .state = CT_CONN_CONNECT,
      .buf = buf,
      .cap = cap,
      .have = 0,
      .start = 0,
      .out = out,
      .out_cap = out_cap,
      .out_len = 0,
      .out_sent = 0,
      .fields = fields,
    };
    cli->nconns++;
    return c;
  }
  return CTTP_NULL;
}

static ct_conn* idle_match(cttp_client* cli, cttp_call* call) {
  for (size_t i = 0; i < cli->max_conns; i++) {
    ct_conn* c = &cli->conns[i];
    if (c->state != CT_CONN_IDLE) continue;
    if (c->port != call->port) continue;
    if (c->host_len != call->host_len) continue;
    if (!cttp_eq_ci(view(c->host, c->host_len), view(call->host, call->host_len))) continue;
    return c;
  }
  return CTTP_NULL;
}

static void bind_call(cttp_client* cli, ct_conn* c, cttp_call* call, bool reused) {
  if (reused) cli->counters.reuses++;
  c->gen = ++cli->generation;
  c->call = call;
  call->conn = c;
  c->reused = reused;
  c->keep = false;
  c->head_written = false;
  c->request_done = false;
  c->awaiting_continue = false;
  c->saw_continue = false;
  c->body_pos = 0;
  c->eof = false;
  c->out_len = 0;
  c->out_sent = 0;
  c->have = 0;
  c->start = 0;
  c->body_at = 0;
  c->waiting = false;
  memcpy(c->host, call->host, call->host_len);
  c->host_len = call->host_len;
  c->port = call->port;
  memset(&c->res, 0, sizeof c->res);
  if (reused) {
    c->state = CT_CONN_HEAD;
    c->deadline = cttp_net_ms() + call->write_ms;
    return;
  }
  c->state = CT_CONN_CONNECT;
  c->addr_count = 0;
  c->addr_at = 0;
  c->dialing = false;
  c->deadline = cttp_net_ms() + cli->cfg.connect_ms;
}

static void service(cttp_client* cli) {
  while (cli->queue_len > 0) {
    cttp_call* call = cli->queue[0];
    ct_conn* match = idle_match(cli, call);
    if (!match) break;
    queue_remove_at(cli, 0);
    bind_call(cli, match, call, true);
  }
  while (cli->queue_len > 0) {
    ct_conn* fresh = conn_alloc(cli);
    if (!fresh) break;
    cttp_call* call = cli->queue[0];
    queue_remove_at(cli, 0);
    bind_call(cli, fresh, call, false);
  }
}

static bool replayable(cttp_call const* call) {
  return call->msg.source.read == CTTP_NULL;
}

static bool can_retry(ct_conn const* c, cttp_call const* call) {
  if (!c->reused || call->saw_response || call->retried) return false;
  if (!replayable(call)) return false;
  return cttp_method_is_idempotent(call->msg.head.method);
}

static bool conn_error(cttp_client* cli, ct_conn* c, cttp_result r) {
  cttp_call* call = c->call;
  if (call && can_retry(c, call)) {
    call->retried = true;
    call->flushed = false;
    call->conn = CTTP_NULL;
    c->call = CTTP_NULL;
    c->reused = false;
    if (!queue_push(cli, call)) call_finish(cli, call, CTTP_ELIMIT);
    conn_close(cli, c);
    return false;
  }
  conn_fail(cli, c, r);
  return false;
}

static bool conn_flush(cttp_client* cli, ct_conn* c) {
  while (c->out_sent < c->out_len) {
    cttp_str part = view(c->out + c->out_sent, c->out_len - c->out_sent);
    size_t sent = 0;
    cttp_result r = cttp_net_send(c->sock, &part, 1, &sent);
    if (r == CTTP_NEED_MORE) {
      c->want_write = true;
      return true;
    }
    if (r != CTTP_OK) { return conn_error(cli, c, r); }
    c->out_sent += sent;
    bool uploading = c->state == CT_CONN_HEAD && c->call && !c->request_done;
    if (uploading) c->deadline = cttp_net_ms() + c->call->write_ms;
  }
  c->want_write = false;
  c->out_len = 0;
  c->out_sent = 0;
  return true;
}

static bool conn_read(cttp_client* cli, ct_conn* c) {
  cttp_call* call = c->call;
  if (!call) {
    char unused[64];
    size_t got = 0;
    cttp_result r = cttp_net_recv(c->sock, unused, sizeof unused, &got);
    if (r == CTTP_NEED_MORE) return true;
    conn_close(cli, c);
    return false;
  }
  if (c->have == c->cap && c->start > 0) {
    size_t left = c->have - c->start;
    if (left > 0) memmove(c->buf, c->buf + c->start, left);
    c->have = left;
    c->body_at = c->body_at > c->start ? c->body_at - c->start : 0;
    c->start = 0;
  }
  if (c->have == c->cap) {
    conn_fail(cli, c, CTTP_ELIMIT);
    return false;
  }
  size_t want = c->state == CT_CONN_TUNNEL ? 1 : c->cap - c->have;
  if (want > c->cap - c->have) want = c->cap - c->have;
  size_t got = 0;
  cttp_result r = cttp_net_recv(c->sock, c->buf + c->have, want, &got);
  if (r == CTTP_OK) {
    c->have += got;
    call->saw_response = true;
    c->deadline = cttp_net_ms() + call->read_ms;
    return true;
  }
  if (r == CTTP_NEED_MORE) return true;
  if (r == CTTP_ECLOSED && c->res.body.kind == CTTP_BODY_EOF) {
    c->eof = true;
    return true;
  }
  return conn_error(cli, c, r);
}

static bool request_body(cttp_client* cli, ct_conn* c) {
  (void)cli;
  cttp_call* call = c->call;
  cttp_str body = call->body_copy ? view(call->body_copy, call->msg.body.len) : call->msg.body;
  while (c->body_pos < body.len && c->out_len < c->out_cap) {
    size_t take = body.len - c->body_pos;
    if (take > c->out_cap - c->out_len) take = c->out_cap - c->out_len;
    memcpy(c->out + c->out_len, body.data + c->body_pos, take);
    c->out_len += take;
    c->body_pos += take;
  }
  if (c->body_pos < body.len) return true;
  c->request_done = true;
  return true;
}

enum src_pull {
  SRC_STALE,
  SRC_BLOCKED,
  SRC_FAILED,
  SRC_DATA
};

static enum src_pull request_pull(
  cttp_client* cli,
  ct_conn* c,
  cttp_call* call,
  unsigned gen,
  char* scratch,
  size_t cap,
  size_t* n,
  cttp_result* out
) {
  cttp_result r = call->msg.source.read(call->msg.source.ctx, scratch, cap, n);
  if (c->gen != gen) return SRC_STALE;
  if (r == CTTP_NEED_MORE || (r == CTTP_OK && *n == 0)) {
    bool first = !c->waiting;
    c->waiting = true;
    if (first) c->deadline = cttp_net_ms() + call->write_ms;
    return SRC_BLOCKED;
  }
  if (r != CTTP_OK && r != CTTP_EDONE) {
    conn_fail(cli, c, r);
    return SRC_FAILED;
  }
  if (*n > cap || (r == CTTP_EDONE && *n != 0)) {
    conn_fail(cli, c, CTTP_EPROTO);
    return SRC_FAILED;
  }
  c->waiting = false;
  c->deadline = cttp_net_ms() + call->write_ms;
  *out = r;
  return SRC_DATA;
}

static bool
request_put_chunk(cttp_client* cli, ct_conn* c, char const* data, size_t n, cttp_result r) {
  cttp_writer w;
  cttp_writer_init(&w, c->out + c->out_len, c->out_cap - c->out_len);
  bool ok = false;
  if (r == CTTP_EDONE) {
    ok = cttp_put_last_chunk(&w);
  } else {
    ok = cttp_put_chunk(&w, view(data, n));
  }
  if (!ok) {
    conn_fail(cli, c, CTTP_ELIMIT);
    return false;
  }
  c->out_len += cttp_writer_len(&w);
  return true;
}

static bool request_source(cttp_client* cli, ct_conn* c) {
  unsigned const gen = c->gen;
  cttp_call* call = c->call;
  char scratch[CT_SOURCE_CHUNK];
  while (c->out_cap - c->out_len > 64) {
    size_t cap = c->out_cap - c->out_len - 32;
    if (cap > sizeof scratch) cap = sizeof scratch;
    size_t n = 0;
    cttp_result r = CTTP_OK;
    enum src_pull pull = request_pull(cli, c, call, gen, scratch, cap, &n, &r);
    if (pull == SRC_STALE || pull == SRC_FAILED) return false;
    if (pull == SRC_BLOCKED) return true;
    if (!request_put_chunk(cli, c, scratch, n, r)) return false;
    if (r == CTTP_EDONE) {
      c->request_done = true;
      return true;
    }
  }
  return true;
}

static bool conn_fill_request(cttp_client* cli, ct_conn* c) {
  cttp_call* call = c->call;
  if (!c->head_written) {
    cttp_head h = call->msg.head;
    h.status = 0;
    h.len = call->msg.source.read != CTTP_NULL ? CTTP_LEN_NONE : (uint64_t)call->msg.body.len;
    cttp_writer w;
    cttp_writer_init(&w, c->out, c->out_cap);
    if (!cttp_head_put(&w, &h)) {
      conn_fail(cli, c, cttp_writer_err(&w));
      return false;
    }
    c->out_len = cttp_writer_len(&w);
    c->head_written = true;
    c->awaiting_continue = waits_for_verdict(&cli->cfg, &call->msg);
  }
  if (c->awaiting_continue) return true;
  if (c->request_done) return true;
  if (call->msg.source.read != CTTP_NULL) return request_source(cli, c);
  return request_body(cli, c);
}

static bool finish_body(cttp_client* cli, ct_conn* c) {
  unsigned gen = c->gen;
  cttp_call* call = c->call;
  if (!call) return false;
  if (c->res.body.kind == CTTP_BODY_EOF) c->keep = false;
  if (cli->cfg.handler.on_body) {
    cli->cfg.handler.on_body(cli->cfg.handler.user, call, CTTP_NIL, true);
  }
  if (c->gen != gen) return false;
  call_finish(cli, call, CTTP_OK);
  return false;
}

static bool conn_body(cttp_client* cli, ct_conn* c) {
  unsigned gen = c->gen;
  cttp_call* call = c->call;
  for (;;) {
    cttp_str span;
    size_t used = 0;
    cttp_result r =
      cttp_body_next(&c->dec, c->buf + c->body_at, c->have - c->body_at, &used, &span);
    c->body_at += used;
    if (r == CTTP_OK) {
      if (span.len > 0 && cli->cfg.handler.on_body) {
        cli->cfg.handler.on_body(cli->cfg.handler.user, call, span, false);
        if (c->gen != gen) return false;
      }
      continue;
    }
    if (r == CTTP_NEED_MORE) break;
    if (r == CTTP_EDONE) {
      c->start = c->body_at;
      return finish_body(cli, c);
    }
    conn_fail(cli, c, r == CTTP_ELIMIT ? CTTP_ELIMIT : CTTP_EPROTO);
    return false;
  }
  c->start = c->body_at;
  if (c->start == c->have) {
    c->start = 0;
    c->have = 0;
    c->body_at = 0;
  }
  if (c->eof) return finish_body(cli, c);
  return true;
}

enum head {
  HEAD_FAILED,
  HEAD_WAIT,
  HEAD_CONTINUE,
  HEAD_PARSED
};

static enum head head_parse(cttp_client* cli, ct_conn* c) {
  c->res.fields = c->fields;
  c->res.field_cap = cli->cfg.max_fields;
  for (;;) {
    if (c->have == c->start) return HEAD_WAIT;
    cttp_result r = cttp_res_parse(&c->res, c->buf + c->start, c->have - c->start);
    if (r == CTTP_NEED_MORE) return HEAD_WAIT;
    if (r != CTTP_OK) {
      conn_fail(cli, c, r == CTTP_ELIMIT ? CTTP_ELIMIT : CTTP_EPROTO);
      return HEAD_FAILED;
    }
    if (c->res.status >= 200) return HEAD_PARSED;
    c->saw_continue = true;
    c->start += c->res.head_len;
    if (!c->request_done) return HEAD_CONTINUE;
  }
}

static bool head_body(cttp_client* cli, ct_conn* c, cttp_call* call, unsigned gen) {
  bool const bodyless = !cttp_status_body(c->res.status) || call->msg.head.method == CTTP_M_HEAD;
  if (call->msg.head.method == CTTP_M_HEAD) cttp_res_skip_body(&c->res);
  c->keep = (c->res.flags & CTTP_F_KEEP_ALIVE) != 0;
  if (cli->cfg.handler.on_response) {
    cli->cfg.handler.on_response(cli->cfg.handler.user, call);
    if (c->gen != gen) return false;
  }
  c->state = CT_CONN_BODY;
  if (bodyless) {
    c->start += c->res.head_len;
    c->body_at = c->start;
    return finish_body(cli, c);
  }
  cttp_body_init(&c->dec, &c->res.body);
  c->body_at = c->start + c->res.head_len;
  return conn_body(cli, c);
}

static bool conn_wait(cttp_client* cli, ct_conn* c) {
  unsigned gen = c->gen;
  cttp_call* call = c->call;
  c->saw_continue = false;
  enum head parsed = head_parse(cli, c);
  if (parsed == HEAD_FAILED) return false;
  if (parsed == HEAD_PARSED) return head_body(cli, c, call, gen);
  if (parsed == HEAD_WAIT && !c->saw_continue) return true;
  c->awaiting_continue = false;
  c->state = CT_CONN_HEAD;
  call->flushed = false;
  return true;
}

static bool conn_head(cttp_client* cli, ct_conn* c) {
  unsigned gen = c->gen;
  cttp_call* call = c->call;
  if (!c->request_done || c->out_sent < c->out_len) {
    if (!conn_fill_request(cli, c)) return false;
    if (!conn_flush(cli, c)) return false;
    bool const sent = c->out_sent == c->out_len && (c->request_done || c->awaiting_continue);
    if (!call->flushed && sent) {
      call->flushed = true;
      c->deadline = cttp_net_ms() + call->read_ms;
    }
    if (c->awaiting_continue && c->out_sent == c->out_len) {
      c->state = CT_CONN_WAIT;
      return conn_wait(cli, c);
    }
    return true;
  }
  if (!call->flushed) {
    call->flushed = true;
    c->deadline = cttp_net_ms() + call->read_ms;
  }

  enum head parsed = head_parse(cli, c);
  if (parsed == HEAD_FAILED) return false;
  if (parsed == HEAD_WAIT) return true;
  return head_body(cli, c, call, gen);
}

static void call_note_reason(cttp_call* call, cttp_socket sock) {
  if (!call || call->reason_len > 0) return;
  cttp_str why = cttp_net_reason(sock);
  if (why.len == 0) return;
  size_t n = why.len < sizeof call->reason - 1 ? why.len : sizeof call->reason - 1;
  memcpy(call->reason, why.data, n);
  call->reason_len = n;
}

static bool conn_handshake(cttp_client* cli, ct_conn* c) {
  bool want_write = false;
  cttp_result r = cttp_net_handshake(c->sock, &want_write);
  if (r == CTTP_NEED_MORE) {
    c->want_write = want_write;
    return true;
  }
  if (r != CTTP_OK) {
    call_note_reason(c->call, c->sock);
    conn_fail(cli, c, r);
    return false;
  }
  cttp_str proto = cttp_net_proto(c->sock);
  if (proto.len > 0 && !cttp_eq_ci(proto, CTTP_LIT("http/1.1"))) {
    conn_fail(cli, c, CTTP_EUNSUPPORTED);
    return false;
  }
  c->want_write = false;
  c->state = CT_CONN_HEAD;
  return conn_head(cli, c);
}

static size_t put_port(char* out, unsigned short port) {
  char digits[5];
  size_t n = 0;
  do {
    digits[n++] = (char)('0' + (port % 10U));
    port = (unsigned short)(port / 10U);
  } while (port != 0);
  for (size_t i = 0; i < n; i++) out[i] = digits[n - 1 - i];
  return n;
}

static bool tunnel_request(cttp_client* cli, ct_conn* c) {
  cttp_call* call = c->call;
  char target[300];
  size_t n = 0;
  bool bare = call->host_len > 0 && memchr(call->host, ':', call->host_len) == CTTP_NULL;
  if (bare) {
    memcpy(target, call->host, call->host_len);
    n = call->host_len;
  } else {
    target[n++] = '[';
    memcpy(target + n, call->host, call->host_len);
    n += call->host_len;
    target[n++] = ']';
  }
  target[n++] = ':';
  n += put_port(target + n, call->port);

  cttp_header auth = {.name = CTTP_LIT("Proxy-Authorization"), .value = cli->cfg.proxy_auth};
  cttp_head h = {
    .method = CTTP_M_CONNECT,
    .target = view(target, n),
    .authority = view(target, n),
    .fields = cli->proxy_auth_len > 0 ? &auth : CTTP_NULL,
    .field_count = cli->proxy_auth_len > 0 ? 1 : 0,
  };
  cttp_writer w;
  cttp_writer_init(&w, c->out, c->out_cap);
  if (!cttp_head_put(&w, &h)) {
    conn_fail(cli, c, cttp_writer_err(&w));
    return false;
  }
  c->out_len = cttp_writer_len(&w);
  c->head_written = true;
  c->request_done = true;
  return true;
}

static bool conn_tunnel(cttp_client* cli, ct_conn* c) {
  if (!c->head_written && !tunnel_request(cli, c)) return false;
  if (c->out_sent < c->out_len) {
    if (!conn_flush(cli, c)) return false;
    if (c->out_sent < c->out_len) return true;
  }
  if (c->have == c->start) return true;

  cttp_res res = {.fields = c->fields, .field_cap = cli->cfg.max_fields};
  cttp_result r = cttp_res_parse(&res, c->buf + c->start, c->have - c->start);
  if (r == CTTP_NEED_MORE) return true;
  if (r != CTTP_OK || res.status / 100 != 2) {
    conn_fail(cli, c, r == CTTP_OK ? CTTP_EPROTO : r);
    return false;
  }
  c->start += res.head_len;
  if (c->have == c->start) {
    c->start = 0;
    c->have = 0;
  }
  c->head_written = false;
  c->request_done = false;
  c->out_len = 0;
  c->out_sent = 0;
  if (cli->cfg.tls) {
    cttp_result wrapped = cttp_net_wrap(&c->sock, cli->cfg.tls, view(c->host, c->host_len));
    if (wrapped != CTTP_OK) {
      conn_fail(cli, c, wrapped);
      return false;
    }
    c->state = CT_CONN_HANDSHAKE;
    return conn_handshake(cli, c);
  }
  c->state = CT_CONN_HEAD;
  return conn_head(cli, c);
}

static bool conn_dialed(cttp_client* cli, ct_conn* c) {
  c->want_write = false;
  c->deadline = cttp_net_ms() + cli->cfg.connect_ms;
  if (cli->proxy.family != 0) {
    c->state = CT_CONN_TUNNEL;
    c->head_written = false;
    c->request_done = false;
    return conn_tunnel(cli, c);
  }
  if (cli->cfg.tls) {
    cttp_result r = cttp_net_wrap(&c->sock, cli->cfg.tls, view(c->host, c->host_len));
    if (r != CTTP_OK) {
      conn_fail(cli, c, r);
      return false;
    }
    c->state = CT_CONN_HANDSHAKE;
    return conn_handshake(cli, c);
  }
  c->state = CT_CONN_HEAD;
  return conn_head(cli, c);
}

enum resolve {
  RESOLVE_FAILED,
  RESOLVE_WAIT,
  RESOLVE_READY
};

static enum resolve resolve_addrs(cttp_client* cli, ct_conn* c, unsigned gen) {
  size_t count = 0;
  cttp_result r = cli->cfg.resolve.lookup(
    cli->cfg.resolve.ctx,
    view(c->host, c->host_len),
    c->port,
    c->addrs,
    CT_ADDRS,
    &count
  );
  if (c->gen != gen) return RESOLVE_FAILED;
  if (r == CTTP_NEED_MORE) {
    c->waiting = true;
    return RESOLVE_WAIT;
  }
  if (r != CTTP_OK || count == 0) {
    conn_fail(cli, c, r == CTTP_OK ? CTTP_EPROTO : r);
    return RESOLVE_FAILED;
  }
  c->waiting = false;
  c->addr_count = count < CT_ADDRS ? count : CT_ADDRS;
  c->addr_at = 0;
  c->deadline = cttp_net_ms() + cli->cfg.connect_ms;
  return RESOLVE_READY;
}

static bool connect_addrs(cttp_client* cli, ct_conn* c) {
  while (c->addr_at < c->addr_count) {
    cli->counters.dials++;
    cttp_result r = cttp_net_connect(&c->sock, c->addrs[c->addr_at]);
    if (r == CTTP_OK) return conn_dialed(cli, c);
    if (r == CTTP_NEED_MORE) {
      c->dialing = true;
      c->want_write = true;
      c->deadline = cttp_net_ms() + cli->cfg.connect_ms;
      return true;
    }
    c->addr_at++;
  }
  conn_fail(cli, c, CTTP_EPROTO);
  return false;
}

static bool conn_connect(cttp_client* cli, ct_conn* c) {
  unsigned const gen = c->gen;
  if (c->dialing) {
    if (!c->polled) return true;
    cttp_result r = cttp_net_connected(c->sock);
    if (r == CTTP_NEED_MORE) {
      c->want_write = true;
      return true;
    }
    c->dialing = false;
    if (r == CTTP_OK) return conn_dialed(cli, c);
    cttp_net_close(c->sock);
    c->sock = (cttp_socket){.handle = -1};
    c->addr_at++;
  }

  if (c->addr_count == 0 && cli->proxy.family != 0) {
    c->addrs[0] = cli->proxy;
    c->addr_count = 1;
    c->addr_at = 0;
    c->deadline = cttp_net_ms() + cli->cfg.connect_ms;
  }

  if (c->addr_count == 0) {
    enum resolve res = resolve_addrs(cli, c, gen);
    if (res == RESOLVE_FAILED) return false;
    if (res == RESOLVE_WAIT) return true;
  }
  return connect_addrs(cli, c);
}

static bool conn_advance(cttp_client* cli, ct_conn* c) {
  switch (c->state) {
    case CT_CONN_CONNECT  : return conn_connect(cli, c);
    case CT_CONN_TUNNEL   : return conn_tunnel(cli, c);
    case CT_CONN_HANDSHAKE: return conn_handshake(cli, c);
    case CT_CONN_HEAD     : return conn_head(cli, c);
    case CT_CONN_WAIT     : return conn_wait(cli, c);
    case CT_CONN_BODY     : return conn_body(cli, c);
    default               : return true;
  }
}

static int wait_ms(cttp_client* cli, int timeout_ms) {
  int wait = timeout_ms;
  int64_t now = cttp_net_ms();
  for (size_t i = 0; i < cli->max_conns; i++) {
    ct_conn* c = &cli->conns[i];
    if (c->state == CT_CONN_FREE) continue;
    if (c->waiting && (wait < 0 || wait > CTTP_POLL_TICK_MS)) wait = CTTP_POLL_TICK_MS;
    if (c->deadline <= 0) continue;
    int64_t delta = c->deadline - now;
    if (delta < 0) delta = 0;
    if (delta > INT_MAX) delta = INT_MAX;
    if (wait < 0 || (int)delta < wait) wait = (int)delta;
  }
  return wait;
}

static void expire(cttp_client* cli) {
  int64_t now = cttp_net_ms();
  for (size_t i = 0; i < cli->max_conns; i++) {
    ct_conn* c = &cli->conns[i];
    if (c->state == CT_CONN_FREE || c->deadline <= 0 || now < c->deadline) continue;
    if (c->state == CT_CONN_WAIT) {
      c->awaiting_continue = false;
      c->state = CT_CONN_HEAD;
      c->call->flushed = false;
      c->deadline = 0;
      (void)conn_head(cli, c);
      continue;
    }
    if (c->call) {
      if (c->state == CT_CONN_HEAD || c->state == CT_CONN_BODY) cli->counters.expiries++;
      conn_fail(cli, c, CTTP_ETIMEDOUT);
    } else {
      conn_close(cli, c);
    }
  }
}

static void client_advance_all(cttp_client* cli) {
  for (size_t i = 0; i < cli->max_conns; i++) {
    ct_conn* c = &cli->conns[i];
    if (c->state == CT_CONN_FREE) continue;
    c->polled = false;
    (void)conn_advance(cli, c);
  }
}

static size_t client_fill(cttp_client* cli) {
  size_t count = 0;
  for (size_t i = 0; i < cli->max_conns; i++) {
    ct_conn* c = &cli->conns[i];
    if (c->state == CT_CONN_FREE || c->sock.handle < 0) continue;
    unsigned events = c->want_write ? CTTP_POLL_WRITE : CTTP_POLL_READ;
    if (c->dialing) events |= CTTP_POLL_READ;
    cli->pfds[count] = (cttp_poll_fd){.sock = c->sock, .events = events};
    cli->slots[count] = i;
    count++;
  }
  return count;
}

static void client_dispatch(cttp_client* cli, size_t count, int ready) {
  for (size_t k = 0; k < count && ready > 0; k++) {
    if (cli->pfds[k].ready == 0) continue;
    ready--;
    ct_conn* c = &cli->conns[cli->slots[k]];
    if (c->state == CT_CONN_FREE) continue;
    if ((cli->pfds[k].ready & (CTTP_POLL_READ | CTTP_POLL_WRITE)) != 0) c->polled = true;
    bool readable = (cli->pfds[k].ready & CTTP_POLL_READ) != 0;
    bool owns_bytes = c->state != CT_CONN_CONNECT && c->state != CT_CONN_HANDSHAKE;
    if (readable && owns_bytes) {
      if (!conn_read(cli, c)) continue;
      if (c->state == CT_CONN_FREE) continue;
      bool const reads_head = c->state == CT_CONN_HEAD || c->state == CT_CONN_WAIT;
      if (reads_head || c->state == CT_CONN_BODY || c->state == CT_CONN_TUNNEL) {
        (void)conn_advance(cli, c);
        continue;
      }
    }
    if (c->state == CT_CONN_FREE) continue;
    (void)conn_advance(cli, c);
  }
}

bool cttp_client_poll(cttp_client* cli, int timeout_ms) {
  if (!cli) return false;
  service(cli);

  client_advance_all(cli);
  size_t const count = client_fill(cli);
  int const wait = wait_ms(cli, timeout_ms);
  int ready = 0;
  if (count > 0) {
    ready = cttp_net_poll(cli->pfds, count, wait);
    if (ready < 0) return false;
  }

  client_dispatch(cli, count, ready);
  expire(cli);
  service(cli);
  return true;
}

cttp_result cttp_client_send(cttp_client* cli, cttp_message const* msg, cttp_call** out) {
  if (!cli || !msg || !out) return CTTP_EINVAL;
  *out = CTTP_NULL;
  if (msg->head.status != 0) return CTTP_EINVAL;
  if (!cli->cfg.resolve.lookup) return CTTP_EINVAL;

  cttp_call* call = calloc(1, sizeof *call);
  if (!call) return CTTP_ENOSPC;
  call->cli = cli;
  call->msg = *msg;
  call->read_ms = cli->cfg.read_ms;
  call->write_ms = cli->cfg.write_ms;

  unsigned short fallback = cli->cfg.tls ? 443 : 80;
  bool split = split_authority(
    msg->head.authority,
    call->host,
    sizeof call->host,
    &call->host_len,
    &call->port,
    fallback
  );
  if (!split) {
    free(call);
    return CTTP_EINVAL;
  }
  if ((msg->flags & CTTP_M_COPY) != 0 && msg->body.len > 0) {
    call->body_copy = malloc(msg->body.len);
    if (!call->body_copy) {
      free(call);
      return CTTP_ENOSPC;
    }
    memcpy(call->body_copy, msg->body.data, msg->body.len);
  }
  if (!expect_attach(cli, call)) {
    free(call->body_copy);
    free(call);
    return CTTP_ENOSPC;
  }

  ct_conn* reuse = idle_match(cli, call);
  if (reuse) {
    bind_call(cli, reuse, call, true);
  } else {
    ct_conn* fresh = conn_alloc(cli);
    if (fresh) {
      bind_call(cli, fresh, call, false);
    } else if (!queue_push(cli, call)) {
      free(call->body_copy);
      free(call);
      return CTTP_ELIMIT;
    }
  }
  *out = call;
  return CTTP_OK;
}

bool cttp_call_cancel(cttp_call* call) {
  if (!call || call->done) return false;
  cttp_client* cli = call->cli;
  if (call->conn) {
    conn_fail(cli, call->conn, CTTP_ECLOSED);
    return true;
  }
  queue_remove(cli, call);
  call_finish(cli, call, CTTP_ECLOSED);
  return true;
}

cttp_str cttp_call_reason(cttp_call const* call) {
  if (!call || call->reason_len == 0) return CTTP_NIL;
  return view(call->reason, call->reason_len);
}

cttp_result cttp_call_result(cttp_call const* call) {
  return call ? call->result : CTTP_EINVAL;
}

cttp_res const* cttp_call_res(cttp_call const* call) {
  if (!call || !call->conn) return CTTP_NULL;
  if (call->conn->res.status == 0) return CTTP_NULL;
  return &call->conn->res;
}

void* cttp_call_user(cttp_call const* call) {
  return call ? call->user : CTTP_NULL;
}

void cttp_call_set_user(cttp_call* call, void* user) {
  if (call) call->user = user;
}

void cttp_call_set_timeout(cttp_call* call, int read_ms, int write_ms) {
  if (!call || call->done || call->flushed) return;
  if (read_ms > 0) call->read_ms = read_ms;
  if (write_ms > 0) call->write_ms = write_ms;
}

void cttp_client_set_proxy(cttp_client* cli, cttp_ip proxy) {
  if (cli) cli->proxy = proxy;
}

size_t cttp_client_conns(cttp_client const* cli) {
  return cli ? cli->nconns : 0;
}

cttp_client_counters cttp_client_stats(cttp_client const* cli) {
  return cli ? cli->counters : (cttp_client_counters){0};
}

static void client_defaults(cttp_client_config* cfg) {
  if (cfg->max_conns == 0) cfg->max_conns = 4;
  if (cfg->max_conns > (size_t)CTTP_POLL_MAX) cfg->max_conns = CTTP_POLL_MAX;
  if (cfg->max_queue == 0) cfg->max_queue = 16;
  if (cfg->max_header == 0) cfg->max_header = 8192;
  if (cfg->max_fields == 0) cfg->max_fields = CTTP_HEADERS_DEFAULT;
  if (cfg->out_cap == 0) cfg->out_cap = 8192;
  if (cfg->connect_ms == 0) cfg->connect_ms = 15000;
  if (cfg->idle_ms == 0) cfg->idle_ms = 60000;
  if (cfg->read_ms == 0) cfg->read_ms = 60000;
  if (cfg->write_ms == 0) cfg->write_ms = 10000;
}

cttp_result cttp_client_open(cttp_client** out, cttp_client_config const* cfg) {
  if (!out || !cfg) return CTTP_EINVAL;
  *out = CTTP_NULL;
  if (cfg->abi_version == 0 || cfg->abi_version > CTTP_ABI_VERSION) return CTTP_EINVAL;
  if (!cfg->handler.on_finish || !cfg->resolve.lookup) return CTTP_EINVAL;

  cttp_client* cli = calloc(1, sizeof *cli);
  if (!cli) return CTTP_ENOSPC;
  cli->cfg = *cfg;
  client_defaults(&cli->cfg);
  cli->max_conns = cli->cfg.max_conns;
  cli->proxy = cli->cfg.proxy;

  if (cli->cfg.proxy_auth.len > 0) {
    cli->proxy_auth = malloc(cli->cfg.proxy_auth.len + 1);
    if (!cli->proxy_auth) {
      free(cli);
      return CTTP_ENOSPC;
    }
    memcpy(cli->proxy_auth, cli->cfg.proxy_auth.data, cli->cfg.proxy_auth.len);
    cli->proxy_auth[cli->cfg.proxy_auth.len] = '\0';
    cli->proxy_auth_len = cli->cfg.proxy_auth.len;
    cli->cfg.proxy_auth = view(cli->proxy_auth, cli->proxy_auth_len);
  }

  cli->conns = calloc(cli->max_conns, sizeof *cli->conns);
  cli->pfds = calloc(cli->max_conns, sizeof *cli->pfds);
  cli->slots = calloc(cli->max_conns, sizeof *cli->slots);
  cli->queue = calloc(cli->cfg.max_queue, sizeof *cli->queue);
  cli->queue_cap = cli->cfg.max_queue;
  if (!cli->conns || !cli->pfds || !cli->slots || !cli->queue) {
    cttp_client_close(cli);
    return CTTP_ENOSPC;
  }

  size_t buf_cap = cli->cfg.max_header > 4096 ? cli->cfg.max_header * 2 : 8192;
  for (size_t i = 0; i < cli->max_conns; i++) {
    ct_conn* c = &cli->conns[i];
    c->buf = malloc(buf_cap);
    c->out = malloc(cli->cfg.out_cap);
    c->fields = calloc(cli->cfg.max_fields, sizeof *c->fields);
    c->cap = buf_cap;
    c->out_cap = cli->cfg.out_cap;
    if (!c->buf || !c->out || !c->fields) {
      cttp_client_close(cli);
      return CTTP_ENOSPC;
    }
  }

  if (!cttp_net_init()) {
    cttp_client_close(cli);
    return CTTP_EPROTO;
  }
  *out = cli;
  return CTTP_OK;
}

void cttp_client_close(cttp_client* cli) {
  if (!cli) return;
  for (size_t i = 0; cli->conns && i < cli->max_conns; i++) {
    if (cli->conns[i].call) call_finish(cli, cli->conns[i].call, CTTP_ECLOSED);
    if (cli->conns[i].state != CT_CONN_FREE) conn_close(cli, &cli->conns[i]);
  }
  while (cli->queue_len > 0) {
    // NOLINTNEXTLINE(clang-analyzer-core.NullDereference): queue_len is only non-zero once open allocated it
    cttp_call* call = cli->queue[0];
    queue_remove_at(cli, 0);
    call_finish(cli, call, CTTP_ECLOSED);
  }
  for (size_t i = 0; cli->conns && i < cli->max_conns; i++) {
    free(cli->conns[i].buf);
    free(cli->conns[i].out);
    free(cli->conns[i].fields);
  }
  cttp_net_fini();
  free(cli->proxy_auth);
  free(cli->conns);
  free(cli->pfds);
  free(cli->slots);
  free(cli->queue);
  free(cli);
}
