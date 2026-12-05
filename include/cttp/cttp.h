/**
 * @file cttp.h
 * @brief HTTP/1.1 parsing and composing over borrowed bytes.
 */
#ifndef CTTP_CTTP_H
#define CTTP_CTTP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cttp/cttp_port.h"

/**
 * @brief Version of these headers: major, minor, patch, and the dotted string.
 */
#define CTTP_VERSION_MAJOR 0
#define CTTP_VERSION_MINOR 2
#define CTTP_VERSION_PATCH 0
#define CTTP_VERSION_STRING "0.2.0"

/**
 * @brief Sizing defaults: field slots per message, head budget in bytes, and the
 * length of the HTTP-date that cttp_date_format writes.
 */
#if CTTP_MSVC_C23
  #define CTTP_HEADERS_DEFAULT ((size_t)32)
  #define CTTP_HEAD_BYTES_DEFAULT ((size_t)16384)
  #define CTTP_HTTP_DATE_LEN ((size_t)29)
#else
constexpr size_t CTTP_HEADERS_DEFAULT = 32;
constexpr size_t CTTP_HEAD_BYTES_DEFAULT = 16384;
constexpr size_t CTTP_HTTP_DATE_LEN = 29;
#endif

/**
 * @brief Borrowed bytes, not NUL terminated.
 *
 * @c data points at the first byte and @c len counts them. The view is valid
 * only while the buffer it came from is alive and has not moved; nothing in the
 * library ever copies into it.
 */
typedef struct cttp_str {
  char const* data; /**< First byte, or CTTP_NULL for an empty view. */
  size_t len;       /**< Byte count. */
} cttp_str;

/**
 * @brief A cttp_str over a string literal, its length counted at compile time.
 */
#define CTTP_LIT(lit) ((cttp_str){.data = (lit), .len = sizeof(lit) - 1})

/**
 * @brief The empty view.
 */
#define CTTP_NIL ((cttp_str){.data = CTTP_NULL, .len = 0})

/**
 * @brief The same two as constant initializers, for file-scope tables: a
 * compound literal is not a constant expression, which C23 still requires there.
 */
#define CTTP_LIT_INIT(lit) {(lit), sizeof(lit) - 1}
#define CTTP_NIL_INIT {CTTP_NULL, 0}

/**
 * @brief Views a NUL terminated string.
 * @param cstr  String to view; a null pointer yields CTTP_NIL.
 * @return The bytes before the terminator, borrowed from @p cstr.
 */
[[nodiscard]] cttp_str cttp_s(char const* cstr);

/**
 * @brief Return code of every entry point.
 */
typedef enum cttp_result CTTP_ENUM_INT {
  CTTP_OK = 0,           /**< Success. */
  CTTP_NEED_MORE = 1,    /**< The input is incomplete: feed more bytes and retry. */
  CTTP_EDONE = 2,        /**< The exchange or the body ended. */
  CTTP_EPROTO = 3,       /**< Malformed input, as the protocol defines it. */
  CTTP_EUNSUPPORTED = 4, /**< Well formed, but this library declines it. */
  CTTP_ELIMIT = 5,       /**< A caller-supplied capacity ran out. */
  CTTP_EOVERFLOW = 6,    /**< A value does not fit the type it would be stored in. */
  CTTP_ENOSPC = 7,       /**< The write buffer is full. */
  CTTP_EINVAL = 8,       /**< An argument was rejected. */
  CTTP_ECLOSED = 9       /**< The peer closed the connection in order. */
} cttp_result;

/**
 * @brief The spelling of a result, for logs.
 * @return One of "CTTP_OK"..."CTTP_ECLOSED", or "CTTP_EUNKNOWN".
 */
[[nodiscard]] cttp_str cttp_result_name(cttp_result r);

/**
 * @brief A request method.
 */
typedef enum cttp_method CTTP_ENUM_UCHAR {
  CTTP_M_OTHER = 0, /**< Any other token: the spelling is in cttp_req.token. */
  CTTP_M_GET,
  CTTP_M_HEAD,
  CTTP_M_POST,
  CTTP_M_PUT,
  CTTP_M_DELETE,
  CTTP_M_CONNECT,
  CTTP_M_OPTIONS,
  CTTP_M_TRACE,
  CTTP_M_PATCH
} cttp_method;

/**
 * @brief The token a method is spelled with.
 * @return "GET" and so on; CTTP_NIL for CTTP_M_OTHER.
 */
[[nodiscard]] cttp_str cttp_method_name(cttp_method m);
/**
 * @brief The method a token names, case sensitively as RFC 9110 requires.
 * @return CTTP_M_OTHER for a token this library does not know.
 */
