#include "cttp/core.h"

#include <string.h>

#include "chars.h"

static uint64_t const SWAR_ONES = 0x0101010101010101ULL;
static uint64_t const SWAR_HIGHS = 0x8080808080808080ULL;
static uint64_t const SWAR_CR_ONES = 0x0D0D0D0D0D0D0D0DULL;
static uint64_t const SWAR_DEL_ONES = 0x7F7F7F7F7F7F7F7FULL;
static uint64_t const SWAR_LOW20_ONES = 0x2020202020202020ULL;
static uint64_t const SWAR_LOW21_ONES = 0x2121212121212121ULL;
static uint64_t const SWAR_QMARK_ONES = 0x3F3F3F3F3F3F3F3FULL;

#if CTTP_MSVC_C23 || (defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__))
enum {
  CT_LITTLE_ENDIAN = 1
};
#else
enum {
  CT_LITTLE_ENDIAN = 0
};
#endif

#if CTTP_MSVC_C23
  #include <intrin.h>
  #if defined(_M_X64) || defined(_M_IX86)
inline static unsigned cttp_ctz64(uint64_t v) {
  unsigned long i;
  _BitScanForward64(&i, v);
  return (unsigned)i;
}
  #else
inline static unsigned cttp_ctz64(uint64_t v) {
  unsigned n = 0;
  while ((v & 1u) == 0) {
    v >>= 1;
    n++;
  }
  return n;
}
  #endif
#else
inline static unsigned cttp_ctz64(uint64_t v) {
  return (unsigned)__builtin_ctzll(v);
}
#endif

#if CT_HAS_SSE2
  #if CTTP_MSVC_C23
inline static unsigned cttp_ctz32(uint32_t v) {
  unsigned long i;
  _BitScanForward(&i, v);
  return (unsigned)i;
}
  #else
inline static unsigned cttp_ctz32(uint32_t v) {
  return (unsigned)__builtin_ctz(v);
}
  #endif
#endif

struct framing {
  bool has_te;
  cttp_str last_coding;
  size_t coding_count;
  bool has_cl;
  uint64_t cl;
  bool conn_close;
  bool conn_keep_alive;
  bool conn_upgrade;
  bool expect_continue;
};

inline static uint64_t swar_eq(uint64_t w, uint64_t want) {
  uint64_t x = w ^ want;
  return (x - SWAR_ONES) & ~x & SWAR_HIGHS;
}

inline static uint64_t swar_below(uint64_t w, uint64_t below_ones) {
  return (w - below_ones) & ~w & SWAR_HIGHS;
}

inline static size_t low_hit(uint64_t hit) {
  size_t at = (size_t)(cttp_ctz64(hit) >> 3);
  return CT_LITTLE_ENDIAN ? at : (size_t)7 - at;
}

static cttp_result head_short(size_t budget) {
  return budget >= CTTP_HEAD_BYTES_DEFAULT ? CTTP_ELIMIT : CTTP_NEED_MORE;
}

static size_t head_budget(size_t len) {
  return len < CTTP_HEAD_BYTES_DEFAULT ? len : CTTP_HEAD_BYTES_DEFAULT;
}

enum scan_rule {
  SCAN_VALUE = 0,
  SCAN_TARGET = 1,
};

inline static bool scan_byte_ok(enum scan_rule rule, unsigned char c) {
  return rule == SCAN_TARGET ? is_target_char(c) : is_field_content_char(c);
}

static char const* scan_stop(char const* at, char stop, cttp_result* err) {
  if (*at == stop) {
    *err = CTTP_OK;
    return at;
  }
  if (*at == '\t') {
    *err = CTTP_OK;
    return CTTP_NULL;
  }
  *err = CTTP_EPROTO;
  return CTTP_NULL;
}

static char const*
scan_tail(char const* p, size_t n, enum scan_rule rule, char stop, size_t* at, cttp_result* err) {
  for (size_t i = *at; i < n; i++) {
    if (p[i] == stop) {
      *err = CTTP_OK;
      return p + i;
    }
    if (!scan_byte_ok(rule, (unsigned char)p[i])) {
      *err = CTTP_EPROTO;
      return CTTP_NULL;
    }
  }
  *err = CTTP_NEED_MORE;
  return CTTP_NULL;
}

