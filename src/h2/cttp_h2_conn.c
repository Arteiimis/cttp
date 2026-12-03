#include <string.h>

#include "cttp/cttp_h2.h"
#include "cttp/cttp_net.h" /* only for struct cttp_slice, no call into it */

/* The connection: settings exchange, stream slots, flow control on both levels,
   and an output queue that holds frame heads in cfg.out while DATA payloads stay
   borrowed from the caller. Nothing here allocates or touches a socket. */

static char const PREFACE[] = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";
enum {
  PREFACE_LEN = sizeof PREFACE - 1,
  FRAME_SIZE_MIN = 16384,
  FRAME_SIZE_MAX = 0xFFFFFF,
  WINDOW_MAX = 0x7FFFFFFF
};

static uint32_t read_u32(char const* p) {
  return ((uint32_t)(unsigned char)p[0] << 24)
    | ((uint32_t)(unsigned char)p[1] << 16)
    | ((uint32_t)(unsigned char)p[2] << 8)
    | (uint32_t)(unsigned char)p[3];
}

size_t cttp_h2_preface_match(char const* data, size_t len) {
  if (!data) return 0;
  size_t n = len < PREFACE_LEN ? len : PREFACE_LEN;
  for (size_t i = 0; i < n; i++) {
    if (data[i] != PREFACE[i]) return i;
  }
  return n;
}

/* --------------------------------------------------------------- out queue */

static struct cttp_writer out_writer(struct cttp_h2_conn* c) {
  struct cttp_writer w;
  cttp_writer_init(&w, c->cfg.out + c->out_len, c->cfg.out_cap - c->out_len);
  return w;
}

static bool out_commit(
  struct cttp_h2_conn* c,
  size_t start,
  size_t len,
  struct cttp_h2_stream* s,
  struct cttp_str body,
  bool end
) {
  if (len == 0 || c->out_count == CTTP_H2_OUT_SLOTS) return false;
  c->out[c->out_count++] =
    (struct cttp_h2_out){.at = start, .len = len, .body = body, .stream = s, .end = end};
  c->out_len = start + len;
  return true;
}

static bool queue_settings_ack(struct cttp_h2_conn* c) {
  struct cttp_writer w = out_writer(c);
  size_t start = c->out_len;
  if (!cttp_h2_write_settings_ack(&w)) return false;
  return out_commit(c, start, cttp_writer_len(&w), nullptr, CTTP_STR_EMPTY, false);
}

static bool queue_ping_ack(struct cttp_h2_conn* c, char const* tag) {
  struct cttp_writer w = out_writer(c);
  size_t start = c->out_len;
  if (!cttp_h2_write_ping(&w, true, tag)) return false;
  return out_commit(c, start, cttp_writer_len(&w), nullptr, CTTP_STR_EMPTY, false);
}

static bool queue_window_update(struct cttp_h2_conn* c, uint32_t stream_id, uint32_t increment) {
  struct cttp_writer w = out_writer(c);
  size_t start = c->out_len;
  if (!cttp_h2_write_window_update(&w, stream_id, increment)) return false;
  return out_commit(c, start, cttp_writer_len(&w), nullptr, CTTP_STR_EMPTY, false);
}

static bool queue_rst(struct cttp_h2_conn* c, uint32_t stream_id, unsigned error) {
  struct cttp_writer w = out_writer(c);
  size_t start = c->out_len;
  if (!cttp_h2_write_rst_stream(&w, stream_id, error)) return false;
  return out_commit(c, start, cttp_writer_len(&w), nullptr, CTTP_STR_EMPTY, false);
}

static bool queue_goaway(struct cttp_h2_conn* c, unsigned error) {
  struct cttp_writer w = out_writer(c);
  size_t start = c->out_len;
  if (!cttp_h2_write_goaway(&w, c->last_stream_id, error)) return false;
  c->goaway = true;
  return out_commit(c, start, cttp_writer_len(&w), nullptr, CTTP_STR_EMPTY, false);
}

/* ------------------------------------------------------------------ streams */

static struct cttp_h2_stream* stream_find(struct cttp_h2_conn* c, uint32_t id) {
  for (size_t i = 0; i < c->cfg.stream_cap; i++) {
    struct cttp_h2_stream* s = &c->cfg.streams[i];
    if (s->id == id && s->state != CTTP_H2_ST_IDLE) return s;
  }
  return nullptr;
}

static struct cttp_header* stream_fields(struct cttp_h2_conn* c, struct cttp_h2_stream* s) {
  return c->cfg.fields + s->slot * c->cfg.field_cap;
}

static char* stream_arena(struct cttp_h2_conn* c, struct cttp_h2_stream* s) {
  return c->cfg.arena + s->slot * c->cfg.arena_cap;
}

