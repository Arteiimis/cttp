#include "support.h"

#include <stdio.h>
#include <string.h>

#include "../src/h2/cttp_h2_internal.h"
#include "cttp/cttp_h2.h"

SUITE("h2_hpack")

enum {
  TABLE_CAP = 4096,
  ARENA_CAP = 8192,
  FIELD_CAP = 32
};

static char g_table[TABLE_CAP];
static char g_arena[ARENA_CAP];
static char g_block[2048];
static cttp_header g_fields[FIELD_CAP];
static char g_table2[TABLE_CAP];
static char g_arena2[ARENA_CAP];
static char g_block2[4096];
static cttp_header g_fields2[FIELD_CAP];

/* Where the decoder is allowed to point. A name or value is a view into the
   caller's block, into the caller's arena, or at a static-table literal - and a
   static literal is a fixed address, so the check is by identity, not by
   "somewhere outside the dynamic table", which any wild pointer would pass.
   The addresses are captured by decoding each static entry once. */
#define STATIC_ENTRIES 61
struct static_view {
  char const* data;
  size_t len;
};
static struct static_view g_static_name[STATIC_ENTRIES + 1][2];
static bool g_static_ready;
static char g_snap_table[TABLE_CAP];

static void snap_static(void) {
  if (g_static_ready) return;
  g_static_ready = true;
  for (unsigned index = 1; index <= STATIC_ENTRIES; index++) {
    char block[2] = {(char)(0x80 | (int)index), 0};
    cttp_h2_hpack hp;
    cttp_h2_hpack_init(&hp, g_snap_table, sizeof g_snap_table);
    cttp_header fields[1];
    cttp_h2_hpack_ctx ctx = {
      .hp = &hp,
      .block = {.data = block, .len = 1},
      .fields = fields,
      .field_cap = 1,
      .arena = g_arena2,
      .arena_cap = sizeof g_arena2,
    };
    if (cttp_h2_hpack_get(&ctx) != CTTP_OK || ctx.field_count != 1) continue;
    g_static_name[index][0] = (struct static_view){fields[0].name.data, fields[0].name.len};
    g_static_name[index][1] = (struct static_view){fields[0].value.data, fields[0].value.len};
  }
}

static bool in_static(cttp_str view) {
  for (unsigned i = 1; i <= STATIC_ENTRIES; i++) {
    for (int k = 0; k < 2; k++) {
      if (g_static_name[i][k].data == view.data && g_static_name[i][k].len == view.len) {
        return true;
      }
    }
  }
  return false;
}

static void reset(cttp_h2_hpack* hp, size_t limit) {
  memset(g_arena, 0, sizeof g_arena);
  cttp_h2_hpack_init(hp, g_table, sizeof g_table);
  hp->limit = limit;
  if (hp->cap > limit) hp->cap = limit;
}

/* The context shape the tests read best: decode one block into g_fields. */
static cttp_result decode_into(
  cttp_h2_hpack* hp,
  cttp_str block,
  cttp_header* fields,
  size_t cap,
  size_t* count,
  char* arena,
  size_t arena_cap,
  size_t* arena_used
) {
  cttp_h2_hpack_ctx ctx = {
    .hp = hp,
    .block = block,
    .fields = fields,
    .field_cap = cap,
    .arena = arena,
    .arena_cap = arena_cap,
    .arena_used = *arena_used,
  };
  cttp_result r = cttp_h2_hpack_get(&ctx);
  *count = ctx.field_count;
  *arena_used = ctx.arena_used;
  return r;
}

static cttp_result decode(
  cttp_h2_hpack* hp,
  char const* hex,
  cttp_header** fields,
  size_t* count,
  size_t arena_cap,
  size_t* arena_used
) {
  size_t len = sup_hex(hex, g_block, sizeof g_block);
  if (len == SIZE_MAX) return CTTP_EINVAL;
  *fields = g_fields;
  *count = 0;
  *arena_used = 0;
  return decode_into(
    hp,
    (cttp_str){.data = g_block, .len = len},
    g_fields,
    FIELD_CAP,
    count,
    g_arena,
    arena_cap,
    arena_used
  );
}

