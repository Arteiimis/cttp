#include "cttp/cttp.h"

#include <string.h>

#include "cttp_chars.h"

/* Word-at-a-time scanning. A header line is almost all printable bytes, so the
   parser steps eight bytes per iteration and only looks at individual bytes
   around a hit. The masks never miss a hit; a false positive only costs a byte
   loop over the eight bytes it flagged. */
static uint64_t const SWAR_ONES = 0x0101010101010101ULL;
static uint64_t const SWAR_HIGHS = 0x8080808080808080ULL;
static uint64_t const SWAR_CR_ONES = 0x0D0D0D0D0D0D0D0DULL;
static uint64_t const SWAR_SP_ONES = 0x2020202020202020ULL;
static uint64_t const SWAR_DEL_ONES = 0x7F7F7F7F7F7F7F7FULL;
static uint64_t const SWAR_LOW20_ONES = 0x2020202020202020ULL; /* bytes < 0x20 */
static uint64_t const SWAR_LOW21_ONES = 0x2121212121212121ULL; /* bytes < 0x21 */
static uint64_t const SWAR_QMARK_ONES = 0x3F3F3F3F3F3F3F3FULL;

/* The same scan sixteen bytes at a time where the target has SSE2, which is
   every x86-64 build. It is a compiler feature, not a platform call: the
   archive still references nothing outside memcpy and friends. */
#if defined(__SSE2__)
  #include <emmintrin.h>
  #define CT_HAS_SSE2 1
#else
  #define CT_HAS_SSE2 0
#endif

#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
enum {
  CT_LITTLE_ENDIAN = 1
};
#else
enum {
  CT_LITTLE_ENDIAN = 0
};
#endif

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

/* Bytes equal to `want`, high bit set in the mask. */
inline static uint64_t swar_eq(uint64_t w, uint64_t want) {
  uint64_t x = w ^ want;
  return (x - SWAR_ONES) & ~x & SWAR_HIGHS;
}

/* Bytes below the broadcast constant, high bit set in the mask. Bytes with the
   high bit set are never reported, which is what lets 0x80-0xFF pass here. */
inline static uint64_t swar_below(uint64_t w, uint64_t below_ones) {
  return (w - below_ones) & ~w & SWAR_HIGHS;
}

/* Index of the first flagged byte in load order. */
inline static size_t low_hit(uint64_t hit) {
  size_t at = (size_t)(__builtin_ctzll(hit) >> 3);
  return CT_LITTLE_ENDIAN ? at : (size_t)7 - at;
}

/* A short buffer that ends before the head does is either incomplete or over the
   head budget, never a parse error: the caller feeds more bytes. */
inline static enum cttp_result head_short(size_t len) {
  return len >= CTTP_HEAD_BYTES_DEFAULT ? CTTP_ELIMIT : CTTP_NEED_MORE;
}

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
      uint64_t hit = swar_eq(w, SWAR_CR_ONES);
      if (hit == 0) {
        i += 8;
        continue;
      }
      i += low_hit(hit);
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

enum scan_rule {
  SCAN_VALUE = 0,  /* up to CR, field-content only */
  SCAN_TARGET = 1, /* up to SP, target bytes only */
};

inline static bool scan_byte_ok(enum scan_rule rule, unsigned char c) {
  return rule == SCAN_TARGET ? is_target_char(c) : is_field_content_char(c);
}

/* Position of the byte that ends the region: the CR of a field value or the SP
   after a request target. Returns nullptr with *err set when a forbidden byte
   comes first (EPROTO) or the buffer runs out (NEED_MORE). */
