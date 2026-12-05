#include "support.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/h2/cttp_h2_internal.h"
#include "cttp/cttp_h2.h"
#include "cttp/cttp_net.h"

SUITE("h2_conn")

enum {
  STREAMS = 4,
  FIELD_CAP = 16,
  ARENA_CAP = 2048,
  TABLE_CAP = 4096,
  OUT_CAP = 8192,
  SINK_CAP = 200000
};

/* One block for everything the connection needs, one for the connection itself:
   the caller no longer multiplies slot counts. */
static char g_mem[65536];
static cttp_h2_conn* g_conn;
static char g_sink[SINK_CAP];
static size_t g_sink_len;

static cttp_req g_req;
static size_t g_requests;
static size_t g_bodies;
static char g_body[512];
static char const* g_body_ptr;
static size_t g_body_len;
static size_t g_ends;
static size_t g_finishes;
static size_t g_closes;
static bool g_respond_in_request;
static bool g_copy_in_request;
static bool g_copy_ok;
static size_t g_copy_len;
static char g_copy_text[200000];
static bool g_silent;
static bool g_check_access;
static cttp_str g_reply = {.data = "ok", .len = 2};

static bool respond(cttp_h2_stream* s, unsigned status, cttp_str body, unsigned flags) {
  cttp_reply r = {
    .head = {.status = status, .content_type = CTTP_LIT("text/plain")},
    .body = body,
    .flags = flags,
  };
  return cttp_h2_reply(g_conn, s, &r);
}

static size_t g_src_left;
static bool g_source_reply;
static bool g_source_ok;

static size_t src_read(void* ctx, char* dst, size_t cap) {
  (void)ctx;
  size_t n = g_src_left < cap ? g_src_left : cap;
  memset(dst, 'v', n);
  g_src_left -= n;
  return n;
}

static void on_request(void* user, cttp_h2_stream* s) {
  (void)user;
  g_requests++;
  cttp_req const* req = cttp_h2_stream_req(s);
  if (req) g_req = *req;
  g_bodies = 0;
  g_body_len = 0;
  if (g_check_access) {
    CHECK(cttp_h2_stream_id(s) == 1);
    unsigned state = cttp_h2_stream_state(s);
    CHECK(state == CTTP_H2_ST_OPEN || state == CTTP_H2_ST_HALF_REMOTE);
    CHECK(cttp_h2_stream_req(s) == req);
    CHECK(cttp_h2_stream_slot(s) < STREAMS);
  }
  if (g_source_reply) {
    cttp_reply r = {
      .head =
        {.status = 200, .content_type = CTTP_LIT("application/octet-stream"), .len = CTTP_LEN_NONE},
      .source = {.ctx = CTTP_NULL, .read = src_read},
    };
    g_source_ok = cttp_h2_reply(g_conn, s, &r);
  }
  if (g_copy_in_request) {
    /* a stack buffer on purpose: the copy must not depend on it after the call */
    char scratch[64];
    memcpy(scratch, "copied", 6);
    cttp_reply r = {
      .head = {.status = 200, .content_type = CTTP_LIT("text/plain")},
      .body = {.data = g_copy_len > sizeof scratch ? g_copy_text : scratch, .len = g_copy_len},
      .flags = CTTP_R_COPY,
    };
    g_copy_ok = cttp_h2_reply(g_conn, s, &r);
  }
  if (g_respond_in_request) (void)respond(s, 200, g_reply, 0);
}

static void on_body(void* user, cttp_h2_stream* s, cttp_str span, bool last) {
  (void)user;
  if (span.len > 0) {
    g_bodies++;
    if (g_body_len == 0) g_body_ptr = span.data;
    if (g_body_len + span.len <= sizeof g_body) {
      memcpy(g_body + g_body_len, span.data, span.len);
      g_body_len += span.len;
    } else {
      g_body_len += span.len;
    }
  }
  if (g_check_access && span.len > 0) {
    CHECK(cttp_h2_stream_state(s) == CTTP_H2_ST_OPEN);
    CHECK(cttp_h2_stream_id(s) == 1);
  }
  if (!last) return;
  g_ends++;
  if (g_silent) return;
  /* the h2 layer only asks when the stream is still unanswered */
  (void)respond(s, 200, g_reply, 0);
}

static void on_finish(void* user, cttp_h2_stream* s) {
  (void)user;
  (void)s;
  g_finishes++;
}

static void on_close(void* user, cttp_h2_conn* c) {
  (void)user;
  (void)c;
  g_closes++;
}

static void reset_counters(void) {
  g_sink_len = 0;
  g_requests = 0;
  g_bodies = 0;
  g_body_len = 0;
  g_ends = 0;
  g_finishes = 0;
  g_closes = 0;
  g_respond_in_request = false;
  g_copy_in_request = false;
  g_copy_ok = false;
  g_copy_len = 0;
  g_source_reply = false;
  g_source_ok = false;
  g_src_left = 0;
  g_silent = false;
  g_check_access = false;
  g_reply = (cttp_str){.data = "ok", .len = 2};
  memset(&g_req, 0, sizeof g_req);
}

static cttp_h2_config const TEST_CFG = {
  .handler =
    {
      .on_request = on_request,
      .on_body = on_body,
      .on_finish = on_finish,
      .on_close = on_close,
    },
  .stream_cap = STREAMS,
  .field_cap = FIELD_CAP,
  .arena_cap = ARENA_CAP,
  .table_cap = TABLE_CAP,
  .out_cap = OUT_CAP,
  .max_body = 4096,
  .initial_window = 65536,
};

/* Two lines of setup: one block for the state, one for the conn. Every test
   starts from a fresh connection, and the ones that need other limits pass
   their own config. */
static bool start_with(cttp_h2_config cfg) {
  reset_counters();
  if (!g_conn) g_conn = malloc(cttp_h2_size());
  cfg.mem = g_mem;
  cfg.mem_size = sizeof g_mem;
  return g_conn && cttp_h2_init(g_conn, &cfg) == CTTP_OK;
}

