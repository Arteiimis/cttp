#include "cttp/core.h"

#include <string.h>

void cttp_writer_init(cttp_writer* w, char* data, size_t cap) {
  if (!w) return;
  *w = (cttp_writer){.data = data, .cap = data ? cap : 0};
}

void cttp_writer_reset(cttp_writer* w) {
  if (!w) return;
  w->len = 0;
  w->err = CTTP_OK;
}

size_t cttp_writer_len(cttp_writer const* w) {
  return w ? w->len : 0;
}

size_t cttp_writer_space(cttp_writer const* w) {
  if (!w || w->err != CTTP_OK) return 0;
  return w->cap - w->len;
}

cttp_result cttp_writer_err(cttp_writer const* w) {
  return w ? w->err : CTTP_EINVAL;
}

bool cttp_put(cttp_writer* w, void const* data, size_t len) {
  if (!w || w->err != CTTP_OK) return false;
  if (len > 0 && !data) {
    w->err = CTTP_EINVAL;
    return false;
  }
  if (len > w->cap - w->len) {
    w->err = CTTP_ENOSPC;
    return false;
  }
  if (len > 0) memcpy(w->data + w->len, data, len);
  w->len += len;
  return true;
}

bool cttp_put_str(cttp_writer* w, cttp_str s) {
  return cttp_put(w, s.data, s.len);
}

bool cttp_put_u64(cttp_writer* w, uint64_t value) {
  char buf[20];
  size_t i = sizeof buf;
  do {
    buf[--i] = (char)('0' + (int)(value % 10));
    value /= 10;
  } while (value != 0);
  return cttp_put(w, buf + i, sizeof buf - i);
}

