/**
 * @file core.h
 * @brief HTTP/1.1 parsing and composing over borrowed bytes.
 */
#ifndef CTTP_CORE_H
#define CTTP_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cttp/port.h"

#define CTTP_VERSION_MAJOR 0
#define CTTP_VERSION_MINOR 5
#define CTTP_VERSION_PATCH 2
#define CTTP_VERSION_STRING "0.5.2"

/**
 * @brief The layout of a configuration struct, as the header that compiled the
 * caller knew it.
 *
 * Every configuration struct begins with this word and a call reads only the
 * fields that word covers: a zero, or a value newer than this library knows, is
 * refused before any other field is read, so a caller written for a later
 * header learns that this library is older instead of having its tail read as
 * fields. Adding a field to a struct that already shipped is a new value here,
 * never a silent change under the old one; the structs a caller allocates whole
 * carry no word, because by then the space is already reserved.
 */
#define CTTP_ABI_VERSION 1

#if CTTP_MSVC_C23
  #define CTTP_HEADERS_DEFAULT ((size_t)32)
  #define CTTP_HEAD_BYTES_DEFAULT ((size_t)16384)
  #define CTTP_HTTP_DATE_LEN ((size_t)29)
#else
static constexpr size_t CTTP_HEADERS_DEFAULT = 32;
static constexpr size_t CTTP_HEAD_BYTES_DEFAULT = 16384;
static constexpr size_t CTTP_HTTP_DATE_LEN = 29;
#endif

/**
 * @brief Borrowed bytes, not NUL terminated.
 *
 * Valid only while the buffer it came from is alive and has not moved; the
 * library never copies into it.
 */
typedef struct cttp_str {
  char const* data; /**< CTTP_NULL in an empty view. */
  size_t len;
} cttp_str;

/**
 * @brief A cttp_str over a string literal, its length counted at compile time.
 */
#define CTTP_LIT(lit) ((cttp_str){.data = (lit), .len = sizeof(lit) - 1})

#define CTTP_NIL ((cttp_str){.data = CTTP_NULL, .len = 0})

/**
 * @brief The same two as constant initializers, for file-scope tables: a
 * compound literal is not a constant expression, which C23 still requires there.
 */
#define CTTP_LIT_INIT(lit) {(lit), sizeof(lit) - 1}
#define CTTP_NIL_INIT {CTTP_NULL, 0}

/**
 * @param cstr  A null pointer yields CTTP_NIL.
 * @return The bytes before the terminator, borrowed from @p cstr.
 */
[[nodiscard]] CTTP_API cttp_str cttp_s(char const* cstr);

/**
 * @brief Return code of every entry point.
 */
typedef enum cttp_result CTTP_ENUM_INT {
  CTTP_OK = 0,
  CTTP_NEED_MORE = 1,    /**< The input is incomplete: feed more bytes and retry. */
  CTTP_EDONE = 2,        /**< The exchange or the body ended. */
  CTTP_EPROTO = 3,       /**< Malformed input, as the protocol defines it. */
  CTTP_EUNSUPPORTED = 4, /**< Well formed, but this library declines it. */
  CTTP_ELIMIT = 5,       /**< A caller-supplied capacity ran out. */
  CTTP_EOVERFLOW = 6,    /**< A value does not fit the type it would be stored in. */
  CTTP_ENOSPC = 7,       /**< The write buffer is full. */
  CTTP_EINVAL = 8,
  CTTP_ECLOSED = 9,      /**< The peer closed the connection in order. */
  CTTP_ETIMEDOUT = 10    /**< A deadline the caller set ran out. */
} cttp_result;

/**
 * @return One of "CTTP_OK"..."CTTP_ECLOSED", or "CTTP_EUNKNOWN".
 */
[[nodiscard]] CTTP_API cttp_str cttp_result_name(cttp_result r);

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
[[nodiscard]] CTTP_API cttp_str cttp_method_name(cttp_method m);

