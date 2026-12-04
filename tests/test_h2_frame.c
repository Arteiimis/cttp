#include "support.h"

#include <stdio.h>
#include <string.h>

#include "../src/h2/cttp_h2_internal.h"
#include "cttp/cttp_h2.h"

SUITE("h2_frame")

TEST(parse, "h2") {
  char bytes[64];
  size_t len = sup_hex("000000040100000000", bytes, sizeof bytes); /* SETTINGS ack */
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
  len = sup_hex("0000040000000000010000", bytes, sizeof bytes);
  CHECK_RESULT(
    cttp_h2_frame_next(bytes, len, CTTP_H2_MAX_FRAME_DEFAULT, &frame, &used),
    CTTP_NEED_MORE
  );
  len = sup_hex("00000400000000000100000000", bytes, sizeof bytes);
  CHECK_RESULT(cttp_h2_frame_next(bytes, len, CTTP_H2_MAX_FRAME_DEFAULT, &frame, &used), CTTP_OK);
  CHECK(frame.type == CTTP_H2_DATA);
  CHECK(frame.stream_id == 1);
  CHECK(frame.length == 4);
  CHECK(used == 13);
  CHECK(frame.payload == bytes + CTTP_H2_FRAME_HEAD);

  /* reserved id bit, oversized frame */
  len = sup_hex("000000000080000001", bytes, sizeof bytes);
  CHECK_RESULT(
    cttp_h2_frame_next(bytes, len, CTTP_H2_MAX_FRAME_DEFAULT, &frame, &used),
    CTTP_EPROTO
  );
  len = sup_hex("004001000000000001", bytes, sizeof bytes);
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
  sup_expect_hex(&w, "00000c040000000000000100001000000200000000");

  cttp_writer_init(&w, buf, sizeof buf);
  ctl = (cttp_h2_ctl){.type = CTTP_H2_SETTINGS, .flags = CTTP_H2_FLAG_ACK};
  CHECK(cttp_h2_put_ctl(&w, &ctl));
  sup_expect_hex(&w, "000000040100000000");

  cttp_writer_init(&w, buf, sizeof buf);
  ctl = (cttp_h2_ctl){.type = CTTP_H2_PING, .flags = CTTP_H2_FLAG_ACK, .tag = "12345678"};
  CHECK(cttp_h2_put_ctl(&w, &ctl));
  sup_expect_hex(&w, "0000080601000000003132333435363738");

  cttp_writer_init(&w, buf, sizeof buf);
  ctl = (cttp_h2_ctl){.type = CTTP_H2_WINDOW_UPDATE, .stream_id = 5, .value = 1000};
  CHECK(cttp_h2_put_ctl(&w, &ctl));
  sup_expect_hex(&w, "000004080000000005000003e8");
  ctl.value = 0;
  CHECK(!cttp_h2_put_ctl(&w, &ctl));

  cttp_writer_init(&w, buf, sizeof buf);
  ctl = (cttp_h2_ctl){.type = CTTP_H2_RST_STREAM, .stream_id = 3, .value = CTTP_H2_CANCEL};
  CHECK(cttp_h2_put_ctl(&w, &ctl));
  sup_expect_hex(&w, "00000403000000000300000008");
  ctl.stream_id = 0;
  CHECK(!cttp_h2_put_ctl(&w, &ctl));

  cttp_writer_init(&w, buf, sizeof buf);
  ctl = (cttp_h2_ctl){.type = CTTP_H2_GOAWAY, .value = 5, .stream_id = CTTP_H2_NO_ERROR};
  CHECK(cttp_h2_put_ctl(&w, &ctl));
  sup_expect_hex(&w, "0000080700000000000000000500000000");

  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(cttp_h2_put_data(&w, 1, 32, true));
  sup_expect_hex(&w, "000020000100000001");

  cttp_writer_init(&w, buf, sizeof buf);
  cttp_h2_frame f = {.type = CTTP_H2_HEADERS, .flags = CTTP_H2_FLAG_END_HEADERS, .stream_id = 7};
  CHECK(cttp_h2_frame_reserve(&w, &f));
  CHECK(cttp_put(&w, "abc", 3));
  CHECK(cttp_h2_frame_commit(&w, &f));
  sup_expect_hex(&w, "000003010400000007616263");
}

/* Every refusal in the frame encoder, and the two boundaries that separate a
   complete frame from one byte short of it. */