static struct cttp_h2_stream* stream_open(struct cttp_h2_conn* c, uint32_t id) {
  for (size_t i = 0; i < c->cfg.stream_cap; i++) {
    struct cttp_h2_stream* s = &c->cfg.streams[i];
    if (s->state != CTTP_H2_ST_IDLE && s->state != CTTP_H2_ST_CLOSED) continue;
    *s = (struct cttp_h2_stream){
      .slot = i,
      .id = id,
      .state = CTTP_H2_ST_OPEN,
      .send_window = c->peer_initial_window,
      .recv_window = (int64_t)c->cfg.initial_window,
      .body_left = UINT64_MAX,
    };
    return s;
  }
  return nullptr;
}

static void stream_finish(struct cttp_h2_conn* c, struct cttp_h2_stream* s) {
  if (s->finished) return;
  s->finished = true;
  if (c->handler.on_finish) c->handler.on_finish(c->user, s);
}

static void stream_close(struct cttp_h2_conn* c, struct cttp_h2_stream* s) {
  stream_finish(c, s);
  s->state = CTTP_H2_ST_CLOSED;
  s->id = 0;
  s->responded = false;
  s->reset = false;
  s->peer_done = false;
  s->send_body = CTTP_STR_EMPTY;
  s->send_pos = 0;
}

/* ------------------------------------------------------------- flow control */

static bool flow_in(struct cttp_h2_conn* c, struct cttp_h2_stream* s, size_t bytes) {
  int64_t amount = (int64_t)bytes;
  if (amount > c->recv_window || amount > s->recv_window) return false;
  c->recv_window -= amount;
  s->recv_window -= amount;
  c->conn_unacked += amount;
  s->recv_unacked += (uint32_t)bytes;
  return true;
}

/* Credit back what the application has consumed, half a window at a time so the
   peer never has to stall on a WINDOW_UPDATE per frame. */
static void flow_release(struct cttp_h2_conn* c, struct cttp_h2_stream* s) {
  if (c->conn_unacked >= 32768) {
    uint32_t give = (uint32_t)c->conn_unacked;
    if (queue_window_update(c, 0, give)) {
      c->recv_window += (int64_t)give;
      c->conn_unacked = 0;
    }
  }
  if (s->recv_unacked >= c->cfg.initial_window / 2 && s->recv_unacked > 0) {
    uint32_t give = s->recv_unacked;
    if (queue_window_update(c, s->id, give)) {
      s->recv_window += (int64_t)give;
      s->recv_unacked = 0;
    }
  }
}

/* -------------------------------------------------------------- sending out */

static void pump_stream(struct cttp_h2_conn* c, struct cttp_h2_stream* s) {
  if (!s->responded || s->state == CTTP_H2_ST_CLOSED) return;
  if (s->state == CTTP_H2_ST_HALF_LOCAL) return;
  while (s->send_pos < s->send_body.len) {
    size_t left = s->send_body.len - s->send_pos;
    int64_t window = s->send_window < c->send_window ? s->send_window : c->send_window;
    if (window <= 0) return;
    size_t take = left;
    if (take > (size_t)window) take = (size_t)window;
    if (take > (size_t)c->peer_max_frame) take = c->peer_max_frame;
    if (c->out_count == CTTP_H2_OUT_SLOTS) return;
    struct cttp_writer w = out_writer(c);
    if (cttp_writer_space(&w) < CTTP_H2_FRAME_HEAD) return;
    size_t start = c->out_len;
    bool end = s->send_pos + take == s->send_body.len;
    if (!cttp_h2_write_data_head(&w, s->id, take, end)) return;
    struct cttp_str body = {.data = s->send_body.data + s->send_pos, .len = take};
    if (!out_commit(c, start, cttp_writer_len(&w), s, body, end)) return;
    s->send_pos += take;
    s->send_window -= (int64_t)take;
    c->send_window -= (int64_t)take;
    if (end) {
      s->state = CTTP_H2_ST_HALF_LOCAL;
      return;
    }
  }
}

void cttp_h2_conn_pump(struct cttp_h2_conn* c) {
  if (!c || !c->cfg.streams) return;
  for (size_t i = 0; i < c->cfg.stream_cap; i++) pump_stream(c, &c->cfg.streams[i]);
}

/* ---------------------------------------------------------------- responses */

static bool is_lower_field_name(struct cttp_str name) {
  if (!cttp_str_is_token(name)) return false;
  for (size_t i = 0; i < name.len; i++) {
    char ch = name.data[i];
    if (ch >= 'A' && ch <= 'Z') return false;
  }
  return true;
}

static struct cttp_str u64_str(char* scratch, size_t cap, uint64_t value) {
  struct cttp_writer w;
  cttp_writer_init(&w, scratch, cap);
  if (!cttp_write_u64(&w, value)) return CTTP_STR_EMPTY;
  return (struct cttp_str){.data = scratch, .len = cttp_writer_len(&w)};
}

/* Writes one HEADERS frame into `w`, which the caller has already positioned at
   c->out + c->out_len. The END_STREAM bit is set here, so both response paths
   decide it in one place. */
