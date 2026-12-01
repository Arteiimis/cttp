#include <stdlib.h>
#include <string.h>

#include "cttp/cttp_net.h"
#include "cttp/cttp_server.h"

enum conn_state {
  CTTP_CONN_IDLE = 0,
  CTTP_CONN_HEAD,
  CTTP_CONN_BODY,
  CTTP_CONN_SEND,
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

struct cttp_conn {
  struct cttp_socket sock;
  enum conn_state state;
  /* Receive buffer: the head is parsed at buf[0] and the body accumulates
     right after it, so no parsed view is ever invalidated by a move. */
  char* buf;
  size_t cap;
  size_t have;
  /* Response: out holds the head, send_body borrows the payload. */
  char* out;
  size_t out_cap;
  size_t out_len;
  size_t out_pos;
  struct cttp_str send_body;
  size_t send_body_pos;
  /* An interim 1xx head, borrowed from a literal, queued before the body. */
  struct cttp_slice interim;
  size_t interim_pos;
  struct cttp_writer writer;
  struct cttp_header fields[CTTP_HEADERS_DEFAULT];
  struct cttp_request req;
  struct cttp_body_decoder dec;
  size_t head_len;
  size_t body_used;
  size_t body_total;
  bool have_request;
  bool responded;
  bool keep_alive;
  void* user;
  int timeout_ms;
  int64_t deadline_ms;
};

struct cttp_server {
  struct cttp_server_config cfg;
  struct cttp_server_handler handler;
  struct cttp_socket listener;
  struct cttp_conn* conns;
  struct cttp_poll_fd* pfds;
  size_t* slots;
  size_t max_conns;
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
  bool keep_alive
) {
  if (!cttp_write_status_line(w, status)) return false;
  if (!cttp_write_date(w, cttp_net_unix_seconds())) return false;
  if (!cttp_write_connection(w, keep_alive)) return false;
  if (content_type.len > 0 && !cttp_write_field_lit(w, "Content-Type", content_type)) return false;
  if (cttp_status_has_body(status) && !cttp_write_content_length(w, content_length)) return false;
  return cttp_write_end_of_head(w);
}

static bool conn_queue_head(struct cttp_conn* c) {
  c->out_len = cttp_writer_len(&c->writer);
  c->out_pos = 0;
  c->responded = true;
  c->state = CTTP_CONN_SEND;
  /* A slow reader gets the same window as a slow writer. */
  c->deadline_ms = cttp_net_monotonic_ms() + c->timeout_ms;
  return true;
}

/* Answers with a status line and the reason phrase as the body, then closes. */
static bool conn_error(struct cttp_conn* c, unsigned status) {
  struct cttp_str reason = cttp_status_reason(status);
  cttp_writer_init(&c->writer, c->out, c->out_cap);
  c->keep_alive = false;
  c->send_body = CTTP_STR_EMPTY;
  c->send_body_pos = 0;
  if (!write_head(&c->writer, status, CTTP_SLIT("text/plain"), reason.len + 1, false)) return false;
  if (!cttp_write_str(&c->writer, reason) || !cttp_write_lit(&c->writer, "\n")) return false;
  return conn_queue_head(c);
}

static bool conn_body_complete(struct cttp_conn const* c) {
  if (c->dec.done || c->req.body.kind == CTTP_BODY_NONE) return true;
  return c->req.body.kind == CTTP_BODY_LENGTH && c->req.body.length == 0;
}

bool cttp_conn_respond(
  struct cttp_conn* c,
  unsigned status,
  struct cttp_str content_type,
  struct cttp_str payload
) {
  if (!c || c->state == CTTP_CONN_IDLE || !c->have_request || c->responded) return false;

  bool keep = c->req.keep_alive && conn_body_complete(c);
  cttp_writer_init(&c->writer, c->out, c->out_cap);
  if (!write_head(&c->writer, status, content_type, payload.len, keep)) return false;

  c->keep_alive = keep;
  c->send_body = cttp_status_has_body(status) && !cttp_conn_is_head(c) ? payload : CTTP_STR_EMPTY;
  return conn_queue_head(c);
}

struct cttp_writer* cttp_conn_writer(struct cttp_conn* c) {
  return &c->writer;
}

bool cttp_conn_send(struct cttp_conn* c, bool keep_alive) {
  if (!c || c->state == CTTP_CONN_IDLE || !c->have_request || c->responded) return false;
  if (cttp_writer_failed(&c->writer)) return false;
  if (keep_alive && !conn_body_complete(c)) return false;

  c->keep_alive = keep_alive;
  c->send_body = CTTP_STR_EMPTY;
  c->send_body_pos = 0;
  return conn_queue_head(c);
}

/* ------------------------------------------------------------------ sending */

static bool conn_pending(struct cttp_conn const* c) {
  return c->interim_pos < c->interim.len
    || c->out_pos < c->out_len
    || c->send_body_pos < c->send_body.len;
}

static enum flush_result conn_flush(struct cttp_conn* c) {
  for (;;) {
    struct cttp_slice parts[3];
    size_t count = 0;
    if (c->interim_pos < c->interim.len) {
      parts[count++] = (struct cttp_slice){
        .data = c->interim.data + c->interim_pos,
        .len = c->interim.len - c->interim_pos,
      };
    }
    if (c->out_pos < c->out_len) {
      parts[count++] =
        (struct cttp_slice){.data = c->out + c->out_pos, .len = c->out_len - c->out_pos};
    }
    if (c->send_body_pos < c->send_body.len) {
      parts[count++] = (struct cttp_slice){
        .data = c->send_body.data + c->send_body_pos,
        .len = c->send_body.len - c->send_body_pos,
      };
    }
    if (count == 0) return FLUSH_DONE;

    size_t sent = 0;
    enum cttp_result r = cttp_net_sendv(c->sock, parts, count, &sent);
    if (r == CTTP_NEED_MORE) return FLUSH_MORE;
    if (r != CTTP_OK) return FLUSH_ERROR;

    size_t left = sent;
    size_t take = left < c->interim.len - c->interim_pos ? left : c->interim.len - c->interim_pos;
    c->interim_pos += take;
    left -= take;
    size_t head_left = c->out_len - c->out_pos;
    take = left < head_left ? left : head_left;
    c->out_pos += take;
    left -= take;
    c->send_body_pos += left;
  }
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

static void conn_reset(struct cttp_conn* c) {
  c->head_len = 0;
  c->body_used = 0;
  c->body_total = 0;
  c->out_len = 0;
  c->out_pos = 0;
  c->send_body = CTTP_STR_EMPTY;
  c->send_body_pos = 0;
  c->interim = (struct cttp_slice){};
  c->interim_pos = 0;
  c->have_request = false;
  c->responded = false;
  c->keep_alive = false;
  c->writer = (struct cttp_writer){};
}

static enum conn_step conn_parse_head(struct cttp_server* srv, struct cttp_conn* c) {
  size_t head_len = 0;
  enum cttp_result r = cttp_head_scan(c->buf, c->have, &head_len);
  if (r == CTTP_NEED_MORE) {
    if (c->have < c->cap) return CONN_WAIT;
    return conn_error(c, 431) ? CONN_CONTINUE : CONN_CLOSE;
  }
  if (r != CTTP_OK) {
    unsigned status = r == CTTP_ELIMIT ? 431u : 400u;
    return conn_error(c, status) ? CONN_CONTINUE : CONN_CLOSE;
  }