#if CT_HAS_SSE2
static char const* scan_blocks_sse(
  char const* p,
  size_t n,
  enum scan_rule rule,
  char stop,
  size_t* at,
  cttp_result* err
) {
  __m128i const limit = _mm_set1_epi8((char)(rule == SCAN_TARGET ? 0x20 : 0x1F));
  __m128i const del = _mm_set1_epi8(0x7F);
  __m128i const zero = _mm_setzero_si128();

  size_t i = *at;
  while (i + 16 <= n) {
    __m128i v;
    memcpy(&v, p + i, sizeof v);
    __m128i below = _mm_cmpeq_epi8(_mm_subs_epu8(v, limit), zero);
    __m128i hit = _mm_or_si128(below, _mm_cmpeq_epi8(v, del));
    unsigned mask = (unsigned)_mm_movemask_epi8(hit);
    while (mask != 0) {
      unsigned k = cttp_ctz32(mask);
      char const* found = scan_stop(p + i + k, stop, err);
      if (found) return found;
      if (*err != CTTP_OK) return CTTP_NULL;
      mask &= mask - 1;
    }
    i += 16;
  }
  *at = i;
  *err = CTTP_NEED_MORE;
  return CTTP_NULL;
}
#endif

static char const* scan_blocks_swar(
  char const* p,
  size_t n,
  char stop,
  uint64_t below_ones,
  size_t* at,
  cttp_result* err
) {
  size_t i = *at;
  while (i + 8 <= n) {
    uint64_t w;
    memcpy(&w, p + i, sizeof w);
    uint64_t hit = swar_below(w, below_ones) | swar_eq(w, SWAR_DEL_ONES);
    while (hit != 0) {
      size_t k = low_hit(hit);
      char const* found = scan_stop(p + i + k, stop, err);
      if (found) return found;
      if (*err != CTTP_OK) return CTTP_NULL;
      hit &= hit - 1;
    }
    i += 8;
  }
  *at = i;
  *err = CTTP_NEED_MORE;
  return CTTP_NULL;
}

static char const* scan_region(
  char const* p,
  char const* end,
  enum scan_rule rule,
  uint64_t below_ones,
  cttp_result* err
) {
  char const stop = rule == SCAN_TARGET ? ' ' : '\r';
  size_t const n = (size_t)(end - p);
  size_t at = 0;
  char const* found = CTTP_NULL;

#if CT_HAS_SSE2
  found = scan_blocks_sse(p, n, rule, stop, &at, err);
  if (*err != CTTP_NEED_MORE) return found;
#endif
  found = scan_blocks_swar(p, n, stop, below_ones, &at, err);
  if (*err != CTTP_NEED_MORE) return found;
  return scan_tail(p, n, rule, stop, &at, err);
}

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
  return CTTP_NULL;
}

static char const* find_cr(char const* p, char const* end, cttp_result* err) {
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
  return CTTP_NULL;
}

static cttp_result parse_version(cttp_str version, unsigned* minor) {
  if (version.len != 8 || memcmp(version.data, "HTTP/", 5) != 0) return CTTP_EPROTO;
  if (version.data[5] != '1') return CTTP_EUNSUPPORTED;
  if (version.data[6] != '.') return CTTP_EPROTO;
  if (version.data[7] < '0' || version.data[7] > '9') return CTTP_EPROTO;
  *minor = version.data[7] >= '1' ? 1U : 0U;
  return CTTP_OK;
}

static cttp_result version_verdict(char const* p, char const* end) {
  static char const EXPECTED[] = "HTTP/1.1\r\n";
  size_t const n = (size_t)(end - p);
  for (size_t i = 0; i < n; i++) {
    char const c = p[i];
    bool const ok = i == 7 ? c >= '0' && c <= '9' : c == EXPECTED[i];
    if (!ok) return CTTP_EPROTO;
  }
  return CTTP_NEED_MORE;
}