static bool write_respond_head(
  struct cttp_writer* w,
  struct cttp_h2_stream* s,
  unsigned status,
  struct cttp_str content_type,
  uint64_t content_length,
  bool bodyless,
  struct cttp_header const* extra,
  size_t extra_count,
  bool end_stream
) {
  struct cttp_h2_frame_at at;
  if (!cttp_h2_frame_reserve(w, &at, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, s->id)) {
    return false;
  }
  if (!cttp_h2_hpack_status(w, status)) return false;
  if (content_type.len > 0) {
    if (!cttp_h2_hpack_field(w, CTTP_SLIT("content-type"), content_type)) return false;
  }
  char number[24];
  if (!bodyless) {
    struct cttp_str length = u64_str(number, sizeof number, content_length);
    if (length.len == 0) return false;
    if (!cttp_h2_hpack_field(w, CTTP_SLIT("content-length"), length)) return false;
  }
  for (size_t i = 0; i < extra_count; i++) {
    if (!is_lower_field_name(extra[i].name)) return false;
    if (!cttp_h2_hpack_field(w, extra[i].name, extra[i].value)) return false;
  }
  if (end_stream) w->data[at.at + 4] |= (char)CTTP_H2_FLAG_END_STREAM;
  return cttp_h2_frame_commit(w, &at);
}

/* One response is one HEADERS frame plus, when it has a body, one DATA frame.
   `bodyless` is what the status and the request method say, not what the caller
   passed in. */
static bool respond_start(
  struct cttp_h2_conn* c,
  struct cttp_h2_stream* s,
  unsigned status,
  struct cttp_str content_type,
  uint64_t content_length,
  bool bodyless,
  struct cttp_header const* extra,
  size_t extra_count,
  bool end_stream,
  struct cttp_writer* w,
  size_t* start
) {
  if (!c || !s || s->responded || s->reset) return false;
  if (s->state != CTTP_H2_ST_OPEN && s->state != CTTP_H2_ST_HALF_REMOTE) return false;
  if (extra_count > 0 && !extra) return false;
  if (c->out_count == CTTP_H2_OUT_SLOTS) return false;

  *w = out_writer(c);
  *start = c->out_len;
  return write_respond_head(
    w,
    s,
    status,
    content_type,
    content_length,
    bodyless,
    extra,
    extra_count,
    end_stream
  );
}

bool cttp_h2_stream_respond(
  struct cttp_h2_conn* c,
  struct cttp_h2_stream* s,
  unsigned status,
  struct cttp_str content_type,
  struct cttp_str payload,
  struct cttp_header const* extra,
  size_t extra_count
) {
  bool bodyless = !cttp_status_has_body(status) || (s && s->request.method == CTTP_M_HEAD);
  if (bodyless) payload = CTTP_STR_EMPTY;

  bool end = payload.len == 0;
  struct cttp_writer w;
  size_t start = 0;
  if (!respond_start(
        c,
        s,
        status,
        content_type,
        payload.len,
        bodyless,
        extra,
        extra_count,
        end,
        &w,
        &start
      )) {
    return false;
  }
  if (!out_commit(c, start, cttp_writer_len(&w), s, CTTP_STR_EMPTY, end)) return false;

  s->responded = true;
  s->send_body = payload;
  s->send_pos = 0;
  if (end) s->state = CTTP_H2_ST_HALF_LOCAL;
  pump_stream(c, s);
  return true;
}

/* The same answer, but the body is copied into the connection's output buffer, so
   the caller may free it as soon as the call returns. A copy has to go out as one
   DATA frame, so it is limited to the current flow-control window and the peer's
   frame size; a larger body belongs on the borrowed path. */
bool cttp_h2_stream_respond_copy(
  struct cttp_h2_conn* c,
  struct cttp_h2_stream* s,
  unsigned status,
  struct cttp_str content_type,
  void const* data,
  size_t len,
  struct cttp_header const* extra,
  size_t extra_count
) {
  if (!c || !s) return false;
  bool bodyless = !cttp_status_has_body(status) || s->request.method == CTTP_M_HEAD;
  size_t n = bodyless ? 0 : len;
  if (n > 0) {
    if (!data) return false;
    int64_t window = s->send_window < c->send_window ? s->send_window : c->send_window;
    if (window <= 0 || (uint64_t)n > (uint64_t)window) return false;
    if (n > (size_t)c->peer_max_frame) return false;
  }

  struct cttp_writer w;
  size_t start = 0;
  if (
    !respond_start(c, s, status, content_type, n, bodyless, extra, extra_count, n == 0, &w, &start)
  ) {
    return false;
  }
  /* Head and payload stay contiguous in `out`, so the copy needs no extra
     slice: pending() hands out one run of bytes. */
  if (n > 0) {
    if (!cttp_h2_write_data_head(&w, s->id, n, true)) return false;
    if (!cttp_write(&w, data, n)) return false;
  }
  if (!out_commit(c, start, cttp_writer_len(&w), s, CTTP_STR_EMPTY, true)) return false;

  s->responded = true;
  s->send_body = CTTP_STR_EMPTY;
  s->send_pos = 0;
  s->state = CTTP_H2_ST_HALF_LOCAL;
  if (n > 0) {
    s->send_window -= (int64_t)n;
    c->send_window -= (int64_t)n;
  }
  return true;
}

