#include <string.h>

#include "cttp/h2.h"
#include "h2_internal.h"

static char const PREFACE[] = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";
enum {
  PREFACE_LEN = sizeof PREFACE - 1,
  FRAME_SIZE_MIN = 16384,
  FRAME_SIZE_MAX = 0xFFFFFF,
  WINDOW_MAX = 0x7FFFFFFF,
  OUT_SLOTS = 16,
  OUT_MIN = 512
};

typedef struct h2_out {
  size_t at;
  size_t len;
  cttp_str body;
  cttp_h2_stream* stream;
  bool end;
} h2_out;

struct cttp_h2_stream {
  cttp_req req;
  cttp_str send_body;
  size_t send_pos;
  cttp_source src;
  uint64_t src_sent;
  uint64_t src_declared;
  bool src_done;
  bool src_waiting;
  size_t slot;
  uint32_t id;
  int64_t send_window;
  int64_t recv_window;
  uint64_t body_left;
  uint64_t body_received;
  size_t arena_used;
  uint32_t recv_unacked;
  unsigned char state;
  bool responded;
  bool finished;
  bool reset;
  bool closing;
  bool peer_done;
};

struct cttp_h2_conn {
  cttp_h2_config cfg;
  cttp_h2_hpack hpack;
  cttp_h2_stream* streams;
  cttp_header* fields;
  char* arena;
  char* table;
  char* out;
  char* block;
  size_t stream_cap;
  size_t field_cap;
  size_t arena_cap;
  size_t out_cap;
  size_t block_cap;
  h2_out outq[OUT_SLOTS];
  size_t out_count;
  size_t out_len;
  size_t sent_total;
  size_t preface_seen;
  size_t block_len;
  uint32_t block_stream;
  bool block_end_stream;
  uint32_t last_stream_id;
  uint32_t peer_max_frame;
  int64_t peer_initial_window;
  int64_t recv_window;
  int64_t send_window;
  int64_t conn_unacked;
  bool preface_done;
  bool first_frame;
  bool goaway;
};

static size_t align8(size_t n) {
  return (n + 7U) & ~(size_t)7U;
}

static void normalize(cttp_h2_config* cfg) {
  if (cfg->stream_cap == 0) cfg->stream_cap = CTTP_H2_STREAMS_DEFAULT;
  if (cfg->field_cap == 0) cfg->field_cap = CTTP_H2_HEADERS_DEFAULT;
  if (cfg->arena_cap == 0) cfg->arena_cap = CTTP_H2_ARENA_DEFAULT;
  if (cfg->table_cap == 0) cfg->table_cap = CTTP_H2_TABLE_DEFAULT;
  if (cfg->out_cap == 0) cfg->out_cap = CTTP_H2_OUT_CAP_DEFAULT;
  if (cfg->block_cap == 0) cfg->block_cap = cfg->arena_cap;
  if (cfg->max_body == 0) cfg->max_body = 65536;
  if (cfg->initial_window == 0) cfg->initial_window = 65535;
}

static size_t grow(size_t total, size_t count, size_t size) {
  if (size != 0 && count > (SIZE_MAX - 8) / size) return SIZE_MAX;
  size_t padded = align8(count * size);
  if (total > SIZE_MAX - padded) return SIZE_MAX;
  return total + padded;
}

static size_t mul(size_t a, size_t b) {
  if (b != 0 && a > SIZE_MAX / b) return SIZE_MAX;
  return a * b;
}

static size_t measure(cttp_h2_config const* cfg) {
  size_t need = grow(0, cfg->stream_cap, sizeof(cttp_h2_stream));
  need = grow(need, mul(cfg->field_cap, cfg->stream_cap), sizeof(cttp_header));
  need = grow(need, mul(cfg->arena_cap, cfg->stream_cap), 1);
  need = grow(need, cfg->table_cap, 1);
  need = grow(need, cfg->out_cap, 1);
  need = grow(need, cfg->block_cap, 1);
  return need;
}

size_t cttp_h2_size(void) {
  return sizeof(cttp_h2_conn);
}

size_t cttp_h2_mem_size(cttp_h2_config const* cfg) {
  if (!cfg) return 0;
  cttp_h2_config norm = *cfg;
  normalize(&norm);
  return measure(&norm);
}

static uint32_t read_u32(char const* p) {
  return ((uint32_t)(unsigned char)p[0] << 24)
    | ((uint32_t)(unsigned char)p[1] << 16)
    | ((uint32_t)(unsigned char)p[2] << 8)
    | (uint32_t)(unsigned char)p[3];
}

size_t cttp_h2_preface(char const* data, size_t len) {
  if (!data) return 0;
  size_t n = len < PREFACE_LEN ? len : PREFACE_LEN;
  for (size_t i = 0; i < n; i++) {
    if (data[i] != PREFACE[i]) return i;
  }
  return n;
}

static cttp_writer out_writer(cttp_h2_conn* c) {
  cttp_writer w;
  cttp_writer_init(&w, c->out + c->out_len, c->out_cap - c->out_len);
  return w;
}

static bool
out_commit(cttp_h2_conn* c, size_t start, size_t len, cttp_h2_stream* s, cttp_str body, bool end) {
  if (len == 0 || c->out_count == OUT_SLOTS) return false;
  c->outq[c->out_count++] =
    (h2_out){.at = start, .len = len, .body = body, .stream = s, .end = end};
  c->out_len = start + len;
  return true;
}

