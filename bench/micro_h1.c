#include <stdio.h>
#include <string.h>

#include "cttp/core.h"

#include "bench.h"
#include "harness.h"

BENCH_IMPL("cttp")

BENCH("request_parse request line", "core") {
  size_t len = 0;
  char const* raw = bench_request_line(&len);
  cttp_header fields[32];
  size_t const iters = bench_iters();
  for (size_t i = 0; i < iters; i++) {
    cttp_req req = {.fields = fields, .field_cap = 32};
    if (cttp_req_parse(&req, raw, len) != CTTP_OK) {
      bench_fail("request_parse rejected the request line");
      return;
    }
  }
  bench_count(iters, iters * len);
}

BENCH("request_parse 8 minimal headers", "core") {
  size_t len = 0;
  char const* raw = bench_request_min(&len);
  cttp_header fields[32];
  size_t const iters = bench_iters();
  for (size_t i = 0; i < iters; i++) {
    cttp_req req = {.fields = fields, .field_cap = 32};
    if (cttp_req_parse(&req, raw, len) != CTTP_OK) {
      bench_fail("request_parse rejected the minimal request");
      return;
    }
  }
  bench_count(iters, iters * len);
}

BENCH("request_parse 8 headers", "core") {
  size_t len = 0;
  char const* raw = bench_request_8(&len);
  cttp_header fields[32];
  size_t const iters = bench_iters();
  for (size_t i = 0; i < iters; i++) {
    cttp_req req = {.fields = fields, .field_cap = 32};
    if (cttp_req_parse(&req, raw, len) != CTTP_OK) {
      bench_fail("request_parse rejected the 8-header request");
      return;
    }
  }
  bench_count(iters, iters * len);
}

BENCH("request_parse 8 headers 48-byte values", "core") {
  size_t len = 0;
  char const* raw = bench_request_wide(&len);
  cttp_header fields[32];
  size_t const iters = bench_iters();
  for (size_t i = 0; i < iters; i++) {
    cttp_req req = {.fields = fields, .field_cap = 32};
    if (cttp_req_parse(&req, raw, len) != CTTP_OK) {
      bench_fail("request_parse rejected the wide-value request");
      return;
    }
  }
  bench_count(iters, iters * len);
}

BENCH("request_parse 31 headers", "core") {
  size_t len = 0;
  char const* raw = bench_request_31(&len);
  cttp_header fields[64];
  size_t const iters = bench_iters();
  for (size_t i = 0; i < iters; i++) {
    cttp_req req = {.fields = fields, .field_cap = 64};
    if (cttp_req_parse(&req, raw, len) != CTTP_OK) {
      bench_fail("request_parse rejected the 31-header request");
      return;
    }
  }
  bench_count(iters, iters * len);
}

BENCH("res_parse 8 headers", "core") {
  size_t len = 0;
  char const* raw = bench_response_8(&len);
  cttp_header fields[32];
  size_t const iters = bench_iters();
  for (size_t i = 0; i < iters; i++) {
    cttp_res res = {.fields = fields, .field_cap = 32};
    if (cttp_res_parse(&res, raw, len) != CTTP_OK) {
      bench_fail("res_parse rejected the response");
      return;
    }
  }
  bench_count(iters, iters * len);
}

BENCH("field_next x-header-29 over 31 headers", "core") {
  size_t len = 0;
  char const* raw = bench_request_31(&len);
  cttp_header fields[64];
  cttp_req req = {.fields = fields, .field_cap = 64};
  if (cttp_req_parse(&req, raw, len) != CTTP_OK) {
    bench_fail("request_parse rejected the 31-header request");
    return;
  }
  size_t const iters = bench_iters();
  size_t sink = 0;
  for (size_t i = 0; i < iters; i++) {
    size_t cursor = 0;
    cttp_str value;
    if (cttp_field_next(fields, req.field_count, CTTP_LIT("x-header-29"), &cursor, &value)) {
      sink += value.len;
    }
  }
  if (sink == 0) { bench_fail("field_next found no x-header-29 field"); }
  bench_count(iters, 0);
}

BENCH("head_put 200 application/json", "core") {
  static char const BODY[] = "{\"ok\":true,\"items\":[],\"total\":0}";
  char out[512];
  size_t const iters = bench_iters();
  for (size_t i = 0; i < iters; i++) {
    cttp_writer w;
    cttp_writer_init(&w, out, sizeof out);
    cttp_head head = {
      .status = 200,
      .content_type = CTTP_LIT("application/json"),
      .len = sizeof BODY - 1,
      .flags = CTTP_H_KEEP_ALIVE,
    };
    bool const wrote = cttp_head_put(&w, &head)
      && cttp_put_str(&w, (cttp_str){.data = BODY, .len = sizeof BODY - 1});
    if (!wrote) {
      bench_fail("head_put ran out of room");
      return;
    }
  }
  bench_count(iters, 0);
}

BENCH("date_format http_date", "core") {
  char out[CTTP_HTTP_DATE_LEN];
  size_t const iters = bench_iters();
  size_t sink = 0;
  for (size_t i = 0; i < iters; i++) {
    sink += cttp_date_format(1767225600 + (int64_t)(i % 86400), out);
  }
  if (sink == 0) { bench_fail("date_format formatted nothing"); }
  bench_count(iters, 0);
}

BENCH("body_next chunked 16 KiB", "core") {
  size_t len = 0;
  size_t payload = 0;
  char const* raw = bench_chunked(&len, &payload);
  cttp_body const info = {.kind = CTTP_BODY_CHUNKED};
  size_t const iters = bench_iters();
  size_t spans = 0;
  for (size_t i = 0; i < iters; i++) {
    cttp_body_decoder dec;
    cttp_body_init(&dec, &info);
    size_t pos = 0;
    for (;;) {
      size_t used = 0;
      cttp_str slice;
      cttp_result const r = cttp_body_next(&dec, raw + pos, len - pos, &used, &slice);
      pos += used;
      if (r == CTTP_OK) {
        spans++;
        continue;
      }
      if (r != CTTP_EDONE) {
        bench_fail("body_next rejected the chunked body");
        return;
      }
      break;
    }
  }
  if (spans == 0) { bench_fail("body_next decoded no span"); }
  bench_count(iters, iters * payload);
}
