/**
 * @file cttp_h2.h
 * @brief HTTP/2 (RFC 9113): frames, HPACK and the connection state machine.
 *
 * No socket and no allocation of its own: every byte the connection needs comes
 * from one memory block the caller provides, which keeps the layer testable by
 * feeding bytes and keeps a DATA payload a view rather than a copy.
 */
#ifndef CTTP_H2_H
#define CTTP_H2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cttp/cttp.h"

/**
 * @brief An HTTP/2 connection, opaque: cttp_h2_size places it, the accessors read it.
 */
typedef struct cttp_h2_conn cttp_h2_conn;
/**
 * @brief One stream, opaque on the same terms as cttp_h2_conn.
 */
typedef struct cttp_h2_stream cttp_h2_stream;

/**
 * @brief What a zero in cttp_h2_config stands for: table, arena, field slots,
 * streams, output buffer, frame head length, largest frame accepted.
 */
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

/**
 * @brief Frame types (RFC 9113 6).
 */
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

/**
 * @brief Error codes (RFC 9113 7).
 *
 * The ones this server never sends are named anyway, so a received code can be
 * reported without a table.
 */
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

/**
 * @brief Frame flag bits; which ones apply depends on the frame type.
 */
enum CTTP_ENUM_UCHAR {
  CTTP_H2_FLAG_END_STREAM = 0x1,  /**< DATA and HEADERS. */
  CTTP_H2_FLAG_ACK = 0x1,         /**< SETTINGS and PING. */
  CTTP_H2_FLAG_END_HEADERS = 0x4, /**< HEADERS and CONTINUATION. */
  CTTP_H2_FLAG_PADDED = 0x8,      /**< DATA and HEADERS. */
  CTTP_H2_FLAG_PRIORITY = 0x20    /**< HEADERS. */
};

/**
 * @brief One frame: a view when received, a reservation when sent.
 */
typedef struct cttp_h2_frame {
  unsigned char type;  /**< CTTP_H2_* frame type. */
  unsigned char flags; /**< CTTP_H2_FLAG_* bits. */
  uint32_t stream_id;  /**< 31 bits, the reserved bit must be zero. */
  uint32_t length;     /**< Payload bytes declared by the head. */
  char const* payload; /**< Borrowed payload. */
  size_t at;           /**< Set by cttp_h2_frame_reserve, used by cttp_h2_frame_commit. */
} cttp_h2_frame;

/**
 * @brief Reads one frame off the wire.
 * @param max_frame_size  Largest payload accepted.
 * @return CTTP_OK with @p used covering head and payload; CTTP_NEED_MORE until nine
 * bytes plus the declared length are present; CTTP_EPROTO on a reserved bit set or
 * a length above @p max_frame_size.
 */
[[nodiscard]] cttp_result cttp_h2_frame_next(
  char const* data,
  size_t len,
  uint32_t max_frame_size,
  cttp_h2_frame* out,
  size_t* used
);

/**
 * @brief Writes the nine-byte head from @c f->type, @c f->flags and
 * @c f->stream_id, leaving the length for cttp_h2_frame_commit.
 *
 * The caller writes the payload in between.
 * @return False when the writer is full.
 */
[[nodiscard]] bool cttp_h2_frame_reserve(cttp_writer* w, cttp_h2_frame* f);
/**
 * @brief Fills in the length the payload ended up with.
 */
[[nodiscard]] bool cttp_h2_frame_commit(cttp_writer* w, cttp_h2_frame const* f);

/**
 * @brief One entry of a SETTINGS payload.
 */
typedef struct cttp_h2_setting {
  unsigned short id; /**< CTTP_H2_SET_* identifier. */
  uint32_t value;    /**< Its value. */
} cttp_h2_setting;

/**
 * @brief SETTINGS identifiers (RFC 9113 6.5.2).
 */
typedef enum cttp_h2_setting_id CTTP_ENUM_USHORT {
  CTTP_H2_SET_HEADER_TABLE_SIZE = 0x1,
  CTTP_H2_SET_ENABLE_PUSH = 0x2,
  CTTP_H2_SET_MAX_CONCURRENT_STREAMS = 0x3,
  CTTP_H2_SET_INITIAL_WINDOW_SIZE = 0x4,
  CTTP_H2_SET_MAX_FRAME_SIZE = 0x5,
  CTTP_H2_SET_MAX_HEADER_LIST_SIZE = 0x6
} cttp_h2_setting_id;

/**
 * @brief The six control frames, as one value instead of six writers.
 */
