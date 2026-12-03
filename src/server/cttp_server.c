#include <stdlib.h>
#include <string.h>

#include "cttp/cttp_h2.h"
#include "cttp/cttp_net.h"
#include "cttp/cttp_server.h"

/* Replies are queued and written in batches: one syscall per batch instead of
   one per response, which is what a loopback or a busy NIC charges for. */
enum {
  /* Two slices per reply, so this must stay within cttp_net_sendv's limit. */
  CTTP_REPLY_BATCH = 16, /* replies per send, and so per sendv iovec pair */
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
struct cttp_reply {
  size_t head_off;
  size_t head_len;
  struct cttp_str body;
};

/* h1 drives exactly one exchange per connection, so the stream is a member
   rather than something allocated: the handler sees the same object on every
   request, which is what "one stream per connection" means. */
struct cttp_stream {
  struct cttp_conn* conn;
  struct cttp_h2_stream* h2; /* null on h1, where the stream is the connection */
  void* user;
  unsigned id;
  bool responded;
  bool finished;
};

enum conn_sniff {
  SNIFF_UNKNOWN = 0,
  SNIFF_H1,
  SNIFF_H2
};

struct cttp_conn {
  struct cttp_server* srv;
  struct cttp_socket sock;
  enum conn_state state;
  /* Receive buffer: the head of the current message sits at buf[start] and its
     body accumulates right behind it, so no parsed view is invalidated by a
     move. Bytes already answered stay put until the batch is on the wire. */
  char* buf;
  size_t cap;
  size_t have;
  size_t start;
  /* Response: heads are appended to out, bodies are borrowed. */
  char* out;
  size_t out_cap;
  size_t out_len;
  struct cttp_writer writer;
  struct cttp_reply replies[CTTP_REPLY_BATCH];
  size_t reply_count;
  size_t reply_bytes;
  size_t sent_total;
  struct cttp_header fields[CTTP_HEADERS_DEFAULT];
  struct cttp_request req;
  struct cttp_body_decoder dec;
  size_t head_len;
  size_t body_used;
  size_t body_total;
  bool have_request;
  bool keep_alive;
  bool want_write;
  struct cttp_stream stream;
  void* tls_conn; /* handshaken connection from the transport table, or null */
  /* HTTP/2: one connection carries many exchanges, so the protocol state and one
     stream object per slot live in arrays allocated when the preface says h2. */
  bool h2_mode;
  unsigned char sniff;
  struct cttp_h2_conn h2;
  struct cttp_h2_stream* h2_streams;
  struct cttp_header* h2_fields;
  struct cttp_stream* streams;
  char* h2_arena;
  char* h2_table;
  char* h2_out;
  char* h2_block;
  int timeout_ms;
  int64_t deadline_ms;
};

struct cttp_server {
  struct cttp_server_config cfg;
  struct cttp_server_counters counters;
  struct cttp_server_handler handler;
  struct cttp_socket listener;
  struct cttp_conn* conns;
  struct cttp_poll_fd* pfds;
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

static bool write_head(
  struct cttp_writer* w,
  unsigned status,
  struct cttp_str content_type,
  uint64_t content_length,
  bool keep_alive,
  struct cttp_header const* extra,
  size_t extra_count
) {
  if (!cttp_write_status_line(w, status)) return false;
  if (!cttp_write_date(w, cttp_net_unix_seconds())) return false;
  if (!cttp_write_connection(w, keep_alive)) return false;
  if (content_type.len > 0 && !cttp_write_field_lit(w, "Content-Type", content_type)) return false;
  for (size_t i = 0; i < extra_count; i++) {
    if (!cttp_write_field(w, extra[i].name, extra[i].value)) return false;
  }
  if (cttp_status_has_body(status) && !cttp_write_content_length(w, content_length)) return false;
  return cttp_write_end_of_head(w);
}

/* Appends whatever the handler wrote as the next reply of the batch. */
static bool conn_queue(struct cttp_conn* c, struct cttp_str body) {
  if (c->reply_count >= CTTP_REPLY_BATCH) return false;
  size_t len = cttp_writer_len(&c->writer);
  struct cttp_reply* r = &c->replies[c->reply_count];
  r->head_off = c->out_len;
  r->head_len = len;
  r->body = body;
  c->reply_count++;
  c->out_len += len;
  c->reply_bytes += len + body.len;
  c->stream.responded = true;
  c->srv->counters.replies++;
  /* A slow reader gets the same window as a slow writer. */
  c->deadline_ms = cttp_net_monotonic_ms() + c->timeout_ms;
  return true;
}

/* Answers with a status line and the reason phrase as the body, then closes. */
static bool conn_error(struct cttp_conn* c, unsigned status) {
  struct cttp_str reason = cttp_status_reason(status);
  if (c->reply_count >= CTTP_REPLY_BATCH) return false;
  if (c->out_cap - c->out_len < 128) return false;

  cttp_writer_init(&c->writer, c->out + c->out_len, c->out_cap - c->out_len);
  c->keep_alive = false;
  if (!write_head(&c->writer, status, CTTP_SLIT("text/plain"), reason.len + 1, false, nullptr, 0)) {
    return false;
  }
  if (!cttp_write_str(&c->writer, reason) || !cttp_write_lit(&c->writer, "\n")) return false;
  return conn_queue(c, CTTP_STR_EMPTY);
}

static bool conn_body_complete(struct cttp_conn const* c) {
  if (c->dec.done || c->req.body.kind == CTTP_BODY_NONE) return true;
  return c->req.body.kind == CTTP_BODY_LENGTH && c->req.body.length == 0;
}

static bool conn_respond(
  struct cttp_conn* c,
  unsigned status,
  struct cttp_str content_type,
  struct cttp_str payload,
  struct cttp_header const* extra,
  size_t extra_count
) {
  if (!c || c->state == CTTP_CONN_IDLE || !c->have_request || c->stream.responded) return false;
  if (extra_count > 0 && !extra) return false;

  bool keep = c->req.keep_alive && conn_body_complete(c);
  struct cttp_str body =
    cttp_status_has_body(status) && !cttp_stream_is_head(&c->stream) ? payload : CTTP_STR_EMPTY;
  cttp_writer_init(&c->writer, c->out + c->out_len, c->out_cap - c->out_len);
  if (!write_head(&c->writer, status, content_type, payload.len, keep, extra, extra_count)) {
    return false;
  }

  c->keep_alive = keep;
  return conn_queue(c, body);
}

/* The body is copied into the output buffer right behind its head, so the reply
   is one run of bytes and the caller may drop its copy the moment this returns.
   Both the head and the body must fit, or nothing is queued and the handler can
   retry with a smaller answer. */
static bool conn_respond_copy(
  struct cttp_conn* c,
  unsigned status,
  struct cttp_str content_type,
  void const* data,
  size_t len
) {
  if (!c || c->state == CTTP_CONN_IDLE || !c->have_request || c->stream.responded) return false;
  if (len > 0 && !data) return false;

  bool keep = c->req.keep_alive && conn_body_complete(c);
  bool sends_body = cttp_status_has_body(status) && !cttp_stream_is_head(&c->stream) && len > 0;
  cttp_writer_init(&c->writer, c->out + c->out_len, c->out_cap - c->out_len);
  if (!write_head(&c->writer, status, content_type, len, keep, nullptr, 0)) return false;
  if (sends_body && !cttp_write(&c->writer, data, len)) return false;

  c->keep_alive = keep;
  return conn_queue(c, CTTP_STR_EMPTY);
}

bool cttp_stream_respond(
  struct cttp_stream* s,
  unsigned status,
  struct cttp_str content_type,
  struct cttp_str payload
) {
  return cttp_stream_respond_fields(s, status, content_type, payload, nullptr, 0);
}

bool cttp_stream_respond_fields(
  struct cttp_stream* s,
  unsigned status,
  struct cttp_str content_type,
  struct cttp_str payload,
  struct cttp_header const* extra,
  size_t extra_count
) {
  if (!s) return false;
  if (s->h2) {
    return cttp_h2_stream_respond(
      &s->conn->h2,
      s->h2,
      status,
      content_type,
      payload,
      extra,
      extra_count
    );
  }
  return conn_respond(s->conn, status, content_type, payload, extra, extra_count);
}

bool cttp_stream_respond_copy(
  struct cttp_stream* s,
  unsigned status,
  struct cttp_str content_type,
  void const* data,
  size_t len
) {
  if (!s) return false;
  if (s->h2) {
    return cttp_h2_stream_respond_copy(
      &s->conn->h2,
      s->h2,
      status,
      content_type,
      data,
      len,
      nullptr,
      0
    );
  }
  return conn_respond_copy(s->conn, status, content_type, data, len);
}

size_t cttp_stream_out_space(struct cttp_stream const* s) {
  if (!s || !s->conn) return 0;
  if (s->h2) return cttp_h2_out_space(&s->conn->h2);
  struct cttp_conn const* c = s->conn;
  if (c->state == CTTP_CONN_IDLE) return 0;
  if (c->reply_count >= CTTP_REPLY_BATCH) return 0; /* the batch flushes on poll */
  return c->out_cap - c->out_len;
}

/* Re-anchored on every call: a batch may have been flushed since the head was
   parsed, and the handler must always write into the space that is still free. */
struct cttp_writer* cttp_stream_writer(struct cttp_stream* s) {
  struct cttp_conn* c = s ? s->conn : nullptr;
  if (!c || c->state == CTTP_CONN_IDLE || s->h2) return nullptr;
  cttp_writer_init(&c->writer, c->out + c->out_len, c->out_cap - c->out_len);
  return &c->writer;
}

bool cttp_stream_send(struct cttp_stream* s, bool keep_alive) {
  struct cttp_conn* c = s ? s->conn : nullptr;
  if (!c || c->state == CTTP_CONN_IDLE || s->h2) return false;
  if (!c->have_request || c->stream.responded) return false;
  if (cttp_writer_failed(&c->writer)) return false;
  if (keep_alive && !conn_body_complete(c)) return false;

  c->keep_alive = keep_alive;
  return conn_queue(c, CTTP_STR_EMPTY);
}

struct cttp_request const* cttp_stream_request(struct cttp_stream const* s) {
  if (!s) return nullptr;
  return s->h2 ? &s->h2->request : &s->conn->req;
}

unsigned cttp_stream_id(struct cttp_stream const* s) {
  return s ? s->id : 0;
}

enum cttp_proto cttp_stream_protocol(struct cttp_stream const* s) {
  return s && s->h2 ? CTTP_PROTO_H2 : CTTP_PROTO_H1;
}

bool cttp_stream_is_head(struct cttp_stream const* s) {
  struct cttp_request const* req = cttp_stream_request(s);
  return req && req->method == CTTP_M_HEAD;
}

void cttp_stream_set_user(struct cttp_stream* s, void* user) {
  if (s) s->user = user;
}

void* cttp_stream_user(struct cttp_stream const* s) {
  return s ? s->user : nullptr;
}

enum cttp_proto cttp_conn_protocol(struct cttp_conn const* c) {
  return c && c->h2_mode ? CTTP_PROTO_H2 : CTTP_PROTO_H1;
}

/* ------------------------------------------------------------------ sending */

static bool conn_should_flush(struct cttp_conn const* c) {
  if (c->reply_count == 0) return false;
  if (!c->keep_alive) return true;
  if (c->reply_count >= CTTP_REPLY_BATCH) return true;
  return c->out_cap - c->out_len < CTTP_OUT_RESERVE;
}

/* Sends whatever the h2 connection has queued: frame heads from its own buffer,
   payloads borrowed straight from the handler. */
static enum flush_result h2_flush(struct cttp_conn* c) {
  struct cttp_slice parts[CTTP_NET_SLICES];
  for (;;) {
    cttp_h2_conn_pump(&c->h2);
    size_t count = cttp_h2_conn_pending(&c->h2, parts, CTTP_NET_SLICES);
    if (count == 0) return FLUSH_DONE;
    size_t sent = 0;
    c->srv->counters.sendvs++;
    enum cttp_result r = cttp_net_sendv(c->sock, parts, count, &sent);
    if (r == CTTP_NEED_MORE) return FLUSH_MORE;
    if (r != CTTP_OK) return FLUSH_ERROR;
    cttp_h2_conn_sent(&c->h2, sent);
  }
}

static enum flush_result conn_flush(struct cttp_conn* c) {
  if (c->h2_mode) return h2_flush(c);
  for (;;) {
    if (c->sent_total >= c->reply_bytes) return FLUSH_DONE;

    struct cttp_slice parts[CTTP_REPLY_BATCH * 2];
    size_t count = 0;
    size_t skip = c->sent_total;
    for (size_t i = 0; i < c->reply_count && count + 2 <= CTTP_REPLY_BATCH * 2; i++) {
      struct cttp_reply const* r = &c->replies[i];
      if (skip < r->head_len) {
        parts[count++] =
          (struct cttp_slice){.data = c->out + r->head_off + skip, .len = r->head_len - skip};
        skip = 0;
      } else {
        skip -= r->head_len;
      }
      if (skip < r->body.len) {
        parts[count++] =
          (struct cttp_slice){.data = r->body.data + skip, .len = r->body.len - skip};
        skip = 0;
      } else {
        skip -= r->body.len;
      }
    }
    if (count == 0) return FLUSH_DONE;

    size_t sent = 0;
    c->srv->counters.sendvs++;
    enum cttp_result r = cttp_net_sendv(c->sock, parts, count, &sent);
    if (r == CTTP_NEED_MORE) return FLUSH_MORE;
    if (r != CTTP_OK) return FLUSH_ERROR;
    c->sent_total += sent;
  }
}

static void conn_compact(struct cttp_conn* c) {
  if (c->start == 0) return;
  size_t left = c->have - c->start;
  c->srv->counters.compact_bytes += left;
  if (left > 0) memmove(c->buf, c->buf + c->start, left);
  c->have = left;
  c->start = 0;
}

/* The batch is on the wire: drop what was answered and reset the batch. */
static bool conn_after_flush(struct cttp_server* srv, struct cttp_conn* c) {
  /* A completed flush means there is nothing left to wait for on the write
     side. Leaving this set parks the connection on write interest forever,
     because a batch that is not full is only flushed when input runs out. */
  c->want_write = false;
  if (!c->keep_alive) return false;

  /* An interim 100-continue is a queued reply too, but it does not end the
     exchange; only a final response does. */
  bool answered = c->stream.responded && !c->stream.finished;
  c->reply_count = 0;
  c->reply_bytes = 0;
  c->sent_total = 0;
  c->out_len = 0;
  /* Before the buffer may move: the request views are still live until here. */
  if (answered) {
    c->stream.finished = true;
    if (srv->handler.on_finish) srv->handler.on_finish(srv->handler.user, &c->stream);
  }
  /* Only between messages is it safe to slide the buffer: a message in flight
     still has views pointing into it. */
  if (c->state == CTTP_CONN_HEAD) conn_compact(c);
  c->keep_alive = true;
  int64_t now = cttp_net_monotonic_ms();
  c->deadline_ms = now + (c->have > c->start ? srv->cfg.read_timeout_ms : srv->cfg.idle_timeout_ms);
  return true;
}

/* ------------------------------------------------------------------ reading */

static bool host_ok(struct cttp_conn const* c) {
  size_t cursor = 0;
  struct cttp_str host;
  if (!cttp_header_next(c->fields, c->req.header_count, CTTP_SLIT("host"), &cursor, &host)) {
    return c->req.minor < 1; /* HTTP/1.0 may omit it */
  }
  if (host.len == 0) return false;
  return !cttp_header_next(c->fields, c->req.header_count, CTTP_SLIT("host"), &cursor, &host);
}

static enum conn_step conn_parse_head(struct cttp_server* srv, struct cttp_conn* c) {
  char const* head = c->buf + c->start;
  size_t avail = c->have - c->start;
  size_t head_len = 0;
  enum cttp_result r = cttp_head_scan(head, avail, &head_len);
  if (r == CTTP_NEED_MORE) {
    if (avail < c->cap - c->start) return CONN_WAIT;
    return conn_error(c, 431) ? CONN_CONTINUE : CONN_CLOSE;
  }
  if (r != CTTP_OK) {
    unsigned status = r == CTTP_ELIMIT ? 431u : 400u;
    return conn_error(c, status) ? CONN_CONTINUE : CONN_CLOSE;
  }

