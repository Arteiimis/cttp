#include <stdlib.h>
#include <string.h>

#include "cttp/h2.h"
#include "cttp/net.h"
#include "cttp/server.h"

enum {
  CTTP_REPLY_BATCH = 16,
  CTTP_OUT_RESERVE = 512
};

enum conn_state {
  CTTP_CONN_IDLE = 0,
  CTTP_CONN_TLS,
  CTTP_CONN_HEAD,
  CTTP_CONN_BODY,
};

enum conn_step {
  CONN_WAIT = 0,
  CONN_CONTINUE,
  CONN_CLOSE,
};

enum flush_result {
  FLUSH_DONE = 0,
  FLUSH_MORE,
  FLUSH_ERROR,
};

typedef struct conn_reply {
  size_t head_off;
  size_t head_len;
  cttp_str body;
} conn_reply;

struct cttp_stream {
  struct cttp_conn* conn;
  cttp_h2_stream* h2;
  void* user;
  uint64_t id;
  bool responded;
  bool finished;
};

enum conn_sniff {
  SNIFF_UNKNOWN = 0,
  SNIFF_H1,
  SNIFF_H2
};

struct cttp_conn {
  cttp_server* srv;
  cttp_socket sock;
  enum conn_state state;
  char* buf;
  size_t cap;
  size_t have;
  size_t start;
  char* out;
  size_t out_cap;
  size_t out_len;
  conn_reply replies[CTTP_REPLY_BATCH];
  size_t reply_count;
  size_t reply_bytes;
  size_t sent_total;
  cttp_header fields[CTTP_HEADERS_DEFAULT];
  cttp_req req;
  cttp_body_decoder dec;
  size_t head_len;
  size_t body_used;
  size_t body_total;
  bool have_request;
  bool keep_alive;
  bool want_write;
  cttp_stream stream;
  void* user;
  cttp_source src;
  bool src_active;
  bool src_waiting;
  bool h2_mode;
  unsigned char sniff;
  cttp_h2_conn* h2;
  char* h2_mem;
  cttp_stream* streams;
  int timeout_ms;
  int64_t deadline_ms;
};

struct cttp_server {
  cttp_server_config cfg;
  cttp_stats stats;
  cttp_socket listener;
  struct cttp_conn* conns;
  cttp_poll_fd* pfds;
  size_t* slots;
  size_t max_conns;
  size_t max_streams;
  size_t h2_out_cap;
  size_t conn_cap;
  size_t nconns;
};

static char const CONTINUE_HEAD[] = "HTTP/1.1 100 Continue\r\n\r\n";

static char const BUSY_RESPONSE[] = "HTTP/1.1 503 Service Unavailable\r\n"
                                    "Connection: close\r\n"
                                    "Content-Length: 0\r\n"
                                    "\r\n";

static bool conn_queue_head(
  struct cttp_conn* c,
  cttp_head const* head,
  uint64_t len,
  bool keep_alive,
  unsigned flags
) {
  if (c->reply_count >= CTTP_REPLY_BATCH) return false;
  cttp_head h = *head;
  h.len = len;
  h.date = cttp_net_now();
  h.flags = flags | (keep_alive ? CTTP_H_KEEP_ALIVE : 0);
  cttp_writer w;
  cttp_writer_init(&w, c->out + c->out_len, c->out_cap - c->out_len);
  if (!cttp_head_put(&w, &h)) return false;
  conn_reply* r = &c->replies[c->reply_count];
  r->head_off = c->out_len;
  r->head_len = cttp_writer_len(&w);
  r->body = CTTP_NIL;
  c->reply_count++;
  c->out_len += r->head_len;
  c->reply_bytes += r->head_len;
  return true;
}

static bool conn_reserve_entry(struct cttp_conn* c) {
  if (c->reply_count >= CTTP_REPLY_BATCH) return false;
  conn_reply* r = &c->replies[c->reply_count++];
  r->head_off = c->out_len;
  r->head_len = 0;
  r->body = CTTP_NIL;
  return true;
}

static void conn_count_reply(struct cttp_conn* c) {
  c->stream.responded = true;
  c->srv->stats.replies++;
  c->deadline_ms = cttp_net_ms() + c->timeout_ms;
}

static bool conn_error(struct cttp_conn* c, unsigned status) {
  if (c->reply_count >= CTTP_REPLY_BATCH) return false;
  if (c->out_cap - c->out_len < 128) return false;

  cttp_str reason = cttp_reason(status);
  size_t body_len = reason.len + 1;
  cttp_head head = {
    .status = status,
    .content_type = CTTP_LIT("text/plain"),
  };
  c->keep_alive = false;
  if (!conn_queue_head(c, &head, body_len, false, 0)) return false;
  conn_reply* r = &c->replies[c->reply_count - 1];
  cttp_writer w;
  cttp_writer_init(&w, c->out + c->out_len, c->out_cap - c->out_len);
  if (!cttp_put_str(&w, reason) || !cttp_put(&w, "\n", 1)) return false;
  r->head_len += cttp_writer_len(&w);
  c->out_len += cttp_writer_len(&w);
  c->reply_bytes += cttp_writer_len(&w);
  conn_count_reply(c);
  return true;
}

