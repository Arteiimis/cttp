#include "harness.h"

#include <stdio.h>
#include <string.h>

#include "cttp/cttp_h2.h"

/* RFC 7541 Appendix C, byte for byte: the vectors are the only proof that the
   decoder, the Huffman table and the dynamic table agree with the spec. */

enum {
  TABLE_CAP = 4096,
  ARENA_CAP = 8192,
  FIELD_CAP = 32
};

static char g_table[TABLE_CAP];
static char g_arena[ARENA_CAP];
static char g_block[1024];
static struct cttp_header g_fields[FIELD_CAP];

static int hex_digit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static size_t from_hex(char const* hex, char* out, size_t cap) {
  size_t n = 0;
  for (size_t i = 0; hex[i] != '\0' && hex[i + 1] != '\0'; i += 2) {
    int hi = hex_digit(hex[i]);
    int lo = hex_digit(hex[i + 1]);
    if (hi < 0 || lo < 0 || n == cap) return SIZE_MAX;
    out[n++] = (char)((hi << 4) | lo);
  }
  return n;
}

static void reset(struct cttp_h2_hpack* hp, size_t limit) {
  memset(g_arena, 0, sizeof g_arena);
  cttp_h2_hpack_init(hp, g_table, sizeof g_table, limit);
}

/* Decodes one hex block into g_fields, returning the result and the count. */
static enum cttp_result decode(
  struct cttp_h2_hpack* hp,
  char const* hex,
  struct cttp_header** fields,
  size_t* count,
  size_t arena_cap,
  size_t* arena_used
) {
  size_t len = from_hex(hex, g_block, sizeof g_block);
  if (len == SIZE_MAX) return CTTP_EINVAL;
  *fields = g_fields;
  *count = 0;
  *arena_used = 0;
  return cttp_h2_hpack_decode(
    hp,
    (struct cttp_str){.data = g_block, .len = len},
    g_fields,
    FIELD_CAP,
    count,
    g_arena,
    arena_cap,
    arena_used
  );
}

static void
expect_fields(struct cttp_header const* f, size_t n, char const* const* want, size_t pairs) {
  CHECK(n == pairs);
  for (size_t i = 0; i < pairs && i < n; i++) {
    CHECK_STR(f[i].name, want[i * 2]);
    CHECK_STR(f[i].value, want[i * 2 + 1]);
  }
}

/* ------------------------------------------------------------------ vectors */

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

static void test_literals(void) {
  harness_case("literals");
  struct cttp_h2_hpack hp;
  struct cttp_header* f = nullptr;
  size_t n = 0;
  size_t used = 0;
  reset(&hp, 4096);

  /* C.2.1: incremental indexing, both strings literal. */
  CHECK_RESULT(
    decode(&hp, "400a637573746f6d2d6b65790d637573746f6d2d686561646572", &f, &n, ARENA_CAP, &used),
    CTTP_OK
  );
  char const* const c21[] = {"custom-key", "custom-header"};
  expect_fields(f, n, c21, PAIRS(c21));
  /* A plain literal is a view into the block, not a copy into the arena. */
  CHECK(f[0].name.data >= g_block && f[0].name.data < g_block + sizeof g_block);
  CHECK(used == 0);

  /* C.2.2: literal without indexing, name taken from the static table. */
  CHECK_RESULT(decode(&hp, "040c2f73616d706c652f70617468", &f, &n, ARENA_CAP, &used), CTTP_OK);
  char const* const c22[] = {":path", "/sample/path"};
  expect_fields(f, n, c22, PAIRS(c22));

  /* C.2.3: never indexed. */
  CHECK_RESULT(
    decode(&hp, "100870617373776f726406736563726574", &f, &n, ARENA_CAP, &used),
    CTTP_OK
  );
  char const* const c23[] = {"password", "secret"};
  expect_fields(f, n, c23, PAIRS(c23));

  /* C.2.4: two indexed fields, both from the static table. */
  CHECK_RESULT(decode(&hp, "8282", &f, &n, ARENA_CAP, &used), CTTP_OK);
  char const* const c24[] = {":method", "GET", ":method", "GET"};
  expect_fields(f, n, c24, PAIRS(c24));
  CHECK(used == 0);
}