static bool start(void) {
  return start_with(TEST_CFG);
}

static cttp_result feed(char const* data, size_t len) {
  size_t used = 0;
  return cttp_h2_feed(g_conn, data, len, &used);
}

static size_t drain(void) {
  cttp_str parts[CTTP_NET_SLICES];
  g_sink_len = 0;
  for (;;) {
    cttp_h2_pump(g_conn);
    size_t count = cttp_h2_pending(g_conn, parts, CTTP_NET_SLICES);
    if (count == 0) break;
    size_t batch = 0;
    for (size_t i = 0; i < count; i++) {
      if (g_sink_len + parts[i].len > sizeof g_sink) return g_sink_len;
      memcpy(g_sink + g_sink_len, parts[i].data, parts[i].len);
      g_sink_len += parts[i].len;
      batch += parts[i].len;
    }
    cttp_h2_sent(g_conn, batch);
  }
  return g_sink_len;
}

/* ------------------------------------------------------- reading the sink */

struct scan {
  size_t at;
};

static bool next_frame(struct scan* sc, cttp_h2_frame* f) {
  if (sc->at + CTTP_H2_FRAME_HEAD > g_sink_len) return false;
  size_t used = 0;
  /* Our own output may exceed the receiving default when the peer raised it. */
  if (cttp_h2_frame_next(g_sink + sc->at, g_sink_len - sc->at, 0xFFFFFFu, f, &used) != CTTP_OK) {
    return false;
  }
  sc->at += used;
  return true;
}

static size_t count_type(unsigned type) {
  size_t n = 0;
  cttp_h2_frame f;
  for (struct scan sc = {0}; next_frame(&sc, &f);) {
    if (f.type == type) n++;
  }
  return n;
}

static bool has_rst(uint32_t stream_id, unsigned error) {
  cttp_h2_frame f;
  for (struct scan sc = {0}; next_frame(&sc, &f);) {
    if (f.type != CTTP_H2_RST_STREAM || f.stream_id != stream_id || f.length != 4) continue;
    uint32_t code = ((uint32_t)(unsigned char)f.payload[0] << 24)
      | ((uint32_t)(unsigned char)f.payload[1] << 16)
      | ((uint32_t)(unsigned char)f.payload[2] << 8)
      | (uint32_t)(unsigned char)f.payload[3];
    if (code == error) return true;
  }
  return false;
}

static size_t count_window_update(uint32_t stream_id, uint32_t increment) {
  size_t n = 0;
  cttp_h2_frame f;
  for (struct scan sc = {0}; next_frame(&sc, &f);) {
    if (f.type != CTTP_H2_WINDOW_UPDATE || f.stream_id != stream_id || f.length != 4) continue;
    uint32_t value = ((uint32_t)(unsigned char)f.payload[0] << 24)
      | ((uint32_t)(unsigned char)f.payload[1] << 16)
      | ((uint32_t)(unsigned char)f.payload[2] << 8)
      | (uint32_t)(unsigned char)f.payload[3];
    if (value == increment) n++;
  }
  return n;
}

static char const PREFACE[] = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";
enum {
  PREFACE_LEN = sizeof PREFACE - 1
};

static bool handshake(void) {
  char buf[128];
  if (sizeof buf < PREFACE_LEN + CTTP_H2_FRAME_HEAD) return false;
  memcpy(buf, PREFACE, PREFACE_LEN);
  size_t len = PREFACE_LEN
    + sup_h2_frame(
                 buf + PREFACE_LEN,
                 sizeof buf - PREFACE_LEN,
                 CTTP_H2_SETTINGS,
                 0,
                 0,
                 CTTP_NULL,
                 0
    );
  if (len == 0 || feed(buf, len) != CTTP_OK) return false;
  drain();
  return !cttp_h2_want_write(g_conn);
}

static size_t simple_request(char* out, size_t cap, char const* path, bool end_stream) {
  char block[256];
  size_t block_len = sup_h2_block(block, sizeof block, "GET", path, "h", CTTP_NULL);
  unsigned char flags = CTTP_H2_FLAG_END_HEADERS;
  if (end_stream) flags = (unsigned char)(flags | CTTP_H2_FLAG_END_STREAM);
  return sup_h2_frame(out, cap, CTTP_H2_HEADERS, flags, 1, block, block_len);
}

/* A request with a body: HEADERS without END_STREAM plus the DATA frames. */
static size_t post_head(char* out, size_t cap, char const* path, char const* content_length) {
  char block[256];
  size_t block_len = sup_h2_block(block, sizeof block, "POST", path, "h", content_length);
  return sup_h2_frame(out, cap, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 1, block, block_len);
}

static char g_frames[80000];
static char g_chunk[16384];
static char g_hp_table[4096];
static cttp_h2_hpack g_hp;

TEST(init, "h2") {
  CHECK(start());
  CHECK(
    sizeof g_mem >= cttp_h2_mem_size(&(
      cttp_h2_config
    ){.stream_cap = STREAMS,
      .field_cap = FIELD_CAP,
      .arena_cap = ARENA_CAP,
      .table_cap = TABLE_CAP,
      .out_cap = OUT_CAP})
  );
  CHECK(cttp_h2_mem_size(CTTP_NULL) == 0);

  /* our SETTINGS go first */
  size_t total = drain();
  cttp_h2_frame f;
  size_t used = 0;
  CHECK_RESULT(cttp_h2_frame_next(g_sink, total, CTTP_H2_MAX_FRAME_DEFAULT, &f, &used), CTTP_OK);
  CHECK(f.type == CTTP_H2_SETTINGS);
  CHECK(f.stream_id == 0);
  CHECK(f.length == 36); /* six settings */
  CHECK(used == total);
  CHECK(!cttp_h2_want_write(g_conn));
}