static bool conn_body_complete(struct cttp_conn const* c) {
  if (c->dec.done || c->req.body.kind == CTTP_BODY_NONE) return true;
  return c->req.body.kind == CTTP_BODY_LENGTH && c->req.body.len == 0;
}

enum pull {
  PULL_BLOCKED,
  PULL_FAILED,
  PULL_DATA
};

static enum pull
source_pull(struct cttp_conn* c, char* scratch, size_t cap, size_t* n, bool* last) {
  cttp_result r = c->src.read(c->src.ctx, scratch, cap, n);
  if (r == CTTP_NEED_MORE || (r == CTTP_OK && *n == 0)) {
    c->src_waiting = true;
    return PULL_BLOCKED;
  }
  if (r != CTTP_OK && r != CTTP_EDONE) return PULL_FAILED;
  if (*n > cap || (r == CTTP_EDONE && *n != 0)) return PULL_FAILED;
  c->src_waiting = false;
  *last = r == CTTP_EDONE;
  return PULL_DATA;
}

static bool
conn_emit_chunk(struct cttp_conn* c, char const* data, size_t n, bool last, size_t space) {
  conn_reply* reply = &c->replies[c->reply_count - 1];
  cttp_writer w;
  cttp_writer_init(&w, c->out + c->out_len, space);
  bool ok = false;
  if (last) {
    ok = cttp_put_last_chunk(&w);
  } else {
    ok = cttp_put_chunk(&w, (cttp_str){.data = data, .len = n});
  }
  if (!ok) return false;
  size_t added = cttp_writer_len(&w);
  reply->head_len += added;
  c->out_len += added;
  c->reply_bytes += added;
  return true;
}

static bool conn_pump_source(struct cttp_conn* c) {
  char scratch[2048];
  while (c->src_active) {
    size_t const space = c->out_cap - c->out_len;
    if (space < 64) return true;
    size_t cap = space - 32;
    if (cap > sizeof scratch) cap = sizeof scratch;

    size_t n = 0;
    bool last = false;
    enum pull pull = source_pull(c, scratch, cap, &n, &last);
    if (pull == PULL_BLOCKED) return true;
    if (pull == PULL_FAILED) return false;

    if (c->reply_count == 0 && !conn_reserve_entry(c)) return false;
    if (!conn_emit_chunk(c, scratch, n, last, space)) return true;
    if (last) c->src_active = false;
  }
  return true;
}

struct reply_shape {
  uint64_t declared;
  bool keep;
  bool bodyless;
  bool streaming;
};

static bool reply_shape(struct cttp_conn const* c, cttp_message const* r, struct reply_shape* sh) {
  if (r->head.status < 100 || r->head.status > 599) return false;
  if (r->head.field_count > 0 && !r->head.fields) return false;

  sh->keep = (c->req.flags & CTTP_F_KEEP_ALIVE) != 0 && conn_body_complete(c);
  sh->bodyless = !cttp_status_body(r->head.status) || c->req.method == CTTP_M_HEAD;
  sh->streaming = r->source.read != CTTP_NULL && !sh->bodyless;

  sh->declared = r->head.len;
  if (sh->streaming) {
    if (sh->declared != 0 && sh->declared != CTTP_LEN_NONE) return false;
    sh->declared = CTTP_LEN_NONE;
  } else if (sh->declared == 0 || sh->declared == CTTP_LEN_NONE) {
    sh->declared = r->body.len;
  }

  bool stated = sh->declared != 0 && sh->declared != CTTP_LEN_NONE;
  return !(stated && !sh->streaming && !sh->bodyless && sh->declared != r->body.len);
}

static bool conn_reply_put(struct cttp_conn* c, cttp_message const* r) {
  if (!c || c->state == CTTP_CONN_IDLE || !c->have_request || c->stream.responded) return false;

  struct reply_shape sh = {};
  if (!reply_shape(c, r, &sh)) return false;

  unsigned const flags = c->req.method == CTTP_M_HEAD ? CTTP_H_HEAD : 0;
  if (!conn_queue_head(c, &r->head, sh.declared, sh.keep, flags)) return false;
  c->keep_alive = sh.keep;

  if (sh.streaming) {
    c->src = r->source;
    c->src_active = true;
    c->src_waiting = false;
    conn_count_reply(c);
    return conn_pump_source(c);
  }

  conn_reply* entry = &c->replies[c->reply_count - 1];
  if (!sh.bodyless && r->body.len > 0) {
    if (r->flags & CTTP_M_COPY) {
      cttp_writer w;
      cttp_writer_init(&w, c->out + c->out_len, c->out_cap - c->out_len);
      if (!cttp_put(&w, r->body.data, r->body.len)) {
        c->reply_count--;
        c->out_len -= entry->head_len;
        c->reply_bytes -= entry->head_len;
        return false;
      }
      entry->head_len += cttp_writer_len(&w);
      c->out_len += cttp_writer_len(&w);
      c->reply_bytes += cttp_writer_len(&w);
      c->srv->stats.copied++;
    } else {
      entry->body = r->body;
      c->reply_bytes += r->body.len;
    }
  }
  conn_count_reply(c);
  return true;
}

