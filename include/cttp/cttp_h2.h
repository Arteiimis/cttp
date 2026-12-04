#ifndef CTTP_H2_H
#define CTTP_H2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cttp/cttp.h"

/* HTTP/2 (RFC 9113) above the core: frames, HPACK and the connection state
   machine. No socket, no allocation of its own: every byte the connection needs
   comes from one memory block the caller provides, which is what keeps the layer
   testable by feeding bytes and keeps a DATA payload a view rather than a copy.

   The connection and the stream are opaque, so their layout can change without
   breaking a caller: cttp_h2_size() and cttp_h2_mem_size() place them, the
   accessors below are what a caller may read. */

typedef struct cttp_h2_conn cttp_h2_conn;
typedef struct cttp_h2_stream cttp_h2_stream;

/* MSVC spells these as macros; see the note in cttp.h. */
#if CTTP_MSVC_C23
  #define CTTP_H2_TABLE_DEFAULT ((size_t)4096)
  #define CTTP_H2_ARENA_DEFAULT ((size_t)4096)
  #define CTTP_H2_HEADERS_DEFAULT ((size_t)32)
  #define CTTP_H2_STREAMS_DEFAULT ((size_t)16)
  #define CTTP_H2_OUT_CAP_DEFAULT ((size_t)8192)
  #define CTTP_H2_FRAME_HEAD ((size_t)9)
  #define CTTP_H2_MAX_FRAME_DEFAULT ((uint32_t)16384)
#else
constexpr size_t CTTP_H2_TABLE_DEFAULT = 4096;
constexpr size_t CTTP_H2_ARENA_DEFAULT = 4096;
constexpr size_t CTTP_H2_HEADERS_DEFAULT = 32;
constexpr size_t CTTP_H2_STREAMS_DEFAULT = 16;
constexpr size_t CTTP_H2_OUT_CAP_DEFAULT = 8192;
constexpr size_t CTTP_H2_FRAME_HEAD = 9;
constexpr uint32_t CTTP_H2_MAX_FRAME_DEFAULT = 16384;
#endif

/* ---------------------------------------------------------------- frames */

typedef enum cttp_h2_type CTTP_ENUM_UCHAR {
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
} cttp_h2_type;

/* RFC 9113 7. The ones this server never sends are still named so a received
   code can be reported without a table. */
typedef enum cttp_h2_error CTTP_ENUM_UINT {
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
} cttp_h2_error;

enum CTTP_ENUM_UCHAR {
  CTTP_H2_FLAG_END_STREAM = 0x1,
  CTTP_H2_FLAG_ACK = 0x1, /* SETTINGS and PING */
  CTTP_H2_FLAG_END_HEADERS = 0x4,
  CTTP_H2_FLAG_PADDED = 0x8,
  CTTP_H2_FLAG_PRIORITY = 0x20
};

/* One frame: a view when received, a reservation when sent. */
typedef struct cttp_h2_frame {
  unsigned char type;
  unsigned char flags;
  uint32_t stream_id; /* 31 bits, the reserved bit must be zero */
  uint32_t length;
  char const* payload;
  size_t at; /* set by cttp_h2_frame_reserve, used by cttp_h2_frame_commit */
} cttp_h2_frame;

/* One frame at a time, no copying: CTTP_NEED_MORE until nine bytes plus the
   declared length are present, CTTP_EPROTO on a reserved bit or a length above
   max_frame_size. */
[[nodiscard]] cttp_result cttp_h2_frame_next(
  char const* data,
  size_t len,
  uint32_t max_frame_size,
  cttp_h2_frame* out,
  size_t* used
);

/* Reserves the nine-byte head from f->type, f->flags and f->stream_id, then fills
   the length in at commit. The caller writes the payload in between. */
[[nodiscard]] bool cttp_h2_frame_reserve(cttp_writer* w, cttp_h2_frame* f);
[[nodiscard]] bool cttp_h2_frame_commit(cttp_writer* w, cttp_h2_frame const* f);

typedef struct cttp_h2_setting {
  unsigned short id;
  uint32_t value;
} cttp_h2_setting;

typedef enum cttp_h2_setting_id CTTP_ENUM_USHORT {
  CTTP_H2_SET_HEADER_TABLE_SIZE = 0x1,
  CTTP_H2_SET_ENABLE_PUSH = 0x2,
  CTTP_H2_SET_MAX_CONCURRENT_STREAMS = 0x3,
  CTTP_H2_SET_INITIAL_WINDOW_SIZE = 0x4,
  CTTP_H2_SET_MAX_FRAME_SIZE = 0x5,
  CTTP_H2_SET_MAX_HEADER_LIST_SIZE = 0x6
} cttp_h2_setting_id;

/* The six control frames, as one value instead of six writers. */
typedef struct cttp_h2_ctl {
  unsigned char type;              /* CTTP_H2_SETTINGS ... CTTP_H2_WINDOW_UPDATE */
  unsigned char flags;             /* CTTP_H2_FLAG_ACK for SETTINGS and PING */
  uint32_t stream_id;
  uint32_t value;                  /* window increment, error code, last stream id */
  cttp_h2_setting const* settings; /* SETTINGS only */
  size_t setting_count;
  char const* tag;                 /* PING payload, eight bytes */
} cttp_h2_ctl;

[[nodiscard]] bool cttp_h2_put_ctl(cttp_writer* w, cttp_h2_ctl const* ctl);

/* ----------------------------------------------------------------- hpack */