typedef struct cttp_h2_ctl {
  unsigned char type;              /**< CTTP_H2_SETTINGS ... CTTP_H2_WINDOW_UPDATE. */
  unsigned char flags;             /**< CTTP_H2_FLAG_ACK for SETTINGS and PING. */
  uint32_t stream_id;              /**< Stream the frame belongs to. */
  uint32_t value;                  /**< Window increment, error code or last stream id. */
  cttp_h2_setting const* settings; /**< SETTINGS only. */
  size_t setting_count;            /**< Entries in @c settings. */
  char const* tag;                 /**< PING payload, eight bytes. */
} cttp_h2_ctl;

/**
 * @brief Writes a control frame.
 * @return False for a type that is not a control frame, or a full writer.
 */
[[nodiscard]] bool cttp_h2_put_ctl(cttp_writer* w, cttp_h2_ctl const* ctl);

/**
 * @brief The HPACK dynamic table (RFC 7541 2.3): caller storage, entries kept in
 * one byte ring from @c head to @c used, evicted oldest first.
 */
typedef struct cttp_h2_hpack {
  char* table;  /**< Ring storage. */
  size_t cap;   /**< Bytes in it. */
  size_t limit; /**< Largest @c cap the peer's SETTINGS_HEADER_TABLE_SIZE allows. */
  size_t size;  /**< Accounted as RFC 7541 4.1 counts: 32 + name + value. */
  size_t used;  /**< End of the live bytes. */
  size_t head;  /**< Oldest live byte. */
} cttp_h2_hpack;

/**
 * @brief Prepares a dynamic table over caller memory.
 */
void cttp_h2_hpack_init(cttp_h2_hpack* hp, char* table, size_t cap);

/**
 * @brief One decode, as a context.
 *
 * A name or value that is a plain literal stays a view into @c block; anything
 * Huffman coded or taken from the dynamic table is copied into @c arena, because
 * a later field of the same block can evict the entry it came from.
 */
typedef struct cttp_h2_hpack_ctx {
  cttp_h2_hpack* hp;   /**< Dynamic table to update. */
  cttp_str block;      /**< Encoded header block. */
  cttp_header* fields; /**< Caller storage for the decoded fields. */
  size_t field_cap;    /**< Slots in @c fields. */
  size_t field_count;  /**< Out: fields decoded. */
  char* arena;         /**< Storage for copied names and values. */
  size_t arena_cap;    /**< Bytes in @c arena. */
  size_t arena_used;   /**< In/out: bytes of @c arena already handed out. */
} cttp_h2_hpack_ctx;

/**
 * @brief Decodes a whole header block.
 * @return CTTP_OK, CTTP_EPROTO for a bad index, a size update above the limit, bad
 * Huffman padding or an integer that does not fit; CTTP_ELIMIT when the fields or
 * the arena fill up.
 */
[[nodiscard]] cttp_result cttp_h2_hpack_get(cttp_h2_hpack_ctx* ctx);

/**
 * @brief Stream states (RFC 9113 5.1).
 *
 * The @c ST_ prefix keeps CTTP_H2_ST_CLOSED apart from the CTTP_H2_STREAM_CLOSED
 * error code.
 */
typedef enum cttp_h2_state CTTP_ENUM_UCHAR {
  CTTP_H2_ST_IDLE = 0,
  CTTP_H2_ST_OPEN,
  CTTP_H2_ST_HALF_REMOTE,
  CTTP_H2_ST_HALF_LOCAL,
  CTTP_H2_ST_CLOSED
} cttp_h2_state;

/**
 * @brief The five callbacks, the same mental model the server layer uses.
 *
 * @c on_open fires once per connection, @c on_request when a head is decoded,
 * @c on_body for every DATA span (the last one with @p last set), @c on_finish
 * when the response is on the wire or the exchange was aborted, and @c on_close
 * when the connection goes. Answer the request from @c on_request when it has no
 * body, otherwise from the @c on_body call whose @p last is true.
 */
typedef struct cttp_h2_handler {
  void* user;
  void (*on_open)(void* user, cttp_h2_conn* c);
  void (*on_request)(void* user, cttp_h2_stream* s);
  void (*on_body)(void* user, cttp_h2_stream* s, cttp_str span, bool last);
  void (*on_finish)(void* user, cttp_h2_stream* s);
  void (*on_close)(void* user, cttp_h2_conn* c);
} cttp_h2_handler;