[[nodiscard]] cttp_method cttp_method_of(cttp_str token);
/**
 * @brief True for methods RFC 9110 calls safe to repeat.
 */
[[nodiscard]] bool cttp_method_is_idempotent(cttp_method m);
/**
 * @brief True for the methods whose requests may carry a body.
 */
[[nodiscard]] bool cttp_method_allows_body(cttp_method m);

/**
 * @brief How a message conveys its body (RFC 9112 6).
 */
typedef enum cttp_body_kind CTTP_ENUM_UCHAR {
  CTTP_BODY_NONE = 0, /**< No body at all. */
  CTTP_BODY_LENGTH,   /**< Content-Length bytes follow. */
  CTTP_BODY_CHUNKED,  /**< Chunked transfer coding. */
  CTTP_BODY_EOF       /**< Until the connection closes. */
} cttp_body_kind;

/**
 * @brief The framing a head declared: which rule applies, and for a length the
 * byte count.
 */
typedef struct cttp_body {
  cttp_body_kind kind; /**< Which rule applies. */
  uint64_t len;        /**< Byte count for CTTP_BODY_LENGTH, 0 otherwise. */
} cttp_body;

/**
 * @brief One field line, name and value as borrowed views.
 */
typedef struct cttp_header {
  cttp_str name;  /**< Field name. */
  cttp_str value; /**< Field value, with leading and trailing OWS already gone. */
} cttp_header;

/**
 * @brief Where a socket binds or connects.
 */
typedef struct cttp_addr {
  char const* host;    /**< Null or "" binds every interface. */
  unsigned short port; /**< Port, in host order. */
} cttp_addr;

/**
 * @brief Byte-for-byte equality, case sensitive.
 */
[[nodiscard]] bool cttp_eq(cttp_str a, cttp_str b);
/**
 * @brief Equality under the ASCII case folding field names use.
 */
[[nodiscard]] bool cttp_eq_ci(cttp_str a, cttp_str b);
/**
 * @brief The same view without leading and trailing OWS.
 */
[[nodiscard]] cttp_str cttp_trim(cttp_str s);
/**
 * @brief True when every byte is legal in a token (RFC 9110 5.6.2), and the
 * view is not empty.
 */
[[nodiscard]] bool cttp_is_token(cttp_str s);
/**
 * @brief True when every byte is legal in a field value or reason phrase
 * (HTAB, VCHAR, obs-text).
 */
[[nodiscard]] bool cttp_is_field(cttp_str s);
/**
 * @brief True when every byte is legal in a request target: printable, without
 * SP, HTAB or DEL.
 */
[[nodiscard]] bool cttp_is_target(cttp_str s);
/**
 * @brief Parses a decimal integer.
 * @param s    Digits only; anything else is CTTP_EINVAL.
 * @param out  Receives the value.
 * @return CTTP_OK, CTTP_EINVAL, or CTTP_EOVERFLOW when the digits exceed
 * UINT64_MAX.
 */
[[nodiscard]] cttp_result cttp_u64(cttp_str s, uint64_t* out);
/**
 * @brief The ASCII lower case of a byte, and the byte itself otherwise.
 */
[[nodiscard]] unsigned char cttp_lower(unsigned char c);

/**
 * @brief Splits a comma separated list, one item per call.
 * @param list    The whole field value.
 * @param cursor  Starts at 0; advanced past the item that was returned.
 * @param item    Receives the item, OWS trimmed.
 * @return False once the list is exhausted. Empty items come back as empty
 * views, so a trailing comma is visible rather than silently accepted.
 */
[[nodiscard]] bool cttp_list_next(cttp_str list, size_t* cursor, cttp_str* item);
/**
 * @brief True when the list contains the token, ignoring case.
 */
[[nodiscard]] bool cttp_list_has(cttp_str list, cttp_str token);

/**
 * @brief Case-insensitive lookup of one field.
 * @param fields  Parsed field lines.
 * @param count   Number of them.
 * @param name    Field name to match.
 * @param value   Receives the value; may be null.
 * @return True when the field is present. A field with an empty value is a hit,
 * which a get returning a view would hide.
 */
[[nodiscard]] bool
cttp_field_find(cttp_header const* fields, size_t count, cttp_str name, cttp_str* value);

/**
 * @brief Visits the fields with one name, duplicates included.
 * @param cursor  Starts at 0; advanced past the field that was returned.
 * @return False once no field with that name is left.
 */
[[nodiscard]] bool cttp_field_next(
  cttp_header const* fields,
  size_t count,
  cttp_str name,
  size_t* cursor,
  cttp_str* value
);

