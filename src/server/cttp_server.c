#include <stdlib.h>
#include <string.h>

#include "cttp/cttp_h2.h"
#include "cttp/cttp_net.h"
#include "cttp/cttp_server.h"

/* Replies are queued and written in batches: one syscall per batch instead of
   one per response, which is what a loopback or a busy NIC charges for. */
enum {
  /* Two slices per reply, so this must stay within cttp_net_send's limit. */
  CTTP_REPLY_BATCH = 16, /* replies per send, and so per send call */
  CTTP_OUT_RESERVE = 512 /* free head room kept before a handler runs */
};

enum conn_state {
  CTTP_CONN_IDLE = 0,
  CTTP_CONN_TLS, /* handshaking: no bytes are parsed yet */
  CTTP_CONN_HEAD,
  CTTP_CONN_BODY,
};

/* What one step of the state machine wants next. */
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

/* One queued response: a head slice inside `out` plus a borrowed body. */
typedef struct conn_reply {
  size_t head_off;
  size_t head_len;
  cttp_str body;
} conn_reply;

/* h1 drives exactly one exchange per connection, so the stream is a member
   rather than something allocated: the handler sees the same object on every
   request, which is what "one stream per connection" means. */
struct cttp_stream {
  struct cttp_conn* conn;
  cttp_h2_stream* h2; /* null on h1, where the stream is the connection */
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
  /* Receive buffer: the head of the current message sits at buf[start] and its
     body accumulates right behind it, so no parsed view is invalidated by a
     move. Bytes already answered stay put until the batch is on the wire. */
  char* buf;
  size_t cap;
  size_t have;
  size_t start;
  /* Response: heads and copied bodies are appended to out, borrowed bodies are
     slices of the caller's memory. */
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
  void* user;      /* cttp_conn_user */
  void* transport; /* handshaken connection from the transport table, or null */
  /* A pulled response body: chunked on h1, read as the buffer drains. */
  cttp_source src;
  bool src_active;
  /* HTTP/2: one connection carries many exchanges, so the protocol state and one
     stream object per slot live in memory allocated when the preface says h2. */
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

/* ---------------------------------------------------------------- responses */

/* Composes and queues one head. `len` is what the head declares, which is not
   always what follows (a HEAD reply declares the length the body would have). */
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

/* A fresh entry for bytes that will be appended to `out` later. */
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
  /* A slow reader gets the same window as a slow writer. */
  c->deadline_ms = cttp_net_ms() + c->timeout_ms;
}

/* Answers with a status line and the reason phrase as the body, then closes. */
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

/* Reads one chunk of a pulled body into the batch. Stops when the buffer is
   nearly full, so the caller flushes and comes back. */
static bool conn_pump_source(struct cttp_conn* c) {
  char scratch[2048];
  while (c->src_active) {
    size_t space = c->out_cap - c->out_len;
    if (space < 64) return true;
    size_t cap = space - 32;
    if (cap > sizeof scratch) cap = sizeof scratch;

    size_t n = c->src.read(c->src.ctx, scratch, cap);
    if (n > cap) n = cap;
    if (c->reply_count == 0 && !conn_reserve_entry(c)) return false;

    conn_reply* r = &c->replies[c->reply_count - 1];
    cttp_writer w;
    cttp_writer_init(&w, c->out + c->out_len, space);
    bool ok;
    if (n == 0) {
      ok = cttp_put_last_chunk(&w);
      c->src_active = false;
    } else {
      ok = cttp_put_chunk(&w, (cttp_str){.data = scratch, .len = n});
    }
    if (!ok) return true; /* out of room after all: the next call retries */
    size_t added = cttp_writer_len(&w);
    r->head_len += added;
    c->out_len += added;
    c->reply_bytes += added;
    if (!c->src_active) return true;
  }
  return true;
}

