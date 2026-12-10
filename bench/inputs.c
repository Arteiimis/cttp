#include <stdio.h>
#include <string.h>

#include "bench.h"

static char const REQ_LINE[] = "GET /api/v1/items?page=2&limit=50 HTTP/1.1\r\n\r\n";

static char const REQ_MIN[] = "GET / HTTP/1.1\r\n"
                              "Host: a\r\n"
                              "Accept: a\r\n"
                              "Accept-Encoding: a\r\n"
                              "Connection: a\r\n"
                              "Cookie: a\r\n"
                              "Referer: a\r\n"
                              "User-Agent: a\r\n"
                              "X-Trace: a\r\n"
                              "\r\n";

static char const REQ_8[] = "GET /api/v1/items?page=2&limit=50 HTTP/1.1\r\n"
                            "Host: example.com\r\n"
                            "User-Agent: cttp-bench/1.0\r\n"
                            "Accept: application/json\r\n"
                            "Accept-Encoding: gzip, deflate\r\n"
                            "Connection: keep-alive\r\n"
                            "Cache-Control: no-cache\r\n"
                            "X-Request-Id: 8f14e45fceea167a5a36dedd4bea2543\r\n"
                            "Cookie: session=abc123; theme=dark\r\n"
                            "\r\n";

static char const RES_8[] = "HTTP/1.1 200 OK\r\n"
                            "Content-Type: application/json\r\n"
                            "Content-Length: 22\r\n"
                            "Date: Tue, 01 Jan 2026 00:00:00 GMT\r\n"
                            "Server: cttp\r\n"
                            "Cache-Control: no-store\r\n"
                            "Vary: Accept\r\n"
                            "Set-Cookie: session=abc123; HttpOnly\r\n"
                            "\r\n";

static char REQ_WIDE[4096];
static size_t REQ_WIDE_LEN;

static char REQ_31[4096];
static size_t REQ_31_LEN;

static char CHUNKED[65536];
static size_t CHUNKED_LEN;
static size_t CHUNKED_PAYLOAD;

static char CHUNKED_MESSAGE[65536 + 128];
static size_t CHUNKED_MESSAGE_LEN;

static bool g_built;

static void put(char* buf, size_t cap, size_t* at, char ch) {
  if (*at + 1 < cap) buf[(*at)++] = ch;
}

static void build_wide_request(void) {
  size_t n = (size_t)snprintf(REQ_WIDE, sizeof REQ_WIDE, "GET / HTTP/1.1\r\n");
  for (int i = 0; i < 8 && n + 1 < sizeof REQ_WIDE; i++) {
    n += (size_t)snprintf(REQ_WIDE + n, sizeof REQ_WIDE - n, "X-Value-%02d: ", i);
    for (int k = 0; k < 48; k++) put(REQ_WIDE, sizeof REQ_WIDE, &n, (char)('a' + (k % 26)));
    put(REQ_WIDE, sizeof REQ_WIDE, &n, '\r');
    put(REQ_WIDE, sizeof REQ_WIDE, &n, '\n');
  }
  put(REQ_WIDE, sizeof REQ_WIDE, &n, '\r');
  put(REQ_WIDE, sizeof REQ_WIDE, &n, '\n');
  REQ_WIDE[n] = '\0';
  REQ_WIDE_LEN = n;
}

static void build_31_headers(void) {
  size_t n =
    (size_t)snprintf(REQ_31, sizeof REQ_31, "GET /api/v1/items?page=2&limit=50 HTTP/1.1\r\n");
  n += (size_t)snprintf(REQ_31 + n, sizeof REQ_31 - n, "Host: example.com\r\n");
  for (int i = 0; i < 30 && n < sizeof REQ_31; i++) {
    n += (size_t)snprintf(REQ_31 + n, sizeof REQ_31 - n, "X-Header-%02d: value-%d\r\n", i, i);
  }
  n += (size_t)snprintf(REQ_31 + n, sizeof REQ_31 - n, "\r\n");
  REQ_31_LEN = n;
}

