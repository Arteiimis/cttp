#include "harness.h"

#include <stdio.h>
#include <string.h>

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

static struct cttp_header g_fields[STREAMS * FIELD_CAP];
static char g_arena[STREAMS * ARENA_CAP];
static struct cttp_h2_stream g_streams[STREAMS];
static char g_table[TABLE_CAP];
static char g_out[OUT_CAP];
static char g_block[4096];
static struct cttp_h2_conn g_conn;
static char g_sink[SINK_CAP];
static size_t g_sink_len;

static struct cttp_request g_req;
static size_t g_requests;
static size_t g_bodies;
static char g_body[512];
static char const* g_body_ptr;
static size_t g_body_len;
static size_t g_ends;
static size_t g_finishes;
static bool g_respond_in_request;
static bool g_copy_in_request;
static bool g_copy_ok;
static size_t g_copy_len;
static char g_copy_text[200000];
static struct cttp_str g_reply = {.data = "ok", .len = 2};

static void on_request(void* user, struct cttp_h2_stream* s) {
  (void)user;
  g_requests++;
  g_req = s->request;
  g_bodies = 0;
  g_body_len = 0;
  if (g_copy_in_request) {
    /* a stack buffer on purpose: the copy must not depend on it after the call */
    char scratch[64];
    memcpy(scratch, "copied", 6);
    g_copy_ok = cttp_h2_stream_respond_copy(
      &g_conn,
      s,
      200,
      CTTP_SLIT("text/plain"),
      g_copy_len > sizeof scratch ? g_copy_text : scratch,
      g_copy_len,
      nullptr,
      0
    );
  }
  if (g_respond_in_request) {
    (void)cttp_h2_stream_respond(&g_conn, s, 200, CTTP_SLIT("text/plain"), g_reply, nullptr, 0);
  }
}

static void on_body(void* user, struct cttp_h2_stream* s, struct cttp_str span) {
  (void)user;
  (void)s;
  g_bodies++;
  if (g_body_len == 0) g_body_ptr = span.data;
  if (g_body_len + span.len <= sizeof g_body) {
    memcpy(g_body + g_body_len, span.data, span.len);
    g_body_len += span.len;
  }
}

static void on_end(void* user, struct cttp_h2_stream* s) {
  (void)user;
  g_ends++;
  (void)cttp_h2_stream_respond(&g_conn, s, 200, CTTP_SLIT("text/plain"), g_reply, nullptr, 0);
}

static void on_finish(void* user, struct cttp_h2_stream* s) {
  (void)user;
  (void)s;
  g_finishes++;
}

static bool start(void) {
  g_sink_len = 0;
  g_requests = 0;
  g_bodies = 0;
  g_body_len = 0;
  g_ends = 0;
  g_finishes = 0;
  g_respond_in_request = false;
  g_copy_in_request = false;
  g_copy_ok = false;
  g_copy_len = 0;
  g_reply = (struct cttp_str){.data = "ok", .len = 2};
  memset(g_streams, 0, sizeof g_streams);
  memset(&g_req, 0, sizeof g_req);
  struct cttp_h2_config cfg = {
    .fields = g_fields,
    .field_cap = FIELD_CAP,
    .arena = g_arena,
    .arena_cap = ARENA_CAP,
    .streams = g_streams,
    .stream_cap = STREAMS,
    .table = g_table,
    .table_cap = TABLE_CAP,
    .out = g_out,
    .out_cap = OUT_CAP,
    .block = g_block,
    .block_cap = sizeof g_block,
    .max_body = 4096,
    .initial_window = 65536,
  };
  struct cttp_h2_handler handler = {
    .on_request = on_request,
    .on_body = on_body,
    .on_end = on_end,
    .on_finish = on_finish,
  };
  return cttp_h2_conn_init(&g_conn, &cfg, &handler, nullptr) == CTTP_OK;
}

static enum cttp_result feed(char const* data, size_t len) {
  size_t used = 0;
  return cttp_h2_conn_feed(&g_conn, data, len, &used);
}