bool cttp_put_hex(cttp_writer* w, uint64_t value) {
  static char const digits[16] =
    {'0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
  char buf[16];
  size_t i = sizeof buf;
  do {
    buf[--i] = digits[value & 0xF];
    value >>= 4;
  } while (value != 0);
  return cttp_put(w, buf + i, sizeof buf - i);
}

bool cttp_put_field(cttp_writer* w, cttp_header f) {
  if (!w) return false;
  if (!cttp_is_token(f.name) || !cttp_is_field(f.value)) {
    w->err = CTTP_EINVAL;
    return false;
  }
  return cttp_put_str(w, f.name)
    && cttp_put(w, ": ", 2)
    && cttp_put_str(w, f.value)
    && cttp_put(w, "\r\n", 2);
}

static bool put_field_lit(cttp_writer* w, char const* name, size_t name_len, cttp_str value) {
  return cttp_put_field(w, (cttp_header){.name = {.data = name, .len = name_len}, .value = value});
}

bool cttp_put_chunk(cttp_writer* w, cttp_str payload) {
  if (!w) return false;
  if (payload.len == 0) {
    w->err = CTTP_EINVAL;
    return false;
  }
  return cttp_put_hex(w, payload.len)
    && cttp_put(w, "\r\n", 2)
    && cttp_put_str(w, payload)
    && cttp_put(w, "\r\n", 2);
}

bool cttp_put_last_chunk(cttp_writer* w) {
  return cttp_put(w, "0\r\n\r\n", 5);
}

static bool put_status_digits(cttp_writer* w, unsigned status) {
  char buf[3] = {
    (char)('0' + (int)(status / 100)),
    (char)('0' + (int)((status / 10) % 10)),
    (char)('0' + (int)(status % 10)),
  };
  return cttp_put(w, buf, sizeof buf);
}

static bool put_response_line(cttp_writer* w, cttp_head const* h) {
  cttp_str reason = h->reason.len > 0 ? h->reason : cttp_reason(h->status);
  if (!cttp_is_field(reason)) {
    w->err = CTTP_EINVAL;
    return false;
  }
  if (!cttp_put(w, "HTTP/1.1 ", 9) || !put_status_digits(w, h->status)) return false;
  if (reason.len > 0 && (!cttp_put(w, " ", 1) || !cttp_put_str(w, reason))) return false;
  return cttp_put(w, "\r\n", 2);
}

static bool put_request_line(cttp_writer* w, cttp_head const* h) {
  cttp_str method = h->method == CTTP_M_OTHER ? h->token : cttp_method_name(h->method);
  if (!cttp_is_token(method) || h->target.len == 0 || !cttp_is_target(h->target)) {
    w->err = CTTP_EINVAL;
    return false;
  }
  return cttp_put_str(w, method)
    && cttp_put(w, " ", 1)
    && cttp_put_str(w, h->target)
    && cttp_put(w, " HTTP/1.1\r\n", 11);
}

static bool put_date(cttp_writer* w, int64_t unix_seconds) {
  char buf[CTTP_HTTP_DATE_LEN];
  size_t len = cttp_date_format(unix_seconds, buf);
  return cttp_put(w, "Date: ", 6) && cttp_put(w, buf, len) && cttp_put(w, "\r\n", 2);
}

static bool put_response_fields(cttp_writer* w, cttp_head const* h) {
  if (h->date != 0 && !put_date(w, h->date)) return false;
  cttp_str const connection =
    h->flags & CTTP_H_KEEP_ALIVE ? CTTP_LIT("keep-alive") : CTTP_LIT("close");
  if (!put_field_lit(w, "Connection", 10, connection)) return false;
  if (h->content_type.len > 0 && !put_field_lit(w, "Content-Type", 12, h->content_type)) {
    return false;
  }
  for (size_t i = 0; i < h->field_count; i++) {
    if (!cttp_put_field(w, h->fields[i])) return false;
  }

  bool bodyless = !cttp_status_body(h->status);
  if (bodyless) return true;
  if (h->len == CTTP_LEN_NONE) {
    if (h->flags & CTTP_H_HEAD) return true;
    return put_field_lit(w, "Transfer-Encoding", 17, CTTP_LIT("chunked"));
  }
  return cttp_put(w, "Content-Length: ", 16) && cttp_put_u64(w, h->len) && cttp_put(w, "\r\n", 2);
}

static bool put_request_framing(cttp_writer* w, cttp_head const* h) {
  if (h->len == CTTP_LEN_NONE) {
    return put_field_lit(w, "Transfer-Encoding", 17, CTTP_LIT("chunked"));
  }
  bool declares_length = h->len > 0 || cttp_method_allows_body(h->method);
  if (!declares_length) return true;
  return cttp_put(w, "Content-Length: ", 16) && cttp_put_u64(w, h->len) && cttp_put(w, "\r\n", 2);
}

static bool put_request_fields(cttp_writer* w, cttp_head const* h) {
  if (h->authority.len > 0 && !put_field_lit(w, "Host", 4, h->authority)) return false;
  if (h->content_type.len > 0 && !put_field_lit(w, "Content-Type", 12, h->content_type)) {
    return false;
  }
  for (size_t i = 0; i < h->field_count; i++) {
    if (!cttp_put_field(w, h->fields[i])) return false;
  }
  return put_request_framing(w, h);
}

bool cttp_head_put(cttp_writer* w, cttp_head const* h) {
  if (!w) return false;
  if (!h) {
    w->err = CTTP_EINVAL;
    return false;
  }
  if (h->field_count > 0 && !h->fields) {
    w->err = CTTP_EINVAL;
    return false;
  }

  if (h->status == 0) {
    if (!put_request_line(w, h)) return false;
    if (!put_request_fields(w, h)) return false;
    return cttp_put(w, "\r\n", 2);
  }

  if (h->status < 100 || h->status > 599) {
    w->err = CTTP_EINVAL;
    return false;
  }
  if (!put_response_line(w, h)) return false;
  if (!put_response_fields(w, h)) return false;
  return cttp_put(w, "\r\n", 2);
}
