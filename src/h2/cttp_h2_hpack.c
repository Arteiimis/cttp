#include <string.h>

#include "cttp/cttp_h2.h"
#include "cttp_h2_huff.h"
#include "cttp_h2_internal.h"

/* ---------------------------------------------------------------- the tables */

/* RFC 7541 Appendix A, 1-based indices; a row with an empty value is a name. */
static cttp_header const STATIC_TABLE[61] = {
  {.name = CTTP_LIT_INIT(":authority"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT(":method"), .value = CTTP_LIT_INIT("GET")},
  {.name = CTTP_LIT_INIT(":method"), .value = CTTP_LIT_INIT("POST")},
  {.name = CTTP_LIT_INIT(":path"), .value = CTTP_LIT_INIT("/")},
  {.name = CTTP_LIT_INIT(":path"), .value = CTTP_LIT_INIT("/index.html")},
  {.name = CTTP_LIT_INIT(":scheme"), .value = CTTP_LIT_INIT("http")},
  {.name = CTTP_LIT_INIT(":scheme"), .value = CTTP_LIT_INIT("https")},
  {.name = CTTP_LIT_INIT(":status"), .value = CTTP_LIT_INIT("200")},
  {.name = CTTP_LIT_INIT(":status"), .value = CTTP_LIT_INIT("204")},
  {.name = CTTP_LIT_INIT(":status"), .value = CTTP_LIT_INIT("206")},
  {.name = CTTP_LIT_INIT(":status"), .value = CTTP_LIT_INIT("304")},
  {.name = CTTP_LIT_INIT(":status"), .value = CTTP_LIT_INIT("400")},
  {.name = CTTP_LIT_INIT(":status"), .value = CTTP_LIT_INIT("404")},
  {.name = CTTP_LIT_INIT(":status"), .value = CTTP_LIT_INIT("500")},
  {.name = CTTP_LIT_INIT("accept-charset"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("accept-encoding"), .value = CTTP_LIT_INIT("gzip, deflate")},
  {.name = CTTP_LIT_INIT("accept-language"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("accept-ranges"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("accept"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("access-control-allow-origin"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("age"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("allow"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("authorization"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("cache-control"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("content-disposition"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("content-encoding"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("content-language"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("content-length"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("content-location"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("content-range"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("content-type"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("cookie"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("date"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("etag"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("expect"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("expires"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("from"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("host"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("if-match"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("if-modified-since"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("if-none-match"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("if-range"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("if-unmodified-since"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("last-modified"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("link"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("location"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("max-forwards"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("proxy-authenticate"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("proxy-authorization"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("range"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("referer"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("refresh"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("retry-after"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("server"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("set-cookie"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("strict-transport-security"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("transfer-encoding"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("user-agent"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("vary"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("via"), .value = CTTP_NIL_INIT},
  {.name = CTTP_LIT_INIT("www-authenticate"), .value = CTTP_NIL_INIT},
};

enum {
  STATIC_COUNT = sizeof STATIC_TABLE / sizeof STATIC_TABLE[0]
};

/* ------------------------------------------------------------------- strings */

static cttp_result
huff_decode(char const* src, size_t len, char* dst, size_t cap, size_t* produced) {
  unsigned state = 0;
  size_t n = 0;
  for (size_t i = 0; i < len; i++) {
    unsigned char byte = (unsigned char)src[i];
    for (unsigned half = 0; half < 2; half++) {
      unsigned nibble = half == 0 ? (unsigned)(byte >> 4) : (unsigned)(byte & 0x0F);
      struct cttp_h2_huff_step const* step = &CTTP_H2_HUFF[state][nibble];
      if (step->sym >= 0) {
        if (n == cap) return CTTP_ELIMIT;
        dst[n++] = (char)step->sym;
      } else if (step->sym == -2) {
        return CTTP_EPROTO;
      }
      state = step->next;
    }
  }
  if (!CTTP_H2_HUFF_END_OK[state]) return CTTP_EPROTO;
  *produced = n;
  return CTTP_OK;
}

/* RFC 7541 5.1: the value sits in the prefix bits and whatever does not fit
   continues in 7-bit groups whose top bit means another group follows. */
static cttp_result read_int(cttp_str block, size_t* at, unsigned prefix, uint64_t* out) {
  if (*at >= block.len) return CTTP_EPROTO;
  uint64_t mask = ((uint64_t)1 << prefix) - 1;
  uint64_t value = (unsigned char)block.data[*at] & mask;
  (*at)++;
  if (value < mask) {
    *out = value;
    return CTTP_OK;
  }
  unsigned shift = 0;
  for (;;) {
    if (*at >= block.len) return CTTP_EPROTO;
    unsigned char byte = (unsigned char)block.data[(*at)++];
    if (shift > 28) return CTTP_EOVERFLOW;
    value += (uint64_t)(byte & 0x7F) << shift;
    if (value > UINT32_MAX) return CTTP_EOVERFLOW;
    shift += 7;
    if ((byte & 0x80) == 0) break;
  }
  *out = value;
  return CTTP_OK;
}

static cttp_result read_string(
  cttp_str block,
  size_t* at,
  char* arena,
  size_t arena_cap,
  size_t* arena_used,
  cttp_str* out
) {
  if (*at >= block.len) return CTTP_EPROTO;
  bool huffman = ((unsigned char)block.data[*at] & 0x80) != 0;
  uint64_t len = 0;
  cttp_result r = read_int(block, at, 7, &len);
  if (r != CTTP_OK) return r;
  if (len > block.len - *at) return CTTP_EPROTO;
  char const* src = block.data + *at;
  *at += (size_t)len;
  if (!huffman) {
    *out = (cttp_str){.data = src, .len = (size_t)len};
    return CTTP_OK;
  }
  if (*arena_used > arena_cap) return CTTP_ELIMIT;
  size_t produced = 0;
  r = huff_decode(src, (size_t)len, arena + *arena_used, arena_cap - *arena_used, &produced);
  if (r != CTTP_OK) return r;
  *out = (cttp_str){.data = arena + *arena_used, .len = produced};
  *arena_used += produced;
  return CTTP_OK;
}

/* ------------------------------------------------------------ dynamic table */

/* An entry is four bytes of name length, four of value length, then the bytes. */
static void put_u32(char* p, uint32_t v) {
  p[0] = (char)(unsigned char)v;
  p[1] = (char)(unsigned char)(v >> 8);
  p[2] = (char)(unsigned char)(v >> 16);
  p[3] = (char)(unsigned char)(v >> 24);
}

static uint32_t get_u32(char const* p) {
  return (uint32_t)(unsigned char)p[0]
    | ((uint32_t)(unsigned char)p[1] << 8)
    | ((uint32_t)(unsigned char)p[2] << 16)
    | ((uint32_t)(unsigned char)p[3] << 24);
}

static size_t entry_stored(char const* p) {
  return 8 + (size_t)get_u32(p) + (size_t)get_u32(p + 4);
}

static size_t entry_accounted(char const* p) {
  return 32 + (size_t)get_u32(p) + (size_t)get_u32(p + 4);
}

void cttp_h2_hpack_init(cttp_h2_hpack* hp, char* table, size_t cap) {
  if (!hp) return;
  *hp = (cttp_h2_hpack){.table = table, .cap = table ? cap : 0, .limit = table ? cap : 0};
}

static void table_evict(cttp_h2_hpack* hp) {
  if (hp->head >= hp->used) return;
  hp->size -= entry_accounted(hp->table + hp->head);
  hp->head += entry_stored(hp->table + hp->head);
  if (hp->head == hp->used) hp->head = hp->used = 0;
}

/* RFC 7541 4.4: an entry bigger than the whole table empties it and is not
   stored; otherwise the oldest entries make room for it. */
static void table_add(cttp_h2_hpack* hp, cttp_str name, cttp_str value) {
  size_t accounted = 32 + name.len + value.len;
  size_t stored = 8 + name.len + value.len;
  if (accounted > hp->cap) {
    hp->head = hp->used = 0;
    hp->size = 0;
    return;
  }
  while (hp->size + accounted > hp->cap && hp->head < hp->used) table_evict(hp);
  if (hp->used + stored > hp->cap) {
    size_t live = hp->used - hp->head;
    if (live > 0) memmove(hp->table, hp->table + hp->head, live);
    hp->head = 0;
    hp->used = live;
  }
  put_u32(hp->table + hp->used, (uint32_t)name.len);
  put_u32(hp->table + hp->used + 4, (uint32_t)value.len);
  memcpy(hp->table + hp->used + 8, name.data, name.len);
  memcpy(hp->table + hp->used + 8 + name.len, value.data, value.len);
  hp->used += stored;
  hp->size += accounted;
}

/* Dynamic index 1 is the newest entry, so count the ring and walk to it. */
static bool table_get(cttp_h2_hpack const* hp, uint64_t index, cttp_str* name, cttp_str* value) {
  size_t off = hp->head;
  size_t count = 0;
  while (off < hp->used) {
    off += entry_stored(hp->table + off);
    count++;
  }
  if (index == 0 || index > count) return false;
  size_t target = count - (size_t)index;
  off = hp->head;
  for (size_t i = 0; i < target; i++) off += entry_stored(hp->table + off);
  uint32_t name_len = get_u32(hp->table + off);
  uint32_t value_len = get_u32(hp->table + off + 4);
  *name = (cttp_str){.data = hp->table + off + 8, .len = name_len};
  *value = (cttp_str){.data = hp->table + off + 8 + name_len, .len = value_len};
  return true;
}

/* Static rows and the dynamic table share one index space. */
static bool lookup(cttp_h2_hpack const* hp, uint64_t index, cttp_str* name, cttp_str* value) {
  if (index == 0) return false;
  if (index <= (uint64_t)STATIC_COUNT) {
    *name = STATIC_TABLE[index - 1].name;
    *value = STATIC_TABLE[index - 1].value;
    return true;
  }
  return table_get(hp, index - (uint64_t)STATIC_COUNT, name, value);
}

/* -------------------------------------------------------------------- decode */

cttp_result cttp_h2_hpack_get(cttp_h2_hpack_ctx* ctx) {
  if (!ctx) return CTTP_EINVAL;
  cttp_h2_hpack* hp = ctx->hp;
  cttp_str block = ctx->block;
  cttp_header* fields = ctx->fields;
  size_t field_cap = ctx->field_cap;
  char* arena = ctx->arena;
  size_t arena_cap = ctx->arena_cap;
  size_t* arena_used = &ctx->arena_used;
  size_t* field_count = &ctx->field_count;
  if (!hp || !hp->table || !fields || !field_count || !arena || !arena_used) return CTTP_EINVAL;

  size_t at = 0;
  size_t count = 0;
  while (at < block.len) {
    unsigned char byte = (unsigned char)block.data[at];
    cttp_str name = CTTP_NIL;
    cttp_str value = CTTP_NIL;
    bool copy_name = false;
    bool copy_value = false;

    if ((byte & 0x80) != 0) {
      uint64_t index = 0;
      cttp_result r = read_int(block, &at, 7, &index);
      if (r != CTTP_OK) return r;
      if (!lookup(hp, index, &name, &value)) return CTTP_EPROTO;
      copy_name = index > (uint64_t)STATIC_COUNT;
      copy_value = copy_name;
    } else if ((byte & 0xE0) == 0x20) {
      uint64_t size = 0;
      cttp_result r = read_int(block, &at, 5, &size);
      if (r != CTTP_OK) return r;
      if (size > hp->limit) return CTTP_EPROTO;
      hp->cap = (size_t)size;
      while (hp->size > hp->cap) table_evict(hp);
      continue;
    } else {
      bool incremental = (byte & 0xC0) == 0x40;
      unsigned prefix = incremental ? 6u : 4u;
      uint64_t index = 0;
      cttp_result r = read_int(block, &at, prefix, &index);
      if (r != CTTP_OK) return r;
      if (index == 0) {
        r = read_string(block, &at, arena, arena_cap, arena_used, &name);
        if (r != CTTP_OK) return r;
      } else {
        cttp_str ignored = CTTP_NIL;
        if (!lookup(hp, index, &name, &ignored)) return CTTP_EPROTO;
        copy_name = index > (uint64_t)STATIC_COUNT;
      }
      r = read_string(block, &at, arena, arena_cap, arena_used, &value);
      if (r != CTTP_OK) return r;
      if (copy_name) {
        /* The insert below may evict the entry this name points at, so give the
           field its own copy first and store from that copy. */
        if (*arena_used > arena_cap || arena_cap - *arena_used < name.len) return CTTP_ELIMIT;
        memcpy(arena + *arena_used, name.data, name.len);
        name = (cttp_str){.data = arena + *arena_used, .len = name.len};
        *arena_used += name.len;
        copy_name = false;
      }
      if (incremental) table_add(hp, name, value);
    }

    if (count == field_cap) return CTTP_ELIMIT;
    if (copy_name) {
      if (*arena_used > arena_cap || arena_cap - *arena_used < name.len) return CTTP_ELIMIT;
      memcpy(arena + *arena_used, name.data, name.len);
      name = (cttp_str){.data = arena + *arena_used, .len = name.len};
      *arena_used += name.len;
    }
    if (copy_value) {
      if (*arena_used > arena_cap || arena_cap - *arena_used < value.len) return CTTP_ELIMIT;
      memcpy(arena + *arena_used, value.data, value.len);
      value = (cttp_str){.data = arena + *arena_used, .len = value.len};
      *arena_used += value.len;
    }
    fields[count++] = (cttp_header){.name = name, .value = value};
  }
  *field_count = count;
  return CTTP_OK;
}

/* -------------------------------------------------------------------- encode */

static bool write_int(cttp_writer* w, unsigned char bits, unsigned prefix, uint64_t value) {
  uint64_t mask = ((uint64_t)1 << prefix) - 1;
  if (value < mask) {
    unsigned char byte = (unsigned char)(bits | (unsigned char)value);
    return cttp_put(w, &byte, 1);
  }
  unsigned char byte = (unsigned char)(bits | (unsigned char)mask);
  if (!cttp_put(w, &byte, 1)) return false;
  value -= mask;
  while (value >= 128) {
    unsigned char more = (unsigned char)(0x80 | (unsigned char)(value & 0x7F));
    if (!cttp_put(w, &more, 1)) return false;
    value >>= 7;
  }
  unsigned char last = (unsigned char)value;
  return cttp_put(w, &last, 1);
}

static bool write_string(cttp_writer* w, cttp_str s) {
  if (!write_int(w, 0, 7, s.len)) return false;
  return cttp_put_str(w, s);
}

static uint64_t static_status_index(unsigned status) {
  switch (status) {
    case 200: return 8;
    case 204: return 9;
    case 206: return 10;
    case 304: return 11;
    case 400: return 12;
    case 404: return 13;
    case 500: return 14;
    default : return 0;
  }
}

bool h2_encode_status(cttp_writer* w, unsigned status) {
  uint64_t index = static_status_index(status);
  if (index != 0) return write_int(w, 0x80, 7, index);
  if (status < 100 || status > 999) return false;
  char digits[3];
  digits[0] = (char)('0' + (int)(status / 100));
  digits[1] = (char)('0' + (int)((status / 10) % 10));
  digits[2] = (char)('0' + (int)(status % 10));
  if (!write_int(w, 0, 4, 8)) return false; /* literal, name is static ":status" */
  return write_string(w, (cttp_str){.data = digits, .len = sizeof digits});
}

bool h2_encode_field(cttp_writer* w, cttp_str name, cttp_str value) {
  if (name.len == 0) return false;
  if (!write_int(w, 0, 4, 0)) return false; /* literal without indexing, new name */
  if (!write_string(w, name)) return false;
  return write_string(w, value);
}