static size_t drain(void) {
  struct cttp_slice parts[CTTP_NET_SLICES];
  g_sink_len = 0;
  for (;;) {
    cttp_h2_conn_pump(&g_conn);
    size_t count = cttp_h2_conn_pending(&g_conn, parts, CTTP_NET_SLICES);
    if (count == 0) break;
    size_t batch = 0;
    for (size_t i = 0; i < count; i++) {
      if (g_sink_len + parts[i].len > sizeof g_sink) return g_sink_len;
      memcpy(g_sink + g_sink_len, parts[i].data, parts[i].len);
      g_sink_len += parts[i].len;
      batch += parts[i].len;
    }
    cttp_h2_conn_sent(&g_conn, batch);
  }
  return g_sink_len;
}

static size_t sink_data_bytes(size_t from) {
  size_t at = from;
  size_t sum = 0;
  while (at + CTTP_H2_FRAME_HEAD <= g_sink_len) {
    struct cttp_h2_frame f;
    size_t used = 0;
    if (
      cttp_h2_frame_next(g_sink + at, g_sink_len - at, CTTP_H2_MAX_FRAME_DEFAULT, &f, &used)
      != CTTP_OK
    ) {
      break;
    }
    if (f.type == CTTP_H2_DATA) sum += f.length;
    at += used;
  }
  return sum;
}

static char const PREFACE[] = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";
enum {
  PREFACE_LEN = sizeof PREFACE - 1
};

static size_t frame(
  char* out,
  size_t cap,
  unsigned char type,
  unsigned char flags,
  uint32_t stream_id,
  char const* payload,
  size_t len
) {
  struct cttp_writer w;
  cttp_writer_init(&w, out, cap);
  struct cttp_h2_frame_at at;
  if (!cttp_h2_frame_reserve(&w, &at, type, flags, stream_id)) return 0;
  if (len > 0 && !cttp_write(&w, payload, len)) return 0;
  if (!cttp_h2_frame_commit(&w, &at)) return 0;
  return cttp_writer_len(&w);
}

static size_t request_block(char* out, size_t cap, char const* method, char const* path) {
  struct cttp_writer w;
  cttp_writer_init(&w, out, cap);
  if (!cttp_h2_hpack_field(&w, CTTP_SLIT(":method"), (struct cttp_str){method, strlen(method)})) {
    return 0;
  }
  if (!cttp_h2_hpack_field(&w, CTTP_SLIT(":scheme"), CTTP_SLIT("http"))) return 0;
  if (!cttp_h2_hpack_field(&w, CTTP_SLIT(":path"), (struct cttp_str){path, strlen(path)})) return 0;
  if (!cttp_h2_hpack_field(&w, CTTP_SLIT(":authority"), CTTP_SLIT("h"))) return 0;
  return cttp_writer_len(&w);
}

static size_t opening(char* out, size_t cap) {
  if (cap < PREFACE_LEN + CTTP_H2_FRAME_HEAD) return 0;
  memcpy(out, PREFACE, PREFACE_LEN);
  return PREFACE_LEN
    + frame(out + PREFACE_LEN, cap - PREFACE_LEN, CTTP_H2_SETTINGS, 0, 0, nullptr, 0);
}

static bool handshake(void) {
  char buf[128];
  size_t len = opening(buf, sizeof buf);
  if (len == 0) return false;
  if (feed(buf, len) != CTTP_OK) return false;
  drain();
  return g_conn.out_count == 0;
}

static size_t simple_request(char* out, size_t cap, char const* path, bool end_stream) {
  char block[256];
  size_t block_len = request_block(block, sizeof block, "GET", path);
  unsigned char flags = CTTP_H2_FLAG_END_HEADERS;
  if (end_stream) flags = (unsigned char)(flags | CTTP_H2_FLAG_END_STREAM);
  return frame(out, cap, CTTP_H2_HEADERS, flags, 1, block, block_len);
}

TEST(init, "h2") {
  CHECK(start());
  /* our SETTINGS go first */
  size_t total = drain();
  CHECK(total >= CTTP_H2_FRAME_HEAD);
  struct cttp_h2_frame f;
  size_t used = 0;
  CHECK_RESULT(cttp_h2_frame_next(g_sink, total, CTTP_H2_MAX_FRAME_DEFAULT, &f, &used), CTTP_OK);
  CHECK(f.type == CTTP_H2_SETTINGS);
  CHECK(f.stream_id == 0);
  CHECK(f.length == 36); /* six settings */
  CHECK(used == total);
  CHECK(!cttp_h2_conn_want_write(&g_conn));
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
  CHECK(g_req.keep_alive);
  CHECK(g_req.body.kind == CTTP_BODY_NONE);
  CHECK(g_req.header_count == 0);

  /* HEADERS, then DATA with END_STREAM */
  size_t total = drain();
  CHECK(total > 2 * CTTP_H2_FRAME_HEAD);
  struct cttp_h2_frame f;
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
  CHECK(g_streams[0].state == CTTP_H2_ST_CLOSED);
}

