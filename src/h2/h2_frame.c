#include "cttp/h2.h"
#include "h2_internal.h"

enum {
  LENGTH_MAX = 0xFFFFFF
};

static uint32_t read_u24(char const* p) {
  return ((uint32_t)(unsigned char)p[0] << 16)
    | ((uint32_t)(unsigned char)p[1] << 8)
    | (uint32_t)(unsigned char)p[2];
}

static uint32_t read_u32(char const* p) {
  return ((uint32_t)(unsigned char)p[0] << 24)
    | ((uint32_t)(unsigned char)p[1] << 16)
    | ((uint32_t)(unsigned char)p[2] << 8)
    | (uint32_t)(unsigned char)p[3];
}

static bool write_u24(cttp_writer* w, uint32_t v) {
  char bytes[3] =
    {(char)(unsigned char)(v >> 16), (char)(unsigned char)(v >> 8), (char)(unsigned char)v};
  return cttp_put(w, bytes, sizeof bytes);
}

static bool write_u32(cttp_writer* w, uint32_t v) {
  char bytes[4] = {
    (char)(unsigned char)(v >> 24),
    (char)(unsigned char)(v >> 16),
    (char)(unsigned char)(v >> 8),
    (char)(unsigned char)v
  };
  return cttp_put(w, bytes, sizeof bytes);
}

static bool write_u16(cttp_writer* w, unsigned short v) {
  char bytes[2] = {(char)(unsigned char)(v >> 8), (char)(unsigned char)v};
  return cttp_put(w, bytes, sizeof bytes);
}

cttp_result cttp_h2_frame_next(
  char const* data,
  size_t len,
  uint32_t max_frame_size,
  cttp_h2_frame* out,
  size_t* used
) {
  if (!data || !out || !used) return CTTP_EINVAL;
  if (len < CTTP_H2_FRAME_HEAD) return CTTP_NEED_MORE;
  uint32_t length = read_u24(data);
  if (length > max_frame_size) return CTTP_EPROTO;
  uint32_t stream_id = read_u32(data + 5);
  if ((stream_id & 0x80000000U) != 0) return CTTP_EPROTO;
  if (len - CTTP_H2_FRAME_HEAD < length) return CTTP_NEED_MORE;
  *out = (cttp_h2_frame){
    .type = (unsigned char)data[3],
    .flags = (unsigned char)data[4],
    .stream_id = stream_id,
    .length = length,
    .payload = data + CTTP_H2_FRAME_HEAD,
    .at = 0,
  };
  *used = CTTP_H2_FRAME_HEAD + length;
  return CTTP_OK;
}

static bool write_head(cttp_writer* w, cttp_h2_frame const* f, size_t length) {
  if (!w || !f || length > LENGTH_MAX) return false;
  if ((f->stream_id & 0x80000000U) != 0) return false;
  return write_u24(w, (uint32_t)length)
    && cttp_put(w, &f->type, 1)
    && cttp_put(w, &f->flags, 1)
    && write_u32(w, f->stream_id);
}

bool cttp_h2_frame_reserve(cttp_writer* w, cttp_h2_frame* f) {
  if (!w || !f) return false;
  if (cttp_writer_space(w) < CTTP_H2_FRAME_HEAD) return false;
  f->at = w->len;
  if (!write_head(w, f, 0)) return false;
  f->payload = CTTP_NULL;
  f->length = 0;
  return true;
}

bool cttp_h2_frame_commit(cttp_writer* w, cttp_h2_frame const* f) {
  if (!w || !f || w->err != CTTP_OK) return false;
  if (f->at > w->len || w->len - f->at < CTTP_H2_FRAME_HEAD) return false;
  size_t length = w->len - f->at - CTTP_H2_FRAME_HEAD;
  if (length > LENGTH_MAX) return false;
  w->data[f->at] = (char)(unsigned char)(length >> 16);
  w->data[f->at + 1] = (char)(unsigned char)(length >> 8);
  w->data[f->at + 2] = (char)(unsigned char)length;
  return true;
}