/**
 * @brief What the parser noticed beyond the fields, as bits in cttp_req.flags
 * and cttp_res.flags.
 */
enum CTTP_ENUM_UINT {
  CTTP_F_KEEP_ALIVE = 1 << 0,   /**< The connection may carry another message. */
  CTTP_F_UPGRADE = 1 << 1,      /**< An Upgrade was offered or accepted. */
  CTTP_F_CONTINUE = 1 << 2,     /**< Expect: 100-continue. */
  CTTP_F_OTHER_CODING = 1 << 3, /**< A transfer coding besides chunked: gzip is yours. */
  CTTP_F_INFORMATIONAL = 1 << 4 /**< A 1xx response: the final one still follows. */
};

/**
 * @brief A parsed request.
 *
 * Storage is the caller's: @c fields and @c field_cap go in, @c field_count and
 * every view come out, all of them borrowing the buffer that was parsed.
 */
typedef struct cttp_req {
  cttp_header* fields; /**< In: caller storage for the field lines. */
  size_t field_cap;    /**< In: slots in @c fields. */
  size_t field_count;  /**< Out: fields actually parsed. */
  cttp_method method;  /**< Known method, or CTTP_M_OTHER. */
  cttp_str token;      /**< Method token as sent, so CTTP_M_OTHER keeps its spelling. */
  cttp_str target;     /**< Request target, path and query together. */
  cttp_str path;       /**< Target up to the '?'. */
  cttp_str query;      /**< Target after the '?', empty when there is none. */
  cttp_body body;      /**< Framing of the body that follows the head. */
  unsigned minor;      /**< Minor version: 1 for HTTP/1.1. */
  unsigned flags;      /**< CTTP_F_* bits. */
  size_t head_len;     /**< Out: bytes of head consumed. */
} cttp_req;

/**
 * @brief A parsed response, with the same storage rule as cttp_req.
 */
typedef struct cttp_res {
  cttp_header* fields; /**< In: caller storage for the field lines. */
  size_t field_cap;    /**< In: slots in @c fields. */
  size_t field_count;  /**< Out: fields actually parsed. */
  unsigned status;     /**< Status code. */
  cttp_str reason;     /**< Reason phrase, as sent; may be empty. */
  cttp_body body;      /**< Framing of the body that follows the head. */
  unsigned minor;      /**< Minor version: 1 for HTTP/1.1. */
  unsigned flags;      /**< CTTP_F_* bits. */
  size_t head_len;     /**< Out: bytes of head consumed. */
} cttp_res;

/**
 * @brief Parses a request head.
 * @param r     Caller storage in, parsed request out.
 * @param data  Bytes starting at the request line.
 * @param len   How many of them are valid.
 * @return CTTP_OK once the head is whole, CTTP_NEED_MORE while it is not,
 * CTTP_EPROTO for a malformed head, CTTP_ELIMIT when @c field_cap ran out.
 * Every view borrows @p data.
 */
[[nodiscard]] cttp_result cttp_req_parse(cttp_req* r, char const* data, size_t len);
/**
 * @brief Parses a response head, on the same terms as cttp_req_parse.
 */
[[nodiscard]] cttp_result cttp_res_parse(cttp_res* r, char const* data, size_t len);

/**
 * @brief Drops the body a response's framing headers describe, for replies to a
 * HEAD request where that body is absent.
 */
void cttp_res_skip_body(cttp_res* r);

/**
 * @brief Fills method, token, target, path, query and body framing from a decoded
 * field list, and applies the pseudo-header rules.
 *
 * This is the entry point for a transport that decodes a field list instead of
 * text, such as HTTP/2 or HTTP/3: @c r->fields and @c r->field_count must be set
 * before the call.
 */
[[nodiscard]] cttp_result cttp_req_from_fields(cttp_req* r);

/**
 * @brief True when a status may carry a body: 200 and above, bar 204 and 304.
 */
[[nodiscard]] bool cttp_status_body(unsigned status);
/**
 * @brief The canonical reason phrase for a status.
 * @return The phrase, or CTTP_NIL for a code this table lacks.
 */
[[nodiscard]] cttp_str cttp_reason(unsigned status);
/**
 * @brief Formats an IMF-fixdate HTTP-date.
 * @param unix_seconds  Seconds since the epoch; clamped to years 0-9999.
 * @param out           Buffer of CTTP_HTTP_DATE_LEN bytes.
 * @return Bytes written, CTTP_HTTP_DATE_LEN, with no terminator; 0 when @p out
 * is null. Integer math only: no clock, no locale.
 */