/**
 * @brief The method a token names, case sensitively as RFC 9110 requires.
 * @return CTTP_M_OTHER for a token this library does not know.
 */
[[nodiscard]] CTTP_API cttp_method cttp_method_of(cttp_str token);

[[nodiscard]] CTTP_API bool cttp_method_is_idempotent(cttp_method m);

[[nodiscard]] CTTP_API bool cttp_method_allows_body(cttp_method m);

typedef enum cttp_body_kind CTTP_ENUM_UCHAR {
  CTTP_BODY_NONE = 0,
  CTTP_BODY_LENGTH,
  CTTP_BODY_CHUNKED,
  CTTP_BODY_EOF
} cttp_body_kind;

typedef struct cttp_body {
  cttp_body_kind kind;
  uint64_t len; /**< Byte count for CTTP_BODY_LENGTH, 0 otherwise. */
} cttp_body;

typedef struct cttp_header {
  cttp_str name;
  cttp_str value; /**< Field value, with leading and trailing OWS already gone. */
} cttp_header;

typedef struct cttp_addr {
  char const* host;    /**< Null or "" binds every interface. */
  unsigned short port; /**< Port, in host order. */
} cttp_addr;

/**
 * @brief A numeric address: what a dial takes once the caller has resolved a
 * name, because resolving one is not this library's job.
 */
typedef struct cttp_ip {
  unsigned short port;     /**< Port, in host order. */
  unsigned char family;    /**< 4 or 6; 0 is "no address". */
  unsigned char bytes[16]; /**< Network order; IPv4 uses the first four. */
} cttp_ip;

[[nodiscard]] CTTP_API bool cttp_eq(cttp_str a, cttp_str b);

/**
 * @brief Equality under the ASCII case folding field names use.
 */
[[nodiscard]] CTTP_API bool cttp_eq_ci(cttp_str a, cttp_str b);

/**
 * @brief The same view, without leading and trailing SP or HTAB.
 */
[[nodiscard]] CTTP_API cttp_str cttp_trim(cttp_str s);

/**
 * @brief True when every byte is legal in a token (RFC 9110 5.6.2), and the
 * view is not empty.
 */
[[nodiscard]] CTTP_API bool cttp_is_token(cttp_str s);

/**
 * @brief True when every byte is legal in a field value or reason phrase
 * (HTAB, VCHAR, obs-text).
 */
[[nodiscard]] CTTP_API bool cttp_is_field(cttp_str s);

/**
 * @brief True when every byte is legal in a request target: printable, without
 * SP, HTAB or DEL.
 */
[[nodiscard]] CTTP_API bool cttp_is_target(cttp_str s);

/**
 * @param s    Digits only; anything else is CTTP_EINVAL.
 * @param out  Receives the value.
 * @return CTTP_OK, CTTP_EINVAL, or CTTP_EOVERFLOW when the digits exceed
 * UINT64_MAX.
 */
[[nodiscard]] CTTP_API cttp_result cttp_u64(cttp_str s, uint64_t* out);

/**
 * @brief ASCII only: every other byte comes back unchanged.
 */
[[nodiscard]] CTTP_API unsigned char cttp_lower(unsigned char c);

/**
 * @param list    The whole field value.
 * @param cursor  Starts at 0; advanced past the item that was returned.
 * @param item    The item, OWS trimmed; empty when the list holds an empty one.
 * @return False once the list is exhausted, so a trailing comma stays visible.
 */
[[nodiscard]] CTTP_API bool cttp_list_next(cttp_str list, size_t* cursor, cttp_str* item);

/**
 * @brief True when the list contains the token, ignoring case.
 */
[[nodiscard]] CTTP_API bool cttp_list_has(cttp_str list, cttp_str token);

/**
 * @param value  Receives the value; may be null.
 * @return True when the field is present, even with an empty value: a get that
 * returned a view could not tell that from a miss.
 */
[[nodiscard]] CTTP_API bool cttp_field_find(cttp_header const* fields, size_t count, cttp_str name, cttp_str* value);