TEST(request, "h2") {
  CHECK(start());
  CHECK(handshake());

  char buf[512];
  size_t len = simple_request(buf, sizeof buf, "/hello?x=1", true);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_requests == 1);
  CHECK(g_ends == 1);
  CHECK(g_req.method == CTTP_M_GET);
  CHECK_STR(g_req.target, "/hello?x=1");
  CHECK_STR(g_req.path, "/hello");
  CHECK_STR(g_req.query, "x=1");
  CHECK((g_req.flags & CTTP_F_KEEP_ALIVE));
  CHECK(g_req.body.kind == CTTP_BODY_NONE);
  CHECK(g_req.field_count == 0);

  /* HEADERS, then DATA with END_STREAM */
  size_t total = drain();
  cttp_h2_frame f;
  size_t used = 0;
  CHECK_RESULT(cttp_h2_frame_next(g_sink, total, CTTP_H2_MAX_FRAME_DEFAULT, &f, &used), CTTP_OK);
  CHECK(f.type == CTTP_H2_HEADERS);
  CHECK(f.stream_id == 1);
  CHECK((f.flags & CTTP_H2_FLAG_END_HEADERS) != 0);
  CHECK((f.flags & CTTP_H2_FLAG_END_STREAM) == 0);
  size_t first = used;
  CHECK_RESULT(
    cttp_h2_frame_next(g_sink + first, total - first, CTTP_H2_MAX_FRAME_DEFAULT, &f, &used),
    CTTP_OK
  );
  CHECK(f.type == CTTP_H2_DATA);
  CHECK(f.stream_id == 1);
  CHECK((f.flags & CTTP_H2_FLAG_END_STREAM) != 0);
  CHECK(f.length == 2 && memcmp(f.payload, "ok", 2) == 0);
  CHECK(g_finishes == 1);

  /* closing the connection ends it once, through the same callback */
  cttp_h2_close(g_conn);
  CHECK(g_closes == 1);
}

TEST(respond_copy, "h2") {
  CHECK(start());
  CHECK(handshake());
  CHECK(cttp_h2_space(g_conn) >= CTTP_H2_FRAME_HEAD);
  CHECK(cttp_h2_space(CTTP_NULL) == 0);

  g_copy_in_request = true;
  g_copy_len = 6;

  char buf[512];
  size_t len = simple_request(buf, sizeof buf, "/copy", true);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_requests == 1);
  CHECK(g_copy_ok);

  size_t total = drain();
  (void)total;
  bool headers = false;
  bool data = false;
  cttp_h2_frame f;
  for (struct scan sc = {0}; next_frame(&sc, &f);) {
    if (f.stream_id != 1) continue;
    if (f.type == CTTP_H2_HEADERS) {
      headers = true;
      CHECK((f.flags & CTTP_H2_FLAG_END_STREAM) == 0);
    }
    if (f.type == CTTP_H2_DATA) {
      data = true;
      CHECK(f.length == 6);
      CHECK(memcmp(f.payload, "copied", 6) == 0);
      CHECK((f.flags & CTTP_H2_FLAG_END_STREAM) != 0);
    }
  }
  CHECK(headers);
  CHECK(data);
  CHECK(g_finishes == 1);
}

/* One test, three limits: the body must fit the output buffer, the stream
   window and the copy budget, and a refused copy must leave the stream
   answerable. */
TEST(respond_copy_boundary, "h2") {
  char buf[512];

  /* exactly the output-buffer budget that fits */
  CHECK(start());
  CHECK(handshake());
  for (size_t i = 0; i < sizeof g_copy_text; i++) g_copy_text[i] = (char)(i & 0x7f);
  g_copy_in_request = true;
  g_copy_len = 8000;

  size_t len = simple_request(buf, sizeof buf, "/fill", true);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_copy_ok);

  drain();
  CHECK_U64(sup_data_bytes(g_sink, g_sink_len), 8000);
  size_t seen = 0;
  bool intact = true;
  cttp_h2_frame f;
  for (struct scan sc = {0}; next_frame(&sc, &f);) {
    if (f.type != CTTP_H2_DATA) continue;
    for (size_t i = 0; i < f.length; i++) {
      if (f.payload[i] != (char)((seen + i) & 0x7f)) intact = false;
    }
    seen += f.length;
  }
  CHECK(seen == 8000);
  CHECK(intact);

  /* one byte past the output buffer: refused whole, and the stream stays open */
  CHECK(start());
  CHECK(handshake());
  g_copy_in_request = true;
  g_copy_len = OUT_CAP;
  len = simple_request(buf, sizeof buf, "/over", true);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(!g_copy_ok);
  drain();
  CHECK_U64(sup_data_bytes(g_sink, g_sink_len), 2); /* the fallback answer */
  CHECK(has_rst(1, CTTP_H2_CANCEL) == false);

  /* past the stream window: refused too */
  CHECK(start());
  CHECK(handshake());
  g_copy_in_request = true;
  g_copy_len = sizeof g_copy_text; /* past the 64 KiB initial window */
  len = simple_request(buf, sizeof buf, "/huge", true);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(!g_copy_ok);
  drain();
  CHECK_U64(sup_data_bytes(g_sink, g_sink_len), 2);
  CHECK(g_finishes == 1);
}

TEST(respond_source, "h2") {
  CHECK(start());
  CHECK(handshake());

  /* 40000 bytes through an 8 KiB output buffer: five rounds of pump and send */
  g_source_reply = true;
  g_src_left = 40000;

  char buf[512];
  size_t len = simple_request(buf, sizeof buf, "/stream", true);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_source_ok);

  drain();
  CHECK_U64(sup_data_bytes(g_sink, g_sink_len), 40000);

  /* the last DATA frame, and only it, ends the stream */
  size_t end_frames = 0;
  cttp_h2_frame f;
  for (struct scan sc = {0}; next_frame(&sc, &f);) {
    if (f.type == CTTP_H2_DATA && (f.flags & CTTP_H2_FLAG_END_STREAM) != 0) end_frames++;
  }
  CHECK(end_frames == 1);
  CHECK(g_finishes == 1);
}