static char const* scan_region(
  char const* p,
  char const* end,
  enum scan_rule rule,
  uint64_t stop_ones,
  uint64_t below_ones,
  enum cttp_result* err
) {
  char const stop = rule == SCAN_TARGET ? ' ' : '\r';
  size_t n = (size_t)(end - p);
  (void)stop_ones;
  size_t i = 0;

#if CT_HAS_SSE2
  {
    /* A byte is flagged when it is at or below SP (the stop byte is included)
       or is DEL. Saturating subtraction gives the unsigned compare SSE2 lacks. */
    __m128i const limit = _mm_set1_epi8((char)(rule == SCAN_TARGET ? 0x20 : 0x1F));
    __m128i const del = _mm_set1_epi8(0x7F);
    __m128i const zero = _mm_setzero_si128();

    while (i + 16 <= n) {
      __m128i v;
      memcpy(&v, p + i, sizeof v);
      __m128i below = _mm_cmpeq_epi8(_mm_subs_epu8(v, limit), zero);
      __m128i hit = _mm_or_si128(below, _mm_cmpeq_epi8(v, del));
      unsigned mask = (unsigned)_mm_movemask_epi8(hit);

      while (mask != 0) {
        unsigned k = (unsigned)__builtin_ctz(mask);
        unsigned char c = (unsigned char)p[i + k];
        if (c == (unsigned char)stop) {
          *err = CTTP_OK;
          return p + i + k;
        }
        if (rule != SCAN_VALUE || c != '\t') {
          *err = CTTP_EPROTO;
          return nullptr;
        }
        mask &= mask - 1; /* HTAB is legal inside a value: look at the next one */
      }
      i += 16;
    }
  }
#endif

  while (i + 8 <= n) {
    uint64_t w;
    memcpy(&w, p + i, sizeof w);
    /* One mask does both jobs: the stop byte is itself below the limit, so any
       word with nothing flagged has neither a stop nor a forbidden byte. */
    uint64_t hit = swar_below(w, below_ones) | swar_eq(w, SWAR_DEL_ONES);
    if (hit == 0) {
      i += 8;
      continue;
    }
    size_t k = low_hit(hit);
    unsigned char c = (unsigned char)p[i + k];
    if (c == (unsigned char)stop) {
      /* Everything before k was unflagged, so it passed the rule already. */
      *err = CTTP_OK;
      return p + i + k;
    }
    if (rule == SCAN_VALUE && c == '\t') {
      /* HTAB is legal inside a value, so look at the rest of this word. */
      for (size_t j = k + 1; j < 8; j++) {
        unsigned char d = (unsigned char)p[i + j];
        if (d == (unsigned char)stop) {
          *err = CTTP_OK;
          return p + i + j;
        }
        if (!is_field_content_char(d)) {
          *err = CTTP_EPROTO;
          return nullptr;
        }
      }
      i += 8;
      continue;
    }
    *err = CTTP_EPROTO;
    return nullptr;
  }
  for (; i < n; i++) {
    unsigned char c = (unsigned char)p[i];
    if (c == (unsigned char)stop) {
      *err = CTTP_OK;
      return p + i;
    }
    if (!scan_byte_ok(rule, c)) {
      *err = CTTP_EPROTO;
      return nullptr;
    }
  }
  *err = CTTP_NEED_MORE;
  return nullptr;
}

/* Position of the wanted byte in the first n bytes, or nullptr. */
static char const* find_byte(char const* p, size_t n, uint64_t want_ones) {
  size_t i = 0;
  while (i + 8 <= n) {
    uint64_t w;
    memcpy(&w, p + i, sizeof w);
    uint64_t hit = swar_eq(w, want_ones);
    if (hit != 0) return p + i + low_hit(hit);
    i += 8;
  }
  for (; i < n; i++) {
    if (p[i] == (char)(want_ones & 0xFF)) return p + i;
  }
  return nullptr;
}