cttp_req const* cttp_stream_req(cttp_stream const* s) {
  if (!s) return CTTP_NULL;
  if (s->h2) return cttp_h2_stream_req(s->h2);
  return s->conn ? &s->conn->req : CTTP_NULL;
}

uint64_t cttp_stream_id(cttp_stream const* s) {
  return s ? s->id : 0;
}

cttp_proto cttp_stream_proto(cttp_stream const* s) {
  return s && s->h2 ? CTTP_PROTO_H2 : CTTP_PROTO_H1;
}

void cttp_stream_set_user(cttp_stream* s, void* user) {
  if (s) s->user = user;
}

void* cttp_stream_user(cttp_stream const* s) {
  return s ? s->user : CTTP_NULL;
}

void cttp_conn_set_user(cttp_conn* c, void* user) {
  if (c) c->user = user;
}

void* cttp_conn_user(cttp_conn const* c) {
  return c ? c->user : CTTP_NULL;
}

cttp_proto cttp_conn_proto(cttp_conn const* c) {
  return c && c->h2_mode ? CTTP_PROTO_H2 : CTTP_PROTO_H1;
}

bool cttp_stream_reply(cttp_stream* s, cttp_message const* r) {
  if (!s || !r || !s->conn) return false;
  if (s->h2) return cttp_h2_reply(s->conn->h2, s->h2, r);
  return conn_reply_put(s->conn, r);
}

size_t cttp_stream_space(cttp_stream const* s) {
  if (!s || !s->conn) return 0;
  if (s->h2) return cttp_h2_space(s->conn->h2);
  struct cttp_conn const* c = s->conn;
  if (c->state == CTTP_CONN_IDLE) return 0;
  if (c->reply_count >= CTTP_REPLY_BATCH) return 0;
  return c->out_cap - c->out_len;
}

static bool conn_should_flush(struct cttp_conn const* c) {
  if (c->reply_count == 0) return false;
  if (!c->keep_alive) return true;
  if (c->reply_count >= CTTP_REPLY_BATCH) return true;
  return c->out_cap - c->out_len < CTTP_OUT_RESERVE;
}

static enum flush_result h2_flush(struct cttp_conn* c) {
  cttp_str parts[CTTP_NET_SLICES];
  for (;;) {
    cttp_h2_pump(c->h2);
    size_t count = cttp_h2_pending(c->h2, parts, CTTP_NET_SLICES);
    if (count == 0) return FLUSH_DONE;
    size_t sent = 0;
    cttp_result r = cttp_net_send(c->sock, parts, count, &sent);
    if (r == CTTP_NEED_MORE) return FLUSH_MORE;
    if (r != CTTP_OK) return FLUSH_ERROR;
    c->srv->stats.sends++;
    cttp_h2_sent(c->h2, sent);
  }
}

static enum flush_result conn_flush(struct cttp_conn* c) {
  if (c->h2_mode) return h2_flush(c);
  for (;;) {
    if (c->sent_total >= c->reply_bytes) return FLUSH_DONE;

    cttp_str parts[CTTP_REPLY_BATCH * 2];
    size_t count = 0;
    size_t skip = c->sent_total;
    for (size_t i = 0; i < c->reply_count && count + 2 <= (size_t)CTTP_REPLY_BATCH * 2; i++) {
      conn_reply const* r = &c->replies[i];
      if (skip < r->head_len) {
        parts[count++] = (cttp_str){.data = c->out + r->head_off + skip, .len = r->head_len - skip};
        skip = 0;
      } else {
        skip -= r->head_len;
      }
      if (skip < r->body.len) {
        parts[count++] = (cttp_str){.data = r->body.data + skip, .len = r->body.len - skip};
        skip = 0;
      } else {
        skip -= r->body.len;
      }
    }
    if (count == 0) return FLUSH_DONE;

    size_t sent = 0;
    cttp_result r = cttp_net_send(c->sock, parts, count, &sent);
    if (r == CTTP_NEED_MORE) return FLUSH_MORE;
    if (r != CTTP_OK) return FLUSH_ERROR;
    c->srv->stats.sends++;
    c->sent_total += sent;
  }
}

static void conn_compact(struct cttp_conn* c) {
  if (c->start == 0) return;
  size_t left = c->have - c->start;
  if (left > 0) memmove(c->buf, c->buf + c->start, left);
  c->have = left;
  c->start = 0;
}

static bool conn_after_flush(cttp_server* srv, struct cttp_conn* c) {
  c->want_write = false;
  if (!c->keep_alive) return false;

  bool answered = c->stream.responded && !c->stream.finished && !c->src_active;
  c->reply_count = 0;
  c->reply_bytes = 0;
  c->sent_total = 0;
  c->out_len = 0;
  if (answered) {
    c->stream.finished = true;
    if (srv->cfg.handler.on_finish) srv->cfg.handler.on_finish(srv->cfg.handler.user, &c->stream);
  }
  if (c->state == CTTP_CONN_HEAD) conn_compact(c);
  c->keep_alive = true;
  int64_t now = cttp_net_ms();
  c->deadline_ms = now + (c->have > c->start ? srv->cfg.read_ms : srv->cfg.idle_ms);
  return true;
}