  r = cttp_request_parse(head, avail, &c->req, c->fields, CTTP_HEADERS_DEFAULT);
  if (r != CTTP_OK || !host_ok(c)) {
    unsigned status = 400u;
    if (r == CTTP_ELIMIT) status = 431u;
    if (r == CTTP_EUNSUPPORTED) status = 505u;
    return conn_error(c, status) ? CONN_CONTINUE : CONN_CLOSE;
  }

  /* Refuse what cannot be decoded or stored before reading a byte of body. */
  if (c->req.body.has_other_coding) return conn_error(c, 501) ? CONN_CONTINUE : CONN_CLOSE;
  if (c->req.body.kind == CTTP_BODY_LENGTH && c->req.body.length > srv->cfg.max_body) {
    return conn_error(c, 413) ? CONN_CONTINUE : CONN_CLOSE;
  }

  c->head_len = head_len;
  c->body_used = 0;
  c->body_total = 0;
  c->have_request = true;
  c->stream.responded = false;
  c->stream.finished = false;
  c->keep_alive = c->req.keep_alive;
  cttp_writer_init(&c->writer, c->out + c->out_len, c->out_cap - c->out_len);
  cttp_body_decoder_init(&c->dec, &c->req.body);
  c->state = CTTP_CONN_BODY;
  c->deadline_ms = cttp_net_monotonic_ms() + srv->cfg.read_timeout_ms;