TEST(respond_copy, "h2") {
  CHECK(start());
  CHECK(handshake());
  CHECK(cttp_h2_out_space(&g_conn) >= CTTP_H2_FRAME_HEAD);
  CHECK(cttp_h2_out_space(nullptr) == 0);

  g_copy_in_request = true;
  g_copy_len = 6;

  char buf[512];
  size_t len = simple_request(buf, sizeof buf, "/copy", true);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_requests == 1);
  CHECK(g_copy_ok);

  size_t total = drain();
  bool headers = false;
  bool data = false;
  size_t at = 0;
  while (at + CTTP_H2_FRAME_HEAD <= total) {
    struct cttp_h2_frame f;
    size_t used = 0;
    if (
      cttp_h2_frame_next(g_sink + at, total - at, CTTP_H2_MAX_FRAME_DEFAULT, &f, &used) != CTTP_OK
    ) {
      break;
    }
    at += used;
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
  g_copy_in_request = false;
}

TEST(respond_copy_too_large, "h2") {
  CHECK(start());
  CHECK(handshake());

  g_copy_in_request = true;
  g_copy_len = sizeof g_copy_text; /* past the 64 KiB initial window */

  char buf[512];
  size_t len = simple_request(buf, sizeof buf, "/huge", true);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_requests == 1);
  CHECK(!g_copy_ok);
  /* a refused copy leaves the stream unanswered, so on_end may still answer */
  CHECK(!g_conn.goaway);

  size_t total = drain();
  CHECK(total > 2 * CTTP_H2_FRAME_HEAD);
  CHECK(g_finishes == 1);
  struct cttp_h2_frame f;
  size_t used = 0;
  CHECK_RESULT(cttp_h2_frame_next(g_sink, total, CTTP_H2_MAX_FRAME_DEFAULT, &f, &used), CTTP_OK);
  CHECK(f.type == CTTP_H2_HEADERS);
  size_t first = used;
  CHECK_RESULT(
    cttp_h2_frame_next(g_sink + first, total - first, CTTP_H2_MAX_FRAME_DEFAULT, &f, &used),
    CTTP_OK
  );
  CHECK(f.type == CTTP_H2_DATA);
  CHECK(f.length == 2 && memcmp(f.payload, "ok", 2) == 0);
  g_copy_in_request = false;
}

TEST(respond_copy_boundary, "h2") {
  CHECK(start());
  CHECK(handshake());

  for (size_t i = 0; i < sizeof g_copy_text; i++) g_copy_text[i] = (char)(i & 0x7f);
  g_copy_in_request = true;
  g_copy_len = 8000;

  char buf[512];
  size_t len = simple_request(buf, sizeof buf, "/fill", true);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_copy_ok);

  size_t total = drain();
  CHECK(sink_data_bytes(0) == 8000);
  size_t seen = 0;
  bool intact = true;
  size_t at = 0;
  while (at + CTTP_H2_FRAME_HEAD <= total) {
    struct cttp_h2_frame f;
    size_t used = 0;
    if (
      cttp_h2_frame_next(g_sink + at, total - at, CTTP_H2_MAX_FRAME_DEFAULT, &f, &used) != CTTP_OK
    ) {
      break;
    }
    at += used;
    if (f.type == CTTP_H2_DATA) {
      for (size_t i = 0; i < f.length; i++) {
        if (f.payload[i] != (char)((seen + i) & 0x7f)) intact = false;
      }
      seen += f.length;
    }
  }
  CHECK(seen == 8000);
  CHECK(intact);
  g_copy_in_request = false;

  /* one byte past what the output buffer leaves after the head */
  CHECK(start());
  CHECK(handshake());
  g_copy_in_request = true;
  g_copy_len = OUT_CAP;
  memset(buf, 0, sizeof buf);
  len = simple_request(buf, sizeof buf, "/over", true);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(!g_copy_ok);
  CHECK(!g_conn.goaway);
  total = drain();
  CHECK(sink_data_bytes(0) == 2); /* the 500-free answer from on_end */
  g_copy_in_request = false;
}