static bool queue_ctl(cttp_h2_conn* c, cttp_h2_ctl const* ctl) {
  cttp_writer w = out_writer(c);
  size_t start = c->out_len;
  if (!cttp_h2_put_ctl(&w, ctl)) return false;
  return out_commit(c, start, cttp_writer_len(&w), CTTP_NULL, CTTP_NIL, false);
}

static bool queue_settings_ack(cttp_h2_conn* c) {
  return queue_ctl(c, &(cttp_h2_ctl){.type = CTTP_H2_SETTINGS, .flags = CTTP_H2_FLAG_ACK});
}

static bool queue_ping_ack(cttp_h2_conn* c, char const* tag) {
  return queue_ctl(c, &(cttp_h2_ctl){.type = CTTP_H2_PING, .flags = CTTP_H2_FLAG_ACK, .tag = tag});
}

static bool queue_window_update(cttp_h2_conn* c, uint32_t stream_id, uint32_t increment) {
  return queue_ctl(
    c,
    &(cttp_h2_ctl){.type = CTTP_H2_WINDOW_UPDATE, .stream_id = stream_id, .value = increment}
  );
}

static bool queue_rst(cttp_h2_conn* c, uint32_t stream_id, unsigned error) {
  return queue_ctl(
    c,
    &(cttp_h2_ctl){.type = CTTP_H2_RST_STREAM, .stream_id = stream_id, .value = error}
  );
}

static bool queue_goaway(cttp_h2_conn* c, unsigned error) {
  bool ok = queue_ctl(
    c,
    &(cttp_h2_ctl){.type = CTTP_H2_GOAWAY, .stream_id = error, .value = c->last_stream_id}
  );
  if (ok) c->goaway = true;
  return ok;
}

static cttp_h2_stream* stream_find(cttp_h2_conn* c, uint32_t id) {
  for (size_t i = 0; i < c->stream_cap; i++) {
    cttp_h2_stream* s = &c->streams[i];
    if (s->id == id && s->state != CTTP_H2_ST_IDLE) return s;
  }
  return CTTP_NULL;
}

static cttp_header* stream_fields(cttp_h2_conn* c, cttp_h2_stream* s) {
  return c->fields + (s->slot * c->field_cap);
}

static char* stream_arena(cttp_h2_conn* c, cttp_h2_stream* s) {
  return c->arena + (s->slot * c->arena_cap);
}

static cttp_h2_stream* stream_open(cttp_h2_conn* c, uint32_t id) {
  for (size_t i = 0; i < c->stream_cap; i++) {
    cttp_h2_stream* s = &c->streams[i];
    if (s->state != CTTP_H2_ST_IDLE && s->state != CTTP_H2_ST_CLOSED) continue;
    *s = (cttp_h2_stream){
      .slot = i,
      .id = id,
      .state = CTTP_H2_ST_OPEN,
      .send_window = c->peer_initial_window,
      .recv_window = (int64_t)c->cfg.initial_window,
      .body_left = UINT64_MAX,
    };
    s->req.fields = stream_fields(c, s);
    s->req.field_cap = c->field_cap;
    return s;
  }
  return CTTP_NULL;
}

static void stream_finish(cttp_h2_conn* c, cttp_h2_stream* s) {
  if (s->finished) return;
  s->finished = true;
  if (c->cfg.handler.on_finish) c->cfg.handler.on_finish(c->cfg.handler.user, s);
}

static bool stream_queued(cttp_h2_conn const* c, cttp_h2_stream const* s) {
  for (size_t i = 0; i < c->out_count; i++) {
    if (c->outq[i].stream == s) return true;
  }
  return false;
}

static void stream_close(cttp_h2_conn* c, cttp_h2_stream* s) {
  if (stream_queued(c, s)) {
    s->closing = true;
    s->reset = true;
    s->responded = false;
    s->src = (cttp_source){};
    s->src_done = true;
    s->src_waiting = false;
    return;
  }
  stream_finish(c, s);
  for (size_t i = 0; i < c->out_count; i++) {
    if (c->outq[i].stream == s) {
      c->outq[i].stream = CTTP_NULL;
      c->outq[i].end = false;
    }
  }
  s->state = CTTP_H2_ST_CLOSED;
  s->id = 0;
  s->responded = false;
  s->reset = false;
  s->closing = false;
  s->peer_done = false;
  s->send_body = CTTP_NIL;
  s->send_pos = 0;
  s->src = (cttp_source){};
  s->src_done = false;
  s->src_waiting = false;
}

static bool flow_in(cttp_h2_conn* c, cttp_h2_stream* s, size_t bytes) {
  int64_t amount = (int64_t)bytes;
  if (amount > c->recv_window || amount > s->recv_window) return false;
  c->recv_window -= amount;
  s->recv_window -= amount;
  c->conn_unacked += amount;
  s->recv_unacked += (uint32_t)bytes;
  return true;
}