/* Bytes a copied reply can use: one run of the output buffer, and only while a
   slot is free. */
size_t cttp_h2_out_space(struct cttp_h2_conn const* c) {
  if (!c || !c->cfg.out || c->out_count >= CTTP_H2_OUT_SLOTS) return 0;
  return c->cfg.out_cap - c->out_len;
}

/* ------------------------------------------------------------ receive paths */

static enum cttp_result finish_head(
  struct cttp_h2_conn* c,
  struct cttp_h2_stream* s,
  struct cttp_str block,
  bool end_stream
);

static enum cttp_result handle_settings(struct cttp_h2_conn* c, struct cttp_h2_frame const* f) {
  if (f->stream_id != 0) return CTTP_EPROTO;
  if ((f->flags & CTTP_H2_FLAG_ACK) != 0) {
    if (f->length != 0) return CTTP_EPROTO;
    return CTTP_OK;
  }
  if (f->length % 6 != 0) return CTTP_EPROTO;
  for (uint32_t i = 0; i + 6 <= f->length; i += 6) {
    unsigned short id =
      (unsigned short)(((unsigned char)f->payload[i] << 8) | (unsigned char)f->payload[i + 1]);
    uint32_t value = read_u32(f->payload + i + 2);
    switch (id) {
      case CTTP_H2_SET_INITIAL_WINDOW_SIZE: {
        if (value > (uint32_t)WINDOW_MAX) return CTTP_EPROTO;
        int64_t delta = (int64_t)value - c->peer_initial_window;
        for (size_t k = 0; k < c->cfg.stream_cap; k++) {
          struct cttp_h2_stream* s = &c->cfg.streams[k];
          if (s->state == CTTP_H2_ST_IDLE || s->state == CTTP_H2_ST_CLOSED) continue;
          s->send_window += delta;
        }
        c->peer_initial_window = (int64_t)value;
        break;
      }
      case CTTP_H2_SET_MAX_FRAME_SIZE:
        if (value < (uint32_t)FRAME_SIZE_MIN || value > (uint32_t)FRAME_SIZE_MAX)
          return CTTP_EPROTO;
        c->peer_max_frame = value;
        break;
      case CTTP_H2_SET_ENABLE_PUSH:
        if (value > 1) return CTTP_EPROTO;
        break;
      default: break;
    }
  }
  if (!queue_settings_ack(c)) return CTTP_EOVERFLOW;
  return CTTP_OK;
}

static enum cttp_result handle_ping(struct cttp_h2_conn* c, struct cttp_h2_frame const* f) {
  if (f->stream_id != 0 || f->length != 8) return CTTP_EPROTO;
  if ((f->flags & CTTP_H2_FLAG_ACK) != 0) return CTTP_OK;
  if (!queue_ping_ack(c, f->payload)) return CTTP_EOVERFLOW;
  return CTTP_OK;
}

static enum cttp_result
handle_window_update(struct cttp_h2_conn* c, struct cttp_h2_frame const* f) {
  if (f->length != 4) return CTTP_EPROTO;
  uint32_t increment = read_u32(f->payload) & 0x7FFFFFFFu;
  if (increment == 0) return CTTP_EPROTO;
  if (f->stream_id == 0) {
    c->send_window += (int64_t)increment;
    if (c->send_window > (int64_t)WINDOW_MAX) return CTTP_EOVERFLOW;
  } else {
    struct cttp_h2_stream* s = stream_find(c, f->stream_id);
    if (!s) return CTTP_OK;
    s->send_window += (int64_t)increment;
    if (s->send_window > (int64_t)WINDOW_MAX) return CTTP_EOVERFLOW;
  }
  cttp_h2_conn_pump(c);
  return CTTP_OK;
}

static enum cttp_result handle_rst(struct cttp_h2_conn* c, struct cttp_h2_frame const* f) {
  if (f->stream_id == 0 || f->length != 4) return CTTP_EPROTO;
  struct cttp_h2_stream* s = stream_find(c, f->stream_id);
  if (s) {
    s->reset = true;
    stream_close(c, s);
  }
  return CTTP_OK;
}

static enum cttp_result handle_goaway(struct cttp_h2_conn* c, struct cttp_h2_frame const* f) {
  if (f->stream_id != 0 || f->length < 8) return CTTP_EPROTO;
  c->goaway = true;
  return CTTP_OK;
}