/**
 * @brief Knobs plus one block of memory.
 *
 * The capacities are bytes or slots, zero meaning the matching CTTP_H2_*_DEFAULT;
 * the caller never multiplies slot counts.
 */
typedef struct cttp_h2_config {
  cttp_h2_handler handler; /**< Callbacks. */
  void* mem;               /**< cttp_h2_mem_size() bytes, sliced by cttp_h2_init. */
  size_t mem_size;         /**< Bytes in @c mem. */
  size_t stream_cap;       /**< Concurrent streams. */
  size_t field_cap;        /**< Field slots per stream. */
  size_t arena_cap;        /**< HPACK copy arena, bytes. */
  size_t table_cap;        /**< Dynamic table, bytes. */
  size_t out_cap;          /**< Output buffer, bytes. */
  size_t block_cap;        /**< Header block reassembly, bytes. */
  size_t max_body;         /**< Largest body accepted per stream. */
  uint32_t initial_window; /**< 0 asks for 65535. */
} cttp_h2_config;

/**
 * @brief Bytes cttp_h2_conn occupies.
 */
[[nodiscard]] size_t cttp_h2_size(void);
/**
 * @brief Bytes the caller must hand to cttp_h2_init for this config.
 */
[[nodiscard]] size_t cttp_h2_mem_size(cttp_h2_config const* cfg);
/**
 * @brief Places a connection in @c cfg->mem.
 * @return CTTP_OK or CTTP_EINVAL when the block is too small for the config.
 */
[[nodiscard]] cttp_result cttp_h2_init(cttp_h2_conn* c, cttp_h2_config const* cfg);

/**
 * @brief Consumes the client preface if it has not been seen yet, then whole frames.
 * @param used  Receives how many bytes were taken; the rest is for the next call.
 * @return CTTP_OK, CTTP_NEED_MORE for a partial frame, or CTTP_EPROTO/
 * CTTP_EOVERFLOW for a connection error, after which the caller sends GOAWAY and
 * closes.
 *
 * The bytes of an unfinished header block must stay where they are until the block
 * completes, so a receive buffer may not move in between.
 */
[[nodiscard]] cttp_result cttp_h2_feed(cttp_h2_conn* c, char const* data, size_t len, size_t* used);

/**
 * @brief Queues whatever the send windows and the output buffer allow.
 */
void cttp_h2_pump(cttp_h2_conn* c);
/**
 * @brief Hands the pending bytes out as slices: frame heads in the config buffer,
 * DATA payloads borrowed from the caller's body.
 * @param parts  Receives at most @p cap views.
 * @return How many views were written.
 */
[[nodiscard]] size_t cttp_h2_pending(cttp_h2_conn* c, cttp_str* parts, size_t cap);
/**
 * @brief Reports how much of what cttp_h2_pending handed out reached the socket.
 */
void cttp_h2_sent(cttp_h2_conn* c, size_t bytes);
/**
 * @brief True while there is output waiting to be written.
 */
[[nodiscard]] bool cttp_h2_want_write(cttp_h2_conn* c);
/**
 * @brief Bytes a copied reply may use: one free output slot's worth of the config
 * buffer.
 */
[[nodiscard]] size_t cttp_h2_space(cttp_h2_conn const* c);

/**
 * @brief How much of the 24-byte client preface @p data carries.
 * @return 24 when it matches completely, otherwise the length of the prefix seen.
 */
[[nodiscard]] size_t cttp_h2_preface(char const* data, size_t len);

/**
 * @brief Ends every live stream, firing @c on_finish, for a connection that is
 * going away before its exchanges finished.
 */
void cttp_h2_close(cttp_h2_conn* c);

/**
 * @brief Answers a stream with the shared reply value.
 *
 * A source is read as the output buffer drains, so a generated body never has to
 * fit in one frame.
 * @return False when the stream is already answered or cannot take a reply.
 */
[[nodiscard]] bool cttp_h2_reply(cttp_h2_conn* c, cttp_h2_stream* s, cttp_reply const* r);

/**
 * @brief The stream's identifier.
 */
uint32_t cttp_h2_stream_id(cttp_h2_stream const* s);
/**
 * @brief Its state, a cttp_h2_state value.
 */
unsigned cttp_h2_stream_state(cttp_h2_stream const* s);
/**
 * @brief The parsed request of the stream.
 */
cttp_req const* cttp_h2_stream_req(cttp_h2_stream const* s);
/**
 * @brief The slot the stream occupies in the caller's per-stream arrays.
 */
size_t cttp_h2_stream_slot(cttp_h2_stream const* s);

#endif