static void flow_release(cttp_h2_conn* c, cttp_h2_stream* s) {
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

enum read {
  READ_WAIT,
  READ_RST,
  READ_FAIL,
  READ_OK
};

static enum read source_read(cttp_h2_conn* c, cttp_h2_stream* s, size_t cap, size_t* n, bool* end) {
  char* dst = c->out + c->out_len + CTTP_H2_FRAME_HEAD;
  cttp_result r = s->src.read(s->src.ctx, dst, cap, n);
  if (r == CTTP_NEED_MORE || (r == CTTP_OK && *n == 0)) {
    s->src_waiting = true;
    return READ_WAIT;
  }
  if (r != CTTP_OK && r != CTTP_EDONE) {
    s->src_done = true;
    s->src_waiting = false;
    (void)queue_rst(c, s->id, CTTP_H2_INTERNAL_ERROR);
    return READ_RST;
  }
  if (*n > cap || (r == CTTP_EDONE && *n != 0)) return READ_FAIL;
  s->src_waiting = false;
  s->src_sent += *n;
  *end = r == CTTP_EDONE;
  return READ_OK;
}

static size_t source_cap(cttp_h2_conn const* c, cttp_h2_stream const* s) {
  int64_t window = s->send_window < c->send_window ? s->send_window : c->send_window;
  if (window <= 0) return 0;
  size_t room = c->out_cap - c->out_len;
  if (room <= CTTP_H2_FRAME_HEAD) return 0;
  size_t cap = room - CTTP_H2_FRAME_HEAD;
  if (cap > (size_t)window) cap = (size_t)window;
  if (cap > c->peer_max_frame) cap = c->peer_max_frame;
  return cap;
}

static bool source_frame(cttp_h2_conn* c, cttp_h2_stream* s, size_t n, size_t start, bool end) {
  cttp_writer w = out_writer(c);
  if (!cttp_h2_put_data(&w, s->id, n, end)) return false;
  if (!out_commit(c, start, CTTP_H2_FRAME_HEAD + n, s, CTTP_NIL, end)) return false;
  s->send_window -= (int64_t)n;
  c->send_window -= (int64_t)n;
  return true;
}

static bool pump_source(cttp_h2_conn* c, cttp_h2_stream* s) {
  for (;;) {
    if (!s->src.read || s->src_done) return true;
    if (c->out_count == OUT_SLOTS) return true;
    size_t const cap = source_cap(c, s);
    if (cap == 0) return true;

    size_t const start = c->out_len;
    size_t n = 0;
    bool end = false;
    enum read read = source_read(c, s, cap, &n, &end);
    if (read == READ_FAIL) return false;
    if (read != READ_OK) return true;

    if (!source_frame(c, s, n, start, end)) return false;
    if (!end) continue;

    s->src_done = true;
    s->state = CTTP_H2_ST_HALF_LOCAL;
    if (s->src_declared != CTTP_LEN_NONE && s->src_sent != s->src_declared) {
      (void)queue_rst(c, s->id, CTTP_H2_INTERNAL_ERROR);
    }
    return true;
  }
}

static void pump_stream(cttp_h2_conn* c, cttp_h2_stream* s) {
  if (!s->responded || s->closing || s->state == CTTP_H2_ST_CLOSED) return;
  if (s->state == CTTP_H2_ST_HALF_LOCAL) return;

  while (s->send_pos < s->send_body.len) {
    size_t left = s->send_body.len - s->send_pos;
    int64_t window = s->send_window < c->send_window ? s->send_window : c->send_window;
    if (window <= 0) return;
    size_t take = left;
    if (take > (size_t)window) take = (size_t)window;
    if (take > (size_t)c->peer_max_frame) take = c->peer_max_frame;
    if (c->out_count == OUT_SLOTS) return;
    cttp_writer w = out_writer(c);
    if (cttp_writer_space(&w) < CTTP_H2_FRAME_HEAD) return;
    size_t start = c->out_len;
    bool last = s->send_pos + take == s->send_body.len;
    if (!cttp_h2_put_data(&w, s->id, take, last)) return;
    cttp_str body = {.data = s->send_body.data + s->send_pos, .len = take};
    if (!out_commit(c, start, cttp_writer_len(&w), s, body, last)) return;
    s->send_pos += take;
    s->send_window -= (int64_t)take;
    c->send_window -= (int64_t)take;
    if (last) {
      s->state = CTTP_H2_ST_HALF_LOCAL;
      return;
    }
  }

  if (s->src.read) (void)pump_source(c, s);
}

void cttp_h2_pump(cttp_h2_conn* c) {
  if (!c || !c->streams) return;
  for (size_t i = 0; i < c->stream_cap; i++) pump_stream(c, &c->streams[i]);
}

static bool is_lower_field_name(cttp_str name) {
  if (!cttp_is_token(name)) return false;
  for (size_t i = 0; i < name.len; i++) {
    char ch = name.data[i];
    if (ch >= 'A' && ch <= 'Z') return false;
  }
  return true;
}

enum {
  LOWER_CAP = 128
};

static bool put_field_lowered(cttp_writer* w, cttp_str name, cttp_str value) {
  if (!cttp_is_token(name)) return false;
  if (is_lower_field_name(name)) return h2_encode_field(w, name, value);
  if (name.len > LOWER_CAP) return false;
  char lower[LOWER_CAP];
  for (size_t i = 0; i < name.len; i++) lower[i] = (char)cttp_lower((unsigned char)name.data[i]);
  return h2_encode_field(w, (cttp_str){.data = lower, .len = name.len}, value);
}

static cttp_str u64_str(char* scratch, size_t cap, uint64_t value) {
  cttp_writer w;
  cttp_writer_init(&w, scratch, cap);
  if (!cttp_put_u64(&w, value)) return CTTP_NIL;
  return (cttp_str){.data = scratch, .len = cttp_writer_len(&w)};
}

static bool put_reply_head(
  cttp_writer* w,
  cttp_h2_stream* s,
  cttp_head const* h,
  uint64_t declared,
  bool bodyless,
  bool end_stream
) {
  cttp_h2_frame f =
    {.type = CTTP_H2_HEADERS, .flags = CTTP_H2_FLAG_END_HEADERS, .stream_id = s->id};
  if (!cttp_h2_frame_reserve(w, &f)) return false;
  if (!h2_encode_status(w, h->status)) return false;
  if ((h->content_type.len > 0) && (!h2_encode_field(w, CTTP_LIT("content-type"), h->content_type)))
    return false;

  if (!bodyless && declared != CTTP_LEN_NONE) {
    char number[24];
    cttp_str len = u64_str(number, sizeof number, declared);
    if (len.len == 0) return false;
    if (!h2_encode_field(w, CTTP_LIT("content-length"), len)) return false;
  }
  for (size_t i = 0; i < h->field_count; i++) {
    if (!put_field_lowered(w, h->fields[i].name, h->fields[i].value)) return false;
  }
  if (end_stream) {
    unsigned char const flags =
      (unsigned char)((unsigned char)w->data[f.at + 4] | (unsigned char)CTTP_H2_FLAG_END_STREAM);
    w->data[f.at + 4] = (char)flags;
  }
  return cttp_h2_frame_commit(w, &f);
}

struct h2_shape {
  uint64_t declared;
  bool bodyless;
  bool streaming;
  bool copy;
  bool end;
};

static bool
h2_reply_shape(cttp_h2_conn* c, cttp_h2_stream* s, cttp_message const* r, struct h2_shape* sh) {
  if (r->head.field_count > 0 && !r->head.fields) return false;
  if (r->head.status < 100 || r->head.status > 599) return false;
  if (c->out_count == OUT_SLOTS) return false;

  sh->bodyless = !cttp_status_body(r->head.status) || s->req.method == CTTP_M_HEAD;
  sh->streaming = r->source.read != CTTP_NULL && !sh->bodyless;

  sh->declared = r->head.len;
  if (sh->streaming) {
    if (sh->declared == 0) sh->declared = CTTP_LEN_NONE;
  } else if (sh->declared == 0 || sh->declared == CTTP_LEN_NONE) {
    sh->declared = r->body.len;
  }
  bool stated = sh->declared != 0 && sh->declared != CTTP_LEN_NONE;
  if (stated && !sh->streaming && !sh->bodyless && sh->declared != r->body.len) return false;

  sh->copy = !sh->streaming && (r->flags & CTTP_M_COPY) != 0 && !sh->bodyless;
  if (sh->copy && r->body.len > 0 && !r->body.data) return false;
  sh->end = !sh->streaming && (r->body.len == 0 || sh->bodyless);

  if (!sh->copy) return true;
  int64_t window = s->send_window < c->send_window ? s->send_window : c->send_window;
  if (window <= 0 || (uint64_t)r->body.len > (uint64_t)window) return false;
  return r->body.len <= (size_t)c->peer_max_frame;
}

static bool reply_commit(
  cttp_h2_conn* c,
  cttp_h2_stream* s,
  cttp_message const* r,
  struct h2_shape const* sh,
  cttp_writer* w,
  size_t start
) {
  size_t const len = cttp_writer_len(w);
  if (sh->copy && r->body.len > 0) {
    if (!cttp_h2_put_data(w, s->id, r->body.len, true)) return false;
    if (!cttp_put(w, r->body.data, r->body.len)) return false;
    if (!out_commit(c, start, cttp_writer_len(w), s, CTTP_NIL, true)) return false;
    s->send_window -= (int64_t)r->body.len;
    c->send_window -= (int64_t)r->body.len;
    s->state = CTTP_H2_ST_HALF_LOCAL;
    return true;
  }
  if (sh->end) {
    if (!out_commit(c, start, len, s, CTTP_NIL, true)) return false;
    s->state = CTTP_H2_ST_HALF_LOCAL;
    return true;
  }
  if (!out_commit(c, start, len, s, CTTP_NIL, false)) return false;
  if (sh->streaming) {
    s->src = r->source;
    s->src_done = false;
    s->src_waiting = false;
    s->src_sent = 0;
    s->src_declared = sh->declared;
    return true;
  }
  s->send_body = r->body;
  s->send_pos = 0;
  return true;
}

bool cttp_h2_reply(cttp_h2_conn* c, cttp_h2_stream* s, cttp_message const* r) {
  if (!c || !s || !r || s->responded || s->reset || s->closing) return false;
  if (s->state != CTTP_H2_ST_OPEN && s->state != CTTP_H2_ST_HALF_REMOTE) return false;

  struct h2_shape sh = {};
  if (!h2_reply_shape(c, s, r, &sh)) return false;

  cttp_writer w = out_writer(c);
  size_t const start = c->out_len;
  if (!put_reply_head(&w, s, &r->head, sh.declared, sh.bodyless, sh.end)) return false;
  if (!reply_commit(c, s, r, &sh, &w, start)) return false;

  s->responded = true;
  pump_stream(c, s);
  return true;
}

size_t cttp_h2_space(cttp_h2_conn const* c) {
  if (!c || !c->out || c->out_count >= OUT_SLOTS) return 0;
  return c->out_cap - c->out_len;
}

static cttp_result finish_head(cttp_h2_conn* c, cttp_h2_stream* s, cttp_str block, bool end_stream);

static cttp_result settings_window(cttp_h2_conn* c, uint32_t value) {
  if (value > (uint32_t)WINDOW_MAX) return CTTP_EPROTO;
  int64_t delta = (int64_t)value - c->peer_initial_window;
  for (size_t k = 0; k < c->stream_cap; k++) {
    cttp_h2_stream* s = &c->streams[k];
    if (s->state == CTTP_H2_ST_IDLE || s->state == CTTP_H2_ST_CLOSED) continue;
    s->send_window += delta;
  }
  c->peer_initial_window = (int64_t)value;
  return CTTP_OK;
}

static cttp_result settings_apply(cttp_h2_conn* c, unsigned short id, uint32_t value) {
  switch (id) {
    case CTTP_H2_SET_INITIAL_WINDOW_SIZE: return settings_window(c, value);
    case CTTP_H2_SET_MAX_FRAME_SIZE:
      if (value < (uint32_t)FRAME_SIZE_MIN || value > (uint32_t)FRAME_SIZE_MAX) {
        return CTTP_EPROTO;
      }
      c->peer_max_frame = value;
      return CTTP_OK;
    case CTTP_H2_SET_ENABLE_PUSH: return value > 1 ? CTTP_EPROTO : CTTP_OK;
    default                     : return CTTP_OK;
  }
}

static cttp_result handle_settings(cttp_h2_conn* c, cttp_h2_frame const* f) {
  if (f->stream_id != 0) return CTTP_EPROTO;
  if ((f->flags & CTTP_H2_FLAG_ACK) != 0) {
    if (f->length != 0) return CTTP_EPROTO;
    return CTTP_OK;
  }
  if (f->length % 6 != 0) return CTTP_EPROTO;
  for (uint32_t i = 0; i + 6 <= f->length; i += 6) {
    unsigned short id =
      (unsigned short)(((unsigned)f->payload[i] << 8) | (unsigned char)f->payload[i + 1]);
    cttp_result r = settings_apply(c, id, read_u32(f->payload + i + 2));
    if (r != CTTP_OK) return r;
  }
  if (!queue_settings_ack(c)) return CTTP_EOVERFLOW;
  return CTTP_OK;
}

static cttp_result handle_ping(cttp_h2_conn* c, cttp_h2_frame const* f) {
  if (f->stream_id != 0 || f->length != 8) return CTTP_EPROTO;
  if ((f->flags & CTTP_H2_FLAG_ACK) != 0) return CTTP_OK;
  if (!queue_ping_ack(c, f->payload)) return CTTP_EOVERFLOW;
  return CTTP_OK;
}

static cttp_result handle_window_update(cttp_h2_conn* c, cttp_h2_frame const* f) {
  if (f->length != 4) return CTTP_EPROTO;
  uint32_t increment = read_u32(f->payload) & 0x7FFFFFFFU;
  if (increment == 0) return CTTP_EPROTO;
  if (f->stream_id == 0) {
    c->send_window += (int64_t)increment;
    if (c->send_window > (int64_t)WINDOW_MAX) return CTTP_EOVERFLOW;
  } else {
    cttp_h2_stream* s = stream_find(c, f->stream_id);
    if (!s) return CTTP_OK;
    s->send_window += (int64_t)increment;
    if (s->send_window > (int64_t)WINDOW_MAX) return CTTP_EOVERFLOW;
  }
  cttp_h2_pump(c);
  return CTTP_OK;
}

static cttp_result handle_rst(cttp_h2_conn* c, cttp_h2_frame const* f) {
  if (f->stream_id == 0 || f->length != 4) return CTTP_EPROTO;
  cttp_h2_stream* s = stream_find(c, f->stream_id);
  if (s) {
    s->reset = true;
    stream_close(c, s);
  }
  return CTTP_OK;
}

static cttp_result handle_goaway(cttp_h2_conn* c, cttp_h2_frame const* f) {
  if (f->stream_id != 0 || f->length < 8) return CTTP_EPROTO;
  c->goaway = true;
  return CTTP_OK;
}

static cttp_result trim_padded(cttp_h2_frame const* f, char const** data, size_t* len) {
  *data = f->payload;
  *len = f->length;
  if ((f->flags & CTTP_H2_FLAG_PADDED) == 0) return CTTP_OK;
  if (*len < 1) return CTTP_EPROTO;
  size_t const pad = (unsigned char)(*data)[0];
  (*data)++;
  (*len)--;
  if (pad > *len) return CTTP_EPROTO;
  *len -= pad;
  return CTTP_OK;
}

static cttp_result trim_priority(cttp_h2_frame const* f, char const** data, size_t* len) {
  if ((f->flags & CTTP_H2_FLAG_PRIORITY) == 0) return CTTP_OK;
  if (*len < 5) return CTTP_EPROTO;
  *data += 5;
  *len -= 5;
  return CTTP_OK;
}

static cttp_result handle_headers(cttp_h2_conn* c, cttp_h2_frame const* f) {
  if (f->stream_id == 0 || (f->stream_id & 1U) == 0) return CTTP_EPROTO;
  cttp_h2_stream* s = stream_find(c, f->stream_id);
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
  } else if (s->req.head_len != 0) {
    if (!queue_rst(c, f->stream_id, CTTP_H2_PROTOCOL_ERROR)) return CTTP_EOVERFLOW;
    stream_close(c, s);
    return CTTP_OK;
  }

  char const* payload = CTTP_NULL;
  size_t len = 0;
  cttp_result r = trim_padded(f, &payload, &len);
  if (r != CTTP_OK) return r;
  r = trim_priority(f, &payload, &len);
  if (r != CTTP_OK) return r;
  bool end_stream = (f->flags & CTTP_H2_FLAG_END_STREAM) != 0;
  if ((f->flags & CTTP_H2_FLAG_END_HEADERS) == 0) {
    if (len > c->block_cap) return CTTP_EOVERFLOW;
    memcpy(c->block, payload, len);
    c->block_stream = f->stream_id;
    c->block_end_stream = end_stream;
    c->block_len = len;
    return CTTP_OK;
  }
  return finish_head(c, s, (cttp_str){.data = payload, .len = len}, end_stream);
}