TEST(body, "h2") {
  CHECK(start());
  CHECK(handshake());

  char buf[512];
  char block[256];
  size_t block_len = sup_h2_block(block, sizeof block, "POST", "/echo", "h", "5");

  size_t len =
    sup_h2_frame(buf, sizeof buf, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 1, block, block_len);
  len += sup_h2_frame(buf + len, sizeof buf - len, CTTP_H2_DATA, 0, 1, "hello", 5);
  len += sup_h2_frame(
    buf + len,
    sizeof buf - len,
    CTTP_H2_DATA,
    CTTP_H2_FLAG_END_STREAM,
    1,
    CTTP_NULL,
    0
  );
  CHECK_RESULT(feed(buf, len), CTTP_OK);

  CHECK(g_requests == 1);
  CHECK(g_req.body.kind == CTTP_BODY_LENGTH);
  CHECK(g_req.body.len == 5);
  CHECK(g_req.field_count == 1);
  CHECK(g_bodies == 1);
  CHECK(g_body_len == 5 && memcmp(g_body, "hello", 5) == 0);

  CHECK(g_body_ptr == buf + 18 + block_len);
  CHECK(g_ends == 1);
  CHECK(g_finishes == 0); /* the response is queued, not on the wire yet */
  drain();
  CHECK(g_finishes == 1);

  CHECK(start());
  CHECK(handshake());
  block_len = sup_h2_block(block, sizeof block, "POST", "/echo", "h", "5");
  len =
    sup_h2_frame(buf, sizeof buf, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 1, block, block_len);
  len += sup_h2_frame(
    buf + len,
    sizeof buf - len,
    CTTP_H2_DATA,
    CTTP_H2_FLAG_END_STREAM,
    1,
    "hello world",
    11
  );
  CHECK_RESULT(feed(buf, len), CTTP_EPROTO);
}

TEST(ping, "h2") {
  CHECK(start());
  CHECK(handshake());
  char buf[64];
  size_t len = sup_h2_frame(buf, sizeof buf, CTTP_H2_PING, 0, 0, "12345678", 8);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  drain();
  cttp_h2_frame f;
  size_t used = 0;
  CHECK_RESULT(
    cttp_h2_frame_next(g_sink, g_sink_len, CTTP_H2_MAX_FRAME_DEFAULT, &f, &used),
    CTTP_OK
  );
  CHECK(f.type == CTTP_H2_PING);
  CHECK((f.flags & CTTP_H2_FLAG_ACK) != 0);
  CHECK(f.length == 8 && memcmp(f.payload, "12345678", 8) == 0);
}

TEST(continuation, "h2") {
  CHECK(start());
  CHECK(handshake());
  char buf[512];
  char block[256];
  size_t block_len = sup_h2_block(block, sizeof block, "GET", "/split", "h", CTTP_NULL);
  size_t half = block_len / 2;
  size_t len = sup_h2_frame(buf, sizeof buf, CTTP_H2_HEADERS, 0, 1, block, half);
  len += sup_h2_frame(
    buf + len,
    sizeof buf - len,
    CTTP_H2_CONTINUATION,
    (unsigned char)(CTTP_H2_FLAG_END_HEADERS | CTTP_H2_FLAG_END_STREAM),
    1,
    block + half,
    block_len - half
  );
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_requests == 1);
  CHECK_STR(g_req.path, "/split");
  CHECK(g_ends == 1);

  CHECK(start());
  CHECK(handshake());
  len = sup_h2_frame(buf, sizeof buf, CTTP_H2_HEADERS, 0, 1, block, half);
  len += sup_h2_frame(buf + len, sizeof buf - len, CTTP_H2_PING, 0, 0, "12345678", 8);
  CHECK_RESULT(feed(buf, len), CTTP_EPROTO);
}

TEST(flow_control, "h2") {
  static char big[100000];
  memset(big, 'z', sizeof big);

  CHECK(start());
  CHECK(handshake());
  g_respond_in_request = true;
  g_reply = (cttp_str){.data = big, .len = sizeof big};

  char buf[512];
  size_t len = simple_request(buf, sizeof buf, "/big", true);
  CHECK_RESULT(feed(buf, len), CTTP_OK);

  /* the default peer window is 65535, so that is what goes out first */
  drain();
  CHECK_U64(sup_data_bytes(g_sink, g_sink_len), 65535);
  CHECK(g_finishes == 0);

  len = sup_h2_frame(buf, sizeof buf, CTTP_H2_WINDOW_UPDATE, 0, 0, "\0\1\0\0", 4);
  len += sup_h2_frame(buf + len, sizeof buf - len, CTTP_H2_WINDOW_UPDATE, 0, 1, "\0\1\0\0", 4);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  drain();
  CHECK_U64(sup_data_bytes(g_sink, g_sink_len), sizeof big - 65535);
  CHECK(g_finishes == 1);
}

TEST(settings_and_window, "h2") {
  CHECK(start());
  CHECK(handshake());

  cttp_h2_setting settings[1] = {{.id = CTTP_H2_SET_INITIAL_WINDOW_SIZE, .value = 1024}};
  char buf[512];
  cttp_writer w;
  cttp_writer_init(&w, buf, sizeof buf);
  cttp_h2_ctl ctl = {.type = CTTP_H2_SETTINGS, .settings = settings, .setting_count = 1};
  CHECK(cttp_h2_put_ctl(&w, &ctl));
  CHECK_RESULT(feed(buf, cttp_writer_len(&w)), CTTP_OK);
  drain();

  /* the new stream window limits the answer to 1024 bytes */
  static char big[4000];
  memset(big, 'w', sizeof big);
  g_reply = (cttp_str){.data = big, .len = sizeof big};
  size_t len = simple_request(buf, sizeof buf, "/x", true);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_requests == 1);
  drain();
  CHECK_U64(sup_data_bytes(g_sink, g_sink_len), 1024);

  /* raising the same setting credits the bytes back to the streams in flight */
  settings[0] = (cttp_h2_setting){.id = CTTP_H2_SET_INITIAL_WINDOW_SIZE, .value = 131072};
  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(cttp_h2_put_ctl(&w, &ctl));
  CHECK_RESULT(feed(buf, cttp_writer_len(&w)), CTTP_OK);
  drain();
  CHECK_U64(sup_data_bytes(g_sink, g_sink_len), sizeof big - 1024);
  CHECK(g_finishes == 1);
}