static cttp_result
parse_start_line(char const* buf, char const* end, cttp_req* out, char const** next) {
  char const* p = buf;
  char const* method = p;
  while (p < end && CTTP_TCHAR[(unsigned char)*p] != 0) p++;
  size_t method_len = (size_t)(p - method);
  if (p == end) return CTTP_NEED_MORE;
  if (method_len == 0 || method_len > 32 || *p != ' ') return CTTP_EPROTO;

  char const* tstart = p + 1;
  cttp_result err = CTTP_OK;
  char const* tstop = scan_region(tstart, end, SCAN_TARGET, SWAR_LOW21_ONES, &err);
  if (!tstop) return err;
  if (tstop == tstart) return CTTP_EPROTO;

  p = tstop + 1;
  if ((size_t)(end - p) < 10) return version_verdict(p, end);
  unsigned minor = 0;
  cttp_result v = parse_version((cttp_str){.data = p, .len = 8}, &minor);
  if (v != CTTP_OK) return v;
  if (p[8] != '\r' || p[9] != '\n') return CTTP_EPROTO;

  out->token = (cttp_str){.data = method, .len = method_len};
  out->method = cttp_method_of(out->token);
  out->target = (cttp_str){.data = tstart, .len = (size_t)(tstop - tstart)};
  out->minor = minor;
  *next = p + 10;
  return CTTP_OK;
}

static cttp_result parse_status_line(cttp_res* res, cttp_str line) {
  if (line.len < 12) return CTTP_EPROTO;

  cttp_result r = parse_version((cttp_str){.data = line.data, .len = 8}, &res->minor);
  if (r != CTTP_OK) return r;
  if (line.data[8] != ' ') return CTTP_EPROTO;

  unsigned status = 0;
  for (size_t i = 9; i < 12; i++) {
    char c = line.data[i];
    if (c < '0' || c > '9') return CTTP_EPROTO;
    status = (status * 10) + (unsigned)(c - '0');
  }
  if (status < 100 || status > 599) return CTTP_EPROTO;
  res->status = status;

  if (line.len > 12) {
    if (line.data[12] != ' ') return CTTP_EPROTO;
    cttp_str reason = {.data = line.data + 13, .len = line.len - 13};
    if (!cttp_is_field(reason)) return CTTP_EPROTO;
    res->reason = reason;
  }
  return CTTP_OK;
}

static cttp_result fram_te(struct framing* out, cttp_str value) {
  out->has_te = true;
  size_t cursor = 0;
  cttp_str item;
  while (cttp_list_next(value, &cursor, &item)) {
    if (item.len > 0) {
      out->last_coding = item;
      out->coding_count++;
    }
  }
  return CTTP_OK;
}

static cttp_result fram_cl(struct framing* out, cttp_str value) {
  size_t cursor = 0;
  cttp_str item;
  while (cttp_list_next(value, &cursor, &item)) {
    uint64_t v = 0;
    cttp_result r = cttp_u64(item, &v);
    if (r != CTTP_OK) return r == CTTP_EOVERFLOW ? CTTP_EOVERFLOW : CTTP_EPROTO;
    if (out->has_cl && v != out->cl) return CTTP_EPROTO;
    out->cl = v;
    out->has_cl = true;
  }
  return CTTP_OK;
}

static cttp_result fram_connection(struct framing* out, cttp_str value) {
  size_t cursor = 0;
  cttp_str item;
  while (cttp_list_next(value, &cursor, &item)) {
    if (cttp_eq_ci(item, CTTP_LIT("close"))) out->conn_close = true;
    else if (cttp_eq_ci(item, CTTP_LIT("keep-alive"))) out->conn_keep_alive = true;
    else if (cttp_eq_ci(item, CTTP_LIT("upgrade"))) out->conn_upgrade = true;
  }
  return CTTP_OK;
}

static cttp_result fram_add(struct framing* out, cttp_header const* h) {
  cttp_str const name = h->name;
  cttp_str const value = h->value;
  if (name.len == 0) return CTTP_OK;

  unsigned char const first = (unsigned char)((unsigned char)name.data[0] | 0x20);
  if (first != 'c' && first != 'e' && first != 't') return CTTP_OK;
  if (first == 'c') {
    if (name.len == 14 && cttp_eq_ci(name, CTTP_LIT("content-length"))) return fram_cl(out, value);
    if (name.len == 10 && cttp_eq_ci(name, CTTP_LIT("connection")))
      return fram_connection(out, value);
    return CTTP_OK;
  }
  if (first == 'e') {
    if (name.len == 6 && cttp_eq_ci(name, CTTP_LIT("expect"))) {
      out->expect_continue |= cttp_list_has(value, CTTP_LIT("100-continue"));
    }
    return CTTP_OK;
  }
  if (name.len == 17 && cttp_eq_ci(name, CTTP_LIT("transfer-encoding"))) return fram_te(out, value);
  return CTTP_OK;
}