static cttp_result handle_continuation(cttp_h2_conn* c, cttp_h2_frame const* f) {
  if (f->stream_id == 0 || c->block_stream != f->stream_id) return CTTP_EPROTO;
  cttp_h2_stream* s = stream_find(c, f->stream_id);
  if (!s) return CTTP_EPROTO;
  if (c->block_len + f->length > c->block_cap) return CTTP_EOVERFLOW;
  memcpy(c->block + c->block_len, f->payload, f->length);
  c->block_len += f->length;
  if ((f->flags & CTTP_H2_FLAG_END_HEADERS) == 0) return CTTP_OK;
  c->block_stream = 0;
  return finish_head(c, s, (cttp_str){.data = c->block, .len = c->block_len}, c->block_end_stream);
}

static void reply_500(cttp_h2_conn* c, cttp_h2_stream* s) {
  cttp_message r = {
    .head = {
      .status = 500,
      .content_type = CTTP_LIT("text/plain"),
      .len = 12,
    },
    .body = CTTP_LIT("no response\n"),
    .flags = CTTP_M_COPY,
  };
  (void)cttp_h2_reply(c, s, &r);
}

static cttp_result data_unclaimed(cttp_h2_conn* c, cttp_h2_frame const* f) {
  int64_t amount = (int64_t)f->length;
  if (amount > c->recv_window) return CTTP_EPROTO;
  c->recv_window -= amount;
  c->conn_unacked += amount;
  if (c->conn_unacked < 32768) return CTTP_OK;
  uint32_t give = (uint32_t)c->conn_unacked;
  if (!queue_window_update(c, 0, give)) return CTTP_EOVERFLOW;
  c->recv_window += (int64_t)give;
  c->conn_unacked = 0;
  return CTTP_OK;
}