static void build_chunked_body(void) {
  size_t n = 0;
  size_t payload = 0;
  for (int c = 0; c < 4; c++) {
    n += (size_t)snprintf(CHUNKED + n, sizeof CHUNKED - n, "1000\r\n");
    memset(CHUNKED + n, 'a' + c, 4096);
    n += 4096;
    payload += 4096;
    put(CHUNKED, sizeof CHUNKED, &n, '\r');
    put(CHUNKED, sizeof CHUNKED, &n, '\n');
  }
  n += (size_t)snprintf(CHUNKED + n, sizeof CHUNKED - n, "0\r\n\r\n");
  CHUNKED_LEN = n;
  CHUNKED_PAYLOAD = payload;
  size_t const head = (size_t)snprintf(
    CHUNKED_MESSAGE,
    sizeof CHUNKED_MESSAGE,
    "POST /items HTTP/1.1\r\nHost: bench.local\r\nTransfer-Encoding: chunked\r\n\r\n"
  );
  memcpy(CHUNKED_MESSAGE + head, CHUNKED, CHUNKED_LEN);
  CHUNKED_MESSAGE_LEN = head + CHUNKED_LEN;
}

void bench_inputs_init(void) {
  if (g_built) { return; }
  build_wide_request();
  build_31_headers();
  build_chunked_body();
  g_built = true;
}

char const* bench_request_line(size_t* len) {
  bench_inputs_init();
  *len = sizeof REQ_LINE - 1;
  return REQ_LINE;
}

char const* bench_request_min(size_t* len) {
  bench_inputs_init();
  *len = sizeof REQ_MIN - 1;
  return REQ_MIN;
}

char const* bench_request_8(size_t* len) {
  bench_inputs_init();
  *len = sizeof REQ_8 - 1;
  return REQ_8;
}

char const* bench_request_wide(size_t* len) {
  bench_inputs_init();
  *len = REQ_WIDE_LEN;
  return REQ_WIDE;
}

char const* bench_request_31(size_t* len) {
  bench_inputs_init();
  *len = REQ_31_LEN;
  return REQ_31;
}

char const* bench_response_8(size_t* len) {
  bench_inputs_init();
  *len = sizeof RES_8 - 1;
  return RES_8;
}

char const* bench_chunked(size_t* len, size_t* payload) {
  bench_inputs_init();
  *len = CHUNKED_LEN;
  *payload = CHUNKED_PAYLOAD;
  return CHUNKED;
}

char const* bench_request_chunked(size_t* len, size_t* payload) {
  bench_inputs_init();
  *len = CHUNKED_MESSAGE_LEN;
  *payload = CHUNKED_PAYLOAD;
  return CHUNKED_MESSAGE;
}

static char HPACK[1024];
static size_t HPACK_LEN;
static size_t HPACK_FIELDS;

static void build_hpack_block(void) {
  size_t n = 0;
  for (int i = 0; i < 8; i++) {
    char name[16];
    char value[24];
    int const name_len = snprintf(name, sizeof name, "x-bench-h%d", i);
    int const value_len = snprintf(value, sizeof value, "value-%d-0000000000", i);
    HPACK[n++] = 0;
    HPACK[n++] = (char)name_len;
    memcpy(HPACK + n, name, (size_t)name_len);
    n += (size_t)name_len;
    HPACK[n++] = (char)value_len;
    memcpy(HPACK + n, value, (size_t)value_len);
    n += (size_t)value_len;
    HPACK_FIELDS++;
  }
  HPACK_LEN = n;
}

char const* bench_hpack_block(size_t* len, size_t* fields) {
  if (HPACK_LEN == 0) { build_hpack_block(); }
  *len = HPACK_LEN;
  *fields = HPACK_FIELDS;
  return HPACK;
}

static char FRAMES[8192];
static size_t FRAMES_LEN;
static size_t FRAMES_COUNT;

static void build_frames(void) {
  size_t n = 0;
  uint32_t stream = 1;
  for (int i = 0; i < 8; i++) {
    size_t const payload = 64 + ((size_t)i * 16);
    FRAMES[n++] = 0;
    FRAMES[n++] = 0;
    FRAMES[n++] = (char)payload;
    FRAMES[n++] = 1;
    FRAMES[n++] = 4;
    FRAMES[n++] = 0;
    FRAMES[n++] = 0;
    FRAMES[n++] = 0;
    FRAMES[n++] = (char)stream;
    for (size_t k = 0; k < payload; k++) { FRAMES[n++] = (char)('a' + (int)(k % 26)); }
    stream += 2;
    FRAMES_COUNT++;
  }
  FRAMES_LEN = n;
}

char const* bench_frames(size_t* len, size_t* count) {
  if (FRAMES_LEN == 0) { build_frames(); }
  *len = FRAMES_LEN;
  *count = FRAMES_COUNT;
  return FRAMES;
}