TEST(body, "h2") {
  CHECK(start());
  CHECK(handshake());

  char buf[512];
  char block[256];
  struct cttp_writer w;
  size_t block_len = request_block(block, sizeof block, "POST", "/echo");
  cttp_writer_init(&w, block + block_len, sizeof block - block_len);
  CHECK(cttp_h2_hpack_field(&w, CTTP_SLIT("content-length"), CTTP_SLIT("5")));
  block_len += cttp_writer_len(&w);

  size_t len =
    frame(buf, sizeof buf, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 1, block, block_len);
  len += frame(buf + len, sizeof buf - len, CTTP_H2_DATA, 0, 1, "hello", 5);
  len += frame(buf + len, sizeof buf - len, CTTP_H2_DATA, CTTP_H2_FLAG_END_STREAM, 1, nullptr, 0);
  CHECK_RESULT(feed(buf, len), CTTP_OK);

  CHECK(g_requests == 1);
  CHECK(g_req.body.kind == CTTP_BODY_LENGTH);
  CHECK(g_req.body.length == 5);
  CHECK(g_req.header_count == 1);
  CHECK(g_bodies == 1);
  CHECK(g_body_len == 5 && memcmp(g_body, "hello", 5) == 0);

  CHECK(g_body_ptr == buf + 18 + block_len);
  CHECK(g_ends == 1);
  CHECK(g_finishes == 0); /* the response is queued, not on the wire yet */
  drain();
  CHECK(g_finishes == 1);

  CHECK(start());
  CHECK(handshake());
  block_len = request_block(block, sizeof block, "POST", "/echo");
  cttp_writer_init(&w, block + block_len, sizeof block - block_len);
  CHECK(cttp_h2_hpack_field(&w, CTTP_SLIT("content-length"), CTTP_SLIT("5")));
  block_len += cttp_writer_len(&w);
  len = frame(buf, sizeof buf, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 1, block, block_len);
  len +=
    frame(buf + len, sizeof buf - len, CTTP_H2_DATA, CTTP_H2_FLAG_END_STREAM, 1, "hello world", 11);
  CHECK_RESULT(feed(buf, len), CTTP_EPROTO);
}

TEST(ping, "h2") {
  CHECK(start());
  CHECK(handshake());
  char buf[64];
  size_t len = frame(buf, sizeof buf, CTTP_H2_PING, 0, 0, "12345678", 8);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  size_t total = drain();
  struct cttp_h2_frame f;
  size_t used = 0;
  CHECK_RESULT(cttp_h2_frame_next(g_sink, total, CTTP_H2_MAX_FRAME_DEFAULT, &f, &used), CTTP_OK);
  CHECK(f.type == CTTP_H2_PING);
  CHECK((f.flags & CTTP_H2_FLAG_ACK) != 0);
  CHECK(f.length == 8 && memcmp(f.payload, "12345678", 8) == 0);
}

