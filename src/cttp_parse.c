#include "cttp/cttp.h"

#include <string.h>

#include "cttp_chars.h"

struct parser {
  char const* p;
  char const* end;
  struct cttp_header* fields;
  size_t cap;
  size_t count;
};

struct framing {
  bool has_te;
  struct cttp_str last_coding;
  size_t coding_count;
  bool has_cl;
  uint64_t cl;
  bool conn_close;
  bool conn_keep_alive;
  bool conn_upgrade;
  bool expect_continue;
};

static char const*
line_end(char const* p, char const* end, struct cttp_str* out, enum cttp_result* err) {
  for (char const* q = p; q + 1 < end; q++) {
    if (*q == '\r') {
      if (q[1] != '\n') {
        *err = CTTP_EPROTO;
        return nullptr;
      }
      *out = (struct cttp_str){.data = p, .len = (size_t)(q - p)};
      *err = CTTP_OK;
      return q + 2;
    }
    if (*q == '\n') {
      *err = CTTP_EPROTO;
      return nullptr;
    }
  }
  *err = CTTP_NEED_MORE;
  return nullptr;
}

#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
enum {
  CT_LITTLE_ENDIAN = 1
};
#else
enum {
  CT_LITTLE_ENDIAN = 0
};
#endif

enum cttp_result cttp_head_scan(char const* buf, size_t len, size_t* head_len) {
  if (!buf || !head_len) return CTTP_EINVAL;
  size_t limit = len < CTTP_HEAD_BYTES_DEFAULT ? len : CTTP_HEAD_BYTES_DEFAULT;
  size_t i = 0;

  while (i + 4 <= limit) {
    /* Jump to the next CR one machine word at a time: header lines are almost
       all CR-free, so most steps skip eight bytes instead of one. The zero-byte
       trick can flag a byte next to a real zero, but never below it, so the
       lowest flagged byte is always a genuine CR. */
    while (i + 8 <= limit) {
      uint64_t w;
      memcpy(&w, buf + i, sizeof w);
      uint64_t cr = w ^ 0x0D0D0D0D0D0D0D0DULL;
      uint64_t hit = (cr - 0x0101010101010101ULL) & ~cr & 0x8080808080808080ULL;
      if (hit == 0) {
        i += 8;
        continue;
      }
      if (CT_LITTLE_ENDIAN) {
        i += (size_t)(__builtin_ctzll(hit) >> 3);
      } else {
        for (size_t k = 0; k < 8; k++) {
          if (buf[i + k] == '\r') {
            i += k;
            break;
          }
        }
      }
      break;
    }
    if (i + 4 > limit) break;
    if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n') {
      *head_len = i + 4;
      return CTTP_OK;
    }
    i++;
  }
  return len >= CTTP_HEAD_BYTES_DEFAULT ? CTTP_ELIMIT : CTTP_NEED_MORE;
}

static enum cttp_result parse_version(struct cttp_str version, unsigned* minor) {
  if (version.len != 8 || memcmp(version.data, "HTTP/", 5) != 0) return CTTP_EPROTO;
  if (version.data[5] != '1') return CTTP_EUNSUPPORTED;
  if (version.data[6] != '.') return CTTP_EPROTO;
  if (version.data[7] < '0' || version.data[7] > '9') return CTTP_EPROTO;
  /* A higher minor version than we speak is processed as HTTP/1.1. */
  *minor = version.data[7] >= '1' ? 1u : 0u;
  return CTTP_OK;
}

static enum cttp_result parse_request_line(struct cttp_request* req, struct cttp_str line) {
  if (line.len == 0) return CTTP_EPROTO;

  char const* sp1 = memchr(line.data, ' ', line.len);
  if (!sp1) return CTTP_EPROTO;

  struct cttp_str method = {.data = line.data, .len = (size_t)(sp1 - line.data)};
  if (method.len > 32 || !cttp_str_is_token(method)) return CTTP_EPROTO;

  char const* tstart = sp1 + 1;
  size_t tlen = line.len - method.len - 1;
  char const* sp2 = memchr(tstart, ' ', tlen);
  if (!sp2 || sp2 == tstart) return CTTP_EPROTO;