TEST(errors, "h2") {
  char buf[512];

  CHECK(start());
  CHECK_RESULT(feed("NOPE", 4), CTTP_EPROTO);

  CHECK(start());
  size_t len = PREFACE_LEN;
  memcpy(buf, PREFACE, PREFACE_LEN);
  len += sup_h2_frame(buf + len, sizeof buf - len, CTTP_H2_PING, 0, 0, "12345678", 8);
  CHECK_RESULT(feed(buf, len), CTTP_EPROTO);

  /* stream 0, and an even (server) id */
  CHECK(start());
  CHECK(handshake());
  len = sup_h2_frame(buf, sizeof buf, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 0, "x", 1);
  CHECK_RESULT(feed(buf, len), CTTP_EPROTO);

  CHECK(start());
  CHECK(handshake());
  len = sup_h2_frame(buf, sizeof buf, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 2, "x", 1);
  CHECK_RESULT(feed(buf, len), CTTP_EPROTO);

  /* uppercase name, connection header, bad te */
  cttp_writer w;
  char block[256];

  struct {
    char const* name;
    char const* value;
  } const bad[3] = {
    {"Bad-Name", "v"},
    {"connection", "keep-alive"},
    {"te", "gzip"},
  };
  for (size_t i = 0; i < 3; i++) {
    CHECK(start());
    CHECK(handshake());
    cttp_writer_init(&w, block, sizeof block);
    CHECK(h2_encode_field(&w, CTTP_LIT(":method"), CTTP_LIT("GET")));
    CHECK(h2_encode_field(&w, CTTP_LIT(":scheme"), CTTP_LIT("http")));
    CHECK(h2_encode_field(&w, CTTP_LIT(":path"), CTTP_LIT("/")));
    CHECK(h2_encode_field(
      &w,
      (cttp_str){bad[i].name, strlen(bad[i].name)},
      (cttp_str){bad[i].value, strlen(bad[i].value)}
    ));
    len = sup_h2_frame(
      buf,
      sizeof buf,
      CTTP_H2_HEADERS,
      (unsigned char)(CTTP_H2_FLAG_END_HEADERS | CTTP_H2_FLAG_END_STREAM),
      1,
      block,
      cttp_writer_len(&w)
    );
    CHECK_RESULT(feed(buf, len), CTTP_EPROTO);
  }

  CHECK(start());
  CHECK(handshake());
  cttp_writer_init(&w, block, sizeof block);
  CHECK(h2_encode_field(&w, CTTP_LIT(":method"), CTTP_LIT("GET")));
  CHECK(h2_encode_field(&w, CTTP_LIT(":scheme"), CTTP_LIT("http")));
  len = sup_h2_frame(
    buf,
    sizeof buf,
    CTTP_H2_HEADERS,
    (unsigned char)(CTTP_H2_FLAG_END_HEADERS | CTTP_H2_FLAG_END_STREAM),
    1,
    block,
    cttp_writer_len(&w)
  );
  CHECK_RESULT(feed(buf, len), CTTP_EPROTO);
}

TEST(rst, "h2") {
  CHECK(start());
  CHECK(handshake());
  char buf[256];
  char block[256];
  size_t block_len = sup_h2_block(block, sizeof block, "POST", "/x", "h", CTTP_NULL);
  size_t len =
    sup_h2_frame(buf, sizeof buf, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 1, block, block_len);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_requests == 1);

  len = sup_h2_frame(buf, sizeof buf, CTTP_H2_RST_STREAM, 0, 1, "\0\0\0\10", 4);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_finishes == 1);
}

/* An upload larger than one credit window: the connection has to hand window
   back or a real client stalls after 32 KiB. The threshold is 32768 on both the
   connection and the stream, so the second 16 KiB frame is what crosses it. */
TEST(window_update, "h2") {
  cttp_h2_config cfg = TEST_CFG;
  cfg.max_body = 131072;
  CHECK(start_with(cfg));
  CHECK(handshake());

  memset(g_chunk, 'u', sizeof g_chunk);
  size_t len = post_head(g_frames, sizeof g_frames, "/up", "40960");
  len += sup_h2_frame(g_frames + len, sizeof g_frames - len, CTTP_H2_DATA, 0, 1, g_chunk, 16384);
  len += sup_h2_frame(g_frames + len, sizeof g_frames - len, CTTP_H2_DATA, 0, 1, g_chunk, 16384);
  len += sup_h2_frame(g_frames + len, sizeof g_frames - len, CTTP_H2_DATA, 0, 1, g_chunk, 8192);
  len += sup_h2_frame(
    g_frames + len,
    sizeof g_frames - len,
    CTTP_H2_DATA,
    CTTP_H2_FLAG_END_STREAM,
    1,
    CTTP_NULL,
    0
  );
  CHECK_RESULT(feed(g_frames, len), CTTP_OK);
  CHECK(g_requests == 1);
  CHECK_U64(g_body_len, 40960);
  CHECK(g_ends == 1);

  drain();
  CHECK(!has_rst(1, CTTP_H2_CANCEL));
  CHECK_U64(count_window_update(0, 32768), 1);
  CHECK_U64(count_window_update(1, 32768), 1);
  CHECK(g_finishes == 1);
}

/* HEADERS carries an optional pad length and an optional priority block; both
   are skipped, and a pad longer than the payload is a protocol error. */
