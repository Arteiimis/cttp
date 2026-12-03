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
constexpr size_t CTTP_H2_STREAMS_DEFAULT = 16;

/* Defined by the platform layer; only the address ever crosses this header. */
struct cttp_slice;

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
   declared length are present, CTTP_EPROTO on a reserved bit or a length above
   max_frame_size. */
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

/* --------------------------------------------------------------- connection */

/* ST_ because the CLOSED error code above already owns that spelling. */
enum cttp_h2_stream_state : unsigned char {
  CTTP_H2_ST_IDLE = 0,
  CTTP_H2_ST_OPEN,
  CTTP_H2_ST_HALF_REMOTE,
  CTTP_H2_ST_HALF_LOCAL,
  CTTP_H2_ST_CLOSED
};

/* One exchange. The server owns the array and maps a slot to its own stream
   object, so this struct never mentions the server. */
struct cttp_h2_stream {
  struct cttp_request request;
  struct cttp_str send_body; /* borrowed until the last DATA frame is on the wire */
  size_t send_pos;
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

struct cttp_h2_handler {
  void (*on_request)(void* user, struct cttp_h2_stream* s);
  void (*on_body)(void* user, struct cttp_h2_stream* s, struct cttp_str span);
  void (*on_end)(void* user, struct cttp_h2_stream* s);
  void (*on_finish)(void* user, struct cttp_h2_stream* s);
};

struct cttp_h2_config {
  struct cttp_header* fields; /* stream_cap * field_cap entries */
  size_t field_cap;
  char* arena;                /* stream_cap * arena_cap bytes */
  size_t arena_cap;
  struct cttp_h2_stream* streams;
  size_t stream_cap;
  char* table;
  size_t table_cap;
  char* out;
  size_t out_cap;
  /* Reassembly for a header block split across CONTINUATION frames. A block that
     fits in one frame is decoded in place, so this is only touched when a client
     spreads one over several frames. */
  char* block;
  size_t block_cap;
  size_t max_body;
  uint32_t initial_window;
};

/* One queued output frame: bytes inside cfg.out, plus the borrowed payload of a
   DATA frame and the bookkeeping that ends a stream once it is on the wire. */
struct cttp_h2_out {
  size_t at;
  size_t len;
  struct cttp_str body;
  struct cttp_h2_stream* stream;
  bool end;
};

constexpr size_t CTTP_H2_OUT_SLOTS = 16;

/* Complete, so the caller decides where it lives: a slot in the server's own
   connection array, or the stack in a test. */
struct cttp_h2_conn {
  struct cttp_h2_config cfg;
  struct cttp_h2_handler handler;
  void* user;
  struct cttp_h2_hpack hpack;
  struct cttp_h2_out out[CTTP_H2_OUT_SLOTS];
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

[[nodiscard]] enum cttp_result cttp_h2_conn_init(
  struct cttp_h2_conn* c,
  struct cttp_h2_config const* cfg,
  struct cttp_h2_handler const* handler,
  void* user
);

/* Consumes the client preface if it has not been seen yet, then whole frames.
   `used` reports how much was taken; anything left is for the next call. A
   connection error comes back as CTTP_EPROTO/CTTP_EOVERFLOW and the caller is
   expected to send GOAWAY and close. The bytes of an unfinished header block
   must stay where they are until the block completes, so a caller that feeds a
   receive buffer must not move it in between. */
[[nodiscard]] enum cttp_result
cttp_h2_conn_feed(struct cttp_h2_conn* c, char const* data, size_t len, size_t* used);

/* Queues whatever the send windows and the output buffer allow, then hands the
   pending bytes out as slices: frame heads in cfg.out, DATA payloads borrowed
   from the caller's body. */
void cttp_h2_conn_pump(struct cttp_h2_conn* c);
[[nodiscard]] size_t
cttp_h2_conn_pending(struct cttp_h2_conn const* c, struct cttp_slice* parts, size_t cap);
void cttp_h2_conn_sent(struct cttp_h2_conn* c, size_t bytes);
[[nodiscard]] bool cttp_h2_conn_want_write(struct cttp_h2_conn const* c);

/* Answers a stream. The payload is borrowed until its last DATA frame is on the
   wire, which the handler learns from on_finish. A HEAD request or a status
   without a body sends END_STREAM on the HEADERS frame and no DATA. */
[[nodiscard]] bool cttp_h2_stream_respond(
  struct cttp_h2_conn* c,
  struct cttp_h2_stream* s,
  unsigned status,
  struct cttp_str content_type,
  struct cttp_str payload,
  struct cttp_header const* extra,
  size_t extra_count
);

/* Same, but the body is copied into the connection's output buffer, so `data` may
   be freed as soon as this returns. A copy has to be one DATA frame, so a body
   larger than the current flow-control window or the peer's frame size fails;
   use the borrowed form for those. */
[[nodiscard]] bool cttp_h2_stream_respond_copy(
  struct cttp_h2_conn* c,
  struct cttp_h2_stream* s,
  unsigned status,
  struct cttp_str content_type,
  void const* data,
  size_t len,
  struct cttp_header const* extra,
  size_t extra_count
);

/* Bytes a copied reply may use: one free output slot's worth of cfg.out. */
[[nodiscard]] size_t cttp_h2_out_space(struct cttp_h2_conn const* c);

/* How much of the 24-byte client preface `data` carries: 24 means a match,
   anything else means it is still a prefix. */
[[nodiscard]] size_t cttp_h2_preface_match(char const* data, size_t len);

/* Ends every live stream, firing on_finish, for a connection that is going away
   before its exchanges finished. */
void cttp_h2_conn_close(struct cttp_h2_conn* c);

#endif