static void expect_fields(cttp_header const* f, size_t n, char const* const* want, size_t pairs) {
  CHECK(n == pairs);
  for (size_t i = 0; i < pairs && i < n; i++) {
    CHECK_STR(f[i].name, want[i * 2]);
    CHECK_STR(f[i].value, want[i * 2 + 1]);
  }
}

static char const* const REQ_FIRST[] =
  {":method", "GET", ":scheme", "http", ":path", "/", ":authority", "www.example.com"};

static char const* const REQ_SECOND[] =
  {":method",
   "GET",
   ":scheme",
   "http",
   ":path",
   "/",
   ":authority",
   "www.example.com",
   "cache-control",
   "no-cache"};

static char const* const REQ_THIRD[] =
  {":method",
   "GET",
   ":scheme",
   "https",
   ":path",
   "/index.html",
   ":authority",
   "www.example.com",
   "custom-key",
   "custom-value"};

static char const* const RES_FIRST[] =
  {":status",
   "302",
   "cache-control",
   "private",
   "date",
   "Mon, 21 Oct 2013 20:13:21 GMT",
   "location",
   "https://www.example.com"};

static char const* const RES_SECOND[] =
  {":status",
   "307",
   "cache-control",
   "private",
   "date",
   "Mon, 21 Oct 2013 20:13:21 GMT",
   "location",
   "https://www.example.com"};

static char const* const RES_THIRD[] =
  {":status",
   "200",
   "cache-control",
   "private",
   "date",
   "Mon, 21 Oct 2013 20:13:22 GMT",
   "location",
   "https://www.example.com",
   "content-encoding",
   "gzip",
   "set-cookie",
   "foo=ASDJKHQKBZXOQWEOPIUAXQWEOIU; max-age=3600; version=1"};

#define PAIRS(list) (sizeof list / sizeof list[0] / 2)

TEST(literals, "h2") {
  cttp_h2_hpack hp;
  cttp_header* f = CTTP_NULL;
  size_t n = 0;
  size_t used = 0;
  reset(&hp, 4096);

  /* C.2.1 */
  CHECK_RESULT(
    decode(&hp, "400a637573746f6d2d6b65790d637573746f6d2d686561646572", &f, &n, ARENA_CAP, &used),
    CTTP_OK
  );
  char const* const c21[] = {"custom-key", "custom-header"};
  expect_fields(f, n, c21, PAIRS(c21));
  /* a plain literal is a view */
  CHECK(f[0].name.data >= g_block && f[0].name.data < g_block + sizeof g_block);
  CHECK(used == 0);

  /* C.2.2 */
  CHECK_RESULT(decode(&hp, "040c2f73616d706c652f70617468", &f, &n, ARENA_CAP, &used), CTTP_OK);
  char const* const c22[] = {":path", "/sample/path"};
  expect_fields(f, n, c22, PAIRS(c22));

  /* C.2.3 */
  CHECK_RESULT(
    decode(&hp, "100870617373776f726406736563726574", &f, &n, ARENA_CAP, &used),
    CTTP_OK
  );
  char const* const c23[] = {"password", "secret"};
  expect_fields(f, n, c23, PAIRS(c23));

  /* C.2.4 */
  CHECK_RESULT(decode(&hp, "8282", &f, &n, ARENA_CAP, &used), CTTP_OK);
  char const* const c24[] = {":method", "GET", ":method", "GET"};
  expect_fields(f, n, c24, PAIRS(c24));
  CHECK(used == 0);
}