TEST(padded_headers, "h2") {
  char block[256];
  size_t block_len = sup_h2_block(block, sizeof block, "GET", "/pad", "h", CTTP_NULL);
  char payload[512];
  char buf[1024];

  /* PADDED with no padding at all */
  payload[0] = 0;
  memcpy(payload + 1, block, block_len);
  CHECK(start());
  CHECK(handshake());
  size_t len = sup_h2_frame(
    buf,
    sizeof buf,
    CTTP_H2_HEADERS,
    (unsigned char)(CTTP_H2_FLAG_END_HEADERS | CTTP_H2_FLAG_END_STREAM | CTTP_H2_FLAG_PADDED),
    1,
    payload,
    block_len + 1
  );
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_requests == 1);
  CHECK_STR(g_req.path, "/pad");

  /* PADDED with seven bytes of padding */
  payload[0] = 7;
  memcpy(payload + 1, block, block_len);
  memset(payload + 1 + block_len, 0, 7);
  CHECK(start());
  CHECK(handshake());
  len = sup_h2_frame(
    buf,
    sizeof buf,
    CTTP_H2_HEADERS,
    (unsigned char)(CTTP_H2_FLAG_END_HEADERS | CTTP_H2_FLAG_END_STREAM | CTTP_H2_FLAG_PADDED),
    1,
    payload,
    block_len + 8
  );
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_requests == 1);

  /* more padding than there are bytes left: a pad length of 250, which does
     not fit a signed char, so it is narrowed from an int on purpose */
  int pad_len = 250;
  payload[0] = (char)pad_len;
  memcpy(payload + 1, block, block_len);
  CHECK(start());
  CHECK(handshake());
  len = sup_h2_frame(
    buf,
    sizeof buf,
    CTTP_H2_HEADERS,
    (unsigned char)(CTTP_H2_FLAG_END_HEADERS | CTTP_H2_FLAG_END_STREAM | CTTP_H2_FLAG_PADDED),
    1,
    payload,
    block_len + 1
  );
  CHECK_RESULT(feed(buf, len), CTTP_EPROTO);

  /* PRIORITY: five bytes of dependency and weight in front of the block */
  memset(payload, 0, 5);
  memcpy(payload + 5, block, block_len);
  CHECK(start());
  CHECK(handshake());
  len = sup_h2_frame(
    buf,
    sizeof buf,
    CTTP_H2_HEADERS,
    (unsigned char)(CTTP_H2_FLAG_END_HEADERS | CTTP_H2_FLAG_END_STREAM | CTTP_H2_FLAG_PRIORITY),
    1,
    payload,
    block_len + 5
  );
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_requests == 1);
  CHECK_STR(g_req.path, "/pad");

  /* both flags at once: pad length, priority, block, padding */
  payload[0] = 3;
  memset(payload + 1, 0, 5);
  memcpy(payload + 6, block, block_len);
  memset(payload + 6 + block_len, 0, 3);
  CHECK(start());
  CHECK(handshake());
  len = sup_h2_frame(
    buf,
    sizeof buf,
    CTTP_H2_HEADERS,
    (unsigned char)(CTTP_H2_FLAG_END_HEADERS
                    | CTTP_H2_FLAG_END_STREAM
                    | CTTP_H2_FLAG_PADDED
                    | CTTP_H2_FLAG_PRIORITY),
    1,
    payload,
    block_len + 9
  );
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_requests == 1);

  /* PADDED on a DATA frame: the pad length byte and the padding go too */
  CHECK(start());
  CHECK(handshake());
  char heads[512];
  size_t heads_len = sup_h2_frame(
    heads,
    sizeof heads,
    CTTP_H2_HEADERS,
    (unsigned char)CTTP_H2_FLAG_END_HEADERS,
    1,
    block,
    block_len
  );
  payload[0] = 3;
  memcpy(payload + 1, "hi", 2);
  memset(payload + 3, 0, 3);
  size_t data_len = sup_h2_frame(
    heads + heads_len,
    sizeof heads - heads_len,
    CTTP_H2_DATA,
    (unsigned char)(CTTP_H2_FLAG_PADDED | CTTP_H2_FLAG_END_STREAM),
    1,
    payload,
    6
  );
  CHECK(data_len > 0);
  CHECK_RESULT(feed(heads, heads_len + data_len), CTTP_OK);
  CHECK(g_requests == 1);
  CHECK_U64(g_body_len, 2);

  /* :status belongs to a response, never to a request */
  cttp_writer w;
  cttp_writer_init(&w, block, sizeof block);
  CHECK(h2_encode_field(&w, CTTP_LIT(":method"), CTTP_LIT("GET")));
  CHECK(h2_encode_field(&w, CTTP_LIT(":scheme"), CTTP_LIT("http")));
  CHECK(h2_encode_field(&w, CTTP_LIT(":path"), CTTP_LIT("/")));
  CHECK(h2_encode_status(&w, 200));
  CHECK(start());
  CHECK(handshake());
  len = sup_h2_frame(
    buf,
    sizeof buf,
    CTTP_H2_HEADERS,
    (unsigned char)(CTTP_H2_FLAG_END_HEADERS | CTTP_H2_FLAG_END_STREAM),
    1,
    block,
    cttp_writer_len(&w)
  );
  CHECK_RESULT(feed(buf, len), CTTP_EPROTO);
}

/* GOAWAY ends the connection for new streams and is otherwise ignored: the
   peer's last stream id is not ours to police. */