static bool host_ok(struct cttp_conn const* c) {
  size_t cursor = 0;
  cttp_str host;
  if (!cttp_field_next(c->req.fields, c->req.field_count, CTTP_LIT("host"), &cursor, &host)) {
    return c->req.minor < 1;
  }
  if (host.len == 0) return false;
  return !cttp_field_next(c->req.fields, c->req.field_count, CTTP_LIT("host"), &cursor, &host);
}

static enum conn_step head_status(struct cttp_conn* c, cttp_result r) {
  unsigned status = 400U;
  if (r == CTTP_ELIMIT) status = 431U;
  if (r == CTTP_EUNSUPPORTED) status = 505U;
  return conn_error(c, status) ? CONN_CONTINUE : CONN_CLOSE;
}

static void conn_queue_continue(struct cttp_conn* c) {
  size_t const len = sizeof CONTINUE_HEAD - 1;
  if (c->reply_count >= CTTP_REPLY_BATCH) return;
  if (c->out_cap - c->out_len < len) return;
  memcpy(c->out + c->out_len, CONTINUE_HEAD, len);
  conn_reply* reply = &c->replies[c->reply_count++];
  reply->head_off = c->out_len;
  reply->head_len = len;
  reply->body = CTTP_NIL;
  c->out_len += len;
  c->reply_bytes += len;
}

static enum conn_step conn_parse_head(cttp_server* srv, struct cttp_conn* c) {
  char const* head = c->buf + c->start;
  size_t avail = c->have - c->start;
  c->req.fields = c->fields;
  c->req.field_cap = CTTP_HEADERS_DEFAULT;

  cttp_result r = cttp_req_parse(&c->req, head, avail);
  if (r == CTTP_NEED_MORE) {
    if (avail < c->cap - c->start) return CONN_WAIT;
    return conn_error(c, 431) ? CONN_CONTINUE : CONN_CLOSE;
  }
  if (r != CTTP_OK || !host_ok(c)) return head_status(c, r);

  if (c->req.flags & CTTP_F_OTHER_CODING) return conn_error(c, 501) ? CONN_CONTINUE : CONN_CLOSE;
  if (c->req.body.kind == CTTP_BODY_LENGTH && c->req.body.len > srv->cfg.max_body) {
    return conn_error(c, 413) ? CONN_CONTINUE : CONN_CLOSE;
  }

  c->head_len = c->req.head_len;
  c->body_used = 0;
  c->body_total = 0;
  c->have_request = true;
  c->stream.responded = false;
  c->stream.finished = false;
  c->src_active = false;
  c->src_waiting = false;
  c->keep_alive = (c->req.flags & CTTP_F_KEEP_ALIVE) != 0;
  cttp_body_init(&c->dec, &c->req.body);
  c->state = CTTP_CONN_BODY;
  c->deadline_ms = cttp_net_ms() + srv->cfg.read_ms;

  if (srv->cfg.handler.on_request) srv->cfg.handler.on_request(srv->cfg.handler.user, &c->stream);
  if (!c->stream.responded && (c->req.flags & CTTP_F_CONTINUE) && !conn_body_complete(c)) {
    conn_queue_continue(c);
  }
  return CONN_CONTINUE;
}

static bool body_span(cttp_server* srv, struct cttp_conn* c, cttp_str span, enum conn_step* out) {
  c->body_total += span.len;
  if (c->body_total > srv->cfg.max_body) {
    *out = conn_error(c, 413) ? CONN_CONTINUE : CONN_CLOSE;
    return false;
  }
  if (!c->stream.responded && span.len > 0 && srv->cfg.handler.on_body) {
    srv->cfg.handler.on_body(srv->cfg.handler.user, &c->stream, span, false);
  }
  return true;
}

static enum conn_step body_status(struct cttp_conn* c, cttp_result r) {
  unsigned status = 400U;
  if (r == CTTP_ELIMIT) status = 431U;
  if (r == CTTP_EOVERFLOW) status = 413U;
  return conn_error(c, status) ? CONN_CONTINUE : CONN_CLOSE;
}

static enum conn_step conn_read_body(cttp_server* srv, struct cttp_conn* c) {
  for (;;) {
    size_t used = 0;
    cttp_str span;
    size_t const body_at = c->start + c->head_len + c->body_used;
    char const* data = c->buf + body_at;
    size_t const avail = c->have - body_at;
    cttp_result r = cttp_body_next(&c->dec, data, avail, &used, &span);
    c->body_used += used;

    if (r == CTTP_OK) {
      enum conn_step step = CONN_CLOSE;
      if (body_span(srv, c, span, &step)) continue;
      return step;
    }
    if (r == CTTP_NEED_MORE) {
      if (c->have < c->cap) return CONN_WAIT;
      return conn_error(c, 413) ? CONN_CONTINUE : CONN_CLOSE;
    }
    if (r != CTTP_EDONE) return body_status(c, r);

    if (!c->stream.responded && srv->cfg.handler.on_body) {
      srv->cfg.handler.on_body(srv->cfg.handler.user, &c->stream, CTTP_NIL, true);
    }
    if (!c->stream.responded) return conn_error(c, 500) ? CONN_CONTINUE : CONN_CLOSE;

    c->start += c->head_len + c->body_used;
    c->head_len = 0;
    c->body_used = 0;
    c->state = CTTP_CONN_HEAD;
    return CONN_CONTINUE;
  }
}