TEST(requests_plain, "h2") {
  cttp_h2_hpack hp;
  cttp_header* f = CTTP_NULL;
  size_t n = 0;
  size_t used = 0;
  reset(&hp, 4096);

  CHECK_RESULT(
    decode(&hp, "828684410f7777772e6578616d706c652e636f6d", &f, &n, ARENA_CAP, &used),
    CTTP_OK
  );
  expect_fields(f, n, REQ_FIRST, PAIRS(REQ_FIRST));

  CHECK_RESULT(decode(&hp, "828684be58086e6f2d6361636865", &f, &n, ARENA_CAP, &used), CTTP_OK);
  expect_fields(f, n, REQ_SECOND, PAIRS(REQ_SECOND));

  CHECK_RESULT(
    decode(
      &hp,
      "828785bf400a637573746f6d2d6b65790c637573746f6d2d76616c7565",
      &f,
      &n,
      ARENA_CAP,
      &used
    ),
    CTTP_OK
  );
  expect_fields(f, n, REQ_THIRD, PAIRS(REQ_THIRD));
}

TEST(requests_huffman, "h2") {
  cttp_h2_hpack hp;
  cttp_header* f = CTTP_NULL;
  size_t n = 0;
  size_t used = 0;
  reset(&hp, 4096);

  CHECK_RESULT(
    decode(&hp, "828684418cf1e3c2e5f23a6ba0ab90f4ff", &f, &n, ARENA_CAP, &used),
    CTTP_OK
  );
  expect_fields(f, n, REQ_FIRST, PAIRS(REQ_FIRST));
  /* Huffman strings land in the arena */
  CHECK(f[3].value.data >= g_arena && f[3].value.data < g_arena + ARENA_CAP);
  CHECK(used > 0);

  CHECK_RESULT(decode(&hp, "828684be5886a8eb10649cbf", &f, &n, ARENA_CAP, &used), CTTP_OK);
  expect_fields(f, n, REQ_SECOND, PAIRS(REQ_SECOND));

  CHECK_RESULT(
    decode(&hp, "828785bf408825a849e95ba97d7f8925a849e95bb8e8b4bf", &f, &n, ARENA_CAP, &used),
    CTTP_OK
  );
  expect_fields(f, n, REQ_THIRD, PAIRS(REQ_THIRD));
}

TEST(responses_plain, "h2") {
  cttp_h2_hpack hp;
  cttp_header* f = CTTP_NULL;
  size_t n = 0;
  size_t used = 0;
  reset(&hp, 256); /* peer's table size, C.5 */

  CHECK_RESULT(
    decode(
      &hp,
      "4803333032580770726976617465611d4d6f6e2c203231204f637420323031332032303a31333a323120474d"
      "546e1768747470733a2f2f7777772e6578616d706c652e636f6d",
      &f,
      &n,
      ARENA_CAP,
      &used
    ),
    CTTP_OK
  );
  expect_fields(f, n, RES_FIRST, PAIRS(RES_FIRST));

  /* dynamic table only */
  CHECK_RESULT(decode(&hp, "4803333037c1c0bf", &f, &n, ARENA_CAP, &used), CTTP_OK);
  expect_fields(f, n, RES_SECOND, PAIRS(RES_SECOND));

  CHECK_RESULT(
    decode(
      &hp,
      "88c1611d4d6f6e2c203231204f637420323031332032303a31333a323220474d54c05a04677a69707738666f6f"
      "3d4153444a4b48514b425a584f5157454f50495541585157454f49553b206d61782d6167653d333630303b20"
      "76657273696f6e3d31",
      &f,
      &n,
      ARENA_CAP,
      &used
    ),
    CTTP_OK
  );
  expect_fields(f, n, RES_THIRD, PAIRS(RES_THIRD));
}

TEST(responses_huffman, "h2") {
  cttp_h2_hpack hp;
  cttp_header* f = CTTP_NULL;
  size_t n = 0;
  size_t used = 0;
  reset(&hp, 256);

  CHECK_RESULT(
    decode(
      &hp,
      "488264025885aec3771a4b6196d07abe941054d444a8200595040b8166e082a62d1bff6e919d29ad171863c7"
      "8f0b97c8e9ae82ae43d3",
      &f,
      &n,
      ARENA_CAP,
      &used
    ),
    CTTP_OK
  );
  expect_fields(f, n, RES_FIRST, PAIRS(RES_FIRST));

  CHECK_RESULT(decode(&hp, "4883640effc1c0bf", &f, &n, ARENA_CAP, &used), CTTP_OK);
  expect_fields(f, n, RES_SECOND, PAIRS(RES_SECOND));

  CHECK_RESULT(
    decode(
      &hp,
      "88c16196d07abe941054d444a8200595040b8166e084a62d1bffc05a839bd9ab77ad94e7821dd7f2e6c7b335"
      "dfdfcd5b3960d5af27087f3672c1ab270fb5291f9587316065c003ed4ee5b1063d5007",
      &f,
      &n,
      ARENA_CAP,
      &used
    ),
    CTTP_OK
  );
  expect_fields(f, n, RES_THIRD, PAIRS(RES_THIRD));
}