struct field_at {
  char const* name;
  size_t name_len;
  char const* value;
  size_t value_len;
  char const* next;
};

static cttp_result next_field(char const* p, char const* end, struct field_at* out) {
  if (p == end) return CTTP_NEED_MORE;
  if (*p == '\r') {
    if (p + 1 == end) return CTTP_NEED_MORE;
    if (p[1] != '\n') return CTTP_EPROTO;
    out->next = p + 2;
    return CTTP_EDONE;
  }

  char const* name = p;
  while (p < end && CTTP_TCHAR[(unsigned char)*p] != 0) p++;
  if (p == end) return CTTP_NEED_MORE;
  if (p == name || *p != ':') return CTTP_EPROTO;
  out->name = name;
  out->name_len = (size_t)(p - name);
  p++;

  while (p < end && (*p == ' ' || *p == '\t')) p++;

  cttp_result err = CTTP_OK;
  char const* cr = scan_region(p, end, SCAN_VALUE, SWAR_LOW20_ONES, &err);
  if (!cr) return err;
  if (cr + 1 == end) return CTTP_NEED_MORE;
  if (cr[1] != '\n') return CTTP_EPROTO;

  char const* vend = cr;
  while (vend > p && (vend[-1] == ' ' || vend[-1] == '\t')) vend--;
  out->value = p;
  out->value_len = (size_t)(vend - p);
  out->next = cr + 2;
  return CTTP_OK;
}

static cttp_result parse_fields(
  char const* p,
  char const* end,
  cttp_header* fields,
  size_t cap,
  struct framing* fr,
  size_t* out_count,
  char const** next
) {
  size_t count = 0;
  for (;;) {
    struct field_at at = {.name = p, .name_len = 0, .value = p, .value_len = 0, .next = p};
    cttp_result r = next_field(p, end, &at);
    if (r == CTTP_EDONE) {
      *out_count = count;
      *next = at.next;
      return CTTP_OK;
    }
    if (r != CTTP_OK) return r;
    if (count >= cap) return CTTP_ELIMIT;

    cttp_header* h = &fields[count++];
    h->name = (cttp_str){.data = at.name, .len = at.name_len};
    h->value = (cttp_str){.data = at.value, .len = at.value_len};
    r = fram_add(fr, h);
    if (r != CTTP_OK) return r;
    p = at.next;
  }
}

static cttp_result
decide_body(struct framing const* f, cttp_body* body, bool is_request, bool* other_coding) {
  *other_coding = false;
  if (f->has_te && f->has_cl) return CTTP_EPROTO;

  if (f->has_te) {
    if (f->last_coding.len == 0) return CTTP_EPROTO;
    if (!cttp_eq_ci(f->last_coding, CTTP_LIT("chunked"))) return CTTP_EUNSUPPORTED;
    body->kind = CTTP_BODY_CHUNKED;
    *other_coding = f->coding_count > 1;
    return CTTP_OK;
  }
  if (f->has_cl) {
    body->kind = CTTP_BODY_LENGTH;
    body->len = f->cl;
    return CTTP_OK;
  }
  body->kind = is_request ? CTTP_BODY_NONE : CTTP_BODY_EOF;
  return CTTP_OK;
}

static bool decide_keep_alive(const struct framing* f, unsigned minor) {
  if (f->conn_close) return false;
  return minor >= 1 ? true : f->conn_keep_alive;
}

static void split_target(cttp_str target, cttp_str* path, cttp_str* query) {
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

  cttp_str rest = {.data = target.data + off, .len = target.len - off};
  char const* q = find_byte(rest.data, rest.len, SWAR_QMARK_ONES);
  if (!q) {
    *path = rest;
    *query = CTTP_NIL;
  } else {
    *path = (cttp_str){.data = rest.data, .len = (size_t)(q - rest.data)};
    *query = (cttp_str){.data = q + 1, .len = rest.len - (size_t)(q - rest.data) - 1};
  }
  if (path->len == 0) *path = CTTP_LIT("/");
}