static void h2_on_open(void* user, cttp_h2_conn* h2) {
  (void)user;
  (void)h2;
}

static void h2_on_request(void* user, cttp_h2_stream* hs) {
  struct cttp_conn* c = user;
  cttp_stream* s = &c->streams[cttp_h2_stream_slot(hs)];
  s->h2 = hs;
  s->id = cttp_h2_stream_id(hs);
  s->user = CTTP_NULL;
  s->responded = false;
  s->finished = false;
  if (c->srv->cfg.handler.on_request) c->srv->cfg.handler.on_request(c->srv->cfg.handler.user, s);
}

static void h2_on_body(void* user, cttp_h2_stream* hs, cttp_str span, bool last) {
  struct cttp_conn* c = user;
  if (!c->srv->cfg.handler.on_body) return;
  c->srv->cfg.handler.on_body(
    c->srv->cfg.handler.user,
    &c->streams[cttp_h2_stream_slot(hs)],
    span,
    last
  );
}

static void h2_on_finish(void* user, cttp_h2_stream* hs) {
  struct cttp_conn* c = user;
  cttp_stream* s = &c->streams[cttp_h2_stream_slot(hs)];
  s->finished = true;
  if (c->srv->cfg.handler.on_finish) c->srv->cfg.handler.on_finish(c->srv->cfg.handler.user, s);
}

static void h2_on_close(void* user, cttp_h2_conn* h2) {
  (void)user;
  (void)h2;
}

static void h2_free(struct cttp_conn* c) {
  free(c->h2);
  free(c->h2_mem);
  free(c->streams);
  c->h2 = CTTP_NULL;
  c->h2_mem = CTTP_NULL;
  c->streams = CTTP_NULL;
}

static bool h2_setup(struct cttp_conn* c) {
  cttp_server* srv = c->srv;
  cttp_h2_config cfg = {
    .handler = {
      .user = c,
      .on_open = h2_on_open,
      .on_request = h2_on_request,
      .on_body = h2_on_body,
      .on_finish = h2_on_finish,
      .on_close = h2_on_close
    },
    .stream_cap = srv->max_streams,
    .field_cap = CTTP_H2_HEADERS_DEFAULT,
    .arena_cap = srv->cfg.max_header,
    .table_cap = CTTP_H2_TABLE_DEFAULT,
    .out_cap = srv->h2_out_cap,
    .block_cap = srv->cfg.max_header,
    .max_body = srv->cfg.max_body,
    .initial_window = 65536
  };
  size_t need = cttp_h2_mem_size(&cfg);
  c->h2_mem = malloc(need);
  c->h2 = malloc(cttp_h2_size());
  c->streams = calloc(srv->max_streams, sizeof *c->streams);
  if (!c->h2_mem || !c->h2 || !c->streams) {
    h2_free(c);
    return false;
  }
  cfg.mem = c->h2_mem;
  cfg.mem_size = need;
  for (size_t i = 0; i < srv->max_streams; i++) c->streams[i] = (cttp_stream){.conn = c};
  if (cttp_h2_init(c->h2, &cfg) != CTTP_OK) {
    h2_free(c);
    return false;
  }
  c->h2_mode = true;
  return true;
}

static bool h2_advance(cttp_server* srv, struct cttp_conn* c) {
  size_t avail = c->have - c->start;
  if (avail > 0) {
    size_t used = 0;
    cttp_result r = cttp_h2_feed(c->h2, c->buf + c->start, avail, &used);
    c->start += used;
    if (r != CTTP_OK && r != CTTP_NEED_MORE) {
      (void)h2_flush(c);
      return false;
    }
  }
  enum flush_result fr = h2_flush(c);
  if (fr == FLUSH_MORE) {
    c->want_write = true;
    return true;
  }
  if (fr == FLUSH_ERROR) return false;
  c->want_write = false;
  if (c->start == c->have) {
    c->start = 0;
    c->have = 0;
  }
  int64_t now = cttp_net_ms();
  c->deadline_ms = now + (c->have > c->start ? srv->cfg.read_ms : srv->cfg.idle_ms);
  return true;
}

enum tls_step {
  TLS_FAILED,
  TLS_PENDING,
  TLS_DONE
};

static enum tls_step conn_tls_step(struct cttp_conn* c) {
  bool want_write = false;
  cttp_result r = cttp_net_handshake(c->sock, &want_write);
  if (r == CTTP_NEED_MORE) {
    c->want_write = want_write;
    return TLS_PENDING;
  }
  if (r != CTTP_OK) return TLS_FAILED;