[[nodiscard]] size_t cttp_date_format(int64_t unix_seconds, char out[CTTP_HTTP_DATE_LEN]);

/**
 * @brief Where a chunked decoder is, one value per character the grammar can be in.
 */
typedef enum cttp_chunk_state CTTP_ENUM_UCHAR {
  CTTP_CH_SIZE_FIRST = 0, /**< First byte of a chunk size line. */
  CTTP_CH_SIZE_HEX,       /**< More size digits. */
  CTTP_CH_SIZE_OWS,       /**< Optional OWS after the size. */
  CTTP_CH_SIZE_EXT,       /**< Chunk extension, skipped to CRLF. */
  CTTP_CH_SIZE_LF,        /**< Waiting for the LF of a size line. */
  CTTP_CH_DATA,           /**< Copying payload to the caller. */
  CTTP_CH_DATA_CR,        /**< CR after the payload. */
  CTTP_CH_DATA_LF,        /**< LF after the payload CR. */
  CTTP_CH_TRAILER,        /**< Trailer fields, skipped to the final CRLF. */
  CTTP_CH_DONE            /**< The body ended. */
} cttp_chunk_state;

/**
 * @brief Decoder state, caller owned, driven by cttp_body_next.
 */
typedef struct cttp_body_decoder {
  cttp_body_kind kind;          /**< Framing this decoder was built for. */
  cttp_chunk_state chunk_state; /**< Position in the chunked grammar. */
  uint64_t remaining;           /**< Bytes still expected in the current chunk. */
  size_t trailer_bytes;         /**< Trailer bytes absorbed so far. */
  bool at_line_start;           /**< True after a CRLF. */
  bool done;                    /**< The body ended. */
} cttp_body_decoder;

/**
 * @brief Prepares a decoder for the framing a head declared.
 */
void cttp_body_init(cttp_body_decoder* d, cttp_body const* body);

/**
 * @brief Decodes the next slice of body from a buffer.
 * @param d     Decoder built by cttp_body_init.
 * @param data  Bytes to consume.
 * @param len   How many of them are valid.
 * @param used  Receives how much of @p data the call consumed.
 * @param span  Receives a view of payload, never a copy.
 * @return CTTP_OK with a non-empty @p span, @c used covering framing plus that
 * span; CTTP_NEED_MORE with @c used telling how much framing was absorbed (keep
 * @c data+used and append the next read to it); CTTP_EDONE with @c used stopping
 * where a pipelined message would begin; CTTP_EPROTO on a bad chunk; CTTP_ELIMIT
 * when the trailers exceed the head budget.
 */
[[nodiscard]] cttp_result
cttp_body_next(cttp_body_decoder* d, char const* data, size_t len, size_t* used, cttp_str* span);

/**
 * @brief A caller-owned output buffer, with the failure of the first write kept
 * for the caller to inspect. Every entry point tolerates a null writer.
 */
typedef struct cttp_writer {
  char* data;      /**< Buffer. */
  size_t cap;      /**< Bytes in it. */
  size_t len;      /**< Bytes written so far. */
  cttp_result err; /**< CTTP_OK, CTTP_ENOSPC or CTTP_EINVAL. */
} cttp_writer;

/**
 * @brief Points a writer at caller memory; a null buffer gives a writer that
 * only reports failures.
 */
void cttp_writer_init(cttp_writer* w, char* data, size_t cap);
/**
 * @brief Rewinds @c len to 0 and clears @c err, keeping the buffer.
 */
void cttp_writer_reset(cttp_writer* w);
/**
 * @brief Bytes written so far.
 */
[[nodiscard]] size_t cttp_writer_len(cttp_writer const* w);
/**
 * @brief Bytes still free; a failed writer reports zero.
 */
[[nodiscard]] size_t cttp_writer_space(cttp_writer const* w);
/**
 * @brief Why a write failed.
 * @return CTTP_OK after a clean run, CTTP_ENOSPC for a full buffer, CTTP_EINVAL
 * for a rejected argument; a null writer reads as CTTP_EINVAL.
 */
[[nodiscard]] cttp_result cttp_writer_err(cttp_writer const* w);

/**
 * @brief Appends raw bytes.
 * @return False when the writer is null, already failed, or full.
 */
[[nodiscard]] bool cttp_put(cttp_writer* w, void const* data, size_t len);
/**
 * @brief Appends a borrowed view.
 */
[[nodiscard]] bool cttp_put_str(cttp_writer* w, cttp_str s);
/**
 * @brief Appends a decimal integer.
 */
