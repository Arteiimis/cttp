#ifndef CTTP_H2_H
#define CTTP_H2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cttp/cttp.h"

/* HTTP/2 (RFC 9113) above the core: frames, HPACK and the connection state
   machine. No socket, no allocation: every buffer belongs to the caller, which
   is what keeps the layer testable by feeding bytes and what keeps a DATA
   payload a view rather than a copy. */

constexpr size_t CTTP_H2_TABLE_DEFAULT = 4096;
constexpr size_t CTTP_H2_ARENA_DEFAULT = 4096;
constexpr size_t CTTP_H2_HEADERS_DEFAULT = 32;

/* The dynamic table (RFC 7541 2.3): caller storage, entries kept in one byte
   ring from `head` to `used`, evicted oldest first. `cap` follows the peer's
   size updates and `limit` is what our SETTINGS_HEADER_TABLE_SIZE allows. */
struct cttp_h2_hpack {
  char* table;
  size_t cap;
  size_t limit;
  size_t size; /* accounted the way RFC 7541 4.1 counts: 32 + name + value */
  size_t used;
  size_t head;
};

void cttp_h2_hpack_init(struct cttp_h2_hpack* hp, char* table, size_t table_cap, size_t limit);

/* Decodes one complete header block into `fields`. A name or value that is a
   plain literal stays a view into `block`; anything Huffman coded or taken from
   the dynamic table is copied into `arena`, because the table can be evicted by
   a later field of the same block. CTTP_EPROTO: bad index, size update above
   the limit, bad Huffman padding, an integer that does not fit. CTTP_ELIMIT:
   `fields` or `arena` full. `arena_used` is in/out. */
[[nodiscard]] enum cttp_result cttp_h2_hpack_decode(
  struct cttp_h2_hpack* hp,
  struct cttp_str block,
  struct cttp_header* fields,
  size_t field_cap,
  size_t* field_count,
  char* arena,
  size_t arena_cap,
  size_t* arena_used
);

/* Encoding is deliberately dumb: a static-table index for a status we know,
   literals without indexing for everything else, never Huffman and never the
   dynamic table. Legal, tiny, and it cannot desync a decoder. */
[[nodiscard]] bool cttp_h2_hpack_status(struct cttp_writer* w, unsigned status);
[[nodiscard]] bool
cttp_h2_hpack_field(struct cttp_writer* w, struct cttp_str name, struct cttp_str value);

/* ------------------------------------------------------------------- frames */

enum cttp_h2_type : unsigned char {
  CTTP_H2_DATA = 0x0,
  CTTP_H2_HEADERS = 0x1,
  CTTP_H2_PRIORITY = 0x2,
  CTTP_H2_RST_STREAM = 0x3,
  CTTP_H2_SETTINGS = 0x4,
  CTTP_H2_PUSH_PROMISE = 0x5,
  CTTP_H2_PING = 0x6,
  CTTP_H2_GOAWAY = 0x7,
  CTTP_H2_WINDOW_UPDATE = 0x8,
  CTTP_H2_CONTINUATION = 0x9
};

/* RFC 9113 7. The ones this server never sends are still named so a received
   code can be reported without a table. */
enum cttp_h2_error : unsigned int {
  CTTP_H2_NO_ERROR = 0x0,
  CTTP_H2_PROTOCOL_ERROR = 0x1,
  CTTP_H2_INTERNAL_ERROR = 0x2,
  CTTP_H2_FLOW_CONTROL_ERROR = 0x3,
  CTTP_H2_SETTINGS_TIMEOUT = 0x4,
  CTTP_H2_STREAM_CLOSED = 0x5,
  CTTP_H2_FRAME_SIZE_ERROR = 0x6,
  CTTP_H2_REFUSED_STREAM = 0x7,
  CTTP_H2_CANCEL = 0x8,
  CTTP_H2_COMPRESSION_ERROR = 0x9,
  CTTP_H2_CONNECT_ERROR = 0xa,
  CTTP_H2_ENHANCE_YOUR_CALM = 0xb,
  CTTP_H2_INADEQUATE_SECURITY = 0xc
};

enum : unsigned char {
  CTTP_H2_FLAG_END_STREAM = 0x1,
  CTTP_H2_FLAG_ACK = 0x1, /* SETTINGS and PING */
  CTTP_H2_FLAG_END_HEADERS = 0x4,
  CTTP_H2_FLAG_PADDED = 0x8,
  CTTP_H2_FLAG_PRIORITY = 0x20
};

constexpr size_t CTTP_H2_FRAME_HEAD = 9;
constexpr uint32_t CTTP_H2_MAX_FRAME_DEFAULT = 16384;

struct cttp_h2_frame {
  unsigned char type;
  unsigned char flags;
  uint32_t stream_id; /* 31 bits, the reserved bit must be zero */
  uint32_t length;
  char const* payload;
};

/* One frame at a time, no copying: CTTP_NEED_MORE until nine bytes plus the
   declared length are present, CTTP_EPROTO on a reserved bit, a length above
   max_frame_size, or a frame that cannot fit in a 24-bit length. */
[[nodiscard]] enum cttp_result cttp_h2_frame_next(
  char const* data,
  size_t len,
  uint32_t max_frame_size,
  struct cttp_h2_frame* out,
  size_t* used
);

/* Where a frame head was reserved, so its length can be filled in later. */
struct cttp_h2_frame_at {
  size_t at;
};

[[nodiscard]] bool cttp_h2_frame_reserve(
  struct cttp_writer* w,
  struct cttp_h2_frame_at* at,
  unsigned char type,
  unsigned char flags,
  uint32_t stream_id
);
[[nodiscard]] bool cttp_h2_frame_commit(struct cttp_writer* w, struct cttp_h2_frame_at const* at);

struct cttp_h2_setting {
  unsigned short id;
  uint32_t value;
};

enum cttp_h2_setting_id : unsigned short {
  CTTP_H2_SET_HEADER_TABLE_SIZE = 0x1,
  CTTP_H2_SET_ENABLE_PUSH = 0x2,
  CTTP_H2_SET_MAX_CONCURRENT_STREAMS = 0x3,
  CTTP_H2_SET_INITIAL_WINDOW_SIZE = 0x4,
  CTTP_H2_SET_MAX_FRAME_SIZE = 0x5,
  CTTP_H2_SET_MAX_HEADER_LIST_SIZE = 0x6
};

[[nodiscard]] bool
cttp_h2_write_settings(struct cttp_writer* w, struct cttp_h2_setting const* settings, size_t count);
[[nodiscard]] bool cttp_h2_write_settings_ack(struct cttp_writer* w);
[[nodiscard]] bool cttp_h2_write_ping(struct cttp_writer* w, bool ack, char const tag[8]);
[[nodiscard]] bool
cttp_h2_write_window_update(struct cttp_writer* w, uint32_t stream_id, uint32_t increment);
[[nodiscard]] bool
cttp_h2_write_rst_stream(struct cttp_writer* w, uint32_t stream_id, unsigned error);
[[nodiscard]] bool
cttp_h2_write_goaway(struct cttp_writer* w, uint32_t last_stream_id, unsigned error);

/* A DATA frame writes only its head here; the payload goes out as a borrowed
   slice, which is what keeps the body zero copy. */
[[nodiscard]] bool
cttp_h2_write_data_head(struct cttp_writer* w, uint32_t stream_id, size_t len, bool end_stream);

#endif