  struct cttp_str target = {.data = tstart, .len = (size_t)(sp2 - tstart)};
  if (!cttp_str_is_target(target)) return CTTP_EPROTO;

  size_t vlen = line.len - (size_t)(sp2 + 1 - line.data);
  enum cttp_result r = parse_version((struct cttp_str){.data = sp2 + 1, .len = vlen}, &req->minor);
  if (r != CTTP_OK) return r;

  req->method = cttp_method_from_str(method);
  req->method_token = method;
  req->target = target;
  return CTTP_OK;
}

static enum cttp_result parse_status_line(struct cttp_response* res, struct cttp_str line) {
  if (line.len < 12) return CTTP_EPROTO;

  enum cttp_result r = parse_version((struct cttp_str){.data = line.data, .len = 8}, &res->minor);
  if (r != CTTP_OK) return r;
  if (line.data[8] != ' ') return CTTP_EPROTO;

  unsigned status = 0;
  for (size_t i = 9; i < 12; i++) {
    char c = line.data[i];
    if (c < '0' || c > '9') return CTTP_EPROTO;
    status = status * 10 + (unsigned)(c - '0');
  }
  if (status < 100 || status > 599) return CTTP_EPROTO;
  res->status = status;

  if (line.len > 12) {
    if (line.data[12] != ' ') return CTTP_EPROTO;
    struct cttp_str reason = {.data = line.data + 13, .len = line.len - 13};
    if (!cttp_str_is_field_content(reason)) return CTTP_EPROTO;
    res->reason = reason;
  }
  return CTTP_OK;
}

/* One pass per line: find the terminator, split at the first colon, validate
   both halves and trim the value while scanning. */
static enum cttp_result parse_fields(struct parser* ps) {
  for (;;) {
    char const* p = ps->p;
    if (p == ps->end) return CTTP_NEED_MORE;

    if (*p == '\r') {
      if (p + 1 == ps->end) return CTTP_NEED_MORE;
      if (p[1] != '\n') return CTTP_EPROTO;
      ps->p = p + 2;
      return CTTP_OK;
    }
    if (ps->count >= ps->cap) return CTTP_ELIMIT;

    char const* q = p;
    while (q < ps->end && *q != ':') {
      /* SP and HTAB are not token bytes, so a folded continuation line is
         rejected here like any other malformed field name. */
      if (!is_tchar((unsigned char)*q)) return CTTP_EPROTO;
      q++;
    }
    if (q == ps->end) return CTTP_NEED_MORE;
    if (q == p) return CTTP_EPROTO;

    struct cttp_str name = {.data = p, .len = (size_t)(q - p)};
    q++;
    while (q < ps->end && (*q == ' ' || *q == '\t')) q++;

    char const* value = q;
    char const* value_end = q;
    while (q < ps->end) {
      char c = *q;
      if (c == '\r' || c == '\n') break;
      if (!is_field_content_char((unsigned char)c)) return CTTP_EPROTO;
      q++;
      if (c != ' ' && c != '\t') value_end = q;
    }
    if (q == ps->end) return CTTP_NEED_MORE;
    if (*q == '\n') return CTTP_EPROTO;
    if (q + 1 == ps->end) return CTTP_NEED_MORE;
    if (q[1] != '\n') return CTTP_EPROTO;

    ps->fields[ps->count++] = (struct cttp_header){
      .name = name,
      .value = {.data = value, .len = (size_t)(value_end - value)},
    };
    ps->p = q + 2;
  }
}