static cttp_result data_end(cttp_h2_conn* c, cttp_h2_stream* s) {
  if (s->req.body.kind == CTTP_BODY_LENGTH && s->body_left != 0) return CTTP_EPROTO;
  if (!s->responded) {
    if (c->cfg.handler.on_body) { c->cfg.handler.on_body(c->cfg.handler.user, s, CTTP_NIL, true); }
    if (!s->responded) reply_500(c, s);
  }
  s->peer_done = true;
  if (s->finished) {
    s->state = CTTP_H2_ST_CLOSED;
  } else if (s->state == CTTP_H2_ST_OPEN) {
    s->state = CTTP_H2_ST_HALF_REMOTE;
  }
  return CTTP_OK;
}

static cttp_result handle_data(cttp_h2_conn* c, cttp_h2_frame const* f) {
  if (f->stream_id == 0) return CTTP_EPROTO;
  cttp_h2_stream* s = stream_find(c, f->stream_id);
  if (!s || s->closing) return data_unclaimed(c, f);
  if (s->state == CTTP_H2_ST_HALF_REMOTE || s->state == CTTP_H2_ST_CLOSED) {
    if (!queue_rst(c, f->stream_id, CTTP_H2_STREAM_CLOSED)) return CTTP_EOVERFLOW;
    stream_close(c, s);
    return CTTP_OK;
  }
  if (!flow_in(c, s, f->length)) return CTTP_EPROTO;

  char const* payload = CTTP_NULL;
  size_t len = 0;
  cttp_result r = trim_padded(f, &payload, &len);
  if (r != CTTP_OK) return r;

  if (s->req.body.kind == CTTP_BODY_LENGTH) {
    if (len > s->body_left) return CTTP_EPROTO;
    s->body_left -= len;
  }
  s->body_received += len;
  if (s->body_received > c->cfg.max_body) {
    if (!queue_rst(c, s->id, CTTP_H2_CANCEL)) return CTTP_EOVERFLOW;
    stream_close(c, s);
    return CTTP_OK;
  }
  if (!s->responded && len > 0 && c->cfg.handler.on_body) {
    c->cfg.handler.on_body(c->cfg.handler.user, s, (cttp_str){.data = payload, .len = len}, false);
  }
  flow_release(c, s);

  if ((f->flags & CTTP_H2_FLAG_END_STREAM) != 0) return data_end(c, s);
  return CTTP_OK;
}