TEST(continuation, "h2") {
  CHECK(start());
  CHECK(handshake());
  char buf[512];
  char block[256];
  size_t block_len = request_block(block, sizeof block, "GET", "/split");
  size_t half = block_len / 2;
  size_t len = frame(buf, sizeof buf, CTTP_H2_HEADERS, 0, 1, block, half);
  len += frame(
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
  len = frame(buf, sizeof buf, CTTP_H2_HEADERS, 0, 1, block, half);
  len += frame(buf + len, sizeof buf - len, CTTP_H2_PING, 0, 0, "12345678", 8);
  CHECK_RESULT(feed(buf, len), CTTP_EPROTO);
}

TEST(flow_control, "h2") {
  static char big[100000];
  memset(big, 'z', sizeof big);

  CHECK(start());
  CHECK(handshake());
  g_respond_in_request = true;
  g_reply = (struct cttp_str){.data = big, .len = sizeof big};

  char buf[512];
  size_t len = simple_request(buf, sizeof buf, "/big", true);
  CHECK_RESULT(feed(buf, len), CTTP_OK);

  struct cttp_h2_stream* s = &g_streams[0];
  CHECK(s->responded);
  /* the default peer window is 65535 */
  CHECK(s->send_pos == 65535);
  drain();
  CHECK(sink_data_bytes(0) == 65535);
  CHECK(g_finishes == 0);

  len = frame(buf, sizeof buf, CTTP_H2_WINDOW_UPDATE, 0, 0, "\0\1\0\0", 4);
  len += frame(buf + len, sizeof buf - len, CTTP_H2_WINDOW_UPDATE, 0, 1, "\0\1\0\0", 4);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  drain();
  CHECK(s->send_pos == sizeof big);
  CHECK(sink_data_bytes(0) == sizeof big - 65535);
  CHECK(g_finishes == 1);
}

TEST(settings_and_window, "h2") {
  CHECK(start());
  CHECK(handshake());

  struct cttp_h2_setting settings[1] = {{.id = CTTP_H2_SET_INITIAL_WINDOW_SIZE, .value = 1024}};
  char buf[128];
  struct cttp_writer w;
  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(cttp_h2_write_settings(&w, settings, 1));
  CHECK_RESULT(feed(buf, cttp_writer_len(&w)), CTTP_OK);
  CHECK(g_conn.peer_initial_window == 1024);
  drain();

  g_reply = CTTP_STR_EMPTY;
  size_t len = simple_request(buf, sizeof buf, "/x", true);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_requests == 1);
  CHECK(g_streams[0].send_window == 1024);

  CHECK(start());
  CHECK(handshake());
  settings[0] = (struct cttp_h2_setting){.id = CTTP_H2_SET_MAX_FRAME_SIZE, .value = 100};
  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(cttp_h2_write_settings(&w, settings, 1));
  CHECK_RESULT(feed(buf, cttp_writer_len(&w)), CTTP_EPROTO);
}

TEST(errors, "h2") {
  char buf[512];

  CHECK(start());
  CHECK_RESULT(feed("NOPE", 4), CTTP_EPROTO);

  CHECK(start());
  size_t len = PREFACE_LEN;
  memcpy(buf, PREFACE, PREFACE_LEN);
  len += frame(buf + len, sizeof buf - len, CTTP_H2_PING, 0, 0, "12345678", 8);
  CHECK_RESULT(feed(buf, len), CTTP_EPROTO);

  /* stream 0, and an even (server) id */
  CHECK(start());
  CHECK(handshake());
  len = frame(buf, sizeof buf, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 0, "x", 1);
  CHECK_RESULT(feed(buf, len), CTTP_EPROTO);

  CHECK(start());
  CHECK(handshake());
  len = frame(buf, sizeof buf, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 2, "x", 1);
  CHECK_RESULT(feed(buf, len), CTTP_EPROTO);

  /* uppercase name, connection header, bad te */
  struct cttp_writer w;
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
    CHECK(cttp_h2_hpack_field(&w, CTTP_SLIT(":method"), CTTP_SLIT("GET")));
    CHECK(cttp_h2_hpack_field(&w, CTTP_SLIT(":scheme"), CTTP_SLIT("http")));
    CHECK(cttp_h2_hpack_field(&w, CTTP_SLIT(":path"), CTTP_SLIT("/")));
    CHECK(cttp_h2_hpack_field(
      &w,
      (struct cttp_str){bad[i].name, strlen(bad[i].name)},
      (struct cttp_str){bad[i].value, strlen(bad[i].value)}
    ));
    len = frame(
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
  CHECK(cttp_h2_hpack_field(&w, CTTP_SLIT(":method"), CTTP_SLIT("GET")));
  CHECK(cttp_h2_hpack_field(&w, CTTP_SLIT(":scheme"), CTTP_SLIT("http")));
  len = frame(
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
  size_t block_len = request_block(block, sizeof block, "POST", "/x");
  size_t len =
    frame(buf, sizeof buf, CTTP_H2_HEADERS, CTTP_H2_FLAG_END_HEADERS, 1, block, block_len);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_requests == 1);

  len = frame(buf, sizeof buf, CTTP_H2_RST_STREAM, 0, 1, "\0\0\0\10", 4);
  CHECK_RESULT(feed(buf, len), CTTP_OK);
  CHECK(g_finishes == 1);
  CHECK(g_streams[0].state == CTTP_H2_ST_CLOSED);
}