static enum cttp_result
scan_framing(const struct cttp_header* fields, size_t count, struct framing* out) {
  *out = (struct framing){};

  for (size_t i = 0; i < count; i++) {
    struct cttp_str name = fields[i].name;
    struct cttp_str value = fields[i].value;

    /* Length first: these four names differ in length, so a header that is not
       one of them costs a single compare instead of four case-insensitive ones. */
    if (name.len == 17) {
      if (!cttp_str_eq_ci(name, CTTP_SLIT("transfer-encoding"))) continue;
      out->has_te = true;
      size_t cursor = 0;
      struct cttp_str item;
      while (cttp_next_list_item(value, &cursor, &item)) {
        if (item.len > 0) {
          out->last_coding = item;
          out->coding_count++;
        }
      }
      continue;
    }
    if (name.len == 14) {
      if (!cttp_str_eq_ci(name, CTTP_SLIT("content-length"))) continue;
      size_t cursor = 0;
      struct cttp_str item;
      while (cttp_next_list_item(value, &cursor, &item)) {
        uint64_t v = 0;
        enum cttp_result r = cttp_str_to_u64(item, &v);
        if (r != CTTP_OK) return r == CTTP_EOVERFLOW ? CTTP_EOVERFLOW : CTTP_EPROTO;
        if (out->has_cl && v != out->cl) return CTTP_EPROTO;
        out->cl = v;
        out->has_cl = true;
      }
      continue;
    }
    if (name.len == 10) {
      if (!cttp_str_eq_ci(name, CTTP_SLIT("connection"))) continue;
      out->conn_close |= cttp_token_list_has(value, CTTP_SLIT("close"));
      out->conn_keep_alive |= cttp_token_list_has(value, CTTP_SLIT("keep-alive"));
      out->conn_upgrade |= cttp_token_list_has(value, CTTP_SLIT("upgrade"));
      continue;
    }
    if (name.len == 6) {
      if (!cttp_str_eq_ci(name, CTTP_SLIT("expect"))) continue;
      out->expect_continue |= cttp_token_list_has(value, CTTP_SLIT("100-continue"));
    }
  }
  return CTTP_OK;
}

static enum cttp_result
decide_body(const struct framing* f, struct cttp_body_info* body, bool is_request) {
  /* both framings at once is the request smuggling pattern, never accepted */
  if (f->has_te && f->has_cl) return CTTP_EPROTO;

  if (f->has_te) {
    if (f->last_coding.len == 0) return CTTP_EPROTO;
    if (!cttp_str_eq_ci(f->last_coding, CTTP_SLIT("chunked"))) return CTTP_EUNSUPPORTED;
    body->kind = CTTP_BODY_CHUNKED;
    body->has_other_coding = f->coding_count > 1;
    return CTTP_OK;
  }
  if (f->has_cl) {
    body->kind = CTTP_BODY_LENGTH;
    body->length = f->cl;
    return CTTP_OK;
  }
  body->kind = is_request ? CTTP_BODY_NONE : CTTP_BODY_EOF;
  return CTTP_OK;
}

static bool decide_keep_alive(const struct framing* f, unsigned minor) {
  if (f->conn_close) return false;
  return minor >= 1 ? true : f->conn_keep_alive;
}

static void split_target(struct cttp_str target, struct cttp_str* path, struct cttp_str* query) {
  size_t off = 0;

  if (target.len > 0 && target.data[0] != '/') {
    for (size_t i = 0; i + 2 < target.len; i++) {
      if (target.data[i] == ':' && target.data[i + 1] == '/' && target.data[i + 2] == '/') {
        off = i + 3;
        while (off < target.len && target.data[off] != '/' && target.data[off] != '?') off++;
        break;
      }
    }
  }

  struct cttp_str rest = {.data = target.data + off, .len = target.len - off};
  char const* q = rest.len > 0 ? memchr(rest.data, '?', rest.len) : nullptr;
  if (!q) {
    *path = rest;
    *query = CTTP_STR_EMPTY;
  } else {
    *path = (struct cttp_str){.data = rest.data, .len = (size_t)(q - rest.data)};
    *query = (struct cttp_str){.data = q + 1, .len = rest.len - (size_t)(q - rest.data) - 1};
  }
  if (path->len == 0) *path = CTTP_SLIT("/");
}

/* Shared head prologue: validate, find the head, fill the cursor and hand back
   the start line. Both entry points differ only after this point. */
