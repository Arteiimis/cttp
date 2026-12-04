/* cttp - zero-copy HTTP/1.1 message handling in C23. */
#ifndef CTTP_CTTP_H
#define CTTP_CTTP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cttp/cttp_port.h"

#define CTTP_VERSION_MAJOR 0
#define CTTP_VERSION_MINOR 2
#define CTTP_VERSION_PATCH 0
#define CTTP_VERSION_STRING "0.2.0"

/* MSVC has no constexpr, and a `static const size_t` is not a constant
   expression in C, so on that compiler these have to be macros. The cast keeps
   the type and keeps them usable as array bounds, which constexpr gives you on
   every other compiler. */
#if CTTP_MSVC_C23
  #define CTTP_HEADERS_DEFAULT ((size_t)32)
  #define CTTP_HEAD_BYTES_DEFAULT ((size_t)16384)
  #define CTTP_HTTP_DATE_LEN ((size_t)29)
#else
constexpr size_t CTTP_HEADERS_DEFAULT = 32;
constexpr size_t CTTP_HEAD_BYTES_DEFAULT = 16384;
constexpr size_t CTTP_HTTP_DATE_LEN = 29;
#endif

/* ---------------------------------------------------------------- values */

/* Borrowed bytes, not NUL terminated, valid only while the source buffer is
   alive and has not moved. Nothing in this library ever copies into it. */
typedef struct cttp_str {
  char const* data;
  size_t len;
} cttp_str;

/* A literal: the compiler knows the length, so this costs nothing. */
#define CTTP_LIT(lit) ((cttp_str){.data = (lit), .len = sizeof(lit) - 1})

#define CTTP_NIL ((cttp_str){.data = CTTP_NULL, .len = 0})

/* The same two for a static initializer: C23 wants a constant expression there
   and a compound literal is not one, which gcc reports under -Wpedantic and
   MSVC refuses outright. */
#define CTTP_LIT_INIT(lit) {(lit), sizeof(lit) - 1}
#define CTTP_NIL_INIT {CTTP_NULL, 0}

/* A runtime C string: one strlen, visible at the call site. */
[[nodiscard]] cttp_str cttp_s(char const* cstr);

typedef enum cttp_result CTTP_ENUM_INT {
  CTTP_OK = 0,
  CTTP_NEED_MORE = 1,
  CTTP_EDONE = 2,
  CTTP_EPROTO = 3,
  CTTP_EUNSUPPORTED = 4,
  CTTP_ELIMIT = 5,
  CTTP_EOVERFLOW = 6,
  CTTP_ENOSPC = 7,
  CTTP_EINVAL = 8,
  CTTP_ECLOSED = 9
} cttp_result;

[[nodiscard]] cttp_str cttp_result_name(cttp_result r);

