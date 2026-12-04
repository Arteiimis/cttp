#include <string.h>

#include "cttp/cttp_h2.h"
#include "cttp_h2_internal.h"

/* The connection: settings exchange, stream slots, flow control on both levels,
   and an output queue that holds frame heads in one buffer while DATA payloads
   stay views into the caller's memory. Nothing here allocates or touches a
   socket: every byte comes from the single block the caller passed in cfg.mem. */

static char const PREFACE[] = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";
enum {
  PREFACE_LEN = sizeof PREFACE - 1,
  FRAME_SIZE_MIN = 16384,
  FRAME_SIZE_MAX = 0xFFFFFF,
  WINDOW_MAX = 0x7FFFFFFF,
  OUT_SLOTS = 16,
  OUT_MIN = 512
};

/* One queued output frame: bytes inside the connection's out buffer, plus the
   borrowed payload of a DATA frame and the bookkeeping that ends a stream once
   it is on the wire. */
typedef struct h2_out {
  size_t at;
  size_t len;
  cttp_str body;
  cttp_h2_stream* stream;
  bool end;
} h2_out;

/* One exchange. The server owns the stream array through cttp_h2_init and maps
   a slot to its own stream object, so this struct never mentions the server. */
struct cttp_h2_stream {
  cttp_req req;
  cttp_str send_body;    /* borrowed until the last DATA frame is on the wire */
  size_t send_pos;
  cttp_source src;       /* a pulled body; wins over send_body when read is set */
  uint64_t src_sent;
  uint64_t src_declared; /* CTTP_LEN_NONE when the caller declared nothing */
  bool src_done;
  size_t slot;
  uint32_t id;
  int64_t send_window;
  int64_t recv_window;
  uint64_t body_left; /* remaining Content-Length bytes, UINT64_MAX when unknown */
  uint64_t body_received;
  size_t arena_used;
  uint32_t recv_unacked;
  unsigned char state;
  bool responded;
  bool finished;
  bool reset;
  bool peer_done; /* the peer sent END_STREAM; the slot frees once ours is out */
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
  return (n + 7u) & ~(size_t)7u;
}

/* Same defaults in both the sizing call and the init call, so mem_size always
   matches what init slices. */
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