  if (srv->handler.on_request) srv->handler.on_request(srv->handler.user, &c->stream);

  /* The client is waiting for permission before it sends the body. Queue the
     interim head like any other reply so it keeps its place in the batch. */
  if (!c->stream.responded && c->req.expect_continue && !conn_body_complete(c)) {
    size_t len = sizeof CONTINUE_HEAD - 1;
    if (c->reply_count < CTTP_REPLY_BATCH && c->out_cap - c->out_len >= len) {
      memcpy(c->out + c->out_len, CONTINUE_HEAD, len);
      struct cttp_reply* reply = &c->replies[c->reply_count++];
      reply->head_off = c->out_len;
      reply->head_len = len;
      reply->body = CTTP_STR_EMPTY;
      c->out_len += len;
      c->reply_bytes += len;
    }
  }
  return CONN_CONTINUE;
}

static enum conn_step conn_read_body(struct cttp_server* srv, struct cttp_conn* c) {
  for (;;) {
    size_t used = 0;
    struct cttp_str slice;
    size_t body_at = c->start + c->head_len + c->body_used;
    char const* data = c->buf + body_at;
    size_t avail = c->have - body_at;
    enum cttp_result r = cttp_body_next(&c->dec, data, avail, &used, &slice);

    if (r == CTTP_OK) {
      c->body_used += used;
      c->body_total += slice.len;
      if (c->body_total > srv->cfg.max_body) {
        return conn_error(c, 413) ? CONN_CONTINUE : CONN_CLOSE;
      }
      if (!c->stream.responded && slice.len > 0 && srv->handler.on_body) {
        srv->handler.on_body(srv->handler.user, &c->stream, slice);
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

    if (!c->stream.responded && srv->handler.on_end) {
      srv->handler.on_end(srv->handler.user, &c->stream);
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

static void h2_on_request(void* user, struct cttp_h2_stream* hs) {
  struct cttp_conn* c = user;
  struct cttp_stream* s = &c->streams[hs->slot];
  s->h2 = hs;
  s->id = hs->id;
  s->user = nullptr;
  s->responded = false;
  s->finished = false;
  if (c->srv->handler.on_request) c->srv->handler.on_request(c->srv->handler.user, s);
}

static void h2_on_body(void* user, struct cttp_h2_stream* hs, struct cttp_str span) {
  struct cttp_conn* c = user;
  if (!c->srv->handler.on_body) return;
  c->srv->handler.on_body(c->srv->handler.user, &c->streams[hs->slot], span);
}

static void h2_on_end(void* user, struct cttp_h2_stream* hs) {
  struct cttp_conn* c = user;
  if (!c->srv->handler.on_end) return;
  c->srv->handler.on_end(c->srv->handler.user, &c->streams[hs->slot]);
}

static void h2_on_finish(void* user, struct cttp_h2_stream* hs) {
  struct cttp_conn* c = user;
  struct cttp_stream* s = &c->streams[hs->slot];
  s->finished = true;
  if (c->srv->handler.on_finish) c->srv->handler.on_finish(c->srv->handler.user, s);
}

static void h2_free(struct cttp_conn* c) {
  free(c->h2_streams);
  free(c->h2_fields);
  free(c->h2_arena);
  free(c->h2_table);
  free(c->h2_out);
  free(c->h2_block);
  free(c->streams);
  c->h2_streams = nullptr;
  c->h2_fields = nullptr;
  c->h2_arena = nullptr;
  c->h2_table = nullptr;
  c->h2_out = nullptr;
  c->h2_block = nullptr;
  c->streams = nullptr;
}

/* One block per h2 connection, sized from config: fields and arena per stream
   slot, because a header view has to survive until its stream finishes. */
static bool h2_setup(struct cttp_conn* c) {
  struct cttp_server* srv = c->srv;
  size_t n = srv->max_streams;
  size_t header = srv->cfg.max_header;
  c->h2_fields = calloc(n * CTTP_H2_HEADERS_DEFAULT, sizeof *c->h2_fields);
  c->h2_arena = calloc(n * header, 1);
  c->h2_streams = calloc(n, sizeof *c->h2_streams);
  c->h2_table = calloc(CTTP_H2_TABLE_DEFAULT, 1);
  c->h2_out = calloc(srv->h2_out_cap, 1);
  c->h2_block = calloc(header, 1);
  c->streams = calloc(n, sizeof *c->streams);
  if (
    !c->h2_fields
    || !c->h2_arena
    || !c->h2_streams
    || !c->h2_table
    || !c->h2_out
    || !c->h2_block
    || !c->streams
  ) {
    h2_free(c);
    return false;
  }
  for (size_t i = 0; i < n; i++) c->streams[i] = (struct cttp_stream){.conn = c};

  struct cttp_h2_config cfg = {
    .fields = c->h2_fields,
    .field_cap = CTTP_H2_HEADERS_DEFAULT,
    .arena = c->h2_arena,
    .arena_cap = header,
    .streams = c->h2_streams,
    .stream_cap = n,
    .table = c->h2_table,
    .table_cap = CTTP_H2_TABLE_DEFAULT,
    .out = c->h2_out,
    .out_cap = srv->h2_out_cap,
    .block = c->h2_block,
    .block_cap = header,
    .max_body = srv->cfg.max_body,
    .initial_window = 65536,
  };
  struct cttp_h2_handler handler = {
    .on_request = h2_on_request,
    .on_body = h2_on_body,
    .on_end = h2_on_end,
    .on_finish = h2_on_finish,
  };
  if (cttp_h2_conn_init(&c->h2, &cfg, &handler, c) != CTTP_OK) {
    h2_free(c);
    return false;
  }
  c->h2_mode = true;
  return true;
}

static bool h2_advance(struct cttp_server* srv, struct cttp_conn* c) {
  size_t avail = c->have - c->start;
  if (avail > 0) {
    size_t used = 0;
    enum cttp_result r = cttp_h2_conn_feed(&c->h2, c->buf + c->start, avail, &used);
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
  int64_t now = cttp_net_monotonic_ms();
  c->deadline_ms = now + (c->have > c->start ? srv->cfg.read_timeout_ms : srv->cfg.idle_timeout_ms);
  return true;
}

/* Runs the connection until it needs I/O; false means drop it. */
static bool conn_advance(struct cttp_server* srv, struct cttp_conn* c);

/* Drives a TLS handshake; the socket layer routes recv and sendv through the
   same transport table once the connection is up. */
static bool conn_tls_advance(struct cttp_server* srv, struct cttp_conn* c) {
  struct cttp_net_tls const* ops = cttp_net_tls_ops();
  if (!ops) return false;

  bool want_write = false;
  enum cttp_result r = ops->handshake(c->tls_conn, &want_write);
  if (r == CTTP_NEED_MORE) {
    c->want_write = want_write;
    return true;
  }
  if (r != CTTP_OK) return false;

  c->want_write = false;
  c->state = CTTP_CONN_HEAD;
  if (ops->is_h2(c->tls_conn)) {
    if (!h2_setup(c)) return false;
    c->sniff = SNIFF_H2;
  } else {
    c->sniff = SNIFF_H1;
  }
  return conn_advance(srv, c);
}

static bool conn_advance(struct cttp_server* srv, struct cttp_conn* c) {
  if (c->state == CTTP_CONN_TLS) return conn_tls_advance(srv, c);
  if (c->sniff == SNIFF_UNKNOWN) {
    size_t avail = c->have - c->start;
    size_t matched = cttp_h2_preface_match(c->buf + c->start, avail);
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

static bool conn_readable(struct cttp_server* srv, struct cttp_conn* c) {
  /* During a handshake the transport reads the socket itself. */
  if (c->state == CTTP_CONN_TLS) return conn_advance(srv, c);
  if (c->have == c->cap) conn_compact(c);
  size_t space = c->cap - c->have;
  if (space > 0) {
    size_t got = 0;
    srv->counters.recvs++;
    enum cttp_result r = cttp_net_recv(c->sock, c->buf + c->have, space, &got);
    if (r == CTTP_OK) {
      c->have += got;
      c->deadline_ms = cttp_net_monotonic_ms() + srv->cfg.read_timeout_ms;
    } else if (r != CTTP_NEED_MORE) {
      return false;
    }
  }
  return conn_advance(srv, c);
}

/* ------------------------------------------------------------- connections */

static void conn_close(struct cttp_server* srv, struct cttp_conn* c) {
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
    cttp_h2_conn_close(&c->h2);
  } else if (c->have_request && !c->stream.finished && srv->handler.on_finish) {
    srv->handler.on_finish(srv->handler.user, &c->stream);
  }
  if (srv->handler.on_close) srv->handler.on_close(srv->handler.user, c);
  if (c->tls_conn) {
    struct cttp_net_tls const* ops = cttp_net_tls_ops();
    if (ops) ops->close(c->tls_conn);
    c->tls_conn = nullptr;
    c->sock.tls = nullptr;
  }
  cttp_net_close(c->sock);
  free(c->buf);
  free(c->out);
  h2_free(c);
  *c = (struct cttp_conn){.sock = (struct cttp_socket){.handle = -1}};
  srv->nconns--;
}

static struct cttp_conn* conn_alloc(struct cttp_server* srv, struct cttp_socket sock) {
  for (size_t i = 0; i < srv->max_conns; i++) {
    struct cttp_conn* c = &srv->conns[i];
    if (c->state != CTTP_CONN_IDLE) continue;

    char* buf = malloc(srv->conn_cap);
    char* out = malloc(srv->cfg.out_cap);
    if (!buf || !out) {
      free(buf);
      free(out);
      return nullptr;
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
      .timeout_ms = srv->cfg.read_timeout_ms,
      .deadline_ms = cttp_net_monotonic_ms() + srv->cfg.idle_timeout_ms,
    };

    struct cttp_net_tls const* ops = cttp_net_tls_ops();
    if (srv->cfg.tls && ops) {
      c->tls_conn = ops->open(srv->cfg.tls, sock);
      if (!c->tls_conn) {
        cttp_net_close(sock);
        *c = (struct cttp_conn){.sock = (struct cttp_socket){.handle = -1}};
        continue;
      }
      c->sock.tls = c->tls_conn;
      c->state = CTTP_CONN_TLS;
    }
    srv->nconns++;
    if (srv->handler.on_open) srv->handler.on_open(srv->handler.user, c);
    return c;
  }
  return nullptr;
}

static void accept_ready(struct cttp_server* srv) {
  for (;;) {
    struct cttp_socket sock = {.handle = -1};
    if (cttp_net_accept(srv->listener, &sock) != CTTP_OK) return;

    struct cttp_conn* c = conn_alloc(srv, sock);
    if (!c) {
      struct cttp_slice busy = {.data = BUSY_RESPONSE, .len = sizeof BUSY_RESPONSE - 1};
      size_t sent = 0;
      (void)cttp_net_sendv(sock, &busy, 1, &sent);
      cttp_net_close(sock);
      continue;
    }
    if (!conn_advance(srv, c)) conn_close(srv, c);
  }
}

/* ---------------------------------------------------------------- lifecycle */

struct cttp_server* cttp_server_create(
  struct cttp_server_config const* cfg,
  struct cttp_server_handler const* handler
) {
  if (!handler) return nullptr;

  struct cttp_server* srv = calloc(1, sizeof *srv);
  if (!srv) return nullptr;
  srv->listener = (struct cttp_socket){.handle = -1};
  srv->cfg = cfg ? *cfg : (struct cttp_server_config){};
  srv->handler = *handler;

  if (srv->cfg.max_conns == 0) srv->cfg.max_conns = 64;
  if (srv->cfg.max_conns > (size_t)CTTP_POLL_MAX - 1) srv->cfg.max_conns = CTTP_POLL_MAX - 1;
  if (srv->cfg.max_body == 0) srv->cfg.max_body = 65536;
  if (srv->cfg.out_cap == 0) srv->cfg.out_cap = 4096;
  if (srv->cfg.backlog == 0) srv->cfg.backlog = 128;
  if (srv->cfg.idle_timeout_ms == 0) srv->cfg.idle_timeout_ms = 60000;
  if (srv->cfg.read_timeout_ms == 0) srv->cfg.read_timeout_ms = 10000;
  if (srv->cfg.max_streams == 0) srv->cfg.max_streams = 16;
  if (srv->cfg.max_header == 0) srv->cfg.max_header = 8192;

  srv->max_conns = srv->cfg.max_conns;
  srv->max_streams = srv->cfg.max_streams;
  srv->h2_out_cap = 8192;
  srv->conn_cap = CTTP_HEAD_BYTES_DEFAULT + srv->cfg.max_body;
  if (srv->conn_cap < srv->cfg.max_body) goto fail;

  srv->conns = calloc(srv->max_conns, sizeof *srv->conns);
  srv->pfds = calloc(srv->max_conns + 1, sizeof *srv->pfds);
  srv->slots = calloc(srv->max_conns + 1, sizeof *srv->slots);
  if (!srv->conns || !srv->pfds || !srv->slots) goto fail;
  if (!cttp_net_init()) goto fail;
  if (cttp_net_listen(&srv->listener, srv->cfg.host, srv->cfg.port, srv->cfg.backlog) != CTTP_OK) {
    goto fail;
  }
  return srv;

fail:
  cttp_server_destroy(srv);
  return nullptr;
}

void cttp_server_destroy(struct cttp_server* srv) {
  if (!srv) return;
  for (size_t i = 0; i < srv->max_conns; i++) {
    if (srv->conns[i].state == CTTP_CONN_IDLE) continue;
    if (srv->conns[i].h2_mode) cttp_h2_conn_close(&srv->conns[i].h2);
    if (srv->handler.on_close) srv->handler.on_close(srv->handler.user, &srv->conns[i]);
    struct cttp_net_tls const* ops = cttp_net_tls_ops();
    if (srv->conns[i].tls_conn && ops) ops->close(srv->conns[i].tls_conn);
    cttp_net_close(srv->conns[i].sock);
    free(srv->conns[i].buf);
    free(srv->conns[i].out);
    h2_free(&srv->conns[i]);
  }
  cttp_net_close(srv->listener);
  free(srv->conns);
  free(srv->pfds);
  free(srv->slots);
  cttp_net_shutdown();
  free(srv);
}

unsigned short cttp_server_port(struct cttp_server const* srv) {
  return srv ? cttp_net_local_port(srv->listener) : 0;
}

size_t cttp_server_conn_count(struct cttp_server const* srv) {
  return srv ? srv->nconns : 0;
}

struct cttp_server_counters cttp_server_counters(struct cttp_server const* srv) {
  return srv ? srv->counters : (struct cttp_server_counters){};
}

/* -------------------------------------------------------------------- poll */

bool cttp_server_poll(struct cttp_server* srv, int timeout_ms) {
  if (!srv) return false;
  srv->counters.polls++;

  size_t count = 0;
  srv->pfds[count] = (struct cttp_poll_fd){.sock = srv->listener, .events = CTTP_POLL_READ};
  srv->slots[count] = SIZE_MAX;
  count++;
  for (size_t i = 0; i < srv->max_conns; i++) {
    struct cttp_conn* c = &srv->conns[i];
    if (c->state == CTTP_CONN_IDLE) continue;
    srv->pfds[count] = (struct cttp_poll_fd){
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

  int64_t now = cttp_net_monotonic_ms();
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