static enum cttp_result head_begin(
  char const* buf,
  size_t len,
  struct cttp_header* fields,
  size_t field_cap,
  struct parser* ps,
  struct cttp_str* start_line
) {
  if (!buf || (!fields && field_cap > 0)) return CTTP_EINVAL;

  size_t head_len = 0;
  enum cttp_result r = cttp_head_scan(buf, len, &head_len);
  if (r != CTTP_OK) return r;

  *ps = (struct parser){.p = buf, .end = buf + head_len, .fields = fields, .cap = field_cap};

  char const* next = line_end(ps->p, ps->end, start_line, &r);
  if (!next) return r;
  ps->p = next;
  return CTTP_OK;
}

enum cttp_result cttp_request_parse(
  char const* buf,
  size_t len,
  struct cttp_request* out,
  struct cttp_header* fields,
  size_t field_cap
) {
  if (!out) return CTTP_EINVAL;
  *out = (struct cttp_request){};

  struct parser ps;
  struct cttp_str line;
  enum cttp_result r = head_begin(buf, len, fields, field_cap, &ps, &line);
  if (r != CTTP_OK) return r;

  r = parse_request_line(out, line);
  if (r != CTTP_OK) return r;
  r = parse_fields(&ps);
  if (r != CTTP_OK) return r;

  struct framing f;
  r = scan_framing(fields, ps.count, &f);
  if (r != CTTP_OK) return r;
  r = decide_body(&f, &out->body, true);
  if (r != CTTP_OK) return r;

  out->keep_alive = decide_keep_alive(&f, out->minor);
  out->wants_upgrade = f.conn_upgrade;
  out->expect_continue = f.expect_continue;
  out->head_len = (size_t)(ps.end - buf);
  out->header_count = ps.count;
  split_target(out->target, &out->path, &out->query);
  return CTTP_OK;
}

void cttp_response_skip_body(struct cttp_response* res) {
  res->body.kind = CTTP_BODY_NONE;
  res->body.length = 0;
  res->body.has_other_coding = false;
}

enum cttp_result cttp_response_parse(
  char const* buf,
  size_t len,
  struct cttp_response* out,
  struct cttp_header* fields,
  size_t field_cap
) {
  if (!out) return CTTP_EINVAL;
  *out = (struct cttp_response){};

  struct parser ps;
  struct cttp_str line;
  enum cttp_result r = head_begin(buf, len, fields, field_cap, &ps, &line);
  if (r != CTTP_OK) return r;

  r = parse_status_line(out, line);
  if (r != CTTP_OK) return r;
  r = parse_fields(&ps);
  if (r != CTTP_OK) return r;

  struct framing f;
  r = scan_framing(fields, ps.count, &f);
  if (r != CTTP_OK) return r;
  r = decide_body(&f, &out->body, false);
  if (r != CTTP_OK) return r;

  out->keep_alive = decide_keep_alive(&f, out->minor);
  out->is_informational = out->status < 200 && out->status != 101;
  out->head_len = (size_t)(ps.end - buf);
  out->header_count = ps.count;

  if (!cttp_status_has_body(out->status)) {
    out->body.kind = CTTP_BODY_NONE;
    out->body.length = 0;
    out->body.has_other_coding = false;
  } else if (out->body.kind == CTTP_BODY_EOF) {
    out->keep_alive = false;
  }
  return CTTP_OK;
}

bool cttp_header_next(
  const struct cttp_header* fields,
  size_t count,
  struct cttp_str name,
  size_t* cursor,
  struct cttp_str* value
) {
  if (!fields || !cursor) return false;
  for (size_t i = *cursor; i < count; i++) {
    if (cttp_str_eq_ci(fields[i].name, name)) {
      *cursor = i + 1;
      if (value) *value = fields[i].value;
      return true;
    }
  }
  *cursor = count;
  return false;
}

struct cttp_str
cttp_header_get(const struct cttp_header* fields, size_t count, struct cttp_str name) {
  size_t cursor = 0;
  struct cttp_str value;
  return cttp_header_next(fields, count, name, &cursor, &value) ? value : CTTP_STR_EMPTY;
}