TEST(goaway, "h2") {
  char buf[256];
  char payload[8] = {0, 0, 0, 0, 0, 0, 0, 0};

  CHECK(start());
  CHECK(handshake());
  size_t len = sup_h2_frame(buf, sizeof buf, CTTP_H2_GOAWAY, 0, 0, payload, sizeof payload);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(drain() == 0);
  CHECK(!cttp_h2_want_write(g_conn));

  /* GOAWAY is a connection frame: a nonzero stream is malformed */
  CHECK(start());
  CHECK(handshake());
  len = sup_h2_frame(buf, sizeof buf, CTTP_H2_GOAWAY, 0, 1, payload, sizeof payload);
  CHECK_RESULT(feed(buf, len), CTTP_EPROTO);

  /* and it must carry the two 32-bit fields */
  CHECK(start());
  CHECK(handshake());
  len = sup_h2_frame(buf, sizeof buf, CTTP_H2_GOAWAY, 0, 0, payload, 4);
  CHECK_RESULT(feed(buf, len), CTTP_EPROTO);

  /* after it, a new HEADERS is dropped instead of answered or reset */
  CHECK(start());
  CHECK(handshake());
  len = sup_h2_frame(buf, sizeof buf, CTTP_H2_GOAWAY, 0, 0, payload, sizeof payload);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  char req[256];
  size_t req_len = simple_request(req, sizeof req, "/late", true);
  CHECK_RESULT(feed(req, req_len), CTTP_OK);
  CHECK(g_requests == 0);
  CHECK(count_type(CTTP_H2_RST_STREAM) == 0);
  CHECK(drain() == 0);

  /* PRIORITY is a per-stream frame and always five bytes long */
  CHECK(start());
  CHECK(handshake());
  len = sup_h2_frame(buf, sizeof buf, CTTP_H2_PRIORITY, 0, 0, payload, 5);
  CHECK_RESULT(feed(buf, len), CTTP_EPROTO);

  /* PUSH_PROMISE is refused outright: this server never enables push */
  CHECK(start());
  CHECK(handshake());
  len = sup_h2_frame(buf, sizeof buf, CTTP_H2_PUSH_PROMISE, 0, 1, payload, 4);
  CHECK_RESULT(feed(buf, len), CTTP_EPROTO);
}

/* The answer a handler never gave: 500 with a fixed body, once. */
TEST(no_response_500, "h2") {
  CHECK(start());
  CHECK(handshake());
  g_silent = true;

  char buf[512];
  size_t len = simple_request(buf, sizeof buf, "/quiet", true);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_requests == 1);
  CHECK(g_ends == 1);

  drain();
  CHECK(g_finishes == 1);
  cttp_h2_frame f;
  size_t used = 0;
  CHECK_RESULT(
    cttp_h2_frame_next(g_sink, g_sink_len, CTTP_H2_MAX_FRAME_DEFAULT, &f, &used),
    CTTP_OK
  );
  CHECK(f.type == CTTP_H2_HEADERS);
  CHECK(f.stream_id == 1);
  cttp_h2_hpack_init(&g_hp, g_hp_table, sizeof g_hp_table);
  CHECK_U64(sup_h2_status(&g_hp, f.payload, f.length), 500);
  CHECK_RESULT(
    cttp_h2_frame_next(g_sink + used, g_sink_len - used, CTTP_H2_MAX_FRAME_DEFAULT, &f, &used),
    CTTP_OK
  );
  CHECK(f.type == CTTP_H2_DATA);
  CHECK_U64(f.length, 12);
  CHECK(memcmp(f.payload, "no response\n", 12) == 0);
  CHECK((f.flags & CTTP_H2_FLAG_END_STREAM) != 0);
}

/* max_body is enforced twice: on the declared length, before the handler runs,
   and on the bytes that actually arrive. */
TEST(body_limit, "h2") {
  cttp_h2_config cfg = TEST_CFG;
  cfg.max_body = 4096;

  CHECK(start_with(cfg));
  CHECK(handshake());
  char buf[512];
  size_t len = post_head(buf, sizeof buf, "/big", "8192");
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_requests == 0);
  drain();
  CHECK(has_rst(1, CTTP_H2_CANCEL));
  CHECK(g_finishes == 1);

  /* the same limit on the wire, without a declared length */
  CHECK(start_with(cfg));
  CHECK(handshake());
  len = post_head(g_frames, sizeof g_frames, "/big", CTTP_NULL);
  len += sup_h2_frame(g_frames + len, sizeof g_frames - len, CTTP_H2_DATA, 0, 1, g_chunk, 4096);
  CHECK_RESULT(feed(g_frames, len), CTTP_OK);
  CHECK_U64(g_body_len, 4096);
  CHECK(!has_rst(1, CTTP_H2_CANCEL));

  len = sup_h2_frame(buf, sizeof buf, CTTP_H2_DATA, CTTP_H2_FLAG_END_STREAM, 1, g_chunk, 1);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  drain();
  CHECK(has_rst(1, CTTP_H2_CANCEL));
  CHECK(g_finishes == 1);
}

/* All stream slots taken: the next stream is refused, and its id counts as
   seen so a replay is a connection error rather than a second refusal. */
TEST(stream_cap, "h2") {
  cttp_h2_config cfg = TEST_CFG;
  cfg.stream_cap = 2;
  CHECK(start_with(cfg));
  CHECK(handshake());

  char buf[1024];
  char block[256];
  size_t block_len = sup_h2_block(block, sizeof block, "POST", "/hold", "h", CTTP_NULL);
  size_t len =
    sup_h2_frame(buf, sizeof buf, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 1, block, block_len);
  len += sup_h2_frame(
    buf + len,
    sizeof buf - len,
    CTTP_H2_HEADERS,
    CTTP_H2_FLAG_END_HEADERS,
    3,
    block,
    block_len
  );
  len += sup_h2_frame(
    buf + len,
    sizeof buf - len,
    CTTP_H2_HEADERS,
    CTTP_H2_FLAG_END_HEADERS,
    5,
    block,
    block_len
  );
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_requests == 2);
  drain();
  CHECK(has_rst(5, CTTP_H2_REFUSED_STREAM));

  /* stream 5 is now the last id we have seen */
  len =
    sup_h2_frame(buf, sizeof buf, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 5, block, block_len);
  CHECK_RESULT(feed(buf, len), CTTP_EPROTO);
}

/* The stream state machine at its edges: trailers, data after END_STREAM, and
   data for a stream that is already gone. */