static cttp_result req_parse(cttp_req* out, char const* buf, char const* end) {
  char const* p = buf;
  cttp_result r = parse_start_line(buf, end, out, &p);
  if (r != CTTP_OK) return r;

  struct framing f = {};
  size_t count = 0;
  bool other_coding = false;
  r = parse_fields(p, end, out->fields, out->field_cap, &f, &count, &p);
  if (r != CTTP_OK) return r;

  r = decide_body(&f, &out->body, true, &other_coding);
  if (r != CTTP_OK) return r;

  if (decide_keep_alive(&f, out->minor)) out->flags |= CTTP_F_KEEP_ALIVE;
  if (f.conn_upgrade) out->flags |= CTTP_F_UPGRADE;
  if (f.expect_continue) out->flags |= CTTP_F_CONTINUE;
  if (other_coding) out->flags |= CTTP_F_OTHER_CODING;
  out->head_len = (size_t)(p - buf);
  out->field_count = count;
  split_target(out->target, &out->path, &out->query);
  return CTTP_OK;
}

cttp_result cttp_req_parse(cttp_req* r, char const* data, size_t len) {
  if (!r || !data || (!r->fields && r->field_cap > 0)) return CTTP_EINVAL;
  r->body = (cttp_body){};
  r->flags = 0;

  size_t const budget = head_budget(len);
  cttp_result rc = req_parse(r, data, data + budget);
  return rc == CTTP_NEED_MORE ? head_short(budget) : rc;
}

void cttp_res_skip_body(cttp_res* res) {
  if (!res) return;
  res->body.kind = CTTP_BODY_NONE;
  res->body.len = 0;
  res->flags &= ~(unsigned)CTTP_F_OTHER_CODING;
}

static cttp_result res_parse(cttp_res* out, char const* buf, char const* end) {
  cttp_result err = CTTP_OK;
  char const* cr = find_cr(buf, end, &err);
  if (!cr) return err;
  if (cr + 1 == end) return CTTP_NEED_MORE;
  if (cr[1] != '\n') return CTTP_EPROTO;

  cttp_result r = parse_status_line(out, (cttp_str){.data = buf, .len = (size_t)(cr - buf)});
  if (r != CTTP_OK) return r;

  struct framing f = {};
  size_t count = 0;
  bool other_coding = false;
  char const* p = cr + 2;
  r = parse_fields(p, end, out->fields, out->field_cap, &f, &count, &p);
  if (r != CTTP_OK) return r;

  r = decide_body(&f, &out->body, false, &other_coding);
  if (r != CTTP_OK) return r;

  bool keep_alive = decide_keep_alive(&f, out->minor);
  if (keep_alive) out->flags |= CTTP_F_KEEP_ALIVE;
  if (other_coding) out->flags |= CTTP_F_OTHER_CODING;
  if (out->status < 200 && out->status != 101) out->flags |= CTTP_F_INFORMATIONAL;
  out->head_len = (size_t)(p - buf);
  out->field_count = count;

  if (!cttp_status_body(out->status)) {
    out->body.kind = CTTP_BODY_NONE;
    out->body.len = 0;
    out->flags &= ~(unsigned)CTTP_F_OTHER_CODING;
  } else if (out->body.kind == CTTP_BODY_EOF) {
    out->flags &= ~(unsigned)CTTP_F_KEEP_ALIVE;
  }
  return CTTP_OK;
}

cttp_result cttp_res_parse(cttp_res* r, char const* data, size_t len) {
  if (!r || !data || (!r->fields && r->field_cap > 0)) return CTTP_EINVAL;
  r->body = (cttp_body){};
  r->reason = CTTP_NIL;
  r->flags = 0;

  size_t const budget = head_budget(len);
  cttp_result rc = res_parse(r, data, data + budget);
  return rc == CTTP_NEED_MORE ? head_short(budget) : rc;
}

bool cttp_field_next(
  cttp_header const* fields,
  size_t count,
  cttp_str name,
  size_t* cursor,
  cttp_str* value
) {
  if (!fields || !cursor) return false;
  for (size_t i = *cursor; i < count; i++) {
    if (cttp_eq_ci(fields[i].name, name)) {
      *cursor = i + 1;
      if (value) *value = fields[i].value;
      return true;
    }
  }
  *cursor = count;
  return false;
}