TEST(table_size, "h2") {
  cttp_h2_hpack hp;
  cttp_header* f = CTTP_NULL;
  size_t n = 0;
  size_t used = 0;
  reset(&hp, 4096);

  CHECK_RESULT(decode(&hp, "3fe11f", &f, &n, ARENA_CAP, &used), CTTP_OK); /* 4096 */
  CHECK(f == g_fields);
  CHECK(hp.cap == 4096);
  CHECK(n == 0);

  CHECK_RESULT(decode(&hp, "3f61", &f, &n, ARENA_CAP, &used), CTTP_OK); /* 128 */
  CHECK(hp.cap == 128);

  CHECK_RESULT(decode(&hp, "3fe21f", &f, &n, ARENA_CAP, &used), CTTP_EPROTO); /* 4097 */
  CHECK(hp.cap == 128);
}

TEST(errors, "h2") {
  cttp_h2_hpack hp;
  cttp_header* f = CTTP_NULL;
  size_t n = 0;
  size_t used = 0;
  reset(&hp, 4096);

  CHECK_RESULT(decode(&hp, "80", &f, &n, ARENA_CAP, &used), CTTP_EPROTO);     /* index 0 */
  CHECK_RESULT(decode(&hp, "ff", &f, &n, ARENA_CAP, &used), CTTP_EPROTO);     /* truncated int */
  CHECK_RESULT(decode(&hp, "00", &f, &n, ARENA_CAP, &used), CTTP_EPROTO);     /* no name */
  CHECK_RESULT(decode(&hp, "0081ff", &f, &n, ARENA_CAP, &used), CTTP_EPROTO); /* padding */
  CHECK_RESULT(decode(&hp, "ffffffffff7f", &f, &n, ARENA_CAP, &used), CTTP_EOVERFLOW);
  CHECK_RESULT(decode(&hp, "828684410f777777", &f, &n, ARENA_CAP, &used), CTTP_EPROTO);

  size_t len = sup_hex("828684410f7777772e6578616d706c652e636f6d", g_block, sizeof g_block);
  /* a field cap of two cannot hold four fields */
  CHECK_RESULT(
    cttp_h2_hpack_get(&(cttp_h2_hpack_ctx){
      .hp = &hp,
      .block = {.data = g_block, .len = len},
      .fields = g_fields,
      .field_cap = 2,
      .arena = g_arena,
      .arena_cap = ARENA_CAP,
    }),
    CTTP_ELIMIT
  );

  len = sup_hex("828684418cf1e3c2e5f23a6ba0ab90f4ff", g_block, sizeof g_block);
  size_t count = 0;
  used = 0;
  CHECK_RESULT(
    decode_into(
      &hp,
      (cttp_str){.data = g_block, .len = len},
      g_fields,
      FIELD_CAP,
      &count,
      g_arena,
      4,
      &used
    ),
    CTTP_ELIMIT
  );
}