  c->want_write = false;
  c->state = CTTP_CONN_HEAD;
  if (cttp_eq_ci(cttp_net_proto(c->sock), CTTP_LIT("h2"))) {
    if (!h2_setup(c)) return TLS_FAILED;
    c->sniff = SNIFF_H2;
  } else {
    c->sniff = SNIFF_H1;
  }
  return TLS_DONE;
}

enum sniff {
  SNIFF_ERROR,
  SNIFF_WAIT,
  SNIFF_GO
};

static enum sniff sniff_advance(struct cttp_conn* c) {
  if (c->sniff != SNIFF_UNKNOWN) return SNIFF_GO;
  size_t const avail = c->have - c->start;
  size_t const matched = cttp_h2_preface(c->buf + c->start, avail);
  if (matched == 24) {
    if (!h2_setup(c)) return SNIFF_ERROR;
    c->sniff = SNIFF_H2;
    return SNIFF_GO;
  }
  if (matched < avail) {
    c->sniff = SNIFF_H1;
    return SNIFF_GO;
  }
  return SNIFF_WAIT;
}

enum step_out {
  OUT_WAIT,
  OUT_FAIL,
  OUT_DONE
};

static enum step_out flush_step(cttp_server* srv, struct cttp_conn* c) {
  enum flush_result fr = conn_flush(c);
  if (fr == FLUSH_MORE) return OUT_WAIT;
  if (fr == FLUSH_ERROR) return OUT_FAIL;
  return conn_after_flush(srv, c) ? OUT_DONE : OUT_FAIL;
}

static enum conn_step read_step(cttp_server* srv, struct cttp_conn* c) {
  if (c->state == CTTP_CONN_HEAD) return conn_parse_head(srv, c);
  if (c->state == CTTP_CONN_BODY) return conn_read_body(srv, c);
  return CONN_CLOSE;
}

enum flow {
  FLOW_FAIL,
  FLOW_WAIT,
  FLOW_AGAIN
};

static enum flow flush_flow(cttp_server* srv, struct cttp_conn* c) {
  enum step_out out = flush_step(srv, c);
  if (out == OUT_WAIT) {
    c->want_write = true;
    return FLOW_WAIT;
  }
  if (out == OUT_FAIL) return FLOW_FAIL;
  return FLOW_AGAIN;
}

static bool conn_run_h1(cttp_server* srv, struct cttp_conn* c) {
  for (;;) {
    if (c->src_active) {
      if (!conn_pump_source(c)) return false;
      if (!conn_should_flush(c)) {
        c->want_write = !c->src_waiting;
        return true;
      }
    }

    if (conn_should_flush(c)) {
      enum flow flow = flush_flow(srv, c);
      if (flow == FLOW_FAIL) return false;
      if (flow == FLOW_WAIT) return true;
      c->want_write = false;
      continue;
    }

    enum conn_step step = read_step(srv, c);
    if (step == CONN_CLOSE) return false;
    if (step == CONN_CONTINUE) continue;
    return flush_flow(srv, c) != FLOW_FAIL;
  }
}

static bool conn_advance(cttp_server* srv, struct cttp_conn* c) {
  while (c->state == CTTP_CONN_TLS) {
    enum tls_step step = conn_tls_step(c);
    if (step == TLS_FAILED) return false;
    if (step == TLS_PENDING) return true;
  }

  enum sniff sniff = sniff_advance(c);
  if (sniff == SNIFF_ERROR) return false;
  if (sniff == SNIFF_WAIT) return true;
  if (c->h2_mode) return h2_advance(srv, c);
  return conn_run_h1(srv, c);
}

static bool conn_readable(cttp_server* srv, struct cttp_conn* c) {
  if (c->state == CTTP_CONN_TLS) return conn_advance(srv, c);
  if (c->have == c->cap && c->state == CTTP_CONN_HEAD) conn_compact(c);
  size_t space = c->cap - c->have;
  if (space > 0) {
    size_t got = 0;
    cttp_result r = cttp_net_recv(c->sock, c->buf + c->have, space, &got);
    if (r == CTTP_OK) {
      srv->stats.recvs++;
      c->have += got;
      c->deadline_ms = cttp_net_ms() + srv->cfg.read_ms;
    } else if (r != CTTP_NEED_MORE) {
      return false;
    }
  }
  return conn_advance(srv, c);
}

static void conn_close(cttp_server* srv, struct cttp_conn* c) {
  if (c->state == CTTP_CONN_IDLE) return;

  if (!c->keep_alive) {
    char scratch[1024];
    for (int i = 0; i < 8; i++) {
      size_t got = 0;
      if (cttp_net_recv(c->sock, scratch, sizeof scratch, &got) != CTTP_OK) break;
    }
  }

  if (c->h2_mode) {
    cttp_h2_close(c->h2);
  } else if (c->have_request && !c->stream.finished && srv->cfg.handler.on_finish) {
    srv->cfg.handler.on_finish(srv->cfg.handler.user, &c->stream);
  }
  if (srv->cfg.handler.on_close) srv->cfg.handler.on_close(srv->cfg.handler.user, c);
  cttp_net_close(c->sock);
  free(c->buf);
  free(c->out);
  h2_free(c);
  *c = (struct cttp_conn){.sock = (cttp_socket){.handle = -1}};
  srv->nconns--;
}

