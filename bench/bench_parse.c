#include <stdio.h>
#include <string.h>
#include <time.h>

#include "cttp/cttp.h"

/* Micro benchmarks for the core. Build them in release mode: xmake f -m release. */

static double now_ns(void) {
  struct timespec ts;
  (void)timespec_get(&ts, TIME_UTC);
  return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static void report_ops(char const* name, size_t iters, double elapsed_ns) {
  double per = elapsed_ns / (double)iters;
  printf("%-34s %9.1f ns/op %11.0f ops/s\n", name, per, per > 0.0 ? 1e9 / per : 0.0);
}

static void report_rate(char const* name, double bytes, double elapsed_ns) {
  double per_sec = bytes * 1e9 / elapsed_ns;
  printf("%-34s %9.0f MB/s\n", name, per_sec / (1024.0 * 1024.0));
}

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

static char REQ_32[4096];
static size_t REQ_32_LEN;

static void build_big_request(void) {
  size_t n = 0;
  int w = snprintf(REQ_32, sizeof REQ_32, "GET /api/v1/items?page=2&limit=50 HTTP/1.1\r\n");
  n = w > 0 ? (size_t)w : 0;
  w = snprintf(REQ_32 + n, sizeof REQ_32 - n, "Host: example.com\r\n");
  n += w > 0 ? (size_t)w : 0;
  for (int i = 0; i < 30 && n < sizeof REQ_32; i++) {
    w = snprintf(REQ_32 + n, sizeof REQ_32 - n, "X-Header-%02d: value-%d\r\n", i, i);
    n += w > 0 ? (size_t)w : 0;
  }
  w = snprintf(REQ_32 + n, sizeof REQ_32 - n, "\r\n");
  n += w > 0 ? (size_t)w : 0;
  REQ_32_LEN = n;
}

static char CHUNKED[65536];
/* The parser takes its storage from the message now; the bench keeps the old
   call shape so the numbers stay comparable. */
static cttp_result
req_parse_bench(char const* raw, size_t len, cttp_req* req, cttp_header* fields, size_t cap) {
  req->fields = fields;
  req->field_cap = cap;
  return cttp_req_parse(req, raw, len);
}
static size_t CHUNKED_LEN;
static size_t CHUNKED_PAYLOAD;

static void build_chunked_body(void) {
  size_t n = 0;
  size_t payload = 0;
  for (int c = 0; c < 4; c++) {
    int w = snprintf(CHUNKED + n, sizeof CHUNKED - n, "1000\r\n");
    n += w > 0 ? (size_t)w : 0;
    memset(CHUNKED + n, 'a' + c, 4096);
    n += 4096;
    payload += 4096;
    CHUNKED[n++] = '\r';
    CHUNKED[n++] = '\n';
  }
  CHUNKED[n++] = '0';
  CHUNKED[n++] = '\r';
  CHUNKED[n++] = '\n';
  CHUNKED[n++] = '\r';
  CHUNKED[n++] = '\n';
  CHUNKED_LEN = n;
  CHUNKED_PAYLOAD = payload;
}

static void bench_request_line(void) {
  /* The smallest thing a caller can time: one line and the empty line behind it. */
  static char const LINE[] = "GET /api/v1/items?page=2&limit=50 HTTP/1.1\r\n\r\n";
  cttp_header fields[32];
  cttp_req req;
  size_t iters = 2000000;
  double t0 = now_ns();
  for (size_t i = 0; i < iters; i++) {
    req.fields = fields;
    req.field_cap = 32;
    if (cttp_req_parse(&req, LINE, sizeof LINE - 1) != CTTP_OK) return;
  }
  report_ops("request line only (46 B)", iters, now_ns() - t0);
}

static void bench_request_parse(void) {
  cttp_header fields[32];
  cttp_req req;
  size_t iters = 500000;

  double t0 = now_ns();
  for (size_t i = 0; i < iters; i++) {
    if (req_parse_bench(REQ_8, sizeof REQ_8 - 1, &req, fields, 32) != CTTP_OK) return;
  }
  report_ops("request_parse 8 headers", iters, now_ns() - t0);
  t0 = now_ns();
  for (size_t i = 0; i < iters; i++) {
    if (req_parse_bench(REQ_32, REQ_32_LEN, &req, fields, 32) != CTTP_OK) return;
  }
  report_ops("request_parse 32 headers", iters, now_ns() - t0);
}

static void bench_header_lookup(void) {
  cttp_header fields[32];
  cttp_req req;
  if (req_parse_bench(REQ_32, REQ_32_LEN, &req, fields, 32) != CTTP_OK) return;

  size_t iters = 2000000;
  size_t sink = 0;
  double t0 = now_ns();
  for (size_t i = 0; i < iters; i++) {
    size_t cursor = 0;
    cttp_str value;
    if (cttp_field_next(fields, req.field_count, CTTP_LIT("host"), &cursor, &value)) {
      sink += value.len;
    }
  }
  report_ops("header_next host (32 headers)", iters, now_ns() - t0);
  if (sink == 0) printf("  (lookup found nothing)\n");
}

static void bench_body_decode(void) {
  cttp_body info = {.kind = CTTP_BODY_CHUNKED};
  cttp_body_decoder dec;
  size_t iters = 200000;
  size_t spans = 0;

  double t0 = now_ns();
  for (size_t i = 0; i < iters; i++) {
    cttp_body_init(&dec, &info);
    size_t pos = 0;
    for (;;) {
      size_t used = 0;
      cttp_str slice;
      cttp_result r = cttp_body_next(&dec, CHUNKED + pos, CHUNKED_LEN - pos, &used, &slice);
      pos += used;
      if (r == CTTP_OK) {
        spans++;
        continue;
      }
      if (r != CTTP_EDONE) return;
      break;
    }
  }
  report_rate("chunked decode 16 KiB", (double)CHUNKED_PAYLOAD * (double)iters, now_ns() - t0);
  if (spans == 0) printf("  (no spans)\n");
}

static void bench_write(void) {
  cttp_str payload = CTTP_LIT("{\"ok\":true,\"items\":[],\"total\":0}");
  char out[512];
  cttp_writer w;
  size_t iters = 2000000;

  double t0 = now_ns();
  for (size_t i = 0; i < iters; i++) {
    cttp_writer_init(&w, out, sizeof out);
    cttp_head head = {
      .status = 200,
      .content_type = CTTP_LIT("application/json"),
      .len = payload.len,
      .flags = CTTP_H_KEEP_ALIVE,
    };
    if (!cttp_head_put(&w, &head) || !cttp_put_str(&w, payload)) return;
  }
  report_ops("head_put 200 application/json", iters, now_ns() - t0);
}

static void bench_date(void) {
  char out[CTTP_HTTP_DATE_LEN];
  size_t iters = 2000000;
  size_t sink = 0;

  double t0 = now_ns();
  for (size_t i = 0; i < iters; i++) {
    sink += cttp_date_format(1767225600 + (int64_t)(i % 86400), out);
  }
  report_ops("format_http_date", iters, now_ns() - t0);
  if (sink == 0) printf("  (no date)\n");
}

int main(void) {
#ifdef NDEBUG
  printf("build: release\n");
#else
  printf("build: DEBUG, unoptimized: run `xmake f -m release` first\n");
#endif
  build_big_request();
  build_chunked_body();
  printf(
    "input: %zu B (8 headers), %zu B (32 headers), %zu B chunked\n",
    sizeof REQ_8 - 1,
    REQ_32_LEN,
    CHUNKED_LEN
  );

  bench_request_line();
  bench_request_parse();
  bench_header_lookup();
  bench_body_decode();
  bench_write();
  bench_date();
  return 0;
}
