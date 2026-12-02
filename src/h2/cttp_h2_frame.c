#include "cttp/cttp_h2.h"

/* The frame layer: a nine byte head, a 24-bit length, a 31-bit stream id, and
   one rule per frame type. Parsing copies nothing, writing goes through the
   same struct cttp_writer the rest of the library uses. */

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

static bool write_u24(struct cttp_writer* w, uint32_t v) {
  char bytes[3] =
    {(char)(unsigned char)(v >> 16), (char)(unsigned char)(v >> 8), (char)(unsigned char)v};
  return cttp_write(w, bytes, sizeof bytes);
}

static bool write_u32(struct cttp_writer* w, uint32_t v) {
  char bytes[4] =
    {(char)(unsigned char)(v >> 24),
     (char)(unsigned char)(v >> 16),
     (char)(unsigned char)(v >> 8),
     (char)(unsigned char)v};
  return cttp_write(w, bytes, sizeof bytes);
}

static bool write_u16(struct cttp_writer* w, unsigned short v) {
  char bytes[2] = {(char)(unsigned char)(v >> 8), (char)(unsigned char)v};
  return cttp_write(w, bytes, sizeof bytes);
}

enum cttp_result cttp_h2_frame_next(
  char const* data,
  size_t len,
  uint32_t max_frame_size,
  struct cttp_h2_frame* out,
  size_t* used
) {
  if (!data || !out || !used) return CTTP_EINVAL;
  if (len < CTTP_H2_FRAME_HEAD) return CTTP_NEED_MORE;
  uint32_t length = read_u24(data);
  if (length > max_frame_size) return CTTP_EPROTO;
  uint32_t stream_id = read_u32(data + 5);
  if ((stream_id & 0x80000000u) != 0) return CTTP_EPROTO;
  if (len - CTTP_H2_FRAME_HEAD < length) return CTTP_NEED_MORE;
  *out = (struct cttp_h2_frame){
    .type = (unsigned char)data[3],
    .flags = (unsigned char)data[4],
    .stream_id = stream_id,
    .length = length,
    .payload = data + CTTP_H2_FRAME_HEAD,
  };
  *used = CTTP_H2_FRAME_HEAD + length;
  return CTTP_OK;
}

static bool write_head(
  struct cttp_writer* w,
  unsigned char type,
  unsigned char flags,
  uint32_t stream_id,
  size_t length
) {
  if (!w || length > LENGTH_MAX) return false;
  if ((stream_id & 0x80000000u) != 0) return false;
  if (!write_u24(w, (uint32_t)length)) return false;
  if (!cttp_write(w, &type, 1)) return false;
  if (!cttp_write(w, &flags, 1)) return false;
  return write_u32(w, stream_id);
}

bool cttp_h2_frame_reserve(
  struct cttp_writer* w,
  struct cttp_h2_frame_at* at,
  unsigned char type,
  unsigned char flags,
  uint32_t stream_id
) {
  if (!w || !at) return false;
  if (cttp_writer_space(w) < CTTP_H2_FRAME_HEAD) return false;
  at->at = w->len;
  return write_head(w, type, flags, stream_id, 0);
}

bool cttp_h2_frame_commit(struct cttp_writer* w, struct cttp_h2_frame_at const* at) {
  if (!w || !at || w->failed) return false;
  if (at->at > w->len || w->len - at->at < CTTP_H2_FRAME_HEAD) return false;
  size_t length = w->len - at->at - CTTP_H2_FRAME_HEAD;
  if (length > LENGTH_MAX) return false;
  w->data[at->at] = (char)(unsigned char)(length >> 16);
  w->data[at->at + 1] = (char)(unsigned char)(length >> 8);
  w->data[at->at + 2] = (char)(unsigned char)length;
  return true;
}

bool cttp_h2_write_settings(
  struct cttp_writer* w,
  struct cttp_h2_setting const* settings,
  size_t count
) {
  if (count > 0 && !settings) return false;
  if (count > LENGTH_MAX / 6) return false;
  struct cttp_h2_frame_at at;
  if (!cttp_h2_frame_reserve(w, &at, CTTP_H2_SETTINGS, 0, 0)) return false;
  for (size_t i = 0; i < count; i++) {
    if (!write_u16(w, settings[i].id)) return false;
    if (!write_u32(w, settings[i].value)) return false;
  }
  return cttp_h2_frame_commit(w, &at);
}

bool cttp_h2_write_settings_ack(struct cttp_writer* w) {
  struct cttp_h2_frame_at at;
  if (!cttp_h2_frame_reserve(w, &at, CTTP_H2_SETTINGS, CTTP_H2_FLAG_ACK, 0)) return false;
  return cttp_h2_frame_commit(w, &at);
}

bool cttp_h2_write_ping(struct cttp_writer* w, bool ack, char const tag[8]) {
  if (!tag) return false;
  if (!write_head(w, CTTP_H2_PING, ack ? CTTP_H2_FLAG_ACK : 0, 0, 8)) return false;
  return cttp_write(w, tag, 8);
}

bool cttp_h2_write_window_update(struct cttp_writer* w, uint32_t stream_id, uint32_t increment) {
  if (increment == 0 || increment > 0x7FFFFFFFu) return false;
  if (!write_head(w, CTTP_H2_WINDOW_UPDATE, 0, stream_id, 4)) return false;
  return write_u32(w, increment);
}

bool cttp_h2_write_rst_stream(struct cttp_writer* w, uint32_t stream_id, unsigned error) {
  if (stream_id == 0 || error > 0xFFFFFFFFu) return false;
  if (!write_head(w, CTTP_H2_RST_STREAM, 0, stream_id, 4)) return false;
  return write_u32(w, (uint32_t)error);
}

bool cttp_h2_write_goaway(struct cttp_writer* w, uint32_t last_stream_id, unsigned error) {
  if ((last_stream_id & 0x80000000u) != 0) return false;
  if (!write_head(w, CTTP_H2_GOAWAY, 0, 0, 8)) return false;
  if (!write_u32(w, last_stream_id)) return false;
  return write_u32(w, (uint32_t)error);
}

bool cttp_h2_write_data_head(
  struct cttp_writer* w,
  uint32_t stream_id,
  size_t len,
  bool end_stream
) {
  if (stream_id == 0 || len > CTTP_H2_MAX_FRAME_DEFAULT) return false;
  return write_head(w, CTTP_H2_DATA, end_stream ? CTTP_H2_FLAG_END_STREAM : 0, stream_id, len);
}