static struct cttp_conn* conn_alloc(cttp_server* srv, cttp_socket sock) {
  for (size_t i = 0; i < srv->max_conns; i++) {
    struct cttp_conn* c = &srv->conns[i];
    if (c->state != CTTP_CONN_IDLE) continue;

    char* buf = malloc(srv->conn_cap);
    char* out = malloc(srv->cfg.out_cap);
    if (!buf || !out) {
      free(buf);
      free(out);
      return CTTP_NULL;
    }
    *c = (struct cttp_conn){
      .srv = srv,
      .sock = sock,
      .state = CTTP_CONN_HEAD,
      .buf = buf,
      .cap = srv->conn_cap,
      .out = out,
      .out_cap = srv->cfg.out_cap,
      .keep_alive = true,
      .stream = {.conn = c, .id = 0},
      .sniff = srv->cfg.http2 ? SNIFF_UNKNOWN : SNIFF_H1,
      .timeout_ms = srv->cfg.read_ms,
      .deadline_ms = cttp_net_ms() + srv->cfg.idle_ms,
    };

    if (srv->cfg.tls) {
      cttp_result r = cttp_net_wrap(&c->sock, srv->cfg.tls, CTTP_NIL);
      if (r != CTTP_OK) {
        cttp_net_close(c->sock);
        free(c->buf);
        free(c->out);
        *c = (struct cttp_conn){.sock = (cttp_socket){.handle = -1}};
        continue;
      }
      c->state = CTTP_CONN_TLS;
    }
    srv->nconns++;
    if (srv->cfg.handler.on_open) srv->cfg.handler.on_open(srv->cfg.handler.user, c);
    return c;
  }
  return CTTP_NULL;
}

static void accept_ready(cttp_server* srv) {
  for (;;) {
    cttp_socket sock = {.handle = -1};
    if (cttp_net_accept(srv->listener, &sock) != CTTP_OK) return;

    struct cttp_conn* c = conn_alloc(srv, sock);
    if (!c) {
      cttp_str busy = {.data = BUSY_RESPONSE, .len = sizeof BUSY_RESPONSE - 1};
      size_t sent = 0;
      (void)cttp_net_send(sock, &busy, 1, &sent);
      cttp_net_close(sock);
      continue;
    }
    if (!conn_advance(srv, c)) conn_close(srv, c);
  }
}

cttp_result cttp_server_open(cttp_server** out, cttp_server_config const* cfg) {
  if (!out) return CTTP_EINVAL;
  *out = CTTP_NULL;
  if (!cfg) return CTTP_EINVAL;

  cttp_server* srv = calloc(1, sizeof *srv);
  if (!srv) return CTTP_ENOSPC;
  srv->listener = (cttp_socket){.handle = -1};
  srv->cfg = *cfg;

  if (srv->cfg.max_conns == 0) srv->cfg.max_conns = 64;
  if (srv->cfg.max_conns > (size_t)CTTP_POLL_MAX - 1) srv->cfg.max_conns = CTTP_POLL_MAX - 1;
  if (srv->cfg.max_body == 0) srv->cfg.max_body = 65536;
  if (srv->cfg.out_cap == 0) srv->cfg.out_cap = 4096;
  if (srv->cfg.backlog == 0) srv->cfg.backlog = 128;
  if (srv->cfg.idle_ms == 0) srv->cfg.idle_ms = 60000;
  if (srv->cfg.read_ms == 0) srv->cfg.read_ms = 10000;
  if (srv->cfg.max_streams == 0) srv->cfg.max_streams = 16;
  if (srv->cfg.max_header == 0) srv->cfg.max_header = 8192;

  srv->max_conns = srv->cfg.max_conns;
  srv->max_streams = srv->cfg.max_streams;
  srv->h2_out_cap = srv->cfg.out_cap > 8192 ? srv->cfg.out_cap : 8192;
  srv->conn_cap = CTTP_HEAD_BYTES_DEFAULT + srv->cfg.max_body;

  srv->conns = calloc(srv->max_conns, sizeof *srv->conns);
  srv->pfds = calloc(srv->max_conns + 1, sizeof *srv->pfds);
  srv->slots = calloc(srv->max_conns + 1, sizeof *srv->slots);
  if (!srv->conns || !srv->pfds || !srv->slots) {
    cttp_server_close(srv);
    return CTTP_ENOSPC;
  }
  if (srv->cfg.tls && !cttp_net_transport()) {
    cttp_server_close(srv);
    return CTTP_EUNSUPPORTED;
  }
  if (!cttp_net_init()) {
    cttp_server_close(srv);
    return CTTP_EPROTO;
  }
  cttp_result r = cttp_net_listen(&srv->listener, srv->cfg.addr, srv->cfg.backlog);
  if (r != CTTP_OK) {
    cttp_net_fini();
    cttp_server_close(srv);
    return r;
  }
  *out = srv;
  return CTTP_OK;
}