  r = cttp_request_parse(c->buf, c->have, &c->req, c->fields, CTTP_HEADERS_DEFAULT);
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
  c->responded = false;
  c->keep_alive = c->req.keep_alive;
  c->writer = (struct cttp_writer){};
  cttp_writer_init(&c->writer, c->out, c->out_cap);
  cttp_body_decoder_init(&c->dec, &c->req.body);
  c->state = CTTP_CONN_BODY;
  c->deadline_ms = cttp_net_monotonic_ms() + srv->cfg.read_timeout_ms;

  if (srv->handler.on_request) srv->handler.on_request(srv->handler.user, c);

  /* The client is waiting for permission before it sends the body. */
  if (!c->responded && c->req.expect_continue && !conn_body_complete(c)) {
    c->interim = (struct cttp_slice){.data = CONTINUE_HEAD, .len = sizeof CONTINUE_HEAD - 1};
    c->interim_pos = 0;
  }
  return CONN_CONTINUE;
}

static enum conn_step conn_read_body(struct cttp_server* srv, struct cttp_conn* c) {
  for (;;) {
    size_t used = 0;
    struct cttp_str slice;
    char const* data = c->buf + c->head_len + c->body_used;
    size_t avail = c->have - c->head_len - c->body_used;
    enum cttp_result r = cttp_body_next(&c->dec, data, avail, &used, &slice);

    if (r == CTTP_OK) {
      c->body_used += used;
      c->body_total += slice.len;
      if (c->body_total > srv->cfg.max_body) {
        return conn_error(c, 413) ? CONN_CONTINUE : CONN_CLOSE;
      }
      if (!c->responded && slice.len > 0 && srv->handler.on_body) {
        srv->handler.on_body(srv->handler.user, c, slice);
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

    if (!c->responded && srv->handler.on_end) srv->handler.on_end(srv->handler.user, c);
    if (!c->responded) return conn_error(c, 500) ? CONN_CONTINUE : CONN_CLOSE;
    return CONN_CONTINUE;
  }
}

/* Drops the message that was just answered and points at the next one. */
static enum conn_step conn_after_send(struct cttp_server* srv, struct cttp_conn* c) {
  if (!c->keep_alive) return CONN_CLOSE;

  size_t consumed = c->head_len + c->body_used;
  if (consumed > c->have) return CONN_CLOSE;
  size_t left = c->have - consumed;
  if (left > 0) memmove(c->buf, c->buf + consumed, left);

  conn_reset(c);
  c->have = left;
  c->state = CTTP_CONN_HEAD;
  int64_t now = cttp_net_monotonic_ms();
  c->deadline_ms = now + (left > 0 ? srv->cfg.read_timeout_ms : srv->cfg.idle_timeout_ms);
  return left > 0 ? CONN_CONTINUE : CONN_WAIT;
}

/* Runs the connection until it needs I/O; false means drop it. */
static bool conn_advance(struct cttp_server* srv, struct cttp_conn* c) {
  for (;;) {
    if (conn_pending(c)) {
      enum flush_result fr = conn_flush(c);
      if (fr == FLUSH_MORE) return true;
      if (fr == FLUSH_ERROR) return false;
      if (c->state == CTTP_CONN_SEND) {
        enum conn_step step = conn_after_send(srv, c);
        if (step == CONN_CLOSE) return false;
        if (step == CONN_WAIT) return true;
      }
      continue;
    }

    enum conn_step step = CONN_CLOSE;
    switch (c->state) {
      case CTTP_CONN_HEAD: step = conn_parse_head(srv, c); break;
      case CTTP_CONN_BODY: step = conn_read_body(srv, c); break;
      case CTTP_CONN_SEND: step = conn_after_send(srv, c); break;
      case CTTP_CONN_IDLE: return false;
    }
    if (step == CONN_CLOSE) return false;
    if (step == CONN_WAIT) return true;
  }
}

static bool conn_readable(struct cttp_server* srv, struct cttp_conn* c) {
  size_t space = c->cap - c->have;
  if (space > 0) {
    size_t got = 0;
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
  if (c->responded && !c->keep_alive) {
    char scratch[1024];
    for (int i = 0; i < 8; i++) {
      size_t got = 0;
      if (cttp_net_recv(c->sock, scratch, sizeof scratch, &got) != CTTP_OK) break;
    }
  }

  if (srv->handler.on_close) srv->handler.on_close(srv->handler.user, c);
  cttp_net_close(c->sock);
  free(c->buf);
  free(c->out);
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
      .sock = sock,
      .state = CTTP_CONN_HEAD,
      .buf = buf,
      .cap = srv->conn_cap,
      .out = out,
      .out_cap = srv->cfg.out_cap,
      .timeout_ms = srv->cfg.read_timeout_ms,
      .deadline_ms = cttp_net_monotonic_ms() + srv->cfg.idle_timeout_ms,
    };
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

  srv->max_conns = srv->cfg.max_conns;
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
    if (srv->handler.on_close) srv->handler.on_close(srv->handler.user, &srv->conns[i]);
    cttp_net_close(srv->conns[i].sock);
    free(srv->conns[i].buf);
    free(srv->conns[i].out);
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

struct cttp_request const* cttp_conn_request(struct cttp_conn const* c) {
  return &c->req;
}

void cttp_conn_set_user(struct cttp_conn* c, void* user) {
  c->user = user;
}

void* cttp_conn_user(struct cttp_conn const* c) {
  return c->user;
}

bool cttp_conn_is_head(struct cttp_conn const* c) {
  return c->have_request && c->req.method == CTTP_M_HEAD;
}

/* -------------------------------------------------------------------- poll */

bool cttp_server_poll(struct cttp_server* srv, int timeout_ms) {
  if (!srv) return false;

  size_t count = 0;
  srv->pfds[count] = (struct cttp_poll_fd){.sock = srv->listener, .events = CTTP_POLL_READ};
  srv->slots[count] = SIZE_MAX;
  count++;
  for (size_t i = 0; i < srv->max_conns; i++) {
    struct cttp_conn* c = &srv->conns[i];
    if (c->state == CTTP_CONN_IDLE) continue;
    bool writing = c->state == CTTP_CONN_SEND || conn_pending(c);
    srv->pfds[count] = (struct cttp_poll_fd){
      .sock = c->sock,
      .events = writing ? CTTP_POLL_WRITE : CTTP_POLL_READ,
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
    if (srv->pfds[k].ready & CTTP_POLL_WRITE) {
      if (!conn_advance(srv, c)) {
        conn_close(srv, c);
        continue;
      }
    }
    if ((srv->pfds[k].ready & CTTP_POLL_READ) && !conn_readable(srv, c)) conn_close(srv, c);
  }

  int64_t now = cttp_net_monotonic_ms();
  for (size_t i = 0; i < srv->max_conns; i++) {
    struct cttp_conn* c = &srv->conns[i];
    if (c->state == CTTP_CONN_IDLE || now < c->deadline_ms) continue;
    if (c->state == CTTP_CONN_SEND || !conn_error(c, 408)) {
      conn_close(srv, c);
      continue;
    }
    if (!conn_advance(srv, c)) conn_close(srv, c);
  }
  return true;
}
