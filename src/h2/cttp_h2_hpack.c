#include <string.h>

#include "cttp/cttp_h2.h"
#include "cttp_h2_huff.h"

/* ---------------------------------------------------------------- the tables */

/* RFC 7541 Appendix A, 1-based indices; a row with an empty value is a name. */
static struct cttp_header const STATIC_TABLE[61] = {
  {.name = CTTP_SLIT(":authority"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT(":method"), .value = CTTP_SLIT("GET")},
  {.name = CTTP_SLIT(":method"), .value = CTTP_SLIT("POST")},
  {.name = CTTP_SLIT(":path"), .value = CTTP_SLIT("/")},
  {.name = CTTP_SLIT(":path"), .value = CTTP_SLIT("/index.html")},
  {.name = CTTP_SLIT(":scheme"), .value = CTTP_SLIT("http")},
  {.name = CTTP_SLIT(":scheme"), .value = CTTP_SLIT("https")},
  {.name = CTTP_SLIT(":status"), .value = CTTP_SLIT("200")},
  {.name = CTTP_SLIT(":status"), .value = CTTP_SLIT("204")},
  {.name = CTTP_SLIT(":status"), .value = CTTP_SLIT("206")},
  {.name = CTTP_SLIT(":status"), .value = CTTP_SLIT("304")},
  {.name = CTTP_SLIT(":status"), .value = CTTP_SLIT("400")},
  {.name = CTTP_SLIT(":status"), .value = CTTP_SLIT("404")},
  {.name = CTTP_SLIT(":status"), .value = CTTP_SLIT("500")},
  {.name = CTTP_SLIT("accept-charset"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("accept-encoding"), .value = CTTP_SLIT("gzip, deflate")},
  {.name = CTTP_SLIT("accept-language"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("accept-ranges"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("accept"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("access-control-allow-origin"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("age"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("allow"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("authorization"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("cache-control"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("content-disposition"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("content-encoding"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("content-language"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("content-length"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("content-location"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("content-range"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("content-type"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("cookie"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("date"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("etag"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("expect"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("expires"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("from"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("host"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("if-match"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("if-modified-since"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("if-none-match"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("if-range"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("if-unmodified-since"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("last-modified"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("link"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("location"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("max-forwards"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("proxy-authenticate"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("proxy-authorization"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("range"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("referer"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("refresh"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("retry-after"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("server"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("set-cookie"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("strict-transport-security"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("transfer-encoding"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("user-agent"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("vary"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("via"), .value = CTTP_STR_EMPTY},
  {.name = CTTP_SLIT("www-authenticate"), .value = CTTP_STR_EMPTY},
};

enum {
  STATIC_COUNT = sizeof STATIC_TABLE / sizeof STATIC_TABLE[0]
};

/* ------------------------------------------------------------------- strings */

static enum cttp_result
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
static enum cttp_result
read_int(struct cttp_str block, size_t* at, unsigned prefix, uint64_t* out) {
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

static enum cttp_result read_string(
  struct cttp_str block,
  size_t* at,
  char* arena,
  size_t arena_cap,
  size_t* arena_used,
  struct cttp_str* out
) {
  if (*at >= block.len) return CTTP_EPROTO;
  bool huffman = ((unsigned char)block.data[*at] & 0x80) != 0;
  uint64_t len = 0;
  enum cttp_result r = read_int(block, at, 7, &len);
  if (r != CTTP_OK) return r;
  if (len > block.len - *at) return CTTP_EPROTO;
  char const* src = block.data + *at;
  *at += (size_t)len;
  if (!huffman) {
    *out = (struct cttp_str){.data = src, .len = (size_t)len};
    return CTTP_OK;
  }
  if (*arena_used > arena_cap) return CTTP_ELIMIT;
  size_t produced = 0;
  r = huff_decode(src, (size_t)len, arena + *arena_used, arena_cap - *arena_used, &produced);
  if (r != CTTP_OK) return r;
  *out = (struct cttp_str){.data = arena + *arena_used, .len = produced};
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

void cttp_h2_hpack_init(struct cttp_h2_hpack* hp, char* table, size_t table_cap, size_t limit) {
  *hp = (struct cttp_h2_hpack){.table = table, .cap = limit, .limit = limit};
  if (table_cap < limit) hp->cap = table_cap;
}

static void table_evict(struct cttp_h2_hpack* hp) {
  if (hp->head >= hp->used) return;
  hp->size -= entry_accounted(hp->table + hp->head);
  hp->head += entry_stored(hp->table + hp->head);
  if (hp->head == hp->used) hp->head = hp->used = 0;
}

/* RFC 7541 4.4: an entry bigger than the whole table empties it and is not
   stored; otherwise the oldest entries make room for it. */
static void table_add(struct cttp_h2_hpack* hp, struct cttp_str name, struct cttp_str value) {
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
static bool table_get(
  struct cttp_h2_hpack const* hp,
  uint64_t index,
  struct cttp_str* name,
  struct cttp_str* value
) {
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
  *name = (struct cttp_str){.data = hp->table + off + 8, .len = name_len};
  *value = (struct cttp_str){.data = hp->table + off + 8 + name_len, .len = value_len};
  return true;
}

/* Static rows and the dynamic table share one index space. */
static bool lookup(
  struct cttp_h2_hpack const* hp,
  uint64_t index,
  struct cttp_str* name,
  struct cttp_str* value
) {
  if (index == 0) return false;
  if (index <= (uint64_t)STATIC_COUNT) {
    *name = STATIC_TABLE[index - 1].name;
    *value = STATIC_TABLE[index - 1].value;
    return true;
  }
  return table_get(hp, index - (uint64_t)STATIC_COUNT, name, value);
}

/* -------------------------------------------------------------------- decode */

enum cttp_result cttp_h2_hpack_decode(
  struct cttp_h2_hpack* hp,
  struct cttp_str block,
  struct cttp_header* fields,
  size_t field_cap,
  size_t* field_count,
  char* arena,
  size_t arena_cap,
  size_t* arena_used
) {
  if (!hp || !hp->table || !fields || !field_count || !arena || !arena_used) return CTTP_EINVAL;

  size_t at = 0;
  size_t count = 0;
  while (at < block.len) {
    unsigned char byte = (unsigned char)block.data[at];
    struct cttp_str name = CTTP_STR_EMPTY;
    struct cttp_str value = CTTP_STR_EMPTY;
    bool copy_name = false;
    bool copy_value = false;

    if ((byte & 0x80) != 0) {
      uint64_t index = 0;
      enum cttp_result r = read_int(block, &at, 7, &index);
      if (r != CTTP_OK) return r;
      if (!lookup(hp, index, &name, &value)) return CTTP_EPROTO;
      copy_name = index > (uint64_t)STATIC_COUNT;
      copy_value = copy_name;
    } else if ((byte & 0xE0) == 0x20) {
      uint64_t size = 0;
      enum cttp_result r = read_int(block, &at, 5, &size);
      if (r != CTTP_OK) return r;
      if (size > hp->limit) return CTTP_EPROTO;
      hp->cap = (size_t)size;
      while (hp->size > hp->cap) table_evict(hp);
      continue;
    } else {
      bool incremental = (byte & 0xC0) == 0x40;
      unsigned prefix = incremental ? 6u : 4u;
      uint64_t index = 0;
      enum cttp_result r = read_int(block, &at, prefix, &index);
      if (r != CTTP_OK) return r;
      if (index == 0) {
        r = read_string(block, &at, arena, arena_cap, arena_used, &name);
        if (r != CTTP_OK) return r;
      } else {
        struct cttp_str ignored = CTTP_STR_EMPTY;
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
        name = (struct cttp_str){.data = arena + *arena_used, .len = name.len};
        *arena_used += name.len;
        copy_name = false;
      }
      if (incremental) table_add(hp, name, value);
    }

    if (count == field_cap) return CTTP_ELIMIT;
    if (copy_name) {
      if (*arena_used > arena_cap || arena_cap - *arena_used < name.len) return CTTP_ELIMIT;
      memcpy(arena + *arena_used, name.data, name.len);
      name = (struct cttp_str){.data = arena + *arena_used, .len = name.len};
      *arena_used += name.len;
    }
    if (copy_value) {
      if (*arena_used > arena_cap || arena_cap - *arena_used < value.len) return CTTP_ELIMIT;
      memcpy(arena + *arena_used, value.data, value.len);
      value = (struct cttp_str){.data = arena + *arena_used, .len = value.len};
      *arena_used += value.len;
    }
    fields[count++] = (struct cttp_header){.name = name, .value = value};
  }
  *field_count = count;
  return CTTP_OK;
}

/* -------------------------------------------------------------------- encode */

static bool write_int(struct cttp_writer* w, unsigned char bits, unsigned prefix, uint64_t value) {
  uint64_t mask = ((uint64_t)1 << prefix) - 1;
  if (value < mask) {
    unsigned char byte = (unsigned char)(bits | (unsigned char)value);
    return cttp_write(w, &byte, 1);
  }
  unsigned char byte = (unsigned char)(bits | (unsigned char)mask);
  if (!cttp_write(w, &byte, 1)) return false;
  value -= mask;
  while (value >= 128) {
    unsigned char more = (unsigned char)(0x80 | (unsigned char)(value & 0x7F));
    if (!cttp_write(w, &more, 1)) return false;
    value >>= 7;
  }
  unsigned char last = (unsigned char)value;
  return cttp_write(w, &last, 1);
}

static bool write_string(struct cttp_writer* w, struct cttp_str s) {
  if (!write_int(w, 0, 7, s.len)) return false;
  return cttp_write_str(w, s);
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

bool cttp_h2_hpack_status(struct cttp_writer* w, unsigned status) {
  uint64_t index = static_status_index(status);
  if (index != 0) return write_int(w, 0x80, 7, index);
  if (status < 100 || status > 999) return false;
  char digits[3];
  digits[0] = (char)('0' + (int)(status / 100));
  digits[1] = (char)('0' + (int)((status / 10) % 10));
  digits[2] = (char)('0' + (int)(status % 10));
  if (!write_int(w, 0, 4, 8)) return false; /* literal, name is static ":status" */
  return write_string(w, (struct cttp_str){.data = digits, .len = sizeof digits});
}

bool cttp_h2_hpack_field(struct cttp_writer* w, struct cttp_str name, struct cttp_str value) {
  if (name.len == 0) return false;
  if (!write_int(w, 0, 4, 0)) return false; /* literal without indexing, new name */
  if (!write_string(w, name)) return false;
  return write_string(w, value);
}