TEST(encoder, "h2") {
  cttp_h2_hpack hp;
  size_t n = 0;
  size_t used = 0;
  char buf[256];

  /* 200 is static: one byte */
  cttp_writer w;
  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(h2_encode_status(&w, 200));
  CHECK(cttp_writer_len(&w) == 1);
  CHECK((unsigned char)buf[0] == 0x88);

  reset(&hp, 4096);
  CHECK_RESULT(
    decode_into(
      &hp,
      (cttp_str){.data = buf, .len = cttp_writer_len(&w)},
      g_fields,
      FIELD_CAP,
      &n,
      g_arena,
      ARENA_CAP,
      &used
    ),
    CTTP_OK
  );
  char const* const status200[] = {":status", "200"};
  expect_fields(g_fields, n, status200, PAIRS(status200));

  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(h2_encode_status(&w, 418));
  CHECK(h2_encode_field(&w, CTTP_LIT("x-test"), CTTP_LIT("yes")));
  CHECK(h2_encode_field(&w, CTTP_LIT("cache-control"), CTTP_LIT("no-cache")));
  CHECK(!h2_encode_field(&w, CTTP_NIL, CTTP_LIT("v")));

  reset(&hp, 4096);
  CHECK_RESULT(
    decode_into(
      &hp,
      (cttp_str){.data = buf, .len = cttp_writer_len(&w)},
      g_fields,
      FIELD_CAP,
      &n,
      g_arena,
      ARENA_CAP,
      &used
    ),
    CTTP_OK
  );
  char const* const encoded[] = {":status", "418", "x-test", "yes", "cache-control", "no-cache"};
  expect_fields(g_fields, n, encoded, PAIRS(encoded));
  CHECK(used == 0); /* literals without indexing stay views */
}

/* Every status the server can answer with crosses the encoder and comes back.
   The static table is the only place a status can lose its value, so the exact
   index byte is asserted for each one that has an entry. */
TEST(status_codes, "h2") {
  struct {
    unsigned status;
    unsigned char first;
  } const cases[] = {
    {200, 0x88},
    {204, 0x89},
    {206, 0x8a},
    {304, 0x8b},
    {400, 0x8c},
    {404, 0x8d},
    {500, 0x8e},
    {418, 0x08}, /* not in the static table: literal, name index 8 */
  };

  for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
    char buf[64];
    cttp_writer w;
    cttp_writer_init(&w, buf, sizeof buf);
    CHECK(h2_encode_status(&w, cases[i].status));
    CHECK(cttp_writer_len(&w) > 0);
    if (cttp_writer_len(&w) == 0) continue;
    CHECK((unsigned char)buf[0] == cases[i].first);

    cttp_h2_hpack hp;
    reset(&hp, 4096);
    size_t n = 0;
    size_t used = 0;
    CHECK_RESULT(
      decode_into(
        &hp,
        (cttp_str){.data = buf, .len = cttp_writer_len(&w)},
        g_fields,
        FIELD_CAP,
        &n,
        g_arena,
        ARENA_CAP,
        &used
      ),
      CTTP_OK
    );
    CHECK(n == 1);
    if (n == 1) {
      CHECK_STR(g_fields[0].name, ":status");
      uint64_t value = 0;
      CHECK_RESULT(cttp_u64(g_fields[0].value, &value), CTTP_OK);
      CHECK_U64(value, cases[i].status);
    }
  }

  /* 999 is the last status the encoder accepts, 1000 is not a status at all. */
  char buf[16];
  cttp_writer w;
  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(h2_encode_status(&w, 999));
  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(!h2_encode_status(&w, 1000));
}

/* A value that does not fit the seven-bit string length prefix: 300 bytes take
   three bytes of length, which is what exercises the multi-byte integer path on
   both sides of the encoder. */