/* The dynamic table (RFC 7541 2.3): caller storage, entries kept in one byte
   ring from `head` to `used`, evicted oldest first. `cap` follows the peer's
   size updates and `limit` is what our SETTINGS_HEADER_TABLE_SIZE allows. */
typedef struct cttp_h2_hpack {
  char* table;
  size_t cap;
  size_t limit;
  size_t size; /* accounted the way RFC 7541 4.1 counts: 32 + name + value */
  size_t used;
  size_t head;
} cttp_h2_hpack;

void cttp_h2_hpack_init(cttp_h2_hpack* hp, char* table, size_t cap);

/* One decode, as a context: a name or value that is a plain literal stays a view
   into `block`; anything Huffman coded or taken from the dynamic table is copied
   into `arena`, because the table can be evicted by a later field of the same
   block. CTTP_EPROTO: bad index, size update above the limit, bad Huffman
   padding, an integer that does not fit. CTTP_ELIMIT: fields or arena full.
   arena_used is in/out. */
typedef struct cttp_h2_hpack_ctx {
  cttp_h2_hpack* hp;
  cttp_str block;
  cttp_header* fields;
  size_t field_cap;
  size_t field_count; /* out */
  char* arena;
  size_t arena_cap;
  size_t arena_used; /* in/out */
} cttp_h2_hpack_ctx;

[[nodiscard]] cttp_result cttp_h2_hpack_get(cttp_h2_hpack_ctx* ctx);

/* ------------------------------------------------------------------ config */

/* ST_ because the CLOSED error code above already owns that spelling. */
typedef enum cttp_h2_state CTTP_ENUM_UCHAR {
  CTTP_H2_ST_IDLE = 0,
  CTTP_H2_ST_OPEN,
  CTTP_H2_ST_HALF_REMOTE,
  CTTP_H2_ST_HALF_LOCAL,
  CTTP_H2_ST_CLOSED
} cttp_h2_state;

/* Same five callbacks as the server's handler, so one mental model covers both
   layers. Answer the request from on_request when it has no body, otherwise
   from the on_body call whose `last` is true. */
typedef struct cttp_h2_handler {
  void* user;
  void (*on_open)(void* user, cttp_h2_conn* c);
  void (*on_request)(void* user, cttp_h2_stream* s);
  void (*on_body)(void* user, cttp_h2_stream* s, cttp_str span, bool last);
  void (*on_finish)(void* user, cttp_h2_stream* s);
  void (*on_close)(void* user, cttp_h2_conn* c);
} cttp_h2_handler;

/* Knobs plus one block of memory: the caller never multiplies slot counts. */
typedef struct cttp_h2_config {
  cttp_h2_handler handler;
  void* mem; /* cttp_h2_mem_size() bytes, sliced by cttp_h2_init */
  size_t mem_size;
  size_t stream_cap, field_cap, arena_cap, table_cap, out_cap, block_cap;
  size_t max_body;
  uint32_t initial_window; /* 0 -> 65535 */
} cttp_h2_config;

[[nodiscard]] size_t cttp_h2_size(void);
[[nodiscard]] size_t cttp_h2_mem_size(cttp_h2_config const* cfg);
[[nodiscard]] cttp_result cttp_h2_init(cttp_h2_conn* c, cttp_h2_config const* cfg);

/* Consumes the client preface if it has not been seen yet, then whole frames.
   `used` reports how much was taken; anything left is for the next call. A
   connection error comes back as CTTP_EPROTO/CTTP_EOVERFLOW and the caller is
   expected to send GOAWAY and close. The bytes of an unfinished header block
   must stay where they are until the block completes, so a caller that feeds a
   receive buffer must not move it in between. */
[[nodiscard]] cttp_result cttp_h2_feed(cttp_h2_conn* c, char const* data, size_t len, size_t* used);

/* Queues whatever the send windows and the output buffer allow, then hands the
   pending bytes out as slices: frame heads in the config buffer, DATA payloads
   borrowed from the caller's body. */
void cttp_h2_pump(cttp_h2_conn* c);
[[nodiscard]] size_t cttp_h2_pending(cttp_h2_conn* c, cttp_str* parts, size_t cap);
void cttp_h2_sent(cttp_h2_conn* c, size_t bytes);
[[nodiscard]] bool cttp_h2_want_write(cttp_h2_conn* c);
/* Bytes a copied reply may use: one free output slot's worth of the config buffer. */
[[nodiscard]] size_t cttp_h2_space(cttp_h2_conn const* c);

/* How much of the 24-byte client preface `data` carries: 24 means a match,
   anything else means it is still a prefix. */
[[nodiscard]] size_t cttp_h2_preface(char const* data, size_t len);

/* Ends every live stream, firing on_finish, for a connection that is going away
   before its exchanges finished. */
void cttp_h2_close(cttp_h2_conn* c);

/* Answers a stream with the shared reply value. A source is read as the output
   buffer drains, so a generated body never has to fit in one frame. */
[[nodiscard]] bool cttp_h2_reply(cttp_h2_conn* c, cttp_h2_stream* s, cttp_reply const* r);

uint32_t cttp_h2_stream_id(cttp_h2_stream const* s);
unsigned cttp_h2_stream_state(cttp_h2_stream const* s);
cttp_req const* cttp_h2_stream_req(cttp_h2_stream const* s);
/* The slot the stream occupies in the caller's per-stream arrays. */
size_t cttp_h2_stream_slot(cttp_h2_stream const* s);

#endif