/**
 * @brief Visits the fields with one name, duplicates included.
 * @param cursor  Starts at 0; advanced past the field that was returned.
 * @return False once no field with that name is left.
 */
[[nodiscard]] CTTP_API bool cttp_field_next(cttp_header const* fields, size_t count, cttp_str name, size_t* cursor, cttp_str* value);

enum CTTP_ENUM_UINT {
  CTTP_F_KEEP_ALIVE = 1 << 0,
  CTTP_F_UPGRADE = 1 << 1,
  CTTP_F_CONTINUE = 1 << 2,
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
  cttp_header* fields; /**< In: caller storage. */
  size_t field_cap;    /**< In: slots in @c fields. */
  size_t field_count;  /**< Out: fields actually parsed. */
  cttp_method method;
  cttp_str token;      /**< Method token as sent, so CTTP_M_OTHER keeps its spelling. */
  cttp_str target;     /**< Request target, path and query together. */
  cttp_str path;
  cttp_str query;
  cttp_body body;
  unsigned minor;  /**< Minor version: 1 for HTTP/1.1. */
  unsigned flags;
  size_t head_len; /**< Out: bytes of head consumed. */
} cttp_req;

/**
 * @brief A parsed response, with the same storage rule as cttp_req.
 */
typedef struct cttp_res {
  cttp_header* fields; /**< In: caller storage. */
  size_t field_cap;    /**< In: slots in @c fields. */
  size_t field_count;  /**< Out: fields actually parsed. */
  unsigned status;
  cttp_str reason;     /**< Reason phrase, as sent; may be empty. */
  cttp_body body;
  unsigned minor;      /**< Minor version: 1 for HTTP/1.1. */
  unsigned flags;
  size_t head_len;     /**< Out: bytes of head consumed. */
} cttp_res;

/**
 * @return CTTP_OK once the head is whole, CTTP_NEED_MORE while it is not,
 * CTTP_EPROTO for a malformed head, CTTP_ELIMIT when @c field_cap runs out or
 * the head passes CTTP_HEAD_BYTES_DEFAULT. Every view borrows @p data.
 */
[[nodiscard]] CTTP_API cttp_result cttp_req_parse(cttp_req* r, char const* data, size_t len);

/**
 * @brief Parses a response head, on the same terms as cttp_req_parse.
 */
[[nodiscard]] CTTP_API cttp_result cttp_res_parse(cttp_res* r, char const* data, size_t len);

/**
 * @brief Drops the body a response's framing headers describe, for replies to a
 * HEAD request where that body is absent.
 */
CTTP_API void cttp_res_skip_body(cttp_res* r);

/**
 * @brief Fills method, token, target, path, query and body framing from a decoded
 * field list, and applies the pseudo-header rules.
 *
 * This is the entry point for a transport that decodes a field list instead of
 * text, such as HTTP/2 or HTTP/3: @c r->fields and @c r->field_count must be set
 * before the call.
 */
[[nodiscard]] CTTP_API cttp_result cttp_req_from_fields(cttp_req* r);

/**
 * @brief True when a status may carry a body: 200 and above, bar 204 and 304.
 */
[[nodiscard]] CTTP_API bool cttp_status_body(unsigned status);

/**
 * @brief The canonical reason phrase for a status.
 * @return The phrase, or CTTP_NIL for a code this table lacks.
 */
[[nodiscard]] CTTP_API cttp_str cttp_reason(unsigned status);

/**
 * @brief Formats an IMF-fixdate HTTP-date.
 * @param unix_seconds  Seconds since the epoch; clamped to years 0-9999.
 * @param out           Buffer of CTTP_HTTP_DATE_LEN bytes.
 * @return Bytes written, CTTP_HTTP_DATE_LEN, with no terminator; 0 when @p out
 * is null. Integer math only: no clock, no locale.
 */