/* One reply value, three body shapes. The head is composed once, here. */
static bool conn_reply_put(struct cttp_conn* c, cttp_reply const* r) {
  if (!c || c->state == CTTP_CONN_IDLE || !c->have_request || c->stream.responded) return false;
  if (r->head.status < 100 || r->head.status > 599) return false;
  if (r->head.field_count > 0 && !r->head.fields) return false;

  bool keep = c->req.flags & CTTP_F_KEEP_ALIVE ? conn_body_complete(c) : false;
  bool bodyless = !cttp_status_body(r->head.status) || c->req.method == CTTP_M_HEAD;
  bool streaming = r->source.read != CTTP_NULL && !bodyless;

  /* A pulled body is chunked here, so an exact total has no framing to live in:
     refuse it instead of writing a length the stream cannot honour. */
  uint64_t declared = r->head.len;
  if (streaming) {
    if (declared != 0 && declared != CTTP_LEN_NONE) return false;
    declared = CTTP_LEN_NONE;
  } else if (declared == 0 || declared == CTTP_LEN_NONE) {
    declared = r->body.len;
  }

  unsigned flags = c->req.method == CTTP_M_HEAD ? CTTP_H_HEAD : 0;
  if (!conn_queue_head(c, &r->head, declared, keep, flags)) return false;
  c->keep_alive = keep;

  if (streaming) {
    c->src = r->source;
    c->src_active = true;
    conn_count_reply(c);
    return conn_pump_source(c);
  }

  conn_reply* entry = &c->replies[c->reply_count - 1];
  if (!bodyless && r->body.len > 0) {
    if (r->flags & CTTP_R_COPY) {
      cttp_writer w;
      cttp_writer_init(&w, c->out + c->out_len, c->out_cap - c->out_len);
      if (!cttp_put(&w, r->body.data, r->body.len)) {
        /* Nothing may stay queued from a failed reply: the handler retries. */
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

/* ------------------------------------------------------------------ streams */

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

bool cttp_stream_reply(cttp_stream* s, cttp_reply const* r) {
  if (!s || !r || !s->conn) return false;
  if (s->h2) return cttp_h2_reply(s->conn->h2, s->h2, r);
  return conn_reply_put(s->conn, r);
}

size_t cttp_stream_space(cttp_stream const* s) {
  if (!s || !s->conn) return 0;
  if (s->h2) return cttp_h2_space(s->conn->h2);
  struct cttp_conn const* c = s->conn;
  if (c->state == CTTP_CONN_IDLE) return 0;
  if (c->reply_count >= CTTP_REPLY_BATCH) return 0; /* the batch flushes on poll */
  return c->out_cap - c->out_len;
}

/* ------------------------------------------------------------------ sending */

static bool conn_should_flush(struct cttp_conn const* c) {
  if (c->reply_count == 0) return false;
  if (!c->keep_alive) return true;
  if (c->reply_count >= CTTP_REPLY_BATCH) return true;
  return c->out_cap - c->out_len < CTTP_OUT_RESERVE;
}

/* Sends whatever the h2 connection has queued: frame heads from its own buffer,
   payloads taken straight from the handler's memory. */
static enum flush_result h2_flush(struct cttp_conn* c) {
  cttp_str parts[CTTP_NET_SLICES];
  for (;;) {
    cttp_h2_pump(c->h2);
    size_t count = cttp_h2_pending(c->h2, parts, CTTP_NET_SLICES);
    if (count == 0) return FLUSH_DONE;
    size_t sent = 0;
    c->srv->stats.sends++;
    cttp_result r = cttp_net_send(c->sock, parts, count, &sent);
    if (r == CTTP_NEED_MORE) return FLUSH_MORE;
    if (r != CTTP_OK) return FLUSH_ERROR;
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
    for (size_t i = 0; i < c->reply_count && count + 2 <= CTTP_REPLY_BATCH * 2; i++) {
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
    c->srv->stats.sends++;
    cttp_result r = cttp_net_send(c->sock, parts, count, &sent);
    if (r == CTTP_NEED_MORE) return FLUSH_MORE;
    if (r != CTTP_OK) return FLUSH_ERROR;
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

/* The batch is on the wire: drop what was answered and reset the batch. */
static bool conn_after_flush(cttp_server* srv, struct cttp_conn* c) {
  /* A completed flush means there is nothing left to wait for on the write
     side. Leaving this set parks the connection on write interest forever,
     because a batch that is not full is only flushed when input runs out. */
  c->want_write = false;
  if (!c->keep_alive) return false;

  /* An interim 100-continue is a queued reply too, but it does not end the
     exchange; only a final response does. A streamed body ends after its last
     chunk, not after the head. */
  bool answered = c->stream.responded && !c->stream.finished && !c->src_active;
  c->reply_count = 0;
  c->reply_bytes = 0;
  c->sent_total = 0;
  c->out_len = 0;
  /* Before the buffer may move: the request views are still live until here. */
  if (answered) {
    c->stream.finished = true;
    if (srv->cfg.handler.on_finish) srv->cfg.handler.on_finish(srv->cfg.handler.user, &c->stream);
  }
  /* Only between messages is it safe to slide the buffer: a message in flight
     still has views pointing into it. */
  if (c->state == CTTP_CONN_HEAD) conn_compact(c);
  c->keep_alive = true;
  int64_t now = cttp_net_ms();
  c->deadline_ms = now + (c->have > c->start ? srv->cfg.read_ms : srv->cfg.idle_ms);
  return true;
}

/* ------------------------------------------------------------------ reading */

static bool host_ok(struct cttp_conn const* c) {
  size_t cursor = 0;
  cttp_str host;
  if (!cttp_field_next(c->req.fields, c->req.field_count, CTTP_LIT("host"), &cursor, &host)) {
    return c->req.minor < 1; /* HTTP/1.0 may omit it */
  }
  if (host.len == 0) return false;
  return !cttp_field_next(c->req.fields, c->req.field_count, CTTP_LIT("host"), &cursor, &host);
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
  if (r != CTTP_OK || !host_ok(c)) {
    unsigned status = 400u;
    if (r == CTTP_ELIMIT) status = 431u;
    if (r == CTTP_EUNSUPPORTED) status = 505u;
    return conn_error(c, status) ? CONN_CONTINUE : CONN_CLOSE;
  }

  /* Refuse what cannot be decoded or stored before reading a byte of body. */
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
  c->keep_alive = (c->req.flags & CTTP_F_KEEP_ALIVE) != 0;
  cttp_body_init(&c->dec, &c->req.body);
  c->state = CTTP_CONN_BODY;
  c->deadline_ms = cttp_net_ms() + srv->cfg.read_ms;

  if (srv->cfg.handler.on_request) srv->cfg.handler.on_request(srv->cfg.handler.user, &c->stream);

  /* The client is waiting for permission before it sends the body. Queue the
     interim head like any other reply so it keeps its place in the batch. */
  if (!c->stream.responded && (c->req.flags & CTTP_F_CONTINUE) && !conn_body_complete(c)) {
    size_t len = sizeof CONTINUE_HEAD - 1;
    if (c->reply_count < CTTP_REPLY_BATCH && c->out_cap - c->out_len >= len) {
      memcpy(c->out + c->out_len, CONTINUE_HEAD, len);
      conn_reply* reply = &c->replies[c->reply_count++];
      reply->head_off = c->out_len;
      reply->head_len = len;
      reply->body = CTTP_NIL;
      c->out_len += len;
      c->reply_bytes += len;
    }
  }
  return CONN_CONTINUE;
}

static enum conn_step conn_read_body(cttp_server* srv, struct cttp_conn* c) {
  for (;;) {
    size_t used = 0;
    cttp_str span;
    size_t body_at = c->start + c->head_len + c->body_used;
    char const* data = c->buf + body_at;
    size_t avail = c->have - body_at;
    cttp_result r = cttp_body_next(&c->dec, data, avail, &used, &span);

    if (r == CTTP_OK) {
      c->body_used += used;
      c->body_total += span.len;
      if (c->body_total > srv->cfg.max_body) {
        return conn_error(c, 413) ? CONN_CONTINUE : CONN_CLOSE;
      }
      if (!c->stream.responded && span.len > 0 && srv->cfg.handler.on_body) {
        srv->cfg.handler.on_body(srv->cfg.handler.user, &c->stream, span, false);
      }
      continue;
    }
    if (r == CTTP_NEED_MORE) {
      if (c->have < c->cap) return CONN_WAIT;
      return conn_error(c, 413) ? CONN_CONTINUE : CONN_CLOSE;
    }
    if (r != CTTP_EDONE) {
      unsigned status = r == CTTP_ELIMIT ? 431u : (r == CTTP_EOVERFLOW ? 413u : 400u);
      return conn_error(c, status) ? CONN_CONTINUE : CONN_CLOSE;
    }

    if (!c->stream.responded && srv->cfg.handler.on_body) {
      srv->cfg.handler.on_body(srv->cfg.handler.user, &c->stream, CTTP_NIL, true);
    }
    if (!c->stream.responded) return conn_error(c, 500) ? CONN_CONTINUE : CONN_CLOSE;

    /* The message is answered; the next one starts right behind it. */
    c->start += c->head_len + c->body_used;
    c->head_len = 0;
    c->body_used = 0;
    c->state = CTTP_CONN_HEAD;
    return CONN_CONTINUE;
  }
}

/* ---------------------------------------------------------------- http/2 */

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

/* One block for the connection's streams, fields, arena, hpack table, output
   buffer and header block; one block for the connection object itself. */
static bool h2_setup(struct cttp_conn* c) {
  cttp_server* srv = c->srv;
  cttp_h2_config cfg = {
    .handler =
      {
        .user = c,
        .on_open = h2_on_open,
        .on_request = h2_on_request,
        .on_body = h2_on_body,
        .on_finish = h2_on_finish,
        .on_close = h2_on_close,
      },
    .stream_cap = srv->max_streams,
    .field_cap = CTTP_H2_HEADERS_DEFAULT,
    .arena_cap = srv->cfg.max_header,
    .table_cap = CTTP_H2_TABLE_DEFAULT,
    .out_cap = srv->h2_out_cap,
    .block_cap = srv->cfg.max_header,
    .max_body = srv->cfg.max_body,
    .initial_window = 65536,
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
      (void)h2_flush(c); /* the GOAWAY that feed queued */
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

/* Runs the connection until it needs I/O; false means drop it. */
static bool conn_advance(cttp_server* srv, struct cttp_conn* c);

/* Drives a TLS handshake; the socket layer routes recv and send through the
   same transport table once the connection is up. */
static bool conn_tls_advance(cttp_server* srv, struct cttp_conn* c) {
  cttp_transport const* t = cttp_net_transport();
  if (!t) return false;

  bool want_write = false;
  cttp_result r = t->handshake(c->transport, &want_write);
  if (r == CTTP_NEED_MORE) {
    c->want_write = want_write;
    return true;
  }
  if (r != CTTP_OK) return false;

  c->want_write = false;
  c->state = CTTP_CONN_HEAD;
  if (t->is_h2(c->transport)) {
    if (!h2_setup(c)) return false;
    c->sniff = SNIFF_H2;
  } else {
    c->sniff = SNIFF_H1;
  }
  return conn_advance(srv, c);
}

static bool conn_advance(cttp_server* srv, struct cttp_conn* c) {
  if (c->state == CTTP_CONN_TLS) return conn_tls_advance(srv, c);
  if (c->sniff == SNIFF_UNKNOWN) {
    size_t avail = c->have - c->start;
    size_t matched = cttp_h2_preface(c->buf + c->start, avail);
    if (matched == 24) {
      if (!h2_setup(c)) return false;
      c->sniff = SNIFF_H2;
    } else if (matched < avail) {
      c->sniff = SNIFF_H1;
    } else {
      return true; /* still a prefix of the preface: wait for more bytes */
    }
  }
  if (c->h2_mode) return h2_advance(srv, c);

  for (;;) {
    /* A pulled body owns the batch until its last chunk is queued. */
    if (c->src_active && !conn_pump_source(c)) return false;

    if (conn_should_flush(c)) {
      enum flush_result fr = conn_flush(c);
      if (fr == FLUSH_MORE) {
        c->want_write = true;
        return true;
      }
      if (fr == FLUSH_ERROR) return false;
      c->want_write = false;
      if (!conn_after_flush(srv, c)) return false;
      continue;
    }
    /* Mid-stream with room free: wait for writability rather than for a read. */
    if (c->src_active) {
      c->want_write = true;
      return true;
    }

    enum conn_step step = CONN_CLOSE;
    if (c->state == CTTP_CONN_HEAD) {
      step = conn_parse_head(srv, c);
    } else if (c->state == CTTP_CONN_BODY) {
      step = conn_read_body(srv, c);
    } else {
      return false;
    }
    if (step == CONN_CLOSE) return false;
    if (step == CONN_CONTINUE) continue;

    /* Nothing more to parse: push what is queued before waiting for input. */
    enum flush_result fr = conn_flush(c);
    if (fr == FLUSH_MORE) {
      c->want_write = true;
      return true;
    }
    if (fr == FLUSH_ERROR) return false;
    return conn_after_flush(srv, c);
  }
}

static bool conn_readable(cttp_server* srv, struct cttp_conn* c) {
  /* During a handshake the transport reads the socket itself. */
  if (c->state == CTTP_CONN_TLS) return conn_advance(srv, c);
  if (c->have == c->cap) conn_compact(c);
  size_t space = c->cap - c->have;
  if (space > 0) {
    size_t got = 0;
    srv->stats.recvs++;
    cttp_result r = cttp_net_recv(c->sock, c->buf + c->have, space, &got);
    if (r == CTTP_OK) {
      c->have += got;
      c->deadline_ms = cttp_net_ms() + srv->cfg.read_ms;
    } else if (r != CTTP_NEED_MORE) {
      return false;
    }
  }
  return conn_advance(srv, c);
}

/* ------------------------------------------------------------- connections */

static void conn_close(cttp_server* srv, struct cttp_conn* c) {
  if (c->state == CTTP_CONN_IDLE) return;

  /* Closing with unread input makes the stack answer with RST, which can throw
     away the response that was just written, so take what the peer already sent. */
  if (!c->keep_alive) {
    char scratch[1024];
    for (int i = 0; i < 8; i++) {
      size_t got = 0;
      if (cttp_net_recv(c->sock, scratch, sizeof scratch, &got) != CTTP_OK) break;
    }
  }

  /* An exchange cut off mid-flight still ends here, so a handler that frees in
     on_finish never leaks. */
  if (c->h2_mode) {
    cttp_h2_close(c->h2);
  } else if (c->have_request && !c->stream.finished && srv->cfg.handler.on_finish) {
    srv->cfg.handler.on_finish(srv->cfg.handler.user, &c->stream);
  }
  if (srv->cfg.handler.on_close) srv->cfg.handler.on_close(srv->cfg.handler.user, c);
  if (c->transport) {
    cttp_transport const* t = cttp_net_transport();
    if (t) t->close(c->transport);
    c->transport = CTTP_NULL;
    c->sock.transport = CTTP_NULL;
  }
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

    cttp_transport const* t = cttp_net_transport();
    if (srv->cfg.tls && t) {
      c->transport = t->open(srv->cfg.tls, sock);
      if (!c->transport) {
        cttp_net_close(sock);
        *c = (struct cttp_conn){.sock = (cttp_socket){.handle = -1}};
        continue;
      }
      c->sock.transport = c->transport;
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

/* ---------------------------------------------------------------- lifecycle */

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
  /* The h2 out buffer follows out_cap up to the 8 KiB the encoder expects. */
  srv->h2_out_cap = srv->cfg.out_cap > 8192 ? srv->cfg.out_cap : 8192;
  srv->conn_cap = CTTP_HEAD_BYTES_DEFAULT + srv->cfg.max_body;

  srv->conns = calloc(srv->max_conns, sizeof *srv->conns);
  srv->pfds = calloc(srv->max_conns + 1, sizeof *srv->pfds);
  srv->slots = calloc(srv->max_conns + 1, sizeof *srv->slots);
  if (!srv->conns || !srv->pfds || !srv->slots) {
    cttp_server_close(srv);
    return CTTP_ENOSPC;
  }
  if (!cttp_net_init()) {
    cttp_server_close(srv);
    return CTTP_EPROTO;
  }
  cttp_result r = cttp_net_listen(&srv->listener, srv->cfg.addr, srv->cfg.backlog);
  if (r != CTTP_OK) {
    cttp_server_close(srv);
    return r;
  }
  *out = srv;
  return CTTP_OK;
}

void cttp_server_close(cttp_server* srv) {
  if (!srv) return;
  for (size_t i = 0; i < srv->max_conns; i++) {
    if (srv->conns[i].state == CTTP_CONN_IDLE) continue;
    if (srv->conns[i].h2_mode) cttp_h2_close(srv->conns[i].h2);
    if (!srv->conns[i].h2_mode && srv->conns[i].have_request && !srv->conns[i].stream.finished) {
      /* An exchange cut off by shutdown still ends, so on_finish frees it. */
      if (srv->cfg.handler.on_finish) {
        srv->cfg.handler.on_finish(srv->cfg.handler.user, &srv->conns[i].stream);
      }
    }
    if (srv->cfg.handler.on_close) {
      srv->cfg.handler.on_close(srv->cfg.handler.user, &srv->conns[i]);
    }
    cttp_transport const* t = cttp_net_transport();
    if (srv->conns[i].transport && t) t->close(srv->conns[i].transport);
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

/* -------------------------------------------------------------------- poll */

bool cttp_server_poll(cttp_server* srv, int timeout_ms) {
  if (!srv) return false;
  srv->stats.polls++;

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

  int ready = cttp_net_poll(srv->pfds, count, timeout_ms);
  if (ready < 0) return false;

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

  int64_t now = cttp_net_ms();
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
  return true;
}