bool cttp_field_find(cttp_header const* fields, size_t count, cttp_str name, cttp_str* value) {
  size_t cursor = 0;
  return cttp_field_next(fields, count, name, &cursor, value);
}

static bool is_lower_name(cttp_str name) {
  if (!cttp_is_token(name)) return false;
  for (size_t i = 0; i < name.len; i++) {
    char ch = name.data[i];
    if (ch >= 'A' && ch <= 'Z') return false;
  }
  return true;
}

static bool is_connection_specific(cttp_str name) {
  static char const* const BANNED[] =
    {"connection", "keep-alive", "proxy-connection", "transfer-encoding", "upgrade"};
  for (size_t i = 0; i < sizeof BANNED / sizeof BANNED[0]; i++) {
    if (cttp_eq(name, cttp_s(BANNED[i]))) return true;
  }
  return false;
}

struct pseudo {
  cttp_str method;
  cttp_str path;
  cttp_str scheme;
  bool regular;
};

static cttp_result pseudo_add(struct pseudo* st, cttp_str name, cttp_str value) {
  if (st->regular) return CTTP_EPROTO;
  if (cttp_eq(name, CTTP_LIT(":authority"))) {
    if (value.len == 0) return CTTP_EPROTO;
    return CTTP_OK;
  }
  cttp_str* slot = CTTP_NULL;
  if (cttp_eq(name, CTTP_LIT(":method"))) {
    slot = &st->method;
  } else if (cttp_eq(name, CTTP_LIT(":path"))) {
    slot = &st->path;
  } else if (cttp_eq(name, CTTP_LIT(":scheme"))) {
    slot = &st->scheme;
  } else {
    return CTTP_EPROTO;
  }
  if (slot->len != 0) return CTTP_EPROTO;
  *slot = value;
  return CTTP_OK;
}

static cttp_result regular_add(cttp_req* r, size_t at, size_t* kept, cttp_body* body) {
  cttp_str name = r->fields[at].name;
  cttp_str value = r->fields[at].value;
  if (!is_lower_name(name)) return CTTP_EPROTO;
  if (is_connection_specific(name)) return CTTP_EPROTO;
  if (cttp_eq(name, CTTP_LIT("te")) && !cttp_eq(value, CTTP_LIT("trailers"))) return CTTP_EPROTO;
  r->fields[*kept] = r->fields[at];
  (*kept)++;
  if (!cttp_eq(name, CTTP_LIT("content-length"))) return CTTP_OK;

  uint64_t len = 0;
  if (cttp_u64(value, &len) != CTTP_OK) return CTTP_EPROTO;
  if (body->kind == CTTP_BODY_LENGTH) return CTTP_EPROTO;
  body->kind = CTTP_BODY_LENGTH;
  body->len = len;
  return CTTP_OK;
}

cttp_result cttp_req_from_fields(cttp_req* r) {
  if (!r || (!r->fields && r->field_count > 0)) return CTTP_EINVAL;

  struct pseudo st = {.method = CTTP_NIL, .path = CTTP_NIL, .scheme = CTTP_NIL, .regular = false};
  size_t kept = 0;
  cttp_body body = {.kind = CTTP_BODY_NONE};
  unsigned flags = CTTP_F_KEEP_ALIVE;

  for (size_t i = 0; i < r->field_count; i++) {
    cttp_str name = r->fields[i].name;
    cttp_str value = r->fields[i].value;
    if (!cttp_is_field(value)) return CTTP_EPROTO;
    cttp_result res = CTTP_OK;
    if (name.len > 0 && name.data[0] == ':') {
      res = pseudo_add(&st, name, value);
    } else {
      st.regular = true;
      res = regular_add(r, i, &kept, &body);
    }
    if (res != CTTP_OK) return res;
  }

  if (st.method.len == 0 || st.path.len == 0 || st.scheme.len == 0) return CTTP_EPROTO;
  if (st.path.data[0] != '/') return CTTP_EPROTO;

  r->method = cttp_method_of(st.method);
  r->token = st.method;
  r->target = st.path;
  split_target(st.path, &r->path, &r->query);
  r->minor = 1;
  r->body = body;
  r->flags = flags;
  r->field_count = kept;
  return CTTP_OK;
}