[[nodiscard]] CTTP_API size_t cttp_date_format(int64_t unix_seconds, char out[CTTP_HTTP_DATE_LEN]);

typedef enum cttp_chunk_state CTTP_ENUM_UCHAR {
  CTTP_CH_SIZE_FIRST = 0,
  CTTP_CH_SIZE_HEX,
  CTTP_CH_SIZE_OWS,
  CTTP_CH_SIZE_EXT,
  CTTP_CH_SIZE_LF,
  CTTP_CH_DATA,
  CTTP_CH_DATA_CR,
  CTTP_CH_DATA_LF,
  CTTP_CH_TRAILER,
  CTTP_CH_DONE
} cttp_chunk_state;

/**
 * @brief Decoder state, caller owned, driven by cttp_body_next.
 */
typedef struct cttp_body_decoder {
  cttp_body_kind kind;
  cttp_chunk_state chunk_state;
  uint64_t remaining; /**< Bytes still expected in the current chunk. */
  size_t trailer_bytes;
  bool at_line_start;
  bool done;
} cttp_body_decoder;

CTTP_API void cttp_body_init(cttp_body_decoder* d, cttp_body const* body);

/**
 * @param used  Receives how much of @p data the call consumed.
 * @param span  Receives a view of payload, never a copy.
 * @return CTTP_OK with a non-empty @p span, @c used covering framing plus that
 * span; CTTP_NEED_MORE with @c used telling how much framing was absorbed (keep
 * @c data+used and append the next read to it); CTTP_EDONE with @c used stopping
 * where a pipelined message would begin; CTTP_EPROTO on a bad chunk; CTTP_ELIMIT
 * when the trailers exceed the head budget.
 */
[[nodiscard]] CTTP_API cttp_result cttp_body_next(cttp_body_decoder* d, char const* data, size_t len, size_t* used, cttp_str* span);

/**
 * @brief A caller-owned output buffer, with the failure of the first write kept
 * for the caller to inspect. Every entry point tolerates a null writer.
 */
typedef struct cttp_writer {
  char* data;
  size_t cap;
  size_t len;
  cttp_result err;
} cttp_writer;

/**
 * @brief Points a writer at caller memory; a null buffer gives a writer that
 * only reports failures.
 */
CTTP_API void cttp_writer_init(cttp_writer* w, char* data, size_t cap);

/**
 * @brief Rewinds @c len to 0 and clears @c err, keeping the buffer.
 */
CTTP_API void cttp_writer_reset(cttp_writer* w);

[[nodiscard]] CTTP_API size_t cttp_writer_len(cttp_writer const* w);

/**
 * @brief Bytes still free; a failed writer reports zero.
 */
[[nodiscard]] CTTP_API size_t cttp_writer_space(cttp_writer const* w);

/**
 * @brief Why a write failed.
 * @return CTTP_OK after a clean run, CTTP_ENOSPC for a full buffer, CTTP_EINVAL
 * for a rejected argument; a null writer reads as CTTP_EINVAL.
 */
[[nodiscard]] CTTP_API cttp_result cttp_writer_err(cttp_writer const* w);

/**
 * @brief Appends raw bytes.
 * @return False when the writer is null, already failed, or full.
 */
[[nodiscard]] CTTP_API bool cttp_put(cttp_writer* w, void const* data, size_t len);

[[nodiscard]] CTTP_API bool cttp_put_str(cttp_writer* w, cttp_str s);

[[nodiscard]] CTTP_API bool cttp_put_u64(cttp_writer* w, uint64_t value);

/**
 * @brief Appends a lower case hexadecimal integer, no prefix.
 */
[[nodiscard]] CTTP_API bool cttp_put_hex(cttp_writer* w, uint64_t value);

/**
 * @brief Appends a field line: the name, a colon and a space, the value, CRLF.
 * @return False with CTTP_EINVAL when the name is not a token or the value holds
 * a byte a field value may not carry.
 */
[[nodiscard]] CTTP_API bool cttp_put_field(cttp_writer* w, cttp_header f);

