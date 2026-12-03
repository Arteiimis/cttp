/* cttp - zero-copy HTTP/1.1 message handling in C23. */
#ifndef CTTP_CTTP_H
#define CTTP_CTTP_H

#include <stddef.h>
#include <stdint.h>

#define CTTP_VERSION_MAJOR 0
#define CTTP_VERSION_MINOR 1
#define CTTP_VERSION_PATCH 0
#define CTTP_VERSION_STRING "0.1.0"

constexpr size_t CTTP_HEADERS_DEFAULT = 32;
constexpr size_t CTTP_HEAD_BYTES_DEFAULT = 16384;
constexpr size_t CTTP_HTTP_DATE_LEN = 29;

/* Borrowed bytes, not NUL terminated, valid only while the source buffer is
   alive and has not moved. Nothing in this library ever copies into it. */
struct cttp_str {
  char const* data;
  size_t len;
};

#define CTTP_SLIT(literal) ((struct cttp_str){.data = (literal), .len = sizeof(literal) - 1})
#define CTTP_STR_EMPTY ((struct cttp_str){.data = nullptr, .len = 0})

enum cttp_result : int {
  CTTP_OK = 0,
  CTTP_NEED_MORE = 1,
  CTTP_EDONE = 2,
  CTTP_EPROTO = 3,
  CTTP_EUNSUPPORTED = 4,
  CTTP_ELIMIT = 5,
  CTTP_EOVERFLOW = 6,
  CTTP_ENOSPC = 7,
  CTTP_EINVAL = 8
};

[[nodiscard]] struct cttp_str cttp_result_name(enum cttp_result r);

enum cttp_method : unsigned char {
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
};

[[nodiscard]] struct cttp_str cttp_method_name(enum cttp_method m);
[[nodiscard]] enum cttp_method cttp_method_from_str(struct cttp_str token);
[[nodiscard]] bool cttp_method_is_idempotent(enum cttp_method m);
[[nodiscard]] bool cttp_method_allows_body(enum cttp_method m);

[[nodiscard]] bool cttp_str_eq(struct cttp_str a, struct cttp_str b);
[[nodiscard]] bool cttp_str_eq_ci(struct cttp_str a, struct cttp_str b);
[[nodiscard]] bool cttp_str_eq_cstr(struct cttp_str a, char const* b);
[[nodiscard]] struct cttp_str cttp_str_trim(struct cttp_str s);
[[nodiscard]] bool cttp_str_is_token(struct cttp_str s);
[[nodiscard]] enum cttp_result cttp_str_to_u64(struct cttp_str s, uint64_t* out);

[[nodiscard]] bool cttp_token_list_has(struct cttp_str list, struct cttp_str token);

/* Split a comma separated list: *cursor starts at 0, OWS is trimmed off every
   item, empty items are returned as empty views, and a trailing comma yields
   one final empty item so "1," is not silently accepted. */
[[nodiscard]] bool cttp_next_list_item(struct cttp_str list, size_t* cursor, struct cttp_str* item);

enum cttp_body_kind : unsigned char {
  CTTP_BODY_NONE = 0,
  CTTP_BODY_LENGTH,
  CTTP_BODY_CHUNKED,
  CTTP_BODY_EOF
};

struct cttp_body_info {
  enum cttp_body_kind kind;
  uint64_t length;
  /* "Transfer-Encoding: gzip, chunked": chunked is handled, gzip is left to you. */
  bool has_other_coding;
};

struct cttp_header {
  struct cttp_str name;
  struct cttp_str value;
};

/* Case-insensitive lookup, true when the field is there. A field present with
   an empty value (*value.len == 0) is a hit, which cttp_header_get cannot say. */
[[nodiscard]] bool cttp_header_find(
  const struct cttp_header* fields,
  size_t count,
  struct cttp_str name,
  struct cttp_str* value
);

[[nodiscard]] struct cttp_str
cttp_header_get(const struct cttp_header* fields, size_t count, struct cttp_str name);

/* *cursor starts at 0 and is advanced past each hit, so duplicates are reachable. */
[[nodiscard]] bool cttp_header_next(
  const struct cttp_header* fields,
  size_t count,
  struct cttp_str name,
  size_t* cursor,
  struct cttp_str* value
);

struct cttp_request {
  enum cttp_method method;
  /* Raw token, so CTTP_M_OTHER keeps its original spelling. */
  struct cttp_str method_token;
  struct cttp_str target;
  struct cttp_str path;
  struct cttp_str query;
  unsigned minor;
  struct cttp_body_info body;
  bool keep_alive;
  bool wants_upgrade;
  bool expect_continue;
  size_t head_len;
  size_t header_count;
};

/* Requires the complete head at `buf`; cttp_head_scan() finds its length while
   reading. CTTP_ELIMIT means `fields` ran out of room. */
[[nodiscard]] enum cttp_result cttp_request_parse(
  char const* buf,
  size_t len,
  struct cttp_request* out,
  struct cttp_header* fields,
  size_t field_cap
);

struct cttp_response {
  unsigned status;
  struct cttp_str reason;
  unsigned minor;
  struct cttp_body_info body;
  bool keep_alive;
  /* 1xx: the final response still follows on this connection. */
  bool is_informational;
  size_t head_len;
  size_t header_count;
};

[[nodiscard]] enum cttp_result cttp_response_parse(
  char const* buf,
  size_t len,
  struct cttp_response* out,
  struct cttp_header* fields,
  size_t field_cap
);