static cttp_result
finish_head(cttp_h2_conn* c, cttp_h2_stream* s, cttp_str block, bool end_stream) {
  cttp_h2_hpack_ctx ctx = {
    .hp = &c->hpack,
    .block = block,
    .fields = stream_fields(c, s),
    .field_cap = c->field_cap,
    .field_count = 0,
    .arena = stream_arena(c, s),
    .arena_cap = c->arena_cap,
    .arena_used = 0,
  };
  cttp_result r = cttp_h2_hpack_get(&ctx);
  if (r != CTTP_OK) { return r == CTTP_ELIMIT ? CTTP_EOVERFLOW : r; }
  s->arena_used = ctx.arena_used;

  s->req.fields = stream_fields(c, s);
  s->req.field_cap = c->field_cap;
  s->req.field_count = ctx.field_count;
  s->req.head_len = block.len;
  r = cttp_req_from_fields(&s->req);
  if (r != CTTP_OK) return r;
  if (s->req.body.kind == CTTP_BODY_LENGTH && s->req.body.len > c->cfg.max_body) {
    if (!queue_rst(c, s->id, CTTP_H2_CANCEL)) return CTTP_EOVERFLOW;
    stream_close(c, s);
    return CTTP_OK;
  }
  s->body_left = s->req.body.kind == CTTP_BODY_LENGTH ? s->req.body.len : UINT64_MAX;
  s->body_received = 0;
  bool declared = s->req.body.kind == CTTP_BODY_LENGTH;
  bool body_missing = end_stream && declared && s->body_left != 0;
  if (body_missing) return CTTP_EPROTO;

  if (c->cfg.handler.on_request) c->cfg.handler.on_request(c->cfg.handler.user, s);
  if (end_stream) {
    if (!s->responded) {
      if (c->cfg.handler.on_body) {
        c->cfg.handler.on_body(c->cfg.handler.user, s, CTTP_NIL, true);
      }
      if (!s->responded) reply_500(c, s);
    }
    s->peer_done = true;
    if (s->finished) s->state = CTTP_H2_ST_CLOSED;
    else if (s->state == CTTP_H2_ST_OPEN) s->state = CTTP_H2_ST_HALF_REMOTE;
  }
  return CTTP_OK;
}