/**
 * @brief Appends one chunked-encoding chunk: size, CRLF, payload, CRLF.
 * @return False with CTTP_EINVAL for an empty payload, which would end the body.
 */
[[nodiscard]] CTTP_API bool cttp_put_chunk(cttp_writer* w, cttp_str payload);

[[nodiscard]] CTTP_API bool cttp_put_last_chunk(cttp_writer* w);

/**
 * @brief Length not known: chunked on HTTP/1.1, no Content-Length on HTTP/2 and 3.
 */
#define CTTP_LEN_NONE UINT64_MAX

enum CTTP_ENUM_UINT {
  CTTP_H_KEEP_ALIVE = 1 << 0,
  CTTP_H_HEAD = 1 << 1, /**< Response to HEAD: declare the length, send no body. */
  CTTP_H_UPGRADE = 1 << 2
};

/**
 * @brief One head, in either direction.
 *
 * @c status picks the direction: non-zero writes a response, 0 writes a request
 * from @c method, @c token and @c target. Field order, the Date rule, the
 * bodyless rule, the request framing rule and the HEAD rule are decided in
 * cttp_head_put, so this is the only place an HTTP/1.1 head is shaped.
 */
typedef struct cttp_head {
  unsigned status;
  cttp_str reason;           /**< Empty asks for the canonical phrase. */
  cttp_method method;
  cttp_str token;            /**< The method token when @c method is CTTP_M_OTHER. */
  cttp_str target;
  cttp_str authority;        /**< Request only: the Host field; empty writes none. */
  cttp_str content_type;     /**< Empty writes no Content-Type field. */
  uint64_t len;              /**< CTTP_LEN_NONE means chunked (h1) or no CL (h2, h3). */
  cttp_header const* fields; /**< Extra fields, borrowed until the head is sent. */
  size_t field_count;
  int64_t date;              /**< Unix seconds for the Date field; 0 writes none. */
  unsigned flags;
} cttp_head;

/**
 * @return False when the arguments are rejected or the writer is full.
 */
[[nodiscard]] CTTP_API bool cttp_head_put(cttp_writer* w, cttp_head const* h);

/**
 * @brief A body that is not in memory yet.
 *
 * @c read writes at most @p cap bytes into @p dst and reports how many through
 * @p written: CTTP_OK with a count above zero is payload, CTTP_OK with zero is
 * read as CTTP_NEED_MORE, CTTP_NEED_MORE means nothing is ready yet, CTTP_EDONE
 * ends the body, and any other code fails the exchange. It is called only while
 * the output buffer has room, and only on the thread that owns the connection,
 * so it never has to block and needs no lock.
 */
typedef struct cttp_source {
  void* ctx;
  cttp_result (*read)(void* ctx, char* dst, size_t cap, size_t* written); /**< Pulls bytes; CTTP_EDONE ends the body with @c written at zero. */
} cttp_source;

enum CTTP_ENUM_UINT {
  CTTP_M_COPY = 1 << 0 /**< Copy the body into the connection buffer; borrow it otherwise. */
};

/**
 * @brief One message in either direction: HTTP/1.1, HTTP/2 and HTTP/3 consume the
 * same struct.
 *
 * A server fills it as a reply and a client as a request; nothing here has a
 * direction, which is why there is one type and not two.
 *
 * Three body shapes: a borrowed view (the default), a copy (CTTP_M_COPY) or a pull
 * source (a non-null @c source.read, which wins over @c body). For a one-shot body
 * leave @c head.len at 0 and let the server fill it in from @c body.len; for a
 * source set @c head.len to CTTP_LEN_NONE (chunked on h1, no Content-Length on h2)
 * or to the exact total.
 */
typedef struct cttp_message {
  cttp_head head;
  cttp_str body; /**< One-shot body, borrowed unless CTTP_M_COPY. */
  cttp_source source;
  unsigned flags;
} cttp_message;

#endif