[[nodiscard]] bool cttp_put_u64(cttp_writer* w, uint64_t value);
/**
 * @brief Appends a lower case hexadecimal integer, no prefix.
 */
[[nodiscard]] bool cttp_put_hex(cttp_writer* w, uint64_t value);
/**
 * @brief Appends a field line: the name, a colon and a space, the value, CRLF.
 * @return False with CTTP_EINVAL when the name is not a token or the value holds
 * a byte a field value may not carry.
 */
[[nodiscard]] bool cttp_put_field(cttp_writer* w, cttp_header f);
/**
 * @brief Appends one chunked-encoding chunk: size, CRLF, payload, CRLF.
 * @return False with CTTP_EINVAL for an empty payload, which would end the body.
 */
[[nodiscard]] bool cttp_put_chunk(cttp_writer* w, cttp_str payload);
/**
 * @brief Appends the last chunk: a zero size and the closing CRLF pair.
 */
[[nodiscard]] bool cttp_put_last_chunk(cttp_writer* w);

/**
 * @brief Length not known: chunked on HTTP/1.1, no Content-Length on HTTP/2 and 3.
 */
#define CTTP_LEN_NONE UINT64_MAX

/**
 * @brief Bits in cttp_head.flags.
 */
enum CTTP_ENUM_UINT {
  CTTP_H_KEEP_ALIVE = 1 << 0, /**< Send "Connection: keep-alive" rather than close. */
  CTTP_H_HEAD = 1 << 1,       /**< Response to HEAD: declare the length, send no body. */
  CTTP_H_UPGRADE = 1 << 2     /**< Send "Connection: Upgrade". */
};

/**
 * @brief One head, in either direction.
 *
 * Everything about a head that is not framing lives here: field order, the Date
 * rule, the bodyless rule and the HEAD rule are decided in cttp_head_put, so this
 * is the only place an HTTP/1.1 head is shaped.
 */
typedef struct cttp_head {
  unsigned status;           /**< Response direction; 0 writes a request instead. */
  cttp_str reason;           /**< Response; empty asks for the canonical phrase. */
  cttp_method method;        /**< Request direction. */
  cttp_str token;            /**< Request direction, the method token for CTTP_M_OTHER. */
  cttp_str target;           /**< Request direction, the request target. */
  cttp_str content_type;     /**< Empty writes no Content-Type field. */
  uint64_t len;              /**< CTTP_LEN_NONE means chunked (h1) or no CL (h2, h3). */
  cttp_header const* fields; /**< Extra fields, borrowed until the head is sent. */
  size_t field_count;        /**< How many of @c fields to write. */
  int64_t date;              /**< Unix seconds for the Date field; 0 writes none. */
  unsigned flags;            /**< CTTP_H_* bits. */
} cttp_head;

/**
 * @brief Writes a head. @c h->status != 0 writes a response, 0 writes a request.
 * @return False when the arguments are rejected or the writer is full.
 */
[[nodiscard]] bool cttp_head_put(cttp_writer* w, cttp_head const* h);

/**
 * @brief A body that is not in memory yet.
 *
 * @c read fills @p dst with at most @p cap bytes and returns how many it wrote; 0
 * means the body ended. It is called only while the output buffer has room, so it
 * never has to block or hold the whole body.
 */
typedef struct cttp_source {
  void* ctx;                                        /**< Passed to @c read. */
  size_t (*read)(void* ctx, char* dst, size_t cap); /**< Pulls bytes; 0 ends the body. */
} cttp_source;

/**
 * @brief Bits in cttp_reply.flags.
 */
enum CTTP_ENUM_UINT {
  CTTP_R_COPY = 1 << 0 /**< Copy the body into the connection buffer; borrow it otherwise. */
};

/**
 * @brief One reply value for every transport: HTTP/1.1, HTTP/2 and HTTP/3 consume
 * the same struct.
 *
 * Three body shapes: a borrowed view (the default), a copy (CTTP_R_COPY) or a pull
 * source (a non-null @c source.read, which wins over @c body). For a one-shot body
 * leave @c head.len at 0 and let the server fill it in from @c body.len; for a
 * source set @c head.len to CTTP_LEN_NONE (chunked on h1, no Content-Length on h2)
 * or to the exact total.
 */
typedef struct cttp_reply {
  cttp_head head;     /**< Status, fields and framing. */
  cttp_str body;      /**< One-shot body, borrowed unless CTTP_R_COPY. */
  cttp_source source; /**< Streaming body; wins when @c source.read is set. */
  unsigned flags;     /**< CTTP_R_COPY. */
} cttp_reply;

#endif
