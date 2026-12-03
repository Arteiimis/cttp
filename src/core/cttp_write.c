#include "cttp/cttp.h"

#include <string.h>

static size_t cstr_len(char const* s) {
  size_t n = 0;
  while (s[n] != '\0') n++;
  return n;
}

/* A writer is the one handle every write function takes, so a null writer is
   the failure mode a caller hits first: cttp_stream_writer returns null on an
   h2 stream, and every entry point has to survive that instead of faulting. */

void cttp_writer_init(struct cttp_writer* w, char* data, size_t cap) {
  if (!w) return;
  *w = (struct cttp_writer){.data = data, .cap = data ? cap : 0};
}

void cttp_writer_reset(struct cttp_writer* w) {
  if (!w) return;
  w->len = 0;
  w->failed = false;
}

bool cttp_writer_failed(const struct cttp_writer* w) {
  return !w || w->failed;
}

size_t cttp_writer_len(const struct cttp_writer* w) {
  return w ? w->len : 0;
}

size_t cttp_writer_space(const struct cttp_writer* w) {
  if (!w || w->failed) return 0;
  return w->cap - w->len;
}

bool cttp_write(struct cttp_writer* w, void const* bytes, size_t len) {
  if (!w || w->failed) return false;
  if (len > 0 && !bytes) {
    w->failed = true;
    return false;
  }
  if (len > w->cap - w->len) {
    w->failed = true;
    return false;
  }
  if (len > 0) memcpy(w->data + w->len, bytes, len);
  w->len += len;
  return true;
}

bool cttp_write_str(struct cttp_writer* w, struct cttp_str s) {
  return cttp_write(w, s.data, s.len);
}

bool cttp_write_lit(struct cttp_writer* w, char const* literal) {
  return cttp_write(w, literal, cstr_len(literal));
}

bool cttp_write_u64(struct cttp_writer* w, uint64_t value) {
  char buf[20];
  size_t i = sizeof buf;
  do {
    buf[--i] = (char)('0' + (int)(value % 10));
    value /= 10;
  } while (value != 0);
  return cttp_write(w, buf + i, sizeof buf - i);
}

bool cttp_write_hex(struct cttp_writer* w, uint64_t value) {
  static char const digits[16] =
    {'0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
  char buf[16];
  size_t i = sizeof buf;
  do {
    buf[--i] = digits[value & 0xF];
    value >>= 4;
  } while (value != 0);
  return cttp_write(w, buf + i, sizeof buf - i);
}

static bool write_status_digits(struct cttp_writer* w, unsigned status) {
  char buf[3] =
    {(char)('0' + (int)(status / 100)),
     (char)('0' + (int)((status / 10) % 10)),
     (char)('0' + (int)(status % 10))};
  return cttp_write(w, buf, sizeof buf);
}

bool cttp_write_request_line_tok(
  struct cttp_writer* w,
  struct cttp_str method,
  struct cttp_str target,
  unsigned minor
) {
  if (!w) return false;
  if (!cttp_str_is_token(method) || target.len == 0 || !cttp_str_is_target(target)) return false;
  return cttp_write_str(w, method)
    && cttp_write_lit(w, " ")
    && cttp_write_str(w, target)
    && cttp_write_lit(w, minor >= 1 ? " HTTP/1.1\r\n" : " HTTP/1.0\r\n");
}

bool cttp_write_request_line(
  struct cttp_writer* w,
  enum cttp_method method,
  struct cttp_str target,
  unsigned minor
) {
  if (method == CTTP_M_OTHER) return false;
  return cttp_write_request_line_tok(w, cttp_method_name(method), target, minor);
}

bool cttp_write_status_line_ex(struct cttp_writer* w, unsigned status, struct cttp_str reason) {
  if (!w) return false;
  if (status < 100 || status > 599 || !cttp_str_is_field_content(reason)) return false;
  if (!cttp_write_lit(w, "HTTP/1.1 ") || !write_status_digits(w, status)) return false;
  if (reason.len > 0 && (!cttp_write_lit(w, " ") || !cttp_write_str(w, reason))) return false;
  return cttp_write_lit(w, "\r\n");
}

bool cttp_write_status_line(struct cttp_writer* w, unsigned status) {
  return cttp_write_status_line_ex(w, status, cttp_status_reason(status));
}

bool cttp_write_field(struct cttp_writer* w, struct cttp_str name, struct cttp_str value) {
  if (!w) return false;
  if (!cttp_str_is_token(name) || !cttp_str_is_field_content(value)) return false;
  return cttp_write_str(w, name)
    && cttp_write_lit(w, ": ")
    && cttp_write_str(w, value)
    && cttp_write_lit(w, "\r\n");
}

bool cttp_write_field_lit(struct cttp_writer* w, char const* name, struct cttp_str value) {
  return cttp_write_field(w, (struct cttp_str){.data = name, .len = cstr_len(name)}, value);
}

bool cttp_write_content_length(struct cttp_writer* w, uint64_t length) {
  return cttp_write_lit(w, "Content-Length: ")
    && cttp_write_u64(w, length)
    && cttp_write_lit(w, "\r\n");
}

bool cttp_write_connection(struct cttp_writer* w, bool keep_alive) {
  return cttp_write_lit(w, keep_alive ? "Connection: keep-alive\r\n" : "Connection: close\r\n");
}

bool cttp_write_date(struct cttp_writer* w, int64_t unix_seconds) {
  char buf[CTTP_HTTP_DATE_LEN];
  size_t len = cttp_format_http_date(unix_seconds, buf);
  return cttp_write_lit(w, "Date: ") && cttp_write(w, buf, len) && cttp_write_lit(w, "\r\n");
}

bool cttp_write_end_of_head(struct cttp_writer* w) {
  return cttp_write_lit(w, "\r\n");
}

bool cttp_write_chunk(struct cttp_writer* w, struct cttp_str payload) {
  if (!w || payload.len == 0) return false;
  return cttp_write_hex(w, payload.len)
    && cttp_write_lit(w, "\r\n")
    && cttp_write_str(w, payload)
    && cttp_write_lit(w, "\r\n");
}

bool cttp_write_last_chunk(struct cttp_writer* w) {
  return cttp_write_lit(w, "0\r\n\r\n");
}

bool cttp_write_response(
  struct cttp_writer* w,
  unsigned status,
  struct cttp_str content_type,
  struct cttp_str payload,
  bool keep_alive
) {
  if (!w) return false;
  bool body = cttp_status_has_body(status);
  if (!cttp_write_status_line(w, status)) return false;
  if (!cttp_write_connection(w, keep_alive)) return false;
  if (content_type.len > 0 && !cttp_write_field_lit(w, "Content-Type", content_type)) return false;
  if (body && !cttp_write_content_length(w, payload.len)) return false;
  if (!cttp_write_end_of_head(w)) return false;
  return body ? cttp_write_str(w, payload) : true;
}

bool cttp_write_head_only(
  struct cttp_writer* w,
  unsigned status,
  struct cttp_str content_type,
  uint64_t content_length,
  bool keep_alive
) {
  if (!w) return false;
  if (!cttp_write_status_line(w, status)) return false;
  if (!cttp_write_connection(w, keep_alive)) return false;
  if (content_type.len > 0 && !cttp_write_field_lit(w, "Content-Type", content_type)) return false;
  if (!cttp_write_content_length(w, content_length)) return false;
  return cttp_write_end_of_head(w);
}