static size_t measure(cttp_h2_config const* cfg) {
  size_t need = align8(sizeof(cttp_h2_stream) * cfg->stream_cap);
  need += align8(sizeof(cttp_header) * cfg->field_cap * cfg->stream_cap);
  need += align8(cfg->arena_cap * cfg->stream_cap);
  need += align8(cfg->table_cap);
  need += align8(cfg->out_cap);
  need += align8(cfg->block_cap);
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

/* --------------------------------------------------------------- out queue */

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

/* ------------------------------------------------------------------ streams */

static cttp_h2_stream* stream_find(cttp_h2_conn* c, uint32_t id) {
  for (size_t i = 0; i < c->stream_cap; i++) {
    cttp_h2_stream* s = &c->streams[i];
    if (s->id == id && s->state != CTTP_H2_ST_IDLE) return s;
  }
  return CTTP_NULL;
}

static cttp_header* stream_fields(cttp_h2_conn* c, cttp_h2_stream* s) {
  return c->fields + s->slot * c->field_cap;
}

static char* stream_arena(cttp_h2_conn* c, cttp_h2_stream* s) {
  return c->arena + s->slot * c->arena_cap;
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

static void stream_close(cttp_h2_conn* c, cttp_h2_stream* s) {
  stream_finish(c, s);
  /* Frames already committed for this stream may still be in the queue. Drop
     their back pointer so a closed (or reused) slot never sees on_finish again. */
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
  s->peer_done = false;
  s->send_body = CTTP_NIL;
  s->send_pos = 0;
  s->src = (cttp_source){};
  s->src_done = false;
}

/* ------------------------------------------------------------- flow control */

static bool flow_in(cttp_h2_conn* c, cttp_h2_stream* s, size_t bytes) {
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

/* -------------------------------------------------------------- sending out */

/* A pulled body: one DATA frame per read, copied into the out buffer because a
   frame head has to be written in front of it. The read only happens while there
   is room, so the source is never asked for bytes that cannot be sent. */
static bool pump_source(cttp_h2_conn* c, cttp_h2_stream* s) {
  for (;;) {
    if (!s->src.read || s->src_done) return true;
    int64_t window = s->send_window < c->send_window ? s->send_window : c->send_window;
    if (window <= 0) return true;
    if (c->out_count == OUT_SLOTS) return true;
    size_t room = c->out_cap - c->out_len;
    if (room <= CTTP_H2_FRAME_HEAD) return true;

    size_t cap = room - CTTP_H2_FRAME_HEAD;
    if (cap > (size_t)window) cap = (size_t)window;
    if (cap > c->peer_max_frame) cap = c->peer_max_frame;
    if (cap == 0) return true;

    size_t start = c->out_len;
    char* dst = c->out + start + CTTP_H2_FRAME_HEAD;
    size_t n = s->src.read(s->src.ctx, dst, cap);
    if (n > cap) n = cap;
    s->src_sent += n;

    cttp_writer w = out_writer(c);
    bool end = n == 0;
    if (!cttp_h2_put_data(&w, s->id, n, end)) return false;
    if (!out_commit(c, start, CTTP_H2_FRAME_HEAD + n, s, CTTP_NIL, end)) return false;
    s->send_window -= (int64_t)n;
    c->send_window -= (int64_t)n;
    if (end) {
      s->src_done = true;
      s->state = CTTP_H2_ST_HALF_LOCAL;
      /* A declared total the source did not produce would leave the peer waiting
         for bytes that never come; reset instead. */
      if (s->src_declared != CTTP_LEN_NONE && s->src_sent != s->src_declared) {
        (void)queue_rst(c, s->id, CTTP_H2_INTERNAL_ERROR);
      }
      return true;
    }
    if (n == 0) return true;
  }
}

static void pump_stream(cttp_h2_conn* c, cttp_h2_stream* s) {
  if (!s->responded || s->state == CTTP_H2_ST_CLOSED) return;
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
    bool end = s->send_pos + take == s->send_body.len;
    if (!cttp_h2_put_data(&w, s->id, take, end)) return;
    cttp_str body = {.data = s->send_body.data + s->send_pos, .len = take};
    if (!out_commit(c, start, cttp_writer_len(&w), s, body, end)) return;
    s->send_pos += take;
    s->send_window -= (int64_t)take;
    c->send_window -= (int64_t)take;
    if (end) {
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

/* ---------------------------------------------------------------- responses */

static bool is_lower_field_name(cttp_str name) {
  if (!cttp_is_token(name)) return false;
  for (size_t i = 0; i < name.len; i++) {
    char ch = name.data[i];
    if (ch >= 'A' && ch <= 'Z') return false;
  }
  return true;
}

/* RFC 9113 8.2.1 wants lowercase field names, and a handler should not have to
   know which protocol it is answering: lower a name that needs it instead of
   refusing the reply. */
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

/* Writes one HEADERS frame into `w`, which the caller has already positioned at
   c->out + c->out_len. The END_STREAM bit is decided here, so both reply paths
   agree on it. */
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
  if (h->content_type.len > 0) {
    if (!h2_encode_field(w, CTTP_LIT("content-type"), h->content_type)) return false;
  }
  if (!bodyless && declared != CTTP_LEN_NONE) {
    char number[24];
    cttp_str len = u64_str(number, sizeof number, declared);
    if (len.len == 0) return false;
    if (!h2_encode_field(w, CTTP_LIT("content-length"), len)) return false;
  }
  for (size_t i = 0; i < h->field_count; i++) {
    if (!put_field_lowered(w, h->fields[i].name, h->fields[i].value)) return false;
  }
  if (end_stream) w->data[f.at + 4] |= (char)CTTP_H2_FLAG_END_STREAM;
  return cttp_h2_frame_commit(w, &f);
}

bool cttp_h2_reply(cttp_h2_conn* c, cttp_h2_stream* s, cttp_reply const* r) {
  if (!c || !s || !r || s->responded || s->reset) return false;
  if (s->state != CTTP_H2_ST_OPEN && s->state != CTTP_H2_ST_HALF_REMOTE) return false;
  if (r->head.field_count > 0 && !r->head.fields) return false;
  if (r->head.status < 100 || r->head.status > 599) return false;
  if (c->out_count == OUT_SLOTS) return false;

  bool bodyless = !cttp_status_body(r->head.status) || s->req.method == CTTP_M_HEAD;
  bool streaming = r->source.read != CTTP_NULL && !bodyless;

  /* One-shot bodies fill the length from the body when the caller left it open;
     a source declares what it will produce, or nothing. */
  uint64_t declared = r->head.len;
  if (streaming) {
    if (declared == 0) declared = CTTP_LEN_NONE;
  } else if (declared == 0 || declared == CTTP_LEN_NONE) {
    declared = r->body.len;
  }

  bool copy = !streaming && (r->flags & CTTP_R_COPY) != 0 && !bodyless;
  if (copy && r->body.len > 0 && !r->body.data) return false;

  if (copy) {
    int64_t window = s->send_window < c->send_window ? s->send_window : c->send_window;
    if (window <= 0 || (uint64_t)r->body.len > (uint64_t)window) return false;
    if (r->body.len > (size_t)c->peer_max_frame) return false;
  }

  bool end = !streaming && (r->body.len == 0 || bodyless);
  cttp_writer w = out_writer(c);
  size_t start = c->out_len;
  if (!put_reply_head(&w, s, &r->head, declared, bodyless, end)) return false;

  if (copy && r->body.len > 0) {
    /* Head and payload stay contiguous in `out`, so the copy needs no extra
       slice: pending() hands out one run of bytes. */
    if (!cttp_h2_put_data(&w, s->id, r->body.len, true)) return false;
    if (!cttp_put(&w, r->body.data, r->body.len)) return false;
    if (!out_commit(c, start, cttp_writer_len(&w), s, CTTP_NIL, true)) return false;
    s->send_window -= (int64_t)r->body.len;
    c->send_window -= (int64_t)r->body.len;
    s->state = CTTP_H2_ST_HALF_LOCAL;
  } else if (end) {
    if (!out_commit(c, start, cttp_writer_len(&w), s, CTTP_NIL, true)) return false;
    s->state = CTTP_H2_ST_HALF_LOCAL;
  } else if (streaming) {
    if (!out_commit(c, start, cttp_writer_len(&w), s, CTTP_NIL, false)) return false;
    s->src = r->source;
    s->src_done = false;
    s->src_sent = 0;
    s->src_declared = declared;
  } else {
    if (!out_commit(c, start, cttp_writer_len(&w), s, CTTP_NIL, false)) return false;
    s->send_body = r->body;
    s->send_pos = 0;
  }

  s->responded = true;
  pump_stream(c, s);
  return true;
}

/* Bytes a copied reply can use: one run of the output buffer, and only while a
   slot is free. */
size_t cttp_h2_space(cttp_h2_conn const* c) {
  if (!c || !c->out || c->out_count >= OUT_SLOTS) return 0;
  return c->out_cap - c->out_len;
}

/* ------------------------------------------------------------ receive paths */

static cttp_result finish_head(cttp_h2_conn* c, cttp_h2_stream* s, cttp_str block, bool end_stream);

static cttp_result handle_settings(cttp_h2_conn* c, cttp_h2_frame const* f) {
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
        for (size_t k = 0; k < c->stream_cap; k++) {
          cttp_h2_stream* s = &c->streams[k];
          if (s->state == CTTP_H2_ST_IDLE || s->state == CTTP_H2_ST_CLOSED) continue;
          s->send_window += delta;
        }
        c->peer_initial_window = (int64_t)value;
        break;
      }
      case CTTP_H2_SET_MAX_FRAME_SIZE:
        if (value < (uint32_t)FRAME_SIZE_MIN || value > (uint32_t)FRAME_SIZE_MAX) {
          return CTTP_EPROTO;
        }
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

static cttp_result handle_ping(cttp_h2_conn* c, cttp_h2_frame const* f) {
  if (f->stream_id != 0 || f->length != 8) return CTTP_EPROTO;
  if ((f->flags & CTTP_H2_FLAG_ACK) != 0) return CTTP_OK;
  if (!queue_ping_ack(c, f->payload)) return CTTP_EOVERFLOW;
  return CTTP_OK;
}

static cttp_result handle_window_update(cttp_h2_conn* c, cttp_h2_frame const* f) {
  if (f->length != 4) return CTTP_EPROTO;
  uint32_t increment = read_u32(f->payload) & 0x7FFFFFFFu;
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

static cttp_result handle_headers(cttp_h2_conn* c, cttp_h2_frame const* f) {
  if (f->stream_id == 0 || (f->stream_id & 1u) == 0) return CTTP_EPROTO;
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
    if (len > c->block_cap) return CTTP_EOVERFLOW;
    memcpy(c->block, payload, len);
    c->block_stream = f->stream_id;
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
  bool end_stream = (f->flags & CTTP_H2_FLAG_END_STREAM) != 0;
  return finish_head(c, s, (cttp_str){.data = c->block, .len = c->block_len}, end_stream);
}

/* The one answer a stream gets when the handler did not produce one. */
static void reply_500(cttp_h2_conn* c, cttp_h2_stream* s) {
  cttp_reply r = {
    .head =
      {
        .status = 500,
        .content_type = CTTP_LIT("text/plain"),
        .len = 12,
      },
    .body = CTTP_LIT("no response\n"),
    .flags = CTTP_R_COPY,
  };
  (void)cttp_h2_reply(c, s, &r);
}

static cttp_result handle_data(cttp_h2_conn* c, cttp_h2_frame const* f) {
  if (f->stream_id == 0) return CTTP_EPROTO;
  cttp_h2_stream* s = stream_find(c, f->stream_id);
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

  if ((f->flags & CTTP_H2_FLAG_END_STREAM) != 0) {
    if (s->req.body.kind == CTTP_BODY_LENGTH && s->body_left != 0) return CTTP_EPROTO;
    if (!s->responded) {
      if (c->cfg.handler.on_body) {
        c->cfg.handler.on_body(c->cfg.handler.user, s, CTTP_NIL, true);
      }
      if (!s->responded) reply_500(c, s);
    }
    s->peer_done = true;
    /* The slot only frees once our own END_STREAM is on the wire, so a response
       queued here keeps the stream alive until cttp_h2_sent sees it. */
    if (s->finished) s->state = CTTP_H2_ST_CLOSED;
    else if (s->state == CTTP_H2_ST_OPEN) s->state = CTTP_H2_ST_HALF_REMOTE;
  }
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
  if (r != CTTP_OK) {
    /* A header block that cannot be decoded desyncs the whole connection. */
    return r == CTTP_ELIMIT ? CTTP_EOVERFLOW : r;
  }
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

/* ------------------------------------------------------------------- driver */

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
    case CTTP_H2_PUSH_PROMISE : return CTTP_EPROTO; /* we never enable push */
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

  /* The block may be reused across connections: every stream must start idle. */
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

  /* Collect what finished first: on_finish may queue another response, and the
     queue must not move under it. */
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