static enum cttp_result handle_headers(struct cttp_h2_conn* c, struct cttp_h2_frame const* f) {
  if (f->stream_id == 0 || (f->stream_id & 1u) == 0) return CTTP_EPROTO;
  struct cttp_h2_stream* s = stream_find(c, f->stream_id);
  if (!s) {
    if (f->stream_id <= c->last_stream_id) return CTTP_EPROTO;
    if (c->goaway) return CTTP_OK;
    s = stream_open(c, f->stream_id);
    if (!s) {
      if (!queue_rst(c, f->stream_id, CTTP_H2_REFUSED_STREAM)) return CTTP_EOVERFLOW;
      c->last_stream_id = f->stream_id;
      return CTTP_OK;
    }
    c->last_stream_id = f->stream_id;
  } else if (s->request.head_len != 0) {
    /* A second head on a live stream is trailers, which v1 does not carry. */
    if (!queue_rst(c, f->stream_id, CTTP_H2_PROTOCOL_ERROR)) return CTTP_EOVERFLOW;
    stream_close(c, s);
    return CTTP_OK;
  }

  char const* payload = f->payload;
  size_t len = f->length;
  if ((f->flags & CTTP_H2_FLAG_PADDED) != 0) {
    if (len < 1) return CTTP_EPROTO;
    size_t pad = (unsigned char)payload[0];
    payload++;
    len--;
    if (pad > len) return CTTP_EPROTO;
    len -= pad;
  }
  if ((f->flags & CTTP_H2_FLAG_PRIORITY) != 0) {
    if (len < 5) return CTTP_EPROTO;
    payload += 5;
    len -= 5;
  }
  bool end_stream = (f->flags & CTTP_H2_FLAG_END_STREAM) != 0;
  if ((f->flags & CTTP_H2_FLAG_END_HEADERS) == 0) {
    if (len > c->cfg.block_cap) return CTTP_EOVERFLOW;
    memcpy(c->cfg.block, payload, len);
    c->block_stream = f->stream_id;
    c->block_len = len;
    return CTTP_OK;
  }
  return finish_head(c, s, (struct cttp_str){.data = payload, .len = len}, end_stream);
}

static enum cttp_result handle_continuation(struct cttp_h2_conn* c, struct cttp_h2_frame const* f) {
  if (f->stream_id == 0 || c->block_stream != f->stream_id) return CTTP_EPROTO;
  struct cttp_h2_stream* s = stream_find(c, f->stream_id);
  if (!s) return CTTP_EPROTO;
  if (c->block_len + f->length > c->cfg.block_cap) return CTTP_EOVERFLOW;
  memcpy(c->cfg.block + c->block_len, f->payload, f->length);
  c->block_len += f->length;
  if ((f->flags & CTTP_H2_FLAG_END_HEADERS) == 0) return CTTP_OK;
  c->block_stream = 0;
  bool end_stream = (f->flags & CTTP_H2_FLAG_END_STREAM) != 0;
  return finish_head(
    c,
    s,
    (struct cttp_str){.data = c->cfg.block, .len = c->block_len},
    end_stream
  );
}

static enum cttp_result handle_data(struct cttp_h2_conn* c, struct cttp_h2_frame const* f) {
  if (f->stream_id == 0) return CTTP_EPROTO;
  struct cttp_h2_stream* s = stream_find(c, f->stream_id);
  if (!s) {
    /* The stream is gone or never existed; the bytes still count against the
       connection window, which is what keeps the peer from stalling. */
    int64_t amount = (int64_t)f->length;
    if (amount > c->recv_window) return CTTP_EPROTO;
    c->recv_window -= amount;
    c->conn_unacked += amount;
    if (c->conn_unacked >= 32768) {
      uint32_t give = (uint32_t)c->conn_unacked;
      if (!queue_window_update(c, 0, give)) return CTTP_EOVERFLOW;
      c->recv_window += (int64_t)give;
      c->conn_unacked = 0;
    }
    return CTTP_OK;
  }
  if (s->state == CTTP_H2_ST_HALF_REMOTE || s->state == CTTP_H2_ST_CLOSED) {
    if (!queue_rst(c, f->stream_id, CTTP_H2_STREAM_CLOSED)) return CTTP_EOVERFLOW;
    stream_close(c, s);
    return CTTP_OK;
  }
  if (!flow_in(c, s, f->length)) return CTTP_EPROTO;

  char const* payload = f->payload;
  size_t len = f->length;
  if ((f->flags & CTTP_H2_FLAG_PADDED) != 0) {
    if (len < 1) return CTTP_EPROTO;
    size_t pad = (unsigned char)payload[0];
    payload++;
    len--;
    if (pad > len) return CTTP_EPROTO;
    len -= pad;
  }

  if (s->request.body.kind == CTTP_BODY_LENGTH) {
    if (len > s->body_left) return CTTP_EPROTO;
    s->body_left -= len;
  }
  s->body_received += len;
  if (s->body_received > c->cfg.max_body) {
    if (!queue_rst(c, s->id, CTTP_H2_CANCEL)) return CTTP_EOVERFLOW;
    stream_close(c, s);
    return CTTP_OK;
  }
  if (!s->responded && len > 0 && c->handler.on_body) {
    c->handler.on_body(c->user, s, (struct cttp_str){.data = payload, .len = len});
  }
  flow_release(c, s);

