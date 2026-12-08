#include <llhttp.h>

#include "bench.h"
#include "harness.h"

BENCH_IMPL("llhttp")

typedef char const* (*input_fn)(size_t* len);

static int g_fields;
static int g_body;

static int on_field(llhttp_t* parser, char const* at, size_t len) {
  (void)parser;
  (void)at;
  g_fields += (int)len;
  return 0;
}

static int on_value(llhttp_t* parser, char const* at, size_t len) {
  (void)parser;
  (void)at;
  g_fields += (int)len;
  return 0;
}

static int on_body(llhttp_t* parser, char const* at, size_t len) {
  (void)parser;
  (void)at;
  g_body += (int)len;
  return 0;
}

static void settings_init(llhttp_settings_t* settings, bool body) {
  llhttp_settings_init(settings);
  settings->on_header_field = on_field;
  settings->on_header_value = on_value;
  if (body) { settings->on_body = on_body; }
}

static void run_head(input_fn get, llhttp_type_t type, char const* what, bool fields) {
  size_t len = 0;
  char const* raw = get(&len);
  llhttp_settings_t settings;
  settings_init(&settings, false);
  llhttp_t parser;
  size_t const iters = bench_iters();
  size_t sink = 0;
  for (size_t i = 0; i < iters; i++) {
    g_fields = 0;
    llhttp_init(&parser, type, &settings);
    llhttp_errno_t const err = llhttp_execute(&parser, raw, len);
    if (err != HPE_OK) {
      bench_fail(what);
      return;
    }
    sink += (size_t)g_fields;
  }
  if (fields && sink == 0) { bench_fail(what); }
  bench_count(iters, iters * len);
}

BENCH("request_parse request line", "core") {
  run_head(bench_request_line, HTTP_REQUEST, "llhttp rejected the request line", false);
}

BENCH("request_parse 8 minimal headers", "core") {
  run_head(bench_request_min, HTTP_REQUEST, "llhttp rejected the minimal request", true);
}

BENCH("request_parse 8 headers", "core") {
  run_head(bench_request_8, HTTP_REQUEST, "llhttp rejected the 8-header request", true);
}

BENCH("request_parse 8 headers 48-byte values", "core") {
  run_head(bench_request_wide, HTTP_REQUEST, "llhttp rejected the wide-value request", true);
}

BENCH("request_parse 31 headers", "core") {
  run_head(bench_request_31, HTTP_REQUEST, "llhttp rejected the 31-header request", true);
}

BENCH("res_parse 8 headers", "core") {
  run_head(bench_response_8, HTTP_RESPONSE, "llhttp rejected the response", true);
}

BENCH("body_next chunked 16 KiB", "core") {
  size_t len = 0;
  size_t payload = 0;
  char const* raw = bench_request_chunked(&len, &payload);
  llhttp_settings_t settings;
  settings_init(&settings, true);
  llhttp_t parser;
  size_t const iters = bench_iters();
  for (size_t i = 0; i < iters; i++) {
    g_body = 0;
    llhttp_init(&parser, HTTP_REQUEST, &settings);
    llhttp_errno_t const err = llhttp_execute(&parser, raw, len);
    if (err != HPE_OK || (size_t)g_body != payload) {
      bench_fail("llhttp decoded the chunked body differently");
      return;
    }
  }
  bench_count(iters, iters * payload);
}