/* Position of the CR ending a line whose bytes are validated elsewhere. */
static char const* find_cr(char const* p, char const* end, enum cttp_result* err) {
  size_t n = (size_t)(end - p);
  size_t i = 0;

  while (i + 8 <= n) {
    uint64_t w;
    memcpy(&w, p + i, sizeof w);
    uint64_t hit = swar_eq(w, SWAR_CR_ONES);
    if (hit != 0) {
      *err = CTTP_OK;
      return p + i + low_hit(hit);
    }
    i += 8;
  }
  for (; i < n; i++) {
    if (p[i] == '\r') {
      *err = CTTP_OK;
      return p + i;
    }
  }
  *err = CTTP_NEED_MORE;
  return nullptr;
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

/* METHOD SP TARGET SP HTTP/1.x CRLF, all in one pass. The version is checked
   byte by byte when the buffer is short, so a complete but malformed start line
   still reports EPROTO instead of asking for more bytes. */
static enum cttp_result parse_start_line(
  char const* buf,
  char const* end,
  size_t len,
  struct cttp_request* out,
  char const** next
) {
  char const* p = buf;
  char const* method = p;
  while (p < end && CTTP_TCHAR[(unsigned char)*p] != 0) p++;
  size_t method_len = (size_t)(p - method);
  if (p == end) return head_short(len);
  if (method_len == 0 || method_len > 32 || *p != ' ') return CTTP_EPROTO;

  enum cttp_result err = CTTP_OK;
  char const* tstart = p + 1;
  char const* tstop = scan_region(tstart, end, SCAN_TARGET, SWAR_SP_ONES, SWAR_LOW21_ONES, &err);
  if (!tstop) return err;
  if (tstop == tstart) return CTTP_EPROTO;

  p = tstop + 1;
  if ((size_t)(end - p) < 10) {
    static char const HTTP[] = "HTTP/";
    for (size_t k = 0; k < 5; k++) {
      if (p + k == end) return head_short(len);
      if (p[k] != HTTP[k]) return CTTP_EPROTO;
    }
    if (p + 5 == end) return head_short(len);
    if (p[5] != '1') return CTTP_EUNSUPPORTED;
    if (p + 6 == end) return head_short(len);
    if (p[6] != '.') return CTTP_EPROTO;
    if (p + 7 == end) return head_short(len);
    if (p[7] < '0' || p[7] > '9') return CTTP_EPROTO;
    if (p + 8 == end) return head_short(len);
    if (p[8] != '\r') return CTTP_EPROTO;
    if (p + 9 == end) return head_short(len);
    if (p[9] != '\n') return CTTP_EPROTO;
  } else {
    if (memcmp(p, "HTTP/", 5) != 0) return CTTP_EPROTO;
    if (p[5] != '1') return CTTP_EUNSUPPORTED;
    if (p[6] != '.' || p[7] < '0' || p[7] > '9') return CTTP_EPROTO;
    if (p[8] != '\r' || p[9] != '\n') return CTTP_EPROTO;
  }

  out->method_token = (struct cttp_str){.data = method, .len = method_len};
  out->method = cttp_method_from_str(out->method_token);
  out->target = (struct cttp_str){.data = tstart, .len = (size_t)(tstop - tstart)};
  /* A higher minor version than we speak is processed as HTTP/1.1. */
  out->minor = p[7] >= '1' ? 1u : 0u;
  *next = p + 10;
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

/* Classifies a field for framing while it is still hot, so framing costs one
   pass over the head instead of a second walk of the header records. Length
   first: these four names differ in length, so a header that is none of them
   costs a single compare instead of four case-insensitive ones. */
static enum cttp_result fram_add(struct framing* out, struct cttp_header const* h) {
  struct cttp_str name = h->name;
  struct cttp_str value = h->value;

  if (name.len == 17) {
    if (!cttp_str_eq_ci(name, CTTP_SLIT("transfer-encoding"))) return CTTP_OK;
    out->has_te = true;
    size_t cursor = 0;
    struct cttp_str item;
    while (cttp_next_list_item(value, &cursor, &item)) {
      if (item.len > 0) {
        out->last_coding = item;
        out->coding_count++;
      }
    }
    return CTTP_OK;
  }
  if (name.len == 14) {
    if (!cttp_str_eq_ci(name, CTTP_SLIT("content-length"))) return CTTP_OK;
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
    return CTTP_OK;
  }
  if (name.len == 10) {
    if (!cttp_str_eq_ci(name, CTTP_SLIT("connection"))) return CTTP_OK;
    /* One walk for all three tokens, because a list walk outnumbers the compares. */
    size_t cursor = 0;
    struct cttp_str item;
    while (cttp_next_list_item(value, &cursor, &item)) {
      if (cttp_str_eq_ci(item, CTTP_SLIT("close"))) out->conn_close = true;
      else if (cttp_str_eq_ci(item, CTTP_SLIT("keep-alive"))) out->conn_keep_alive = true;
      else if (cttp_str_eq_ci(item, CTTP_SLIT("upgrade"))) out->conn_upgrade = true;
    }
    return CTTP_OK;
  }
  if (name.len == 6) {
    if (!cttp_str_eq_ci(name, CTTP_SLIT("expect"))) return CTTP_OK;
    out->expect_continue |= cttp_token_list_has(value, CTTP_SLIT("100-continue"));
  }
  return CTTP_OK;
}

/* Field lines up to the empty one, which is where the head ends: names are
   token bytes, values are field-content, and each one is classified for framing
   as soon as it is parsed. */
static enum cttp_result parse_fields(
  char const* p,
  char const* end,
  size_t len,
  struct cttp_header* fields,
  size_t cap,
  struct framing* fr,
  size_t* out_count,
  char const** next
) {
  size_t count = 0;
  for (;;) {
    if (p == end) return head_short(len);
    if (*p == '\r') {
      if (p + 1 == end) return head_short(len);
      if (p[1] != '\n') return CTTP_EPROTO;
      *out_count = count;
      *next = p + 2;
      return CTTP_OK;
    }
    if (count >= cap) return CTTP_ELIMIT;

    char const* name = p;
    while (p < end && CTTP_TCHAR[(unsigned char)*p] != 0) p++;
    if (p == end) return head_short(len);
    /* SP and HTAB are not token bytes, so a folded continuation line is
       rejected here like any other malformed field name. */
    if (p == name || *p != ':') return CTTP_EPROTO;
    size_t name_len = (size_t)(p - name);
    p++;

    while (p < end && (*p == ' ' || *p == '\t')) p++;

    enum cttp_result err = CTTP_OK;
    char const* cr = scan_region(p, end, SCAN_VALUE, SWAR_CR_ONES, SWAR_LOW20_ONES, &err);
    if (!cr) return err == CTTP_EPROTO ? CTTP_EPROTO : head_short(len);
    if (cr + 1 == end) return head_short(len);
    if (cr[1] != '\n') return CTTP_EPROTO;

    char const* vend = cr;
    while (vend > p && (vend[-1] == ' ' || vend[-1] == '\t')) vend--;

    struct cttp_header* h = &fields[count++];
    h->name = (struct cttp_str){.data = name, .len = name_len};
    h->value = (struct cttp_str){.data = p, .len = (size_t)(vend - p)};
    enum cttp_result fr_res = fram_add(fr, h);
    if (fr_res != CTTP_OK) return fr_res;
    p = cr + 2;
  }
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
  char const* q = find_byte(rest.data, rest.len, SWAR_QMARK_ONES);
  if (!q) {
    *path = rest;
    *query = CTTP_STR_EMPTY;
  } else {
    *path = (struct cttp_str){.data = rest.data, .len = (size_t)(q - rest.data)};
    *query = (struct cttp_str){.data = q + 1, .len = rest.len - (size_t)(q - rest.data) - 1};
  }
  if (path->len == 0) *path = CTTP_SLIT("/");
}

enum cttp_result cttp_request_parse(
  char const* buf,
  size_t len,
  struct cttp_request* out,
  struct cttp_header* fields,
  size_t field_cap
) {
  if (!out || !buf || (!fields && field_cap > 0)) return CTTP_EINVAL;
  /* Only the body needs clearing up front: every other field is assigned. */
  out->body = (struct cttp_body_info){};

  char const* const end = buf + len;
  char const* p = buf;
  enum cttp_result r = parse_start_line(buf, end, len, out, &p);
  if (r != CTTP_OK) return r;

  struct framing f = {};
  size_t count = 0;
  r = parse_fields(p, end, len, fields, field_cap, &f, &count, &p);
  if (r != CTTP_OK) return r;

  r = decide_body(&f, &out->body, true);
  if (r != CTTP_OK) return r;

  out->keep_alive = decide_keep_alive(&f, out->minor);
  out->wants_upgrade = f.conn_upgrade;
  out->expect_continue = f.expect_continue;
  out->head_len = (size_t)(p - buf);
  out->header_count = count;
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
  if (!out || !buf || (!fields && field_cap > 0)) return CTTP_EINVAL;
  out->body = (struct cttp_body_info){};
  out->reason = CTTP_STR_EMPTY;

  char const* const end = buf + len;
  enum cttp_result err = CTTP_OK;
  char const* cr = find_cr(buf, end, &err);
  if (!cr) return head_short(len);
  if (cr + 1 == end) return head_short(len);
  if (cr[1] != '\n') return CTTP_EPROTO;

  enum cttp_result r =
    parse_status_line(out, (struct cttp_str){.data = buf, .len = (size_t)(cr - buf)});
  if (r != CTTP_OK) return r;

  struct framing f = {};
  size_t count = 0;
  char const* p = cr + 2;
  r = parse_fields(p, end, len, fields, field_cap, &f, &count, &p);
  if (r != CTTP_OK) return r;

  r = decide_body(&f, &out->body, false);
  if (r != CTTP_OK) return r;

  out->keep_alive = decide_keep_alive(&f, out->minor);
  out->is_informational = out->status < 200 && out->status != 101;
  out->head_len = (size_t)(p - buf);
  out->header_count = count;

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
  struct cttp_header const* fields,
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

bool cttp_header_find(
  struct cttp_header const* fields,
  size_t count,
  struct cttp_str name,
  struct cttp_str* value
) {
  size_t cursor = 0;
  return cttp_header_next(fields, count, name, &cursor, value);
}

struct cttp_str
cttp_header_get(struct cttp_header const* fields, size_t count, struct cttp_str name) {
  struct cttp_str value = CTTP_STR_EMPTY;
  (void)cttp_header_find(fields, count, name, &value);
  return value;
}