  if ((f->flags & CTTP_H2_FLAG_END_STREAM) != 0) {
    if (s->request.body.kind == CTTP_BODY_LENGTH && s->body_left != 0) return CTTP_EPROTO;
    if (!s->responded) {
      if (c->handler.on_end) c->handler.on_end(c->user, s);
      if (!s->responded) {
        (void)cttp_h2_stream_respond(
          c,
          s,
          500,
          CTTP_SLIT("text/plain"),
          CTTP_SLIT("no response\n"),
          nullptr,
          0
        );
      }
    }
    s->peer_done = true;
    /* The slot only frees once our own END_STREAM is on the wire, so a response
       queued here keeps the stream alive until cttp_h2_conn_sent sees it. */
    if (s->finished) s->state = CTTP_H2_ST_CLOSED;
    else if (s->state == CTTP_H2_ST_OPEN) s->state = CTTP_H2_ST_HALF_REMOTE;
  }
  return CTTP_OK;
}

/* ------------------------------------------------------ request from a block */

static bool connection_specific(struct cttp_str name) {
  static char const* const BANNED[] =
    {"connection", "keep-alive", "proxy-connection", "transfer-encoding", "upgrade"};
  for (size_t i = 0; i < sizeof BANNED / sizeof BANNED[0]; i++) {
    if (cttp_str_eq_cstr(name, BANNED[i])) return true;
  }
  return false;
}

static void split_path(struct cttp_str target, struct cttp_str* path, struct cttp_str* query) {
  for (size_t i = 0; i < target.len; i++) {
    if (target.data[i] != '?') continue;
    *path = (struct cttp_str){.data = target.data, .len = i};
    *query = (struct cttp_str){.data = target.data + i + 1, .len = target.len - i - 1};
    return;
  }
  *path = target;
  *query = CTTP_STR_EMPTY;
}

/* Turns a decoded header list into the request the handler sees, enforcing the
   pseudo-header rules of RFC 9113 8.3 on the way. */
static enum cttp_result apply_fields(
  struct cttp_h2_conn* c,
  struct cttp_h2_stream* s,
  struct cttp_header* fields,
  size_t count,
  size_t block_len
) {
  struct cttp_request req = {.keep_alive = true, .head_len = block_len, .minor = 1};
  struct cttp_str method = CTTP_STR_EMPTY;
  struct cttp_str path = CTTP_STR_EMPTY;
  struct cttp_str scheme = CTTP_STR_EMPTY;
  bool regular = false;
  size_t kept = 0;

  for (size_t i = 0; i < count; i++) {
    struct cttp_str name = fields[i].name;
    struct cttp_str value = fields[i].value;
    if (name.len > 0 && name.data[0] == ':') {
      if (regular) return CTTP_EPROTO; /* pseudo-header after a regular field */
      if (cttp_str_eq_cstr(name, ":authority")) {
        /* Validated and dropped: the request has no authority field, and h1
           shaped callers read the host from a header instead. */
        if (value.len == 0) return CTTP_EPROTO;
        continue;
      }
      struct cttp_str* slot = nullptr;
      if (cttp_str_eq_cstr(name, ":method")) slot = &method;
      else if (cttp_str_eq_cstr(name, ":path")) slot = &path;
      else if (cttp_str_eq_cstr(name, ":scheme")) slot = &scheme;
      else return CTTP_EPROTO;
      if (slot->len != 0) return CTTP_EPROTO; /* repeated pseudo-header */
      *slot = value;
      continue;
    }
    regular = true;
    if (!is_lower_field_name(name)) return CTTP_EPROTO;
    if (connection_specific(name)) return CTTP_EPROTO;
    if (cttp_str_eq_cstr(name, "te") && !cttp_str_eq_cstr(value, "trailers")) return CTTP_EPROTO;
    fields[kept++] = fields[i];
    if (cttp_str_eq_cstr(name, "content-length")) {
      uint64_t length = 0;
      if (cttp_str_to_u64(value, &length) != CTTP_OK) return CTTP_EPROTO;
      if (req.body.kind == CTTP_BODY_LENGTH) return CTTP_EPROTO;
      req.body.kind = CTTP_BODY_LENGTH;
      req.body.length = length;
    }
  }

  if (method.len == 0 || path.len == 0 || scheme.len == 0) return CTTP_EPROTO;
  if (path.data[0] != '/') return CTTP_EPROTO; /* only origin-form is served */
  if (req.body.kind == CTTP_BODY_LENGTH && req.body.length > c->cfg.max_body) {
    req.body.kind = CTTP_BODY_LENGTH;
    req.body.length = 0;
    return CTTP_ELIMIT; /* the caller answers with RST_STREAM(CANCEL) */
  }
  req.method = cttp_method_from_str(method);
  req.method_token = method;
  req.target = path;
  split_path(path, &req.path, &req.query);
  req.header_count = kept;
  s->request = req;
  s->body_left = req.body.kind == CTTP_BODY_LENGTH ? req.body.length : UINT64_MAX;
  s->body_received = 0;
  return CTTP_OK;
}