void cttp_server_close(cttp_server* srv) {
  if (!srv) return;
  for (size_t i = 0; srv->conns && i < srv->max_conns; i++) {
    if (srv->conns[i].state == CTTP_CONN_IDLE) continue;
    if (srv->conns[i].h2_mode) cttp_h2_close(srv->conns[i].h2);
    bool const unfinished =
      !srv->conns[i].h2_mode && srv->conns[i].have_request && !srv->conns[i].stream.finished;
    if (unfinished && srv->cfg.handler.on_finish) {
      srv->cfg.handler.on_finish(srv->cfg.handler.user, &srv->conns[i].stream);
    }
    if (srv->cfg.handler.on_close) {
      srv->cfg.handler.on_close(srv->cfg.handler.user, &srv->conns[i]);
    }
    cttp_net_close(srv->conns[i].sock);
    free(srv->conns[i].buf);
    free(srv->conns[i].out);
    h2_free(&srv->conns[i]);
  }
  if (srv->listener.handle >= 0) {
    cttp_net_close(srv->listener);
    cttp_net_fini();
  }
  free(srv->conns);
  free(srv->pfds);
  free(srv->slots);
  free(srv);
}

unsigned short cttp_server_port(cttp_server const* srv) {
  return srv ? cttp_net_port(srv->listener) : 0;
}

size_t cttp_server_conns(cttp_server const* srv) {
  return srv ? srv->nconns : 0;
}

cttp_stats cttp_server_stats(cttp_server const* srv) {
  return srv ? srv->stats : (cttp_stats){};
}

static bool source_waiting(struct cttp_conn const* c) {
  return c->src_waiting || (c->h2_mode && cttp_h2_source_waiting(c->h2));
}

static int poll_wait_ms(cttp_server const* srv, int timeout_ms) {
  int wait = timeout_ms;
  for (size_t i = 0; i < srv->max_conns; i++) {
    struct cttp_conn const* c = &srv->conns[i];
    if (c->state == CTTP_CONN_IDLE) continue;
    if (!source_waiting(c)) continue;
    wait = wait < 0 || wait > CTTP_POLL_TICK_MS ? CTTP_POLL_TICK_MS : wait;
  }
  return wait;
}

static size_t poll_fill(cttp_server* srv) {
  size_t count = 0;
  srv->pfds[count] = (cttp_poll_fd){.sock = srv->listener, .events = CTTP_POLL_READ};
  srv->slots[count] = SIZE_MAX;
  count++;
  for (size_t i = 0; i < srv->max_conns; i++) {
    struct cttp_conn* c = &srv->conns[i];
    if (c->state == CTTP_CONN_IDLE) continue;
    srv->pfds[count] = (cttp_poll_fd){
      .sock = c->sock,
      .events = c->want_write ? CTTP_POLL_WRITE : CTTP_POLL_READ,
    };
    srv->slots[count] = i;
    count++;
  }
  return count;
}

static void poll_dispatch(cttp_server* srv, size_t count, int ready) {
  for (size_t k = 0; k < count && ready > 0; k++) {
    if (srv->pfds[k].ready == 0) continue;
    ready--;
    if (srv->slots[k] == SIZE_MAX) {
      accept_ready(srv);
      continue;
    }
    struct cttp_conn* c = &srv->conns[srv->slots[k]];
    if (c->state == CTTP_CONN_IDLE) continue;
    if (c->want_write) {
      if (!conn_advance(srv, c)) conn_close(srv, c);
      continue;
    }
    if ((srv->pfds[k].ready & CTTP_POLL_READ) && !conn_readable(srv, c)) conn_close(srv, c);
  }
}

static void poll_sources(cttp_server* srv) {
  for (size_t i = 0; i < srv->max_conns; i++) {
    struct cttp_conn* c = &srv->conns[i];
    if (c->state == CTTP_CONN_IDLE) continue;
    if (!source_waiting(c)) continue;
    if (!conn_advance(srv, c)) conn_close(srv, c);
  }
}

static void poll_deadlines(cttp_server* srv, int64_t now) {
  for (size_t i = 0; i < srv->max_conns; i++) {
    struct cttp_conn* c = &srv->conns[i];
    if (c->state == CTTP_CONN_IDLE || now < c->deadline_ms) continue;
    if (c->h2_mode || c->state == CTTP_CONN_TLS) {
      conn_close(srv, c);
      continue;
    }
    if (c->reply_count > 0 || !conn_error(c, 408)) {
      conn_close(srv, c);
      continue;
    }
    if (!conn_advance(srv, c)) conn_close(srv, c);
  }
}

bool cttp_server_poll(cttp_server* srv, int timeout_ms) {
  if (!srv) return false;

  int const wait = poll_wait_ms(srv, timeout_ms);
  size_t const count = poll_fill(srv);
  int const ready = cttp_net_poll(srv->pfds, count, wait);
  if (ready < 0) return false;
  if (ready > 0) srv->stats.polls++;

  poll_dispatch(srv, count, ready);
  poll_sources(srv);
  poll_deadlines(srv, cttp_net_ms());
  return true;
}