static cttp_result handle_frame(cttp_h2_conn* c, cttp_h2_frame const* f) {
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
    case CTTP_H2_PUSH_PROMISE : return CTTP_EPROTO;
    case CTTP_H2_PING         : return handle_ping(c, f);
    case CTTP_H2_GOAWAY       : return handle_goaway(c, f);
    case CTTP_H2_WINDOW_UPDATE: return handle_window_update(c, f);
    case CTTP_H2_CONTINUATION : return handle_continuation(c, f);
    default                   : return CTTP_EPROTO;
  }
}

cttp_result cttp_h2_init(cttp_h2_conn* c, cttp_h2_config const* cfg) {
  if (!c || !cfg) return CTTP_EINVAL;

  cttp_h2_config norm = *cfg;
  normalize(&norm);
  if (!norm.mem || norm.mem_size < measure(&norm)) return CTTP_EINVAL;

  *c = (cttp_h2_conn){.cfg = norm};
  char* mem = norm.mem;
  size_t off = 0;

  c->stream_cap = norm.stream_cap;
  c->field_cap = norm.field_cap;
  c->arena_cap = norm.arena_cap;
  c->out_cap = norm.out_cap;
  c->block_cap = norm.block_cap;

  c->streams = (cttp_h2_stream*)(mem + off);
  off += align8(sizeof(cttp_h2_stream) * c->stream_cap);
  c->fields = (cttp_header*)(mem + off);
  off += align8(sizeof(cttp_header) * c->field_cap * c->stream_cap);
  c->arena = mem + off;
  off += align8(c->arena_cap * c->stream_cap);
  c->table = mem + off;
  off += align8(norm.table_cap);
  c->out = mem + off;
  off += align8(c->out_cap);
  c->block = mem + off;

  memset(c->streams, 0, sizeof *c->streams * c->stream_cap);
  for (size_t i = 0; i < c->stream_cap; i++) {
    c->streams[i].slot = i;
    c->streams[i].req.fields = stream_fields(c, &c->streams[i]);
    c->streams[i].req.field_cap = c->field_cap;
  }

  c->peer_max_frame = CTTP_H2_MAX_FRAME_DEFAULT;
  c->peer_initial_window = 65535;
  c->recv_window = 65535;
  c->send_window = 65535;
  c->first_frame = true;
  cttp_h2_hpack_init(&c->hpack, c->table, norm.table_cap);

  cttp_h2_setting settings[6] = {
    {.id = CTTP_H2_SET_HEADER_TABLE_SIZE, .value = (uint32_t)norm.table_cap},
    {.id = CTTP_H2_SET_ENABLE_PUSH, .value = 0},
    {.id = CTTP_H2_SET_MAX_CONCURRENT_STREAMS, .value = (uint32_t)c->stream_cap},
    {.id = CTTP_H2_SET_INITIAL_WINDOW_SIZE, .value = norm.initial_window},
    {.id = CTTP_H2_SET_MAX_FRAME_SIZE, .value = CTTP_H2_MAX_FRAME_DEFAULT},
    {.id = CTTP_H2_SET_MAX_HEADER_LIST_SIZE, .value = (uint32_t)c->arena_cap},
  };
  cttp_h2_ctl ctl = {.type = CTTP_H2_SETTINGS, .settings = settings, .setting_count = 6};
  if (!queue_ctl(c, &ctl)) return CTTP_EINVAL;
  if (cfg->handler.on_open) cfg->handler.on_open(cfg->handler.user, c);
  return CTTP_OK;
}