static void test_requests_plain(void) {
  harness_case("requests_plain");
  struct cttp_h2_hpack hp;
  struct cttp_header* f = nullptr;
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

static void test_requests_huffman(void) {
  harness_case("requests_huffman");
  struct cttp_h2_hpack hp;
  struct cttp_header* f = nullptr;
  size_t n = 0;
  size_t used = 0;
  reset(&hp, 4096);

  CHECK_RESULT(
    decode(&hp, "828684418cf1e3c2e5f23a6ba0ab90f4ff", &f, &n, ARENA_CAP, &used),
    CTTP_OK
  );
  expect_fields(f, n, REQ_FIRST, PAIRS(REQ_FIRST));
  /* Huffman coded strings cannot be views, so they land in the arena. */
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

static void test_responses_plain(void) {
  harness_case("responses_plain");
  struct cttp_h2_hpack hp;
  struct cttp_header* f = nullptr;
  size_t n = 0;
  size_t used = 0;
  reset(&hp, 256); /* the peer's SETTINGS_HEADER_TABLE_SIZE in Appendix C.5 */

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

  /* Indexed entries that only exist in the dynamic table. */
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

static void test_responses_huffman(void) {
  harness_case("responses_huffman");
  struct cttp_h2_hpack hp;
  struct cttp_header* f = nullptr;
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

/* ------------------------------------------------------------- table updates */

static void test_table_size(void) {
  harness_case("table_size");
  struct cttp_h2_hpack hp;
  struct cttp_header* f = nullptr;
  size_t n = 0;
  size_t used = 0;
  reset(&hp, 4096);

  CHECK_RESULT(decode(&hp, "3fe11f", &f, &n, ARENA_CAP, &used), CTTP_OK); /* 4096 */
  CHECK(f == g_fields);
  CHECK(hp.cap == 4096);
  CHECK(n == 0);

  CHECK_RESULT(decode(&hp, "3f61", &f, &n, ARENA_CAP, &used), CTTP_OK); /* 128 */
  CHECK(hp.cap == 128);

  /* Above our SETTINGS_HEADER_TABLE_SIZE is a connection error. */
  CHECK_RESULT(decode(&hp, "3fe21f", &f, &n, ARENA_CAP, &used), CTTP_EPROTO); /* 4097 */
  CHECK(hp.cap == 128);
}

/* -------------------------------------------------------------------- errors */

static void test_errors(void) {
  harness_case("errors");
  struct cttp_h2_hpack hp;
  struct cttp_header* f = nullptr;
  size_t n = 0;
  size_t used = 0;
  reset(&hp, 4096);

  CHECK_RESULT(decode(&hp, "80", &f, &n, ARENA_CAP, &used), CTTP_EPROTO);     /* index 0 */
  CHECK_RESULT(decode(&hp, "ff", &f, &n, ARENA_CAP, &used), CTTP_EPROTO);     /* truncated int */
  CHECK_RESULT(decode(&hp, "00", &f, &n, ARENA_CAP, &used), CTTP_EPROTO);     /* no name */
  CHECK_RESULT(decode(&hp, "0081ff", &f, &n, ARENA_CAP, &used), CTTP_EPROTO); /* padding */
  CHECK_RESULT(decode(&hp, "ffffffffff7f", &f, &n, ARENA_CAP, &used), CTTP_EOVERFLOW);
  CHECK_RESULT(decode(&hp, "828684410f777777", &f, &n, ARENA_CAP, &used), CTTP_EPROTO);

  /* A fields array that cannot hold the block is a limit, not a protocol error. */
  size_t len = from_hex("828684410f7777772e6578616d706c652e636f6d", g_block, sizeof g_block);
  size_t count = 0;
  used = 0;
  CHECK_RESULT(
    cttp_h2_hpack_decode(
      &hp,
      (struct cttp_str){.data = g_block, .len = len},
      g_fields,
      2,
      &count,
      g_arena,
      ARENA_CAP,
      &used
    ),
    CTTP_ELIMIT
  );

  /* So is an arena that cannot hold the Huffman output. */
  len = from_hex("828684418cf1e3c2e5f23a6ba0ab90f4ff", g_block, sizeof g_block);
  count = 0;
  used = 0;
  CHECK_RESULT(
    cttp_h2_hpack_decode(
      &hp,
      (struct cttp_str){.data = g_block, .len = len},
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

/* -------------------------------------------------------------------- encode */

static void test_encoder(void) {
  harness_case("encoder");
  struct cttp_h2_hpack hp;
  size_t n = 0;
  size_t used = 0;
  char buf[256];

  /* 200 is a static entry, so it must be a single indexed byte. */
  struct cttp_writer w;
  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(cttp_h2_hpack_status(&w, 200));
  CHECK(cttp_writer_len(&w) == 1);
  CHECK((unsigned char)buf[0] == 0x88);

  reset(&hp, 4096);
  CHECK_RESULT(
    cttp_h2_hpack_decode(
      &hp,
      (struct cttp_str){.data = buf, .len = cttp_writer_len(&w)},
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

  /* Everything else: a status we have no index for, plus two fields. */
  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(cttp_h2_hpack_status(&w, 418));
  CHECK(cttp_h2_hpack_field(&w, CTTP_SLIT("x-test"), CTTP_SLIT("yes")));
  CHECK(cttp_h2_hpack_field(&w, CTTP_SLIT("cache-control"), CTTP_SLIT("no-cache")));
  CHECK(!cttp_h2_hpack_field(&w, CTTP_STR_EMPTY, CTTP_SLIT("v")));

  reset(&hp, 4096);
  CHECK_RESULT(
    cttp_h2_hpack_decode(
      &hp,
      (struct cttp_str){.data = buf, .len = cttp_writer_len(&w)},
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

/* ---------------------------------------------------------------------- fuzz */

static uint32_t g_seed = 12345;

static uint32_t xorshift(void) {
  uint32_t x = g_seed;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  g_seed = x;
  return x;
}

static void test_fuzz(void) {
  harness_case("fuzz");
  struct cttp_h2_hpack hp;
  for (int round = 0; round < 20000; round++) {
    reset(&hp, 4096);
    size_t len = xorshift() % 64;
    for (size_t i = 0; i < len; i++) g_block[i] = (char)(xorshift() & 0xFF);
    size_t count = 0;
    size_t used = 0;
    enum cttp_result r = cttp_h2_hpack_decode(
      &hp,
      (struct cttp_str){.data = g_block, .len = len},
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
  }
}

int main(void) {
  test_literals();
  test_requests_plain();
  test_requests_huffman();
  test_responses_plain();
  test_responses_huffman();
  test_table_size();
  test_errors();
  test_encoder();
  test_fuzz();
  return harness_report();
}
