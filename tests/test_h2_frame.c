#include "harness.h"

#include <stdio.h>
#include <string.h>

#include "../src/h2/cttp_h2_internal.h"
#include "cttp/cttp_h2.h"

SUITE("h2_frame")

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

static void expect_bytes(cttp_writer const* w, char const* hex) {
  char want[256];
  size_t want_len = from_hex(hex, want, sizeof want);
  CHECK(want_len != SIZE_MAX);
  CHECK(cttp_writer_len(w) == want_len);
  if (cttp_writer_len(w) == want_len) CHECK(memcmp(w->data, want, want_len) == 0);
}

TEST(parse, "h2") {
  char bytes[64];
  size_t len = from_hex("000000040100000000", bytes, sizeof bytes); /* SETTINGS ack */
  CHECK(len == 9);

  cttp_h2_frame frame;
  size_t used = 0;
  CHECK_RESULT(cttp_h2_frame_next(bytes, len, CTTP_H2_MAX_FRAME_DEFAULT, &frame, &used), CTTP_OK);
  CHECK(used == 9);
  CHECK(frame.type == CTTP_H2_SETTINGS);
  CHECK(frame.flags == CTTP_H2_FLAG_ACK);
  CHECK(frame.stream_id == 0);
  CHECK(frame.length == 0);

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

  /* reserved id bit, oversized frame */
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

TEST(writers, "h2") {
  char buf[256];
  cttp_writer w;

  cttp_h2_setting settings[2] = {
    {.id = CTTP_H2_SET_HEADER_TABLE_SIZE, .value = 4096},
    {.id = CTTP_H2_SET_ENABLE_PUSH, .value = 0},
  };
  cttp_writer_init(&w, buf, sizeof buf);
  cttp_h2_ctl ctl = {.type = CTTP_H2_SETTINGS, .settings = settings, .setting_count = 2};
  CHECK(cttp_h2_put_ctl(&w, &ctl));
  expect_bytes(&w, "00000c040000000000000100001000000200000000");

  cttp_writer_init(&w, buf, sizeof buf);
  ctl = (cttp_h2_ctl){.type = CTTP_H2_SETTINGS, .flags = CTTP_H2_FLAG_ACK};
  CHECK(cttp_h2_put_ctl(&w, &ctl));
  expect_bytes(&w, "000000040100000000");

  cttp_writer_init(&w, buf, sizeof buf);
  ctl = (cttp_h2_ctl){.type = CTTP_H2_PING, .flags = CTTP_H2_FLAG_ACK, .tag = "12345678"};
  CHECK(cttp_h2_put_ctl(&w, &ctl));
  expect_bytes(&w, "0000080601000000003132333435363738");

  cttp_writer_init(&w, buf, sizeof buf);
  ctl = (cttp_h2_ctl){.type = CTTP_H2_WINDOW_UPDATE, .stream_id = 5, .value = 1000};
  CHECK(cttp_h2_put_ctl(&w, &ctl));
  expect_bytes(&w, "000004080000000005000003e8");
  ctl.value = 0;
  CHECK(!cttp_h2_put_ctl(&w, &ctl));

  cttp_writer_init(&w, buf, sizeof buf);
  ctl = (cttp_h2_ctl){.type = CTTP_H2_RST_STREAM, .stream_id = 3, .value = CTTP_H2_CANCEL};
  CHECK(cttp_h2_put_ctl(&w, &ctl));
  expect_bytes(&w, "00000403000000000300000008");
  ctl.stream_id = 0;
  CHECK(!cttp_h2_put_ctl(&w, &ctl));

  cttp_writer_init(&w, buf, sizeof buf);
  ctl = (cttp_h2_ctl){.type = CTTP_H2_GOAWAY, .value = 5, .stream_id = CTTP_H2_NO_ERROR};
  CHECK(cttp_h2_put_ctl(&w, &ctl));
  expect_bytes(&w, "0000080700000000000000000500000000");

  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(cttp_h2_put_data(&w, 1, 32, true));
  expect_bytes(&w, "000020000100000001");
  CHECK(!cttp_h2_put_data(&w, 1, 0x1000000u, false));

  cttp_writer_init(&w, buf, sizeof buf);
  cttp_h2_frame f = {.type = CTTP_H2_HEADERS, .flags = CTTP_H2_FLAG_END_HEADERS, .stream_id = 7};
  CHECK(cttp_h2_frame_reserve(&w, &f));
  CHECK(cttp_put(&w, "abc", 3));
  CHECK(cttp_h2_frame_commit(&w, &f));
  expect_bytes(&w, "000003010400000007616263");
}
TEST(roundtrip, "h2") {
  char buf[256];
  cttp_writer w;
  cttp_h2_frame frame;
  size_t used = 0;

  cttp_h2_setting settings[1] = {{.id = CTTP_H2_SET_MAX_FRAME_SIZE, .value = 16384}};
  cttp_writer_init(&w, buf, sizeof buf);
  cttp_h2_ctl one = {.type = CTTP_H2_SETTINGS, .settings = settings, .setting_count = 1};
  CHECK(cttp_h2_put_ctl(&w, &one));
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
  cttp_h2_ctl away = {.type = CTTP_H2_GOAWAY, .value = 9, .stream_id = CTTP_H2_ENHANCE_YOUR_CALM};
  CHECK(cttp_h2_put_ctl(&w, &away));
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

TEST(fuzz, "h2,fuzz") {
  char bytes[64];
  for (int round = 0; round < 20000; round++) {
    size_t len = xorshift() % sizeof bytes;
    for (size_t i = 0; i < len; i++) bytes[i] = (char)(xorshift() & 0xFF);
    cttp_h2_frame frame;
    size_t used = 0;
    cttp_result r = cttp_h2_frame_next(bytes, len, CTTP_H2_MAX_FRAME_DEFAULT, &frame, &used);
    CHECK(r == CTTP_OK || r == CTTP_NEED_MORE || r == CTTP_EPROTO);
    if (r == CTTP_OK) {
      CHECK(used <= len);
      CHECK(used == CTTP_H2_FRAME_HEAD + frame.length);
    }
  }
}
