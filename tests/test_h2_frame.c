#include "harness.h"

#include <stdio.h>
#include <string.h>

#include "cttp/cttp_h2.h"

/* Every frame head is nine bytes: a 24-bit length, a type, flags and a 31-bit
   stream id. The writers are checked byte for byte, the parser against the same
   bytes, and the two against each other. */

static int hex_digit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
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

/* The bytes a writer produced must equal this hex string exactly. */
static void expect_bytes(struct cttp_writer const* w, char const* hex) {
  char want[256];
  size_t want_len = from_hex(hex, want, sizeof want);
  CHECK(want_len != SIZE_MAX);
  CHECK(cttp_writer_len(w) == want_len);
  if (cttp_writer_len(w) == want_len) CHECK(memcmp(w->data, want, want_len) == 0);
}

static void test_parse(void) {
  harness_case("parse");
  char bytes[64];
  size_t len = from_hex("000000040100000000", bytes, sizeof bytes); /* SETTINGS ack */
  CHECK(len == 9);

  struct cttp_h2_frame frame;
  size_t used = 0;
  CHECK_RESULT(cttp_h2_frame_next(bytes, len, CTTP_H2_MAX_FRAME_DEFAULT, &frame, &used), CTTP_OK);
  CHECK(used == 9);
  CHECK(frame.type == CTTP_H2_SETTINGS);
  CHECK(frame.flags == CTTP_H2_FLAG_ACK);
  CHECK(frame.stream_id == 0);
  CHECK(frame.length == 0);

  /* Eight bytes are not a head yet, and a declared payload must be there. */
  CHECK_RESULT(
    cttp_h2_frame_next(bytes, 8, CTTP_H2_MAX_FRAME_DEFAULT, &frame, &used),
    CTTP_NEED_MORE
  );
  len = from_hex("0000040000000000010000", bytes, sizeof bytes);
  CHECK_RESULT(
    cttp_h2_frame_next(bytes, len, CTTP_H2_MAX_FRAME_DEFAULT, &frame, &used),
    CTTP_NEED_MORE
  );
  len = from_hex("00000400000000000100000000", bytes, sizeof bytes);
  CHECK_RESULT(cttp_h2_frame_next(bytes, len, CTTP_H2_MAX_FRAME_DEFAULT, &frame, &used), CTTP_OK);
  CHECK(frame.type == CTTP_H2_DATA);
  CHECK(frame.stream_id == 1);
  CHECK(frame.length == 4);
  CHECK(used == 13);
  CHECK(frame.payload == bytes + CTTP_H2_FRAME_HEAD);

  /* A reserved stream id bit, and a frame above the negotiated size. */
  len = from_hex("000000000080000001", bytes, sizeof bytes);
  CHECK_RESULT(
    cttp_h2_frame_next(bytes, len, CTTP_H2_MAX_FRAME_DEFAULT, &frame, &used),
    CTTP_EPROTO
  );
  len = from_hex("004001000000000001", bytes, sizeof bytes);
  CHECK_RESULT(
    cttp_h2_frame_next(bytes, len, CTTP_H2_MAX_FRAME_DEFAULT, &frame, &used),
    CTTP_EPROTO
  );
  CHECK_RESULT(cttp_h2_frame_next(bytes, len, 0x4001, &frame, &used), CTTP_NEED_MORE);
}

