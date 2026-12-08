#include <picohttpparser.h>

#include <string.h>

#include "bench.h"
#include "harness.h"

BENCH_IMPL("picohttpparser")

typedef char const* (*input_fn)(size_t* len);

static bool field_is(struct phr_header const* header, char const* name) {
  size_t const len = strlen(name);
  if (header->name_len != len) { return false; }
  for (size_t i = 0; i < len; i++) {
    unsigned char a = (unsigned char)header->name[i];
    unsigned char b = (unsigned char)name[i];
    if (a >= 'A' && a <= 'Z') { a = (unsigned char)(a - 'A' + 'a'); }
    if (b >= 'A' && b <= 'Z') { b = (unsigned char)(b - 'A' + 'a'); }
    if (a != b) { return false; }
  }
  return true;
}

static void run_request(input_fn get, char const* what) {
  size_t len = 0;
  char const* raw = get(&len);
  struct phr_header headers[64];
  size_t const iters = bench_iters();
  size_t sink = 0;
  for (size_t i = 0; i < iters; i++) {
    size_t count = 64;
    char const* method = 0;
    size_t method_len = 0;
    char const* path = 0;
    size_t path_len = 0;
    int minor = 0;
    int const rc = phr_parse_request(
      raw,
      len,
      &method,
      &method_len,
      &path,
      &path_len,
      &minor,
      headers,
      &count,
      0
    );
    if (rc < 0) {
      bench_fail(what);
      return;
    }
    sink += count + method_len + path_len;
  }
  if (sink == 0) { bench_fail(what); }
  bench_count(iters, iters * len);
}

BENCH("request_parse request line", "core") {
  run_request(bench_request_line, "picohttpparser rejected the request line");
}

BENCH("request_parse 8 minimal headers", "core") {
  run_request(bench_request_min, "picohttpparser rejected the minimal request");
}

BENCH("request_parse 8 headers", "core") {
  run_request(bench_request_8, "picohttpparser rejected the 8-header request");
}

BENCH("request_parse 8 headers 48-byte values", "core") {
  run_request(bench_request_wide, "picohttpparser rejected the wide-value request");
}

BENCH("request_parse 31 headers", "core") {
  run_request(bench_request_31, "picohttpparser rejected the 31-header request");
}

BENCH("res_parse 8 headers", "core") {
  size_t len = 0;
  char const* raw = bench_response_8(&len);
  struct phr_header headers[32];
  size_t const iters = bench_iters();
  size_t sink = 0;
  for (size_t i = 0; i < iters; i++) {
    size_t count = 32;
    int minor = 0;
    int status = 0;
    char const* message = 0;
    size_t message_len = 0;
    int const rc =
      phr_parse_response(raw, len, &minor, &status, &message, &message_len, headers, &count, 0);
    if (rc < 0) {
      bench_fail("picohttpparser rejected the response");
      return;
    }
    sink += count + message_len;
  }
  if (sink == 0) { bench_fail("picohttpparser parsed no field"); }
  bench_count(iters, iters * len);
}

BENCH("field_next x-header-29 over 31 headers", "core") {
  size_t len = 0;
  char const* raw = bench_request_31(&len);
  struct phr_header headers[64];
  size_t count = 64;
  char const* method = 0;
  size_t method_len = 0;
  char const* path = 0;
  size_t path_len = 0;
  int minor = 0;
  int const parsed =
    phr_parse_request(raw, len, &method, &method_len, &path, &path_len, &minor, headers, &count, 0);
  if (parsed < 0) {
    bench_fail("picohttpparser rejected the 31-header request");
    return;
  }
  size_t const iters = bench_iters();
  size_t sink = 0;
  for (size_t i = 0; i < iters; i++) {
    for (size_t k = 0; k < count; k++) {
      if (field_is(&headers[k], "x-header-29")) {
        sink += headers[k].value_len;
        break;
      }
    }
  }
  if (sink == 0) { bench_fail("picohttpparser found no x-header-29 field"); }
  bench_count(iters, 0);
}