static enum cttp_result finish_head(
  struct cttp_h2_conn* c,
  struct cttp_h2_stream* s,
  struct cttp_str block,
  bool end_stream
) {
  struct cttp_header* fields = stream_fields(c, s);
  size_t count = 0;
  s->arena_used = 0;
  enum cttp_result r = cttp_h2_hpack_decode(
    &c->hpack,
    block,
    fields,
    c->cfg.field_cap,
    &count,
    stream_arena(c, s),
    c->cfg.arena_cap,
    &s->arena_used
  );
  if (r != CTTP_OK) {
    /* A header block that cannot be decoded desyncs the whole connection. */
    return r == CTTP_ELIMIT ? CTTP_EOVERFLOW : r;
  }
  r = apply_fields(c, s, fields, count, block.len);
  if (r == CTTP_ELIMIT) {
    if (!queue_rst(c, s->id, CTTP_H2_CANCEL)) return CTTP_EOVERFLOW;
    stream_close(c, s);
    return CTTP_OK;
  }
  if (r != CTTP_OK) return r;

  if (c->handler.on_request) c->handler.on_request(c->user, s);
  if (end_stream) {
    if (!s->responded) {
      if (c->handler.on_end) c->handler.on_end(c->user, s);
      if (!s->responded) {
        (void)cttp_h2_stream_respond(
          c,
          s,
          500,
          CTTP_SLIT("text/plain"),
          CTTP_SLIT("no response\n"),
          nullptr,
          0
        );
      }
    }
    s->peer_done = true;
    if (s->finished) s->state = CTTP_H2_ST_CLOSED;
    else if (s->state == CTTP_H2_ST_OPEN) s->state = CTTP_H2_ST_HALF_REMOTE;
  }
  return CTTP_OK;
}

/* ------------------------------------------------------------------- driver */

static enum cttp_result handle_frame(struct cttp_h2_conn* c, struct cttp_h2_frame const* f) {
  if (c->first_frame) {
    if (f->type != CTTP_H2_SETTINGS) return CTTP_EPROTO;
    c->first_frame = false;
  }
  if (c->block_stream != 0 && f->type != CTTP_H2_CONTINUATION) return CTTP_EPROTO;
  switch (f->type) {
    case CTTP_H2_DATA   : return handle_data(c, f);
    case CTTP_H2_HEADERS: return handle_headers(c, f);
    case CTTP_H2_PRIORITY:
      if (f->stream_id == 0 || f->length != 5) return CTTP_EPROTO;
      return CTTP_OK;
    case CTTP_H2_RST_STREAM   : return handle_rst(c, f);
    case CTTP_H2_SETTINGS     : return handle_settings(c, f);
    case CTTP_H2_PUSH_PROMISE : return CTTP_EPROTO; /* we never enable push */
    case CTTP_H2_PING         : return handle_ping(c, f);
    case CTTP_H2_GOAWAY       : return handle_goaway(c, f);
    case CTTP_H2_WINDOW_UPDATE: return handle_window_update(c, f);
    case CTTP_H2_CONTINUATION : return handle_continuation(c, f);
    default                   : return CTTP_EPROTO;
  }
}

enum cttp_result cttp_h2_conn_init(
  struct cttp_h2_conn* c,
  struct cttp_h2_config const* cfg,
  struct cttp_h2_handler const* handler,
  void* user
) {
  if (!c || !cfg || !cfg->streams || !cfg->fields || !cfg->arena || !cfg->table || !cfg->out) {
    return CTTP_EINVAL;
  }
  if (!cfg->block || cfg->block_cap == 0) return CTTP_EINVAL;
  if (cfg->stream_cap == 0 || cfg->field_cap == 0 || cfg->arena_cap == 0) return CTTP_EINVAL;

  *c = (struct cttp_h2_conn){.cfg = *cfg};
  if (handler) c->handler = *handler;
  c->user = user;
  c->peer_max_frame = CTTP_H2_MAX_FRAME_DEFAULT;
  c->peer_initial_window = 65535;
  c->recv_window = 65535;
  c->send_window = 65535;
  c->first_frame = true;
  if (c->cfg.initial_window == 0) c->cfg.initial_window = 65536;
  cttp_h2_hpack_init(&c->hpack, cfg->table, cfg->table_cap, cfg->table_cap);

  struct cttp_h2_setting settings[6] = {
    {.id = CTTP_H2_SET_HEADER_TABLE_SIZE, .value = (uint32_t)cfg->table_cap},
    {.id = CTTP_H2_SET_ENABLE_PUSH, .value = 0},
    {.id = CTTP_H2_SET_MAX_CONCURRENT_STREAMS, .value = (uint32_t)cfg->stream_cap},
    {.id = CTTP_H2_SET_INITIAL_WINDOW_SIZE, .value = c->cfg.initial_window},
    {.id = CTTP_H2_SET_MAX_FRAME_SIZE, .value = CTTP_H2_MAX_FRAME_DEFAULT},
    {.id = CTTP_H2_SET_MAX_HEADER_LIST_SIZE, .value = (uint32_t)cfg->arena_cap},
  };
  struct cttp_writer w = out_writer(c);
  size_t start = c->out_len;
  if (!cttp_h2_write_settings(&w, settings, 6)) return CTTP_EINVAL;
  if (!out_commit(c, start, cttp_writer_len(&w), nullptr, CTTP_STR_EMPTY, false)) {
    return CTTP_EINVAL;
  }
  return CTTP_OK;
}