static void test_writers(void) {
  harness_case("writers");
  char buf[256];
  struct cttp_writer w;

  struct cttp_h2_setting settings[2] = {
    {.id = CTTP_H2_SET_HEADER_TABLE_SIZE, .value = 4096},
    {.id = CTTP_H2_SET_ENABLE_PUSH, .value = 0},
  };
  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(cttp_h2_write_settings(&w, settings, 2));
  expect_bytes(&w, "00000c040000000000000100001000000200000000");

  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(cttp_h2_write_settings_ack(&w));
  expect_bytes(&w, "000000040100000000");

  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(cttp_h2_write_ping(&w, true, "12345678"));
  expect_bytes(&w, "0000080601000000003132333435363738");

  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(cttp_h2_write_window_update(&w, 5, 1000));
  expect_bytes(&w, "000004080000000005000003e8");
  CHECK(!cttp_h2_write_window_update(&w, 5, 0));

  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(cttp_h2_write_rst_stream(&w, 3, CTTP_H2_CANCEL));
  expect_bytes(&w, "00000403000000000300000008");
  CHECK(!cttp_h2_write_rst_stream(&w, 0, CTTP_H2_CANCEL));

  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(cttp_h2_write_goaway(&w, 5, CTTP_H2_NO_ERROR));
  expect_bytes(&w, "0000080700000000000000000500000000");

  /* A DATA frame carries only its head here; the body is a borrowed slice. */
  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(cttp_h2_write_data_head(&w, 1, 32, true));
  expect_bytes(&w, "000020000100000001");
  CHECK(!cttp_h2_write_data_head(&w, 1, CTTP_H2_MAX_FRAME_DEFAULT + 1, false));

  /* Reserve, write the payload, then fill the length in. */
  cttp_writer_init(&w, buf, sizeof buf);
  struct cttp_h2_frame_at at;
  CHECK(cttp_h2_frame_reserve(&w, &at, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 7));
  CHECK(cttp_write_lit(&w, "abc"));
  CHECK(cttp_h2_frame_commit(&w, &at));
  expect_bytes(&w, "000003010400000007616263");
}

static void test_roundtrip(void) {
  harness_case("roundtrip");
  char buf[256];
  struct cttp_writer w;
  struct cttp_h2_frame frame;
  size_t used = 0;

  struct cttp_h2_setting settings[1] = {{.id = CTTP_H2_SET_MAX_FRAME_SIZE, .value = 16384}};
  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(cttp_h2_write_settings(&w, settings, 1));
  CHECK_RESULT(
    cttp_h2_frame_next(buf, cttp_writer_len(&w), CTTP_H2_MAX_FRAME_DEFAULT, &frame, &used),
    CTTP_OK
  );
  CHECK(frame.type == CTTP_H2_SETTINGS);
  CHECK(frame.length == 6);
  CHECK(used == cttp_writer_len(&w));
  CHECK((unsigned char)frame.payload[0] == 0x00 && (unsigned char)frame.payload[1] == 0x05);
  CHECK((unsigned char)frame.payload[2] == 0x00 && (unsigned char)frame.payload[5] == 0x00);

  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(cttp_h2_write_goaway(&w, 9, CTTP_H2_ENHANCE_YOUR_CALM));
  CHECK_RESULT(
    cttp_h2_frame_next(buf, cttp_writer_len(&w), CTTP_H2_MAX_FRAME_DEFAULT, &frame, &used),
    CTTP_OK
  );
  CHECK(frame.type == CTTP_H2_GOAWAY && frame.stream_id == 0 && frame.length == 8);
}

static uint32_t g_seed = 987654321;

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
  char bytes[64];
  for (int round = 0; round < 20000; round++) {
    size_t len = xorshift() % sizeof bytes;
    for (size_t i = 0; i < len; i++) bytes[i] = (char)(xorshift() & 0xFF);
    struct cttp_h2_frame frame;
    size_t used = 0;
    enum cttp_result r = cttp_h2_frame_next(bytes, len, CTTP_H2_MAX_FRAME_DEFAULT, &frame, &used);
    CHECK(r == CTTP_OK || r == CTTP_NEED_MORE || r == CTTP_EPROTO);
    if (r == CTTP_OK) {
      CHECK(used <= len);
      CHECK(used == CTTP_H2_FRAME_HEAD + frame.length);
    }
  }
}

int main(void) {
  test_parse();
  test_writers();
  test_roundtrip();
  test_fuzz();
  return harness_report();
}