TEST(long_literals, "h2") {
  static char value[300];
  for (size_t i = 0; i < sizeof value; i++) value[i] = (char)('a' + (i % 26));

  char buf[512];
  cttp_writer w;
  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(h2_encode_field(&w, CTTP_LIT("x-long"), (cttp_str){value, sizeof value}));
  /* 0x00 literal, 0x05 name length, "x-long", 0x7F 300 continues as 0xAD 0x01 */
  CHECK(cttp_writer_len(&w) > 11);
  CHECK((unsigned char)buf[8] == 0x7f);
  CHECK((unsigned char)buf[9] == 0xad);
  CHECK((unsigned char)buf[10] == 0x01);

  cttp_h2_hpack hp;
  reset(&hp, 4096);
  size_t n = 0;
  size_t used = 0;
  CHECK_RESULT(
    decode_into(
      &hp,
      (cttp_str){.data = buf, .len = cttp_writer_len(&w)},
      g_fields,
      FIELD_CAP,
      &n,
      g_arena,
      ARENA_CAP,
      &used
    ),
    CTTP_OK
  );
  CHECK(n == 1);
  if (n != 1) return;
  CHECK_STR(g_fields[0].name, "x-long");
  CHECK_U64(g_fields[0].value.len, sizeof value);
  CHECK(memcmp(g_fields[0].value.data, value, sizeof value) == 0);

  /* The same header through the encoder one more time comes back identical. */
  char again[512];
  cttp_writer w2;
  cttp_writer_init(&w2, again, sizeof again);
  CHECK(h2_encode_field(&w2, g_fields[0].name, g_fields[0].value));
  CHECK(cttp_writer_len(&w2) == cttp_writer_len(&w));
  CHECK(memcmp(again, buf, cttp_writer_len(&w)) == 0);
}

/* Random blocks, with the invariants a decoder must keep regardless of input:
   every view points into memory the caller owns, the arena stays inside its
   budget, and a block that decodes re-encodes to the same fields. */
TEST(fuzz, "h2,fuzz") {
  cttp_h2_hpack hp;
  sup_rng_seed(12345);
  for (int round = 0; round < 200000; round++) {
    reset(&hp, 4096);
    size_t len = sup_rng() % 64;
    for (size_t i = 0; i < len; i++) g_block[i] = (char)(sup_rng() & 0xFF);

    size_t count = 0;
    size_t used = 0;
    cttp_result r = decode_into(
      &hp,
      (cttp_str){.data = g_block, .len = len},
      g_fields,
      FIELD_CAP,
      &count,
      g_arena,
      ARENA_CAP,
      &used
    );
    CHECK(r == CTTP_OK || r == CTTP_EPROTO || r == CTTP_EOVERFLOW || r == CTTP_ELIMIT);
    CHECK(count <= FIELD_CAP);
    CHECK(used <= ARENA_CAP);
    /* the accounting the table is written against never exceeds its capacity */
    CHECK(hp.size <= hp.cap);
    CHECK(hp.used <= hp.cap);
    if (r != CTTP_OK) continue;

    /* A view points into the block, into the arena, or at a static literal -
       never into the mutable dynamic table, whose entries a later field of the
       same block can evict. */
    snap_static();
    for (size_t i = 0; i < count; i++) {
      cttp_str pair[2] = {g_fields[i].name, g_fields[i].value};
      for (int k = 0; k < 2; k++) {
        bool in_block = pair[k].data >= g_block && pair[k].data + pair[k].len <= g_block + len;
        bool in_arena =
          pair[k].data >= g_arena && pair[k].data + pair[k].len <= g_arena + ARENA_CAP;
        CHECK(pair[k].len == 0 || in_block || in_arena || in_static(pair[k]));
      }
    }

    /* Re-encoding then decoding yields the same field list. */
    if (count == 0 || count > 8) continue;
    cttp_writer w;
    cttp_writer_init(&w, g_block2, sizeof g_block2);
    bool encoded = true;
    for (size_t i = 0; i < count && encoded; i++) {
      encoded = h2_encode_field(&w, g_fields[i].name, g_fields[i].value);
    }
    if (!encoded) continue;

    cttp_h2_hpack hp2;
    cttp_h2_hpack_init(&hp2, g_table2, sizeof g_table2);
    size_t count2 = 0;
    size_t used2 = 0;
    CHECK_RESULT(
      decode_into(
        &hp2,
        (cttp_str){.data = g_block2, .len = cttp_writer_len(&w)},
        g_fields2,
        FIELD_CAP,
        &count2,
        g_arena2,
        sizeof g_arena2,
        &used2
      ),
      CTTP_OK
    );
    CHECK(count2 == count);
    for (size_t i = 0; i < count && i < count2; i++) {
      CHECK(cttp_eq(g_fields2[i].name, g_fields[i].name));
      CHECK(cttp_eq(g_fields2[i].value, g_fields[i].value));
    }
  }
}