[[nodiscard]] bool cttp_status_has_body(unsigned status);

/* For responses to HEAD, whose framing headers describe an absent body. */
void cttp_response_skip_body(struct cttp_response* res);

/* CTTP_OK with *head_len once CRLFCRLF appears, CTTP_NEED_MORE before that,
   CTTP_EPROTO on a control byte that cannot occur in a head, CTTP_ELIMIT past
   the head budget. */
[[nodiscard]] enum cttp_result cttp_head_scan(char const* buf, size_t len, size_t* head_len);

enum cttp_chunk_state : unsigned char {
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
};

struct cttp_body_decoder {
  enum cttp_body_kind kind;
  /* chunked only; the other kinds dispatch on kind and ignore it */
  enum cttp_chunk_state chunk_state;
  uint64_t remaining;
  size_t trailer_bytes;
  bool at_line_start;
  bool done;
};

void cttp_body_decoder_init(struct cttp_body_decoder* dec, const struct cttp_body_info* info);

/* Yields slices of `data`, never a copy.
   CTTP_OK: *slice is non-empty, *consumed covers framing plus that slice.
   CTTP_NEED_MORE: *consumed tells how much framing was absorbed; keep
     `data + *consumed` and append the next read to it.
   CTTP_EDONE: *consumed stops where a pipelined message would begin. */
[[nodiscard]] enum cttp_result cttp_body_next(
  struct cttp_body_decoder* dec,
  char const* data,
  size_t len,
  size_t* consumed,
  struct cttp_str* slice
);

struct cttp_writer {
  char* data;
  size_t cap;
  size_t len;
  /* Set when a write did not fit. A false return with this unset means the
     argument was invalid, not that the buffer was too small. */
  bool failed;
};

/* Every write function below tolerates a null writer and returns false, because
   cttp_stream_writer() hands back null on an h2 stream. */

void cttp_writer_init(struct cttp_writer* w, char* data, size_t cap);
void cttp_writer_reset(struct cttp_writer* w);
[[nodiscard]] bool cttp_writer_failed(const struct cttp_writer* w);
[[nodiscard]] size_t cttp_writer_len(const struct cttp_writer* w);
/* Bytes still free; a failed writer reports zero. */
[[nodiscard]] size_t cttp_writer_space(const struct cttp_writer* w);

[[nodiscard]] bool cttp_write(struct cttp_writer* w, void const* bytes, size_t len);
[[nodiscard]] bool cttp_write_str(struct cttp_writer* w, struct cttp_str s);
[[nodiscard]] bool cttp_write_lit(struct cttp_writer* w, char const* literal);
[[nodiscard]] bool cttp_write_u64(struct cttp_writer* w, uint64_t value);
[[nodiscard]] bool cttp_write_hex(struct cttp_writer* w, uint64_t value);

[[nodiscard]] bool cttp_write_request_line(
  struct cttp_writer* w,
  enum cttp_method method,
  struct cttp_str target,
  unsigned minor
);

/* Same, for a method this library has no enum value for (CTTP_M_OTHER). */
[[nodiscard]] bool cttp_write_request_line_tok(
  struct cttp_writer* w,
  struct cttp_str method,
  struct cttp_str target,
  unsigned minor
);
[[nodiscard]] bool cttp_write_status_line(struct cttp_writer* w, unsigned status);
[[nodiscard]] bool
cttp_write_status_line_ex(struct cttp_writer* w, unsigned status, struct cttp_str reason);

[[nodiscard]] bool
cttp_write_field(struct cttp_writer* w, struct cttp_str name, struct cttp_str value);
[[nodiscard]] bool
cttp_write_field_lit(struct cttp_writer* w, char const* name, struct cttp_str value);
[[nodiscard]] bool cttp_write_content_length(struct cttp_writer* w, uint64_t length);
[[nodiscard]] bool cttp_write_connection(struct cttp_writer* w, bool keep_alive);
[[nodiscard]] bool cttp_write_date(struct cttp_writer* w, int64_t unix_seconds);
[[nodiscard]] bool cttp_write_end_of_head(struct cttp_writer* w);

[[nodiscard]] bool cttp_write_chunk(struct cttp_writer* w, struct cttp_str payload);
[[nodiscard]] bool cttp_write_last_chunk(struct cttp_writer* w);

[[nodiscard]] bool cttp_write_response(
  struct cttp_writer* w,
  unsigned status,
  struct cttp_str content_type,
  struct cttp_str payload,
  bool keep_alive
);

/* Response to a HEAD request: declares content_length, sends no body. */
[[nodiscard]] bool cttp_write_head_only(
  struct cttp_writer* w,
  unsigned status,
  struct cttp_str content_type,
  uint64_t content_length,
  bool keep_alive
);

[[nodiscard]] struct cttp_str cttp_status_reason(unsigned status);

/* Writes CTTP_HTTP_DATE_LEN bytes, uses integer math only: no clock, no locale. */
[[nodiscard]] size_t cttp_format_http_date(int64_t unix_seconds, char out[CTTP_HTTP_DATE_LEN]);

[[nodiscard]] unsigned char cttp_ascii_lower(unsigned char c);

/* True when every byte is legal in a field value or reason phrase
   (HTAB, VCHAR, obs-text); the parser and the writer share this one rule. */
[[nodiscard]] bool cttp_str_is_field_content(struct cttp_str s);

/* True when every byte is legal in a request-target (printable, no SP/HTAB, no DEL). */
[[nodiscard]] bool cttp_str_is_target(struct cttp_str s);

#endif