typedef enum cttp_method CTTP_ENUM_UCHAR {
  CTTP_M_OTHER = 0,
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

[[nodiscard]] cttp_str cttp_method_name(cttp_method m);
[[nodiscard]] cttp_method cttp_method_of(cttp_str token);
[[nodiscard]] bool cttp_method_is_idempotent(cttp_method m);
[[nodiscard]] bool cttp_method_allows_body(cttp_method m);

typedef enum cttp_body_kind CTTP_ENUM_UCHAR {
  CTTP_BODY_NONE = 0,
  CTTP_BODY_LENGTH,
  CTTP_BODY_CHUNKED,
  CTTP_BODY_EOF
} cttp_body_kind;

typedef struct cttp_body {
  cttp_body_kind kind;
  uint64_t len;
} cttp_body;

typedef struct cttp_header {
  cttp_str name;
  cttp_str value;
} cttp_header;

/* Something a socket connects to. A value, so the core header can carry it. */
typedef struct cttp_addr {
  char const* host; /* null or "" binds every interface */
  unsigned short port;
} cttp_addr;

/* -------------------------------------------------------------- helpers */

[[nodiscard]] bool cttp_eq(cttp_str a, cttp_str b);
[[nodiscard]] bool cttp_eq_ci(cttp_str a, cttp_str b);
[[nodiscard]] cttp_str cttp_trim(cttp_str s);
[[nodiscard]] bool cttp_is_token(cttp_str s);
/* True when every byte is legal in a field value or reason phrase
   (HTAB, VCHAR, obs-text); the parser and the writer share this one rule. */
[[nodiscard]] bool cttp_is_field(cttp_str s);
/* True when every byte is legal in a request-target (printable, no SP/HTAB, no DEL). */
[[nodiscard]] bool cttp_is_target(cttp_str s);
[[nodiscard]] cttp_result cttp_u64(cttp_str s, uint64_t* out);
[[nodiscard]] unsigned char cttp_lower(unsigned char c);

/* Split a comma separated list: *cursor starts at 0, OWS is trimmed off every
   item, empty items are returned as empty views, and a trailing comma yields
   one final empty item so "1," is not silently accepted. */
[[nodiscard]] bool cttp_list_next(cttp_str list, size_t* cursor, cttp_str* item);
[[nodiscard]] bool cttp_list_has(cttp_str list, cttp_str token);

/* Case-insensitive lookup, true when the field is there. A field present with
   an empty value (*value.len == 0) is a hit, which a get would hide. */
[[nodiscard]] bool
cttp_field_find(cttp_header const* fields, size_t count, cttp_str name, cttp_str* value);

/* *cursor starts at 0 and is advanced past each hit, so duplicates are reachable. */
[[nodiscard]] bool cttp_field_next(
  cttp_header const* fields,
  size_t count,
  cttp_str name,
  size_t* cursor,
  cttp_str* value
);

/* -------------------------------------------------------------- messages */

/* Request flags. */
enum CTTP_ENUM_UINT {
  CTTP_F_KEEP_ALIVE = 1 << 0,
  CTTP_F_UPGRADE = 1 << 1,
  CTTP_F_CONTINUE = 1 << 2,
  /* "Transfer-Encoding: gzip, chunked": chunked is handled, gzip is left to you. */
  CTTP_F_OTHER_CODING = 1 << 3,
  /* response direction: 1xx, the final response still follows */
  CTTP_F_INFORMATIONAL = 1 << 4
};

/* The field storage lives in the message, so a parse needs no storage
   arguments and a caller cannot pass a capacity that does not match. */
typedef struct cttp_req {
  cttp_header* fields; /* in: caller storage */
  size_t field_cap;    /* in */
  size_t field_count;  /* out */
  cttp_method method;
  /* Raw token, so CTTP_M_OTHER keeps its original spelling. */
  cttp_str token;
  cttp_str target;
  cttp_str path;
  cttp_str query;
  cttp_body body;
  unsigned minor;
  unsigned flags;  /* CTTP_F_KEEP_ALIVE | CTTP_F_UPGRADE | CTTP_F_CONTINUE | ... */
  size_t head_len; /* out */
} cttp_req;

typedef struct cttp_res {
  cttp_header* fields;
  size_t field_cap;
  size_t field_count;
  unsigned status;
  cttp_str reason;
  cttp_body body;
  unsigned minor;
  unsigned flags;
  size_t head_len;
} cttp_res;

/* Requires the complete head at `data`; CTTP_ELIMIT means the fields ran out of
   room. Every parsed view borrows `data`. */
[[nodiscard]] cttp_result cttp_req_parse(cttp_req* r, char const* data, size_t len);
[[nodiscard]] cttp_result cttp_res_parse(cttp_res* r, char const* data, size_t len);

/* For responses to HEAD, whose framing headers describe an absent body. */
void cttp_res_skip_body(cttp_res* r);

/* Fills method, token, target, path, query and body framing from a decoded field
   list, and owns the pseudo-header rules: shared by h2, h3 and any other
   transport that decodes a field list instead of text. r->fields and
   r->field_count must be set first. */
[[nodiscard]] cttp_result cttp_req_from_fields(cttp_req* r);

/* --------------------------------------------------------------- status */

[[nodiscard]] bool cttp_status_body(unsigned status);
[[nodiscard]] cttp_str cttp_reason(unsigned status);

/* Writes CTTP_HTTP_DATE_LEN bytes, uses integer math only: no clock, no locale. */
[[nodiscard]] size_t cttp_date_format(int64_t unix_seconds, char out[CTTP_HTTP_DATE_LEN]);

/* --------------------------------------------------------- body decoder */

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

typedef struct cttp_body_decoder {
  cttp_body_kind kind;
  /* chunked only; the other kinds dispatch on kind and ignore it */
  cttp_chunk_state chunk_state;
  uint64_t remaining;
  size_t trailer_bytes;
  bool at_line_start;
  bool done;
} cttp_body_decoder;

void cttp_body_init(cttp_body_decoder* d, cttp_body const* body);

/* Yields slices of `data`, never a copy.
   CTTP_OK: *span is non-empty, *used covers framing plus that span.
   CTTP_NEED_MORE: *used tells how much framing was absorbed; keep
     `data + *used` and append the next read to it.
   CTTP_EDONE: *used stops where a pipelined message would begin. */
[[nodiscard]] cttp_result
cttp_body_next(cttp_body_decoder* d, char const* data, size_t len, size_t* used, cttp_str* span);

/* ---------------------------------------------------------------- writer */

typedef struct cttp_writer {
  char* data;
  size_t cap;
  size_t len;
  /* Why a write failed: CTTP_ENOSPC for a full buffer, CTTP_EINVAL for a
     rejected argument. Every entry point tolerates a null writer. */
  cttp_result err;
} cttp_writer;

void cttp_writer_init(cttp_writer* w, char* data, size_t cap);
void cttp_writer_reset(cttp_writer* w);
[[nodiscard]] size_t cttp_writer_len(cttp_writer const* w);
/* Bytes still free; a failed writer reports zero. */
[[nodiscard]] size_t cttp_writer_space(cttp_writer const* w);
[[nodiscard]] cttp_result cttp_writer_err(cttp_writer const* w);

[[nodiscard]] bool cttp_put(cttp_writer* w, void const* data, size_t len);
[[nodiscard]] bool cttp_put_str(cttp_writer* w, cttp_str s);
[[nodiscard]] bool cttp_put_u64(cttp_writer* w, uint64_t value);
[[nodiscard]] bool cttp_put_hex(cttp_writer* w, uint64_t value);
[[nodiscard]] bool cttp_put_field(cttp_writer* w, cttp_header f);
[[nodiscard]] bool cttp_put_chunk(cttp_writer* w, cttp_str payload);
[[nodiscard]] bool cttp_put_last_chunk(cttp_writer* w);

/* ------------------------------------------------------------------ head */

/* CTTP_LEN_NONE means "length not known": chunked on h1, no Content-Length on
   h2 and h3. */
#define CTTP_LEN_NONE UINT64_MAX

enum CTTP_ENUM_UINT {
  CTTP_H_KEEP_ALIVE = 1 << 0,
  /* Response to a HEAD request: declare the length, send no body. */
  CTTP_H_HEAD = 1 << 1,
  CTTP_H_UPGRADE = 1 << 2
};

/* One head, both directions: status != 0 writes a response, status == 0 writes
   a request. Field order, the Date rule, the bodyless rule and the HEAD rule
   live in cttp_head_put, so the h1 encoder is the only place that decides them. */
typedef struct cttp_head {
  unsigned status;           /* response; 0 in the request direction */
  cttp_str reason;           /* response; empty -> the canonical phrase */
  cttp_method method;        /* request direction */
  cttp_str token;            /* request direction, method token when CTTP_M_OTHER */
  cttp_str target;           /* request direction */
  cttp_str content_type;     /* empty -> no field */
  uint64_t len;              /* CTTP_LEN_NONE -> chunked (h1), no CL (h2/h3) */
  cttp_header const* fields; /* extra fields, borrowed until sent */
  size_t field_count;
  int64_t date;              /* 0 -> no Date field */
  unsigned flags;            /* CTTP_H_KEEP_ALIVE | CTTP_H_HEAD | CTTP_H_UPGRADE */
} cttp_head;

[[nodiscard]] bool cttp_head_put(cttp_writer* w, cttp_head const* h);

/* ------------------------------------------------------------------ reply */

/* A body that is not in memory yet: read() fills dst with at most cap bytes and
   returns how many it wrote, 0 means the body ended. It is called only while the
   output buffer has room, so it never has to block or buffer the whole body. */
typedef struct cttp_source {
  void* ctx;
  size_t (*read)(void* ctx, char* dst, size_t cap);
} cttp_source;

enum CTTP_ENUM_UINT {
  /* Copy body into the connection buffer now; borrowed otherwise. */
  CTTP_R_COPY = 1 << 0
};

/* One reply value, three body shapes: a borrowed view (the default), a copy
   (CTTP_R_COPY) or a pull source. Transport neutral, so h1, h2 and h3 all
   consume it. Length rule: leave head.len at 0 for a one-shot body and the
   server fills it from body.len; for a source set head.len to CTTP_LEN_NONE
   (chunked on h1, no Content-Length on h2) or to the exact total. */
typedef struct cttp_reply {
  cttp_head head;
  cttp_str body;      /* one shot; borrowed unless CTTP_R_COPY */
  cttp_source source; /* streaming; wins when read is set */
  unsigned flags;     /* CTTP_R_COPY */
} cttp_reply;

#endif