cttp_result cttp_h2_feed(cttp_h2_conn* c, char const* data, size_t len, size_t* used) {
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
    cttp_h2_frame frame;
    size_t frame_len = 0;
    cttp_result r = cttp_h2_frame_next(data + at, len - at, c->peer_max_frame, &frame, &frame_len);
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
  cttp_h2_pump(c);
  *used = at;
  return CTTP_OK;
}

size_t cttp_h2_pending(cttp_h2_conn* c, cttp_str* parts, size_t cap) {
  if (!c || !parts) return 0;
  size_t count = 0;
  size_t skip = c->sent_total;
  for (size_t i = 0; i < c->out_count && count + 2 <= cap; i++) {
    h2_out const* e = &c->outq[i];
    if (skip < e->len) {
      parts[count++] = (cttp_str){.data = c->out + e->at + skip, .len = e->len - skip};
      skip = 0;
    } else {
      skip -= e->len;
    }
    if (e->body.len > 0) {
      if (skip < e->body.len) {
        parts[count++] = (cttp_str){.data = e->body.data + skip, .len = e->body.len - skip};
        skip = 0;
      } else {
        skip -= e->body.len;
      }
    }
  }
  return count;
}

void cttp_h2_sent(cttp_h2_conn* c, size_t bytes) {
  if (!c || bytes == 0) return;
  c->sent_total += bytes;

  cttp_h2_stream* finished[OUT_SLOTS];
  size_t nfinished = 0;
  size_t done = 0;
  size_t dropped = 0;
  while (dropped < c->out_count) {
    h2_out* e = &c->outq[dropped];
    size_t total = e->len + e->body.len;
    if (c->sent_total < done + total) break;
    done += total;
    if (e->end && e->stream) finished[nfinished++] = e->stream;
    dropped++;
  }
  if (dropped == 0) return;

  c->sent_total -= done;
  c->out_count -= dropped;
  if (c->out_count > 0) memmove(c->outq, c->outq + dropped, c->out_count * sizeof c->outq[0]);
  if (c->out_count == 0) {
    c->out_len = 0;
  } else {
    size_t shift = c->outq[0].at;
    if (shift > 0) {
      memmove(c->out, c->out + shift, c->out_len - shift);
      c->out_len -= shift;
      for (size_t i = 0; i < c->out_count; i++) c->outq[i].at -= shift;
    }
  }
  for (size_t i = 0; i < nfinished; i++) {
    stream_finish(c, finished[i]);
    if (finished[i]->peer_done) finished[i]->state = CTTP_H2_ST_CLOSED;
  }
  for (size_t i = 0; i < c->stream_cap; i++) {
    if (!c->streams[i].closing) continue;
    if (stream_queued(c, &c->streams[i])) continue;
    stream_close(c, &c->streams[i]);
  }
  cttp_h2_pump(c);
}

void cttp_h2_close(cttp_h2_conn* c) {
  if (!c || !c->streams) return;
  for (size_t i = 0; i < c->stream_cap; i++) {
    cttp_h2_stream* s = &c->streams[i];
    if (s->state == CTTP_H2_ST_IDLE || s->finished) continue;
    stream_finish(c, s);
    s->state = CTTP_H2_ST_CLOSED;
  }
  if (c->cfg.handler.on_close) c->cfg.handler.on_close(c->cfg.handler.user, c);
}

bool cttp_h2_want_write(cttp_h2_conn* c) {
  if (!c) return false;
  return c->out_count > 0;
}

bool cttp_h2_source_waiting(cttp_h2_conn const* c) {
  if (!c) return false;
  for (size_t i = 0; i < c->stream_cap; i++) {
    if (c->streams[i].src_waiting) return true;
  }
  return false;
}

uint32_t cttp_h2_stream_id(cttp_h2_stream const* s) {
  return s ? s->id : 0;
}

unsigned cttp_h2_stream_state(cttp_h2_stream const* s) {
  return s ? s->state : (unsigned)CTTP_H2_ST_IDLE;
}

cttp_req const* cttp_h2_stream_req(cttp_h2_stream const* s) {
  return s ? &s->req : CTTP_NULL;
}

size_t cttp_h2_stream_slot(cttp_h2_stream const* s) {
  return s ? s->slot : 0;
}