enum cttp_result
cttp_h2_conn_feed(struct cttp_h2_conn* c, char const* data, size_t len, size_t* used) {
  if (!c || !data || !used) return CTTP_EINVAL;
  size_t at = 0;

  if (!c->preface_done) {
    size_t want = PREFACE_LEN - c->preface_seen;
    size_t take = len < want ? len : want;
    if (memcmp(data, PREFACE + c->preface_seen, take) != 0) return CTTP_EPROTO;
    c->preface_seen += take;
    at = take;
    if (c->preface_seen < PREFACE_LEN) {
      *used = at;
      return CTTP_NEED_MORE;
    }
    c->preface_done = true;
  }

  while (at < len) {
    struct cttp_h2_frame frame;
    size_t frame_len = 0;
    enum cttp_result r =
      cttp_h2_frame_next(data + at, len - at, c->peer_max_frame, &frame, &frame_len);
    if (r != CTTP_OK) {
      *used = at;
      return r;
    }
    r = handle_frame(c, &frame);
    if (r != CTTP_OK) {
      (void)
        queue_goaway(c, r == CTTP_EOVERFLOW ? CTTP_H2_ENHANCE_YOUR_CALM : CTTP_H2_PROTOCOL_ERROR);
      *used = at;
      return r;
    }
    at += frame_len;
  }
  cttp_h2_conn_pump(c);
  *used = at;
  return CTTP_OK;
}

size_t cttp_h2_conn_pending(struct cttp_h2_conn const* c, struct cttp_slice* parts, size_t cap) {
  if (!c || !parts) return 0;
  size_t count = 0;
  size_t skip = c->sent_total;
  for (size_t i = 0; i < c->out_count && count + 2 <= cap; i++) {
    struct cttp_h2_out const* e = &c->out[i];
    if (skip < e->len) {
      parts[count++] = (struct cttp_slice){.data = c->cfg.out + e->at + skip, .len = e->len - skip};
      skip = 0;
    } else {
      skip -= e->len;
    }
    if (e->body.len > 0) {
      if (skip < e->body.len) {
        parts[count++] =
          (struct cttp_slice){.data = e->body.data + skip, .len = e->body.len - skip};
        skip = 0;
      } else {
        skip -= e->body.len;
      }
    }
  }
  return count;
}

void cttp_h2_conn_sent(struct cttp_h2_conn* c, size_t bytes) {
  if (!c || bytes == 0) return;
  c->sent_total += bytes;

  /* Collect what finished first: on_finish may queue another response, and the
     queue must not move under it. */
  struct cttp_h2_stream* finished[CTTP_H2_OUT_SLOTS];
  size_t nfinished = 0;
  size_t done = 0;
  size_t dropped = 0;
  while (dropped < c->out_count) {
    struct cttp_h2_out* e = &c->out[dropped];
    size_t total = e->len + e->body.len;
    if (c->sent_total < done + total) break;
    done += total;
    if (e->end && e->stream) finished[nfinished++] = e->stream;
    dropped++;
  }
  if (dropped == 0) return;

  c->sent_total -= done;
  c->out_count -= dropped;
  if (c->out_count > 0) { memmove(c->out, c->out + dropped, c->out_count * sizeof c->out[0]); }
  if (c->out_count == 0) {
    c->out_len = 0;
  } else {
    size_t shift = c->out[0].at;
    if (shift > 0) {
      memmove(c->cfg.out, c->cfg.out + shift, c->out_len - shift);
      c->out_len -= shift;
      for (size_t i = 0; i < c->out_count; i++) c->out[i].at -= shift;
    }
  }
  for (size_t i = 0; i < nfinished; i++) {
    stream_finish(c, finished[i]);
    if (finished[i]->peer_done) finished[i]->state = CTTP_H2_ST_CLOSED;
  }
  cttp_h2_conn_pump(c);
}

void cttp_h2_conn_close(struct cttp_h2_conn* c) {
  if (!c || !c->cfg.streams) return;
  for (size_t i = 0; i < c->cfg.stream_cap; i++) {
    struct cttp_h2_stream* s = &c->cfg.streams[i];
    if (s->state == CTTP_H2_ST_IDLE || s->finished) continue;
    stream_finish(c, s);
    s->state = CTTP_H2_ST_CLOSED;
  }
}

bool cttp_h2_conn_want_write(struct cttp_h2_conn const* c) {
  if (!c) return false;
  return c->out_count > 0;
}
