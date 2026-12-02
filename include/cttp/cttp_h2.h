#ifndef CTTP_H2_H
#define CTTP_H2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cttp/cttp.h"

/* HTTP/2 (RFC 9113) above the core: frames, HPACK and the connection state
   machine. No socket, no allocation: every buffer belongs to the caller, which
   is what keeps the layer testable by feeding bytes and what keeps a DATA
   payload a view rather than a copy. */

constexpr size_t CTTP_H2_TABLE_DEFAULT = 4096;
constexpr size_t CTTP_H2_ARENA_DEFAULT = 4096;
constexpr size_t CTTP_H2_HEADERS_DEFAULT = 32;

/* The dynamic table (RFC 7541 2.3): caller storage, entries kept in one byte
   ring from `head` to `used`, evicted oldest first. `cap` follows the peer's
   size updates and `limit` is what our SETTINGS_HEADER_TABLE_SIZE allows. */
struct cttp_h2_hpack {
  char* table;
  size_t cap;
  size_t limit;
  size_t size; /* accounted the way RFC 7541 4.1 counts: 32 + name + value */
  size_t used;
  size_t head;
};

void cttp_h2_hpack_init(struct cttp_h2_hpack* hp, char* table, size_t table_cap, size_t limit);

/* Decodes one complete header block into `fields`. A name or value that is a
   plain literal stays a view into `block`; anything Huffman coded or taken from
   the dynamic table is copied into `arena`, because the table can be evicted by
   a later field of the same block. CTTP_EPROTO: bad index, size update above
   the limit, bad Huffman padding, an integer that does not fit. CTTP_ELIMIT:
   `fields` or `arena` full. `arena_used` is in/out. */
[[nodiscard]] enum cttp_result cttp_h2_hpack_decode(
  struct cttp_h2_hpack* hp,
  struct cttp_str block,
  struct cttp_header* fields,
  size_t field_cap,
  size_t* field_count,
  char* arena,
  size_t arena_cap,
  size_t* arena_used
);

/* Encoding is deliberately dumb: a static-table index for a status we know,
   literals without indexing for everything else, never Huffman and never the
   dynamic table. Legal, tiny, and it cannot desync a decoder. */
[[nodiscard]] bool cttp_h2_hpack_status(struct cttp_writer* w, unsigned status);
[[nodiscard]] bool
cttp_h2_hpack_field(struct cttp_writer* w, struct cttp_str name, struct cttp_str value);

#endif