TEST(stream_lifecycle, "h2") {
  char buf[1024];
  char block[256];
  size_t block_len = sup_h2_block(block, sizeof block, "POST", "/life", "h", CTTP_NULL);

  /* a second HEADERS on a live stream is trailers, which v1 does not carry */
  CHECK(start());
  CHECK(handshake());
  size_t len =
    sup_h2_frame(buf, sizeof buf, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 1, block, block_len);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_requests == 1);
  len = sup_h2_frame(
    buf,
    sizeof buf,
    CTTP_H2_HEADERS,
    (unsigned char)(CTTP_H2_FLAG_END_HEADERS | CTTP_H2_FLAG_END_STREAM),
    1,
    block,
    block_len
  );
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  drain();
  CHECK(has_rst(1, CTTP_H2_PROTOCOL_ERROR));
  CHECK(g_finishes == 1);

  /* data after the request's END_STREAM, in the same feed call. The peer window
     is zero, so the reply stays queued and the stream is half-remote when the
     extra frame arrives. */
  CHECK(start());
  CHECK(handshake());
  cttp_h2_setting settings[1] = {{.id = CTTP_H2_SET_INITIAL_WINDOW_SIZE, .value = 0}};
  cttp_writer w;
  cttp_writer_init(&w, buf, sizeof buf);
  cttp_h2_ctl ctl = {.type = CTTP_H2_SETTINGS, .settings = settings, .setting_count = 1};
  CHECK(cttp_h2_put_ctl(&w, &ctl));
  CHECK_RESULT(feed(buf, cttp_writer_len(&w)), CTTP_OK);
  len =
    sup_h2_frame(buf, sizeof buf, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 1, block, block_len);
  len +=
    sup_h2_frame(buf + len, sizeof buf - len, CTTP_H2_DATA, CTTP_H2_FLAG_END_STREAM, 1, "hi", 2);
  len += sup_h2_frame(buf + len, sizeof buf - len, CTTP_H2_DATA, 0, 1, "more", 4);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_ends == 1);
  drain();
  CHECK(has_rst(1, CTTP_H2_STREAM_CLOSED));
  CHECK(g_finishes == 1);

  /* an id that never opened is not a stream: its bytes are only charged to the
     connection window, with no reset and no request. */
  CHECK(start());
  CHECK(handshake());
  len = simple_request(buf, sizeof buf, "/gone", true);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  drain();
  CHECK(g_finishes == 1);
  len = sup_h2_frame(buf, sizeof buf, CTTP_H2_DATA, 0, 9, "zzz", 3);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  drain();
  CHECK(count_type(CTTP_H2_RST_STREAM) == 0);
  CHECK(g_requests == 1);
}

/* Peer settings that change how we send: the frame size cap and a window raise
   for streams already in flight. */
TEST(settings_peer, "h2") {
  static char big[40000];
  memset(big, 'p', sizeof big);

  /* a 32 KiB frame cap turns a 40 KiB body from three DATA frames into two */
  CHECK(start());
  CHECK(handshake());
  cttp_h2_setting settings[1] = {{.id = CTTP_H2_SET_MAX_FRAME_SIZE, .value = 32768}};
  char buf[512];
  cttp_writer w;
  cttp_writer_init(&w, buf, sizeof buf);
  cttp_h2_ctl ctl = {.type = CTTP_H2_SETTINGS, .settings = settings, .setting_count = 1};
  CHECK(cttp_h2_put_ctl(&w, &ctl));
  CHECK_RESULT(feed(buf, cttp_writer_len(&w)), CTTP_OK);
  drain();

  g_respond_in_request = true;
  g_reply = (cttp_str){.data = big, .len = sizeof big};
  char req[512];
  size_t len = simple_request(req, sizeof req, "/wide", true);
  CHECK_RESULT(feed(req, len), CTTP_OK);
  drain();
  CHECK_U64(sup_data_bytes(g_sink, g_sink_len), sizeof big);
  CHECK_U64(count_type(CTTP_H2_DATA), 2);

  /* the cap has to be a legal frame size: below the minimum, above the maximum */
  CHECK(start());
  CHECK(handshake());
  settings[0] = (cttp_h2_setting){.id = CTTP_H2_SET_MAX_FRAME_SIZE, .value = 16383};
  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(cttp_h2_put_ctl(&w, &ctl));
  CHECK_RESULT(feed(buf, cttp_writer_len(&w)), CTTP_EPROTO);

  CHECK(start());
  CHECK(handshake());
  settings[0] = (cttp_h2_setting){.id = CTTP_H2_SET_MAX_FRAME_SIZE, .value = 0x1000000};
  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(cttp_h2_put_ctl(&w, &ctl));
  CHECK_RESULT(feed(buf, cttp_writer_len(&w)), CTTP_EPROTO);

  /* ENABLE_PUSH only has two values, and this server never pushes */
  CHECK(start());
  CHECK(handshake());
  settings[0] = (cttp_h2_setting){.id = CTTP_H2_SET_ENABLE_PUSH, .value = 2};
  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(cttp_h2_put_ctl(&w, &ctl));
  CHECK_RESULT(feed(buf, cttp_writer_len(&w)), CTTP_EPROTO);
}

/* The accessors a handler is meant to use, read from inside the callbacks where
   they are valid, plus the null forms for the paths a caller may hit anyway. */
TEST(stream_accessors, "h2") {
  CHECK(start());
  CHECK(handshake());

  CHECK(cttp_h2_stream_id(CTTP_NULL) == 0);
  CHECK(cttp_h2_stream_state(CTTP_NULL) == CTTP_H2_ST_IDLE);
  CHECK(cttp_h2_stream_req(CTTP_NULL) == CTTP_NULL);
  CHECK(cttp_h2_stream_slot(CTTP_NULL) == 0);

  g_check_access = true;
  char buf[1024];
  char block[256];
  size_t block_len = sup_h2_block(block, sizeof block, "POST", "/acc", "h", "3");
  size_t len =
    sup_h2_frame(buf, sizeof buf, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 1, block, block_len);
  len += sup_h2_frame(buf + len, sizeof buf - len, CTTP_H2_DATA, 0, 1, "abc", 3);
  len += sup_h2_frame(
    buf + len,
    sizeof buf - len,
    CTTP_H2_DATA,
    CTTP_H2_FLAG_END_STREAM,
    1,
    CTTP_NULL,
    0
  );
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_requests == 1);
  CHECK(g_ends == 1);
  CHECK_STR(g_req.path, "/acc");
  drain();
  CHECK(g_finishes == 1);
}