static bool put_settings(cttp_writer* w, cttp_h2_ctl const* ctl) {
  bool const ack = (ctl->flags & CTTP_H2_FLAG_ACK) != 0;
  if (ack && ctl->setting_count > 0) return false;
  if (ctl->setting_count > LENGTH_MAX / 6) return false;
  if (ctl->setting_count > 0 && !ctl->settings) return false;
  cttp_h2_frame f = {.type = CTTP_H2_SETTINGS, .flags = ack ? CTTP_H2_FLAG_ACK : 0, .stream_id = 0};
  if (!cttp_h2_frame_reserve(w, &f)) return false;
  for (size_t i = 0; i < ctl->setting_count; i++) {
    if (!write_u16(w, ctl->settings[i].id) || !write_u32(w, ctl->settings[i].value)) {
      return false;
    }
  }
  return cttp_h2_frame_commit(w, &f);
}

static bool put_ping(cttp_writer* w, cttp_h2_ctl const* ctl) {
  if (!ctl->tag) return false;
  cttp_h2_frame f = {
    .type = CTTP_H2_PING,
    .flags = (ctl->flags & CTTP_H2_FLAG_ACK) ? CTTP_H2_FLAG_ACK : 0,
    .stream_id = 0
  };
  if (!cttp_h2_frame_reserve(w, &f)) return false;
  return cttp_put(w, ctl->tag, 8) && cttp_h2_frame_commit(w, &f);
}

static bool put_stream_value(cttp_writer* w, cttp_h2_ctl const* ctl, cttp_h2_type type) {
  cttp_h2_frame f = {.type = type, .flags = 0, .stream_id = ctl->stream_id};
  if (!cttp_h2_frame_reserve(w, &f)) return false;
  return write_u32(w, ctl->value) && cttp_h2_frame_commit(w, &f);
}

static bool put_window_update(cttp_writer* w, cttp_h2_ctl const* ctl) {
  if (ctl->value == 0 || ctl->value > 0x7FFFFFFFU) return false;
  return put_stream_value(w, ctl, CTTP_H2_WINDOW_UPDATE);
}

static bool put_rst_stream(cttp_writer* w, cttp_h2_ctl const* ctl) {
  if (ctl->stream_id == 0) return false;
  return put_stream_value(w, ctl, CTTP_H2_RST_STREAM);
}

static bool put_goaway(cttp_writer* w, cttp_h2_ctl const* ctl) {
  if ((ctl->value & 0x80000000U) != 0) return false;
  cttp_h2_frame f = {.type = CTTP_H2_GOAWAY, .flags = 0, .stream_id = 0};
  if (!cttp_h2_frame_reserve(w, &f)) return false;
  return write_u32(w, ctl->value) && write_u32(w, ctl->stream_id) && cttp_h2_frame_commit(w, &f);
}

bool cttp_h2_put_ctl(cttp_writer* w, cttp_h2_ctl const* ctl) {
  if (!w || !ctl) return false;

  switch (ctl->type) {
    case CTTP_H2_SETTINGS     : return put_settings(w, ctl);
    case CTTP_H2_PING         : return put_ping(w, ctl);
    case CTTP_H2_WINDOW_UPDATE: return put_window_update(w, ctl);
    case CTTP_H2_RST_STREAM   : return put_rst_stream(w, ctl);
    case CTTP_H2_GOAWAY       : return put_goaway(w, ctl);
    default                   : return false;
  }
}

bool cttp_h2_put_data(cttp_writer* w, uint32_t stream_id, size_t len, bool end_stream) {
  if (!w || len > LENGTH_MAX) return false;
  cttp_h2_frame f = {
    .type = CTTP_H2_DATA,
    .flags = end_stream ? CTTP_H2_FLAG_END_STREAM : 0,
    .stream_id = stream_id
  };
  return write_head(w, &f, len);
}