TEST(rejects, "h2") {
  char buf[256];
  cttp_writer w;

  /* A payload longer than 24 bits cannot be framed. */
  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(!cttp_h2_put_data(&w, 1, 0x1000000u, false));
  CHECK(cttp_writer_len(&w) == 0);

  /* An unknown control type has no wire form. */
  cttp_writer_init(&w, buf, sizeof buf);
  cttp_h2_ctl ctl = {.type = 0x0au};
  CHECK(!cttp_h2_put_ctl(&w, &ctl));

  /* SETTINGS carries settings or the ack bit, never both. */
  cttp_h2_setting one = {.id = CTTP_H2_SET_ENABLE_PUSH, .value = 0};
  ctl = (cttp_h2_ctl){
    .type = CTTP_H2_SETTINGS,
    .flags = CTTP_H2_FLAG_ACK,
    .settings = &one,
    .setting_count = 1
  };
  CHECK(!cttp_h2_put_ctl(&w, &ctl));

  /* A PING without its eight-byte tag would be a malformed frame. */
  ctl = (cttp_h2_ctl){.type = CTTP_H2_PING};
  CHECK(!cttp_h2_put_ctl(&w, &ctl));

  /* No room for the nine-byte head. */
  char tiny[8];
  cttp_writer_init(&w, tiny, sizeof tiny);
  cttp_h2_frame f = {.type = CTTP_H2_HEADERS, .stream_id = 1};
  CHECK(!cttp_h2_frame_reserve(&w, &f));
  CHECK(cttp_writer_len(&w) == 0);

  /* A commit whose reservation is gone (nothing was reserved here). */
  cttp_writer_init(&w, buf, sizeof buf);
  f = (cttp_h2_frame){.type = CTTP_H2_HEADERS, .stream_id = 1, .at = 0};
  CHECK(!cttp_h2_frame_commit(&w, &f));

  /* Nine bytes of head plus the payload is the exact boundary. */
  char bytes[32];
  size_t len = sup_hex("00000400000000000100000000", bytes, sizeof bytes);
  cttp_h2_frame frame;
  size_t used = 0;
  CHECK_RESULT(cttp_h2_frame_next(bytes, len, CTTP_H2_MAX_FRAME_DEFAULT, &frame, &used), CTTP_OK);
  CHECK(used == len);
  CHECK_RESULT(
    cttp_h2_frame_next(bytes, len - 1, CTTP_H2_MAX_FRAME_DEFAULT, &frame, &used),
    CTTP_NEED_MORE
  );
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

/* 200k random buffers, with the properties that must hold on every one of them
   rather than only "the result is one of three enums". */
TEST(fuzz, "h2,fuzz") {
  char bytes[64];
  sup_rng_seed(987654321);
  for (int round = 0; round < 200000; round++) {
    size_t len = sup_rng() % sizeof bytes;
    for (size_t i = 0; i < len; i++) bytes[i] = (char)(sup_rng() & 0xFF);

    cttp_h2_frame frame;
    size_t used = 0;
    cttp_result r = cttp_h2_frame_next(bytes, len, CTTP_H2_MAX_FRAME_DEFAULT, &frame, &used);
    CHECK(r == CTTP_OK || r == CTTP_NEED_MORE || r == CTTP_EPROTO);
    if (r != CTTP_OK) continue;

    CHECK(used == CTTP_H2_FRAME_HEAD + frame.length);
    CHECK(used <= len);
    CHECK(frame.length <= CTTP_H2_MAX_FRAME_DEFAULT);
    CHECK(frame.payload >= bytes && frame.payload + frame.length <= bytes + len);
    if (used != CTTP_H2_FRAME_HEAD + frame.length || used > len) continue;

    /* The same bytes must parse the same way: nothing is read from somewhere
       else, and no byte of the input is consumed by accident. */
    cttp_h2_frame again;
    size_t used_again = 0;
    CHECK_RESULT(
      cttp_h2_frame_next(bytes, len, CTTP_H2_MAX_FRAME_DEFAULT, &again, &used_again),
      CTTP_OK
    );
    CHECK(again.type == frame.type);
    CHECK(again.flags == frame.flags);
    CHECK(again.stream_id == frame.stream_id);
    CHECK(again.length == frame.length);
    CHECK(used_again == used);
  }
}
